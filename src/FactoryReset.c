#include "FactoryReset.h"
#include "BcdHive.h"
#include "Screen.h"
#include "Log.h"

#define RESET_STORE_PATH        L"\\EFI\\Microsoft\\Boot\\BCD"
#define RESET_STORE_MAX_SIZE    (16 * 1024 * 1024)
// {globalsettings}
#define RESET_OBJECT            ((CONST CHAR8*) "{7ea2e1ac-2e61-4728-aaa3-896d9d0a9f0e}")
#define RESET_ELEMENT           0x25000AAA
#define RESET_SCENARIO_MASK     0x7FF
#define RESET_FIELDS_MASK       0x3FFFFF
// Scenario 2, second field 1
#define RESET_REQUEST           0x802

#define RESET_TICK_MS           20
// Microsoft's gives 30 s for each button
#define RESET_STEP_MS           30000
// Firmware repeats a button while it is held. Events of the same button
// closer together than this belong to one press.
#define RESET_REPEAT_GAP_MS     600
#define RESET_MESSAGE_MS        30000

static const SCREEN_COLOR mColorText = { 0xFF, 0xFF, 0xFF };
static const SCREEN_COLOR mColorDim = { 0xA0, 0xA0, 0xA0 };
static const SCREEN_COLOR mColorDone = { 0x00, 0x78, 0xD7 };
static const SCREEN_COLOR mColorError = { 0xFF, 0x60, 0x60 };

// What Microsoft's reads: volume up, volume down, power, volume down
static const UINT16 mSequence[] = { SCAN_UP, SCAN_DOWN, SCAN_SUSPEND, SCAN_DOWN };
#define RESET_SEQUENCE_LENGTH   (sizeof(mSequence) / sizeof(mSequence[0]))

static CHAR16* mExplanation[] = {
	L"This starts Windows 10 Mobile's",
	L"factory reset, as its Developer",
	L"Menu does. The phone restarts",
	L"into it.",
	L"",
	L"Press in turn to go ahead:",
	L"volume up, volume down,",
	L"power, volume down",
	L"",
	L"To cancel, wait 30 seconds"
};
#define RESET_EXPLANATION_LINES (sizeof(mExplanation) / sizeof(mExplanation[0]))

typedef struct _RESET_FLAG {
	EFI_HANDLE Volume;
	UINT64 Value;
	// Where the value's 8 bytes are in the store file
	UINTN Offset;
} RESET_FLAG;

typedef struct _RESET_SCREEN {
	SCREEN Screen;
	SCREEN_INPUT Input;
	UINTN TitleScale;
	UINTN TextScale;
	UINTN Top;
} RESET_SCREEN;

// ---------------------------------------------------------------------------
// The store

static EFI_STATUS OpenStore(EFI_HANDLE Volume, UINT64 Mode, EFI_FILE_PROTOCOL** File)
{
	EFI_STATUS Status;
	EFI_SIMPLE_FILE_SYSTEM_PROTOCOL* FileSystem = NULL;
	EFI_FILE_PROTOCOL* Root = NULL;

	Status = gBS->HandleProtocol(Volume, &gEfiSimpleFileSystemProtocolGuid, (VOID**) &FileSystem);
	if (EFI_ERROR(Status) || FileSystem == NULL) return EFI_NOT_FOUND;

	Status = FileSystem->OpenVolume(FileSystem, &Root);
	if (EFI_ERROR(Status)) return Status;

	Status = Root->Open(Root, File, RESET_STORE_PATH, Mode, 0);
	Root->Close(Root);

	return Status;
}

static EFI_STATUS ReadStore(EFI_HANDLE Volume, UINT8** Data, UINTN* Size)
{
	EFI_STATUS Status;
	EFI_FILE_PROTOCOL* File = NULL;
	EFI_FILE_INFO* Info = NULL;
	UINTN InfoSize = 0;
	UINT8* Buffer = NULL;
	UINTN BufferSize;

	Status = OpenStore(Volume, EFI_FILE_MODE_READ, &File);
	if (EFI_ERROR(Status)) return Status;

	Status = File->GetInfo(File, &gEfiFileInfoGuid, &InfoSize, NULL);
	if (Status == EFI_BUFFER_TOO_SMALL)
	{
		Status = gBS->AllocatePool(EfiBootServicesData, InfoSize, (VOID**) &Info);
		if (!EFI_ERROR(Status)) Status = File->GetInfo(File, &gEfiFileInfoGuid, &InfoSize, Info);
	}

	if (EFI_ERROR(Status) || Info == NULL)
	{
		if (!EFI_ERROR(Status)) Status = EFI_DEVICE_ERROR;
		goto Done;
	}

	if (Info->FileSize == 0 || Info->FileSize > RESET_STORE_MAX_SIZE)
	{
		Status = EFI_BAD_BUFFER_SIZE;
		goto Done;
	}

	BufferSize = (UINTN) Info->FileSize;
	Status = gBS->AllocatePool(EfiBootServicesData, BufferSize, (VOID**) &Buffer);
	if (EFI_ERROR(Status)) goto Done;

	Status = File->Read(File, &BufferSize, Buffer);
	if (!EFI_ERROR(Status) && BufferSize != (UINTN) Info->FileSize) Status = EFI_DEVICE_ERROR;

	if (EFI_ERROR(Status))
	{
		gBS->FreePool(Buffer);
		goto Done;
	}

	*Data = Buffer;
	*Size = BufferSize;

Done:
	if (Info != NULL) gBS->FreePool(Info);
	File->Close(File);
	return Status;
}

static EFI_STATUS FindFlagOn(EFI_HANDLE Volume, RESET_FLAG* Flag)
{
	EFI_STATUS Status;
	UINT8* Data = NULL;
	UINTN Size = 0;

	Status = ReadStore(Volume, &Data, &Size);
	if (EFI_ERROR(Status)) return Status;

	Status = BcdHiveFindInteger(Data, Size, RESET_OBJECT, RESET_ELEMENT, &Flag->Value, &Flag->Offset);
	gBS->FreePool(Data);

	Flag->Volume = Volume;
	return Status;
}

// The store the boot manager uses: the one on the volume it was started
// from, the EFIESP. No other volume is looked at, since a copy of the EFIESP
// on a memory card would have one as well, and changing that would do
// nothing.
static EFI_STATUS FindFlag(EFI_HANDLE ImageHandle, RESET_FLAG* Flag)
{
	EFI_STATUS Status;
	EFI_LOADED_IMAGE* Image = NULL;

	Status = gBS->HandleProtocol(ImageHandle, &LoadedImageProtocol, (VOID**) &Image);
	if (EFI_ERROR(Status) || Image == NULL || Image->DeviceHandle == NULL) return EFI_NOT_FOUND;

	return FindFlagOn(Image->DeviceHandle, Flag);
}

// Writes the value's 8 bytes in place and reads them back
static EFI_STATUS WriteFlag(RESET_FLAG* Flag, UINT64 Value)
{
	EFI_STATUS Status;
	RESET_FLAG Check;
	EFI_FILE_PROTOCOL* File = NULL;
	UINT8 Bytes[8];
	UINTN Size = sizeof(Bytes);

	// Nothing may have changed since the store was read
	Status = FindFlagOn(Flag->Volume, &Check);
	if (EFI_ERROR(Status)) return Status;
	if (Check.Offset != Flag->Offset || Check.Value != Flag->Value) return EFI_MEDIA_CHANGED;

	for (UINTN Index = 0; Index < sizeof(Bytes); Index++)
	{
		Bytes[Index] = (UINT8) (Value >> (8 * Index));
	}

	Status = OpenStore(Flag->Volume, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, &File);
	if (EFI_ERROR(Status)) return Status;

	Status = File->SetPosition(File, Flag->Offset);
	if (!EFI_ERROR(Status)) Status = File->Write(File, &Size, Bytes);
	if (!EFI_ERROR(Status) && Size != sizeof(Bytes)) Status = EFI_DEVICE_ERROR;
	if (!EFI_ERROR(Status)) Status = File->Flush(File);
	File->Close(File);

	if (EFI_ERROR(Status)) return Status;

	Status = FindFlagOn(Flag->Volume, &Check);
	if (EFI_ERROR(Status)) return Status;

	return Check.Value == Value ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

BOOLEAN FactoryResetAvailable(EFI_HANDLE ImageHandle)
{
	RESET_FLAG Flag;

	return !EFI_ERROR(FindFlag(ImageHandle, &Flag));
}

// ---------------------------------------------------------------------------
// The screen

static VOID DrawLines(RESET_SCREEN* Ui, CHAR16* Title, CHAR16** Lines, UINTN Count, const SCREEN_COLOR* Color)
{
	UINTN Line;

	ScreenFill(&Ui->Screen, 0, 0, Ui->Screen.Width, Ui->Screen.Height, &gScreenBlack);

	Line = Ui->Screen.Height / 8;
	ScreenDrawTextCentered(&Ui->Screen, Title, Line, Ui->TitleScale, &mColorText);
	Line += ScreenTextHeight(Ui->TitleScale) + ScreenTextHeight(Ui->TextScale);

	for (UINTN Index = 0; Index < Count; Index++)
	{
		ScreenDrawTextCentered(&Ui->Screen, Lines[Index], Line, Ui->TextScale, Color);
		Line += ScreenTextHeight(Ui->TextScale);
	}

	Ui->Top = Line + ScreenTextHeight(Ui->TextScale);
}

static VOID DrawProgress(RESET_SCREEN* Ui, UINTN Done)
{
	CHAR16 Text[16];

	UnicodeSPrint(Text, sizeof(Text), L"%u of %u", (UINT32) Done, (UINT32) RESET_SEQUENCE_LENGTH);
	ScreenFill(&Ui->Screen, 0, Ui->Top, Ui->Screen.Width, ScreenTextHeight(Ui->TitleScale), &gScreenBlack);
	ScreenDrawTextCentered(&Ui->Screen, Text, Ui->Top, Ui->TitleScale, &mColorDone);
}

// Shows a message until a button, or for Milliseconds
static VOID ShowMessage(
	RESET_SCREEN* Ui,
	CHAR16* Title,
	CHAR16** Lines,
	UINTN Count,
	const SCREEN_COLOR* Color,
	UINTN Milliseconds
)
{
	EFI_INPUT_KEY Key;

	DrawLines(Ui, Title, Lines, Count, Color);

	// A button still held is not an answer
	gBS->Stall(500 * 1000);
	for (UINTN Index = 0; Index < 32 && ScreenReadKey(&Ui->Input, &Key); Index++) { }

	for (UINTN Waited = 0; Waited < Milliseconds; Waited += RESET_TICK_MS)
	{
		if (ScreenReadKey(&Ui->Input, &Key)) return;
		gBS->Stall(RESET_TICK_MS * 1000);
	}
}

static VOID ShowProblem(RESET_SCREEN* Ui, CHAR16* First, CHAR16* Second, EFI_STATUS Status)
{
	CHAR16 Code[48];
	CHAR16* Lines[5];

	UnicodeSPrint(Code, sizeof(Code), L"(%r)", Status);

	Lines[0] = First;
	Lines[1] = Second;
	Lines[2] = Code;
	Lines[3] = L"";
	Lines[4] = L"Any button: back to the menu";
	ShowMessage(Ui, L"Factory reset", Lines, 5, &mColorError, RESET_MESSAGE_MS);
}

// TRUE when the user pressed the whole sequence. As with Microsoft's, buttons
// before the first volume up do not count, and every step has 30 seconds.
static BOOLEAN AskConfirmation(RESET_SCREEN* Ui)
{
	EFI_INPUT_KEY Key;
	UINTN Position = 0;
	UINT64 Now = 0;
	UINT64 LastStep = 0;
	UINT64 LastKeyAt = 0;
	UINT16 LastKey = 0;

	DrawLines(Ui, L"Factory reset", mExplanation, RESET_EXPLANATION_LINES, &mColorDim);

	// The press that chose this entry is not an answer
	for (UINTN Index = 0; Index < 32 && ScreenReadKey(&Ui->Input, &Key); Index++) { }

	for (;;)
	{
		while (ScreenReadKey(&Ui->Input, &Key))
		{
			if (Position == 0 && Key.ScanCode != mSequence[0]) continue;

			if (Position != 0 && Key.ScanCode == LastKey && Now - LastKeyAt <= RESET_REPEAT_GAP_MS)
			{
				LastKeyAt = Now;
				continue;
			}

			if (Key.ScanCode != mSequence[Position]) return FALSE;

			Position++;
			LastKey = Key.ScanCode;
			LastKeyAt = Now;
			LastStep = Now;
			DrawProgress(Ui, Position);

			if (Position == RESET_SEQUENCE_LENGTH) return TRUE;
		}

		if (Now - LastStep >= RESET_STEP_MS) return FALSE;

		gBS->Stall(RESET_TICK_MS * 1000);
		Now += RESET_TICK_MS;
	}
}

VOID FactoryResetRun(EFI_HANDLE ImageHandle)
{
	EFI_STATUS Status;
	RESET_SCREEN Ui;
	RESET_FLAG Flag;
	CHAR16* Lines[2];

	SetMem(&Ui, sizeof(Ui), 0);

	// Without a screen nobody can see what is asked
	if (EFI_ERROR(ScreenOpen(&Ui.Screen))) return;
	ScreenOpenInput(&Ui.Input);
	if (Ui.Input.Extended == NULL && Ui.Input.Simple == NULL) return;

	Ui.TitleScale = ScreenReadableScale(&Ui.Screen);
	Ui.TextScale = ScreenDetailScale(Ui.TitleScale);

	Status = FindFlag(ImageHandle, &Flag);
	if (EFI_ERROR(Status))
	{
		ShowProblem(&Ui, L"The boot configuration could not", L"be read. Nothing was changed.", Status);
		return;
	}

	// Microsoft's asks only when no other scenario is pending
	if ((Flag.Value & RESET_SCENARIO_MASK) != 0)
	{
		ShowProblem(&Ui, L"Another startup task is pending.", L"Nothing was changed.", EFI_ALREADY_STARTED);
		return;
	}

	if (!AskConfirmation(&Ui))
	{
		Lines[0] = L"Nothing was changed.";
		ShowMessage(&Ui, L"Cancelled", Lines, 1, &mColorDim, 3000);
		return;
	}

	// WriteFlag reads the store again and leaves it alone if it changed
	Status = WriteFlag(&Flag, (Flag.Value & ~(UINT64) RESET_FIELDS_MASK) | RESET_REQUEST);
	if (EFI_ERROR(Status))
	{
		ShowProblem(&Ui, L"The boot configuration could not", L"be changed.", Status);
		return;
	}

	Lines[0] = L"Restarting into Windows 10";
	Lines[1] = L"Mobile's factory reset";
	DrawLines(&Ui, L"Factory reset", Lines, 2, &mColorDim);
	gBS->Stall(2 * 1000 * 1000);

	gRT->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, NULL);
}
