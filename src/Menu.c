#include "Menu.h"
#include "Font16x32.h"

// One step of the input loop, and how often the countdown is redrawn
#define MENU_POLL_MICROSECONDS      20000
#define MENU_POLLS_PER_SECOND       (1000000 / MENU_POLL_MICROSECONDS)

// The text is scaled in whole steps so that about 30 title characters fit
// across the short side of the screen: 3x on 1440 pixels, 2x on 1080, 1x on 720.
#define MENU_PIXELS_PER_SCALE_STEP  480

typedef struct _MENU_COLOR {
	UINT8 Red;
	UINT8 Green;
	UINT8 Blue;
} MENU_COLOR;

static const MENU_COLOR mColorBackground = { 0x00, 0x00, 0x00 };
static const MENU_COLOR mColorText = { 0xFF, 0xFF, 0xFF };
static const MENU_COLOR mColorDim = { 0xA0, 0xA0, 0xA0 };
static const MENU_COLOR mColorSelected = { 0x00, 0x78, 0xD7 };

typedef struct _MENU_SCREEN {
	EFI_GRAPHICS_OUTPUT_PROTOCOL* Gop;
	// Set when the firmware refuses Blt and the frame buffer is written instead
	UINT32* FrameBuffer;
	UINTN PixelsPerScanLine;
	BOOLEAN FrameBufferIsBgr;
	UINTN Width;
	UINTN Height;

	UINTN TitleScale;
	UINTN DetailScale;
	UINTN Margin;
	UINTN Padding;
	UINTN RowHeight;
	UINTN RowGap;
	UINTN RowsTop;
	UINTN HeaderTop;
	UINTN CountdownTop;
	UINTN HintTop;
} MENU_SCREEN;

typedef struct _MENU_INPUT {
	EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL* Extended;
	SIMPLE_INPUT_INTERFACE* Simple;
} MENU_INPUT;

static UINTN TextLength(CHAR16* Text)
{
	UINTN Length = 0;

	if (Text == NULL) return 0;
	while (Text[Length] != 0) Length++;
	return Length;
}

static UINTN TextWidth(CHAR16* Text, UINTN Scale)
{
	return TextLength(Text) * FONT_GLYPH_WIDTH * Scale;
}

static EFI_STATUS FillRect(
	MENU_SCREEN* Screen,
	UINTN X,
	UINTN Y,
	UINTN Width,
	UINTN Height,
	const MENU_COLOR* Color
)
{
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL Pixel;
	UINT32 Raw;

	// Clip to the screen
	if (X >= Screen->Width || Y >= Screen->Height) return EFI_SUCCESS;
	if (Width > Screen->Width - X) Width = Screen->Width - X;
	if (Height > Screen->Height - Y) Height = Screen->Height - Y;
	if (Width == 0 || Height == 0) return EFI_SUCCESS;

	if (Screen->FrameBuffer != NULL)
	{
		Raw = Screen->FrameBufferIsBgr ?
			((UINT32) Color->Blue | ((UINT32) Color->Green << 8) | ((UINT32) Color->Red << 16)) :
			((UINT32) Color->Red | ((UINT32) Color->Green << 8) | ((UINT32) Color->Blue << 16));

		for (UINTN Row = 0; Row < Height; Row++)
		{
			UINT32* Line = Screen->FrameBuffer + (Y + Row) * Screen->PixelsPerScanLine + X;
			for (UINTN Column = 0; Column < Width; Column++)
			{
				Line[Column] = Raw;
			}
		}

		return EFI_SUCCESS;
	}

	Pixel.Blue = Color->Blue;
	Pixel.Green = Color->Green;
	Pixel.Red = Color->Red;
	Pixel.Reserved = 0;

	return Screen->Gop->Blt(
		Screen->Gop,
		&Pixel,
		EfiBltVideoFill,
		0,
		0,
		X,
		Y,
		Width,
		Height,
		0
	);
}

// Draws text with its top left corner at X, Y. The background is left alone,
// so the caller clears the area first. Text that does not fit is cut off.
static VOID DrawText(
	MENU_SCREEN* Screen,
	CHAR16* Text,
	UINTN X,
	UINTN Y,
	UINTN Scale,
	const MENU_COLOR* Color
)
{
	UINTN Length = TextLength(Text);

	for (UINTN Index = 0; Index < Length; Index++)
	{
		UINTN GlyphX = X + Index * FONT_GLYPH_WIDTH * Scale;
		CHAR16 Character = Text[Index];
		const UINT16* Glyph;

		if (GlyphX + FONT_GLYPH_WIDTH * Scale > Screen->Width) break;

		if (Character < FONT_FIRST_CHAR || Character > FONT_LAST_CHAR)
		{
			Character = L'?';
		}

		Glyph = gFontGlyphs[Character - FONT_FIRST_CHAR];

		for (UINTN Row = 0; Row < FONT_GLYPH_HEIGHT; Row++)
		{
			UINT16 Bits = Glyph[Row];
			UINTN Column = 0;

			if (Bits == 0) continue;

			// One rectangle for every run of set pixels in the row
			while (Column < FONT_GLYPH_WIDTH)
			{
				UINTN RunStart;

				while (Column < FONT_GLYPH_WIDTH && (Bits & (0x8000 >> Column)) == 0) Column++;
				if (Column >= FONT_GLYPH_WIDTH) break;

				RunStart = Column;
				while (Column < FONT_GLYPH_WIDTH && (Bits & (0x8000 >> Column)) != 0) Column++;

				FillRect(
					Screen,
					GlyphX + RunStart * Scale,
					Y + Row * Scale,
					(Column - RunStart) * Scale,
					Scale,
					Color
				);
			}
		}
	}
}

static VOID DrawTextCentered(
	MENU_SCREEN* Screen,
	CHAR16* Text,
	UINTN Y,
	UINTN Scale,
	const MENU_COLOR* Color
)
{
	UINTN Width = TextWidth(Text, Scale);
	UINTN X = Width < Screen->Width ? (Screen->Width - Width) / 2 : 0;

	DrawText(Screen, Text, X, Y, Scale, Color);
}

static CHAR16* mHeaderTitle = L"Boot Shim";
static CHAR16* mHeaderDetail = L"Choose what to start";
static CHAR16* mHintMove = L"Volume up / down: move";
static CHAR16* mHintStart = L"Any other button: start";
// The longest countdown text, used to size the text
static CHAR16* mCountdownSample = L"Starting in 9999 s";

static UINTN LongestLength(CHAR16* A, CHAR16* B)
{
	UINTN LengthA = TextLength(A);
	UINTN LengthB = TextLength(B);

	return LengthA > LengthB ? LengthA : LengthB;
}

// Sizes that follow from a pair of text scales
static VOID MeasureLayout(
	MENU_SCREEN* Screen,
	UINTN TitleScale,
	UINTN DetailScale,
	UINTN Count,
	UINTN* HeaderHeight,
	UINTN* FooterHeight,
	UINTN* RowsHeight
)
{
	UINTN ShortSide = Screen->Width < Screen->Height ? Screen->Width : Screen->Height;

	Screen->TitleScale = TitleScale;
	Screen->DetailScale = DetailScale;
	Screen->Margin = ShortSide / 24;
	Screen->Padding = 8 * TitleScale;
	Screen->RowHeight = FONT_GLYPH_HEIGHT * TitleScale + FONT_GLYPH_HEIGHT * DetailScale + 3 * Screen->Padding;
	Screen->RowGap = Screen->Padding;

	// Title and subtitle at the top; countdown and two hint lines at the bottom
	*HeaderHeight = 2 * Screen->Margin + FONT_GLYPH_HEIGHT * TitleScale + Screen->Padding +
		FONT_GLYPH_HEIGHT * DetailScale + Screen->Margin;
	*FooterHeight = Screen->Margin + 3 * FONT_GLYPH_HEIGHT * DetailScale + 3 * Screen->Padding +
		Screen->Margin;
	*RowsHeight = Count * Screen->RowHeight + (Count - 1) * Screen->RowGap;
}

// Picks text sizes and positions for the screen at hand. Descriptions are one
// step smaller than titles from 3x up. When the longest line does not fit
// across, or the rows do not fit between header and footer, descriptions
// shrink first and titles after.
static VOID LayoutScreen(
	MENU_SCREEN* Screen,
	BOOT_MENU_ENTRY* Entries,
	UINTN Count
)
{
	UINTN ShortSide = Screen->Width < Screen->Height ? Screen->Width : Screen->Height;
	UINTN LongestTitle = TextLength(mHeaderTitle);
	UINTN LongestDetail = LongestLength(mHeaderDetail, mCountdownSample);
	UINTN TitleScale = ShortSide / MENU_PIXELS_PER_SCALE_STEP;
	UINTN DetailScale;
	UINTN HeaderHeight = 0;
	UINTN FooterHeight = 0;
	UINTN RowsHeight = 0;
	UINTN Available;
	BOOLEAN Fits = FALSE;

	if (LongestLength(mHintMove, mHintStart) > LongestDetail)
	{
		LongestDetail = LongestLength(mHintMove, mHintStart);
	}

	for (UINTN Index = 0; Index < Count; Index++)
	{
		if (TextLength(Entries[Index].Title) > LongestTitle) LongestTitle = TextLength(Entries[Index].Title);
		if (TextLength(Entries[Index].Detail) > LongestDetail) LongestDetail = TextLength(Entries[Index].Detail);
	}

	if (TitleScale < 1) TitleScale = 1;

	for (; TitleScale >= 1 && !Fits; TitleScale--)
	{
		for (DetailScale = TitleScale >= 3 ? TitleScale - 1 : TitleScale; DetailScale >= 1; DetailScale--)
		{
			UINTN Sides;

			MeasureLayout(Screen, TitleScale, DetailScale, Count, &HeaderHeight, &FooterHeight, &RowsHeight);
			Sides = 2 * Screen->Margin + 4 * Screen->Padding;

			if (LongestTitle * FONT_GLYPH_WIDTH * TitleScale + Sides <= Screen->Width &&
				LongestDetail * FONT_GLYPH_WIDTH * DetailScale + Sides <= Screen->Width &&
				HeaderHeight + RowsHeight + FooterHeight <= Screen->Height)
			{
				Fits = TRUE;
				break;
			}
		}
	}

	// Nothing fits: the smallest text it is, cut off where it has to be
	if (!Fits)
	{
		MeasureLayout(Screen, 1, 1, Count, &HeaderHeight, &FooterHeight, &RowsHeight);
	}

	Screen->HeaderTop = 2 * Screen->Margin;
	Screen->HintTop = Screen->Height > FooterHeight ?
		Screen->Height - Screen->Margin - 2 * FONT_GLYPH_HEIGHT * Screen->DetailScale - Screen->Padding : 0;
	Screen->CountdownTop = Screen->HintTop > FONT_GLYPH_HEIGHT * Screen->DetailScale + 2 * Screen->Padding ?
		Screen->HintTop - FONT_GLYPH_HEIGHT * Screen->DetailScale - 2 * Screen->Padding : 0;

	// Rows sit in the middle of what is left between header and footer
	Available = Screen->Height > HeaderHeight + FooterHeight ?
		Screen->Height - HeaderHeight - FooterHeight : 0;
	Screen->RowsTop = HeaderHeight + (Available > RowsHeight ? (Available - RowsHeight) / 2 : 0);
}

static VOID DrawRow(
	MENU_SCREEN* Screen,
	BOOT_MENU_ENTRY* Entry,
	UINTN Index,
	BOOLEAN IsSelected
)
{
	UINTN Top = Screen->RowsTop + Index * (Screen->RowHeight + Screen->RowGap);
	UINTN Left = Screen->Margin;
	UINTN Width = Screen->Width - 2 * Screen->Margin;
	UINTN TextLeft = Left + 2 * Screen->Padding;

	FillRect(Screen, Left, Top, Width, Screen->RowHeight, IsSelected ? &mColorSelected : &mColorBackground);

	DrawText(
		Screen,
		Entry->Title,
		TextLeft,
		Top + Screen->Padding,
		Screen->TitleScale,
		&mColorText
	);

	DrawText(
		Screen,
		Entry->Detail,
		TextLeft,
		Top + 2 * Screen->Padding + FONT_GLYPH_HEIGHT * Screen->TitleScale,
		Screen->DetailScale,
		IsSelected ? &mColorText : &mColorDim
	);
}

static VOID DrawCountdown(
	MENU_SCREEN* Screen,
	UINTN SecondsLeft,
	BOOLEAN IsCounting
)
{
	CHAR16 Text[32];
	CHAR16 Digits[8];
	CHAR16* Prefix = L"Starting in ";
	UINTN Length = 0;
	UINTN DigitCount = 0;

	FillRect(
		Screen,
		0,
		Screen->CountdownTop,
		Screen->Width,
		FONT_GLYPH_HEIGHT * Screen->DetailScale,
		&mColorBackground
	);

	if (!IsCounting) return;

	if (SecondsLeft > 9999) SecondsLeft = 9999;

	while (Prefix[Length] != 0)
	{
		Text[Length] = Prefix[Length];
		Length++;
	}

	do
	{
		Digits[DigitCount++] = (CHAR16) (L'0' + SecondsLeft % 10);
		SecondsLeft /= 10;
	} while (SecondsLeft != 0);

	while (DigitCount != 0) Text[Length++] = Digits[--DigitCount];

	Text[Length++] = L' ';
	Text[Length++] = L's';
	Text[Length] = 0;

	DrawTextCentered(Screen, Text, Screen->CountdownTop, Screen->DetailScale, &mColorText);
}

static VOID DrawAll(
	MENU_SCREEN* Screen,
	BOOT_MENU_ENTRY* Entries,
	UINTN Count,
	UINTN Current
)
{
	FillRect(Screen, 0, 0, Screen->Width, Screen->Height, &mColorBackground);

	DrawTextCentered(Screen, mHeaderTitle, Screen->HeaderTop, Screen->TitleScale, &mColorText);
	DrawTextCentered(
		Screen,
		mHeaderDetail,
		Screen->HeaderTop + FONT_GLYPH_HEIGHT * Screen->TitleScale + Screen->Padding,
		Screen->DetailScale,
		&mColorDim
	);

	for (UINTN Index = 0; Index < Count; Index++)
	{
		DrawRow(Screen, &Entries[Index], Index, Index == Current);
	}

	DrawTextCentered(Screen, mHintMove, Screen->HintTop, Screen->DetailScale, &mColorDim);
	DrawTextCentered(
		Screen,
		mHintStart,
		Screen->HintTop + FONT_GLYPH_HEIGHT * Screen->DetailScale + Screen->Padding,
		Screen->DetailScale,
		&mColorDim
	);
}

static EFI_STATUS OpenScreen(MENU_SCREEN* Screen)
{
	EFI_STATUS Status;
	EFI_GRAPHICS_OUTPUT_MODE_INFORMATION* Info;

	SetMem(Screen, sizeof(MENU_SCREEN), 0);

	Status = gBS->LocateProtocol(
		&gEfiGraphicsOutputProtocolGuid,
		NULL,
		(VOID**) &Screen->Gop
	);

	if (EFI_ERROR(Status) || Screen->Gop == NULL || Screen->Gop->Mode == NULL ||
		Screen->Gop->Mode->Info == NULL)
	{
		return EFI_UNSUPPORTED;
	}

	Info = Screen->Gop->Mode->Info;
	Screen->Width = Info->HorizontalResolution;
	Screen->Height = Info->VerticalResolution;

	// Too small for even the smallest text
	if (Screen->Width < 320 || Screen->Height < 240) return EFI_UNSUPPORTED;

	// Blt is the firmware's own way to put pixels on the panel, so it is tried
	// first. When it is refused, write to the frame buffer directly, which
	// needs a 32 bit pixel format.
	Status = FillRect(Screen, 0, 0, Screen->Width, Screen->Height, &mColorBackground);
	if (!EFI_ERROR(Status)) return EFI_SUCCESS;

	if ((Info->PixelFormat != PixelRedGreenBlueReserved8BitPerColor &&
		Info->PixelFormat != PixelBlueGreenRedReserved8BitPerColor) ||
		Screen->Gop->Mode->FrameBufferBase == 0 ||
		Screen->Gop->Mode->FrameBufferBase > UINT32_MAX ||
		Info->PixelsPerScanLine < Screen->Width)
	{
		return EFI_UNSUPPORTED;
	}

	Screen->FrameBuffer = (UINT32*) (UINTN) Screen->Gop->Mode->FrameBufferBase;
	Screen->PixelsPerScanLine = Info->PixelsPerScanLine;
	Screen->FrameBufferIsBgr = Info->PixelFormat == PixelBlueGreenRedReserved8BitPerColor;

	return EFI_SUCCESS;
}

static VOID OpenInput(MENU_INPUT* Input)
{
	EFI_STATUS Status;

	Input->Extended = NULL;
	Input->Simple = gST->ConIn;

	// Like the Windows Boot Manager: the extended protocol when the console
	// has it, the plain one otherwise. Never both, they may share one queue.
	if (gST->ConsoleInHandle != NULL)
	{
		Status = gBS->HandleProtocol(
			gST->ConsoleInHandle,
			&SimpleTextInputExProtocol,
			(VOID**) &Input->Extended
		);

		if (EFI_ERROR(Status)) Input->Extended = NULL;
	}
}

static BOOLEAN ReadKey(MENU_INPUT* Input, EFI_INPUT_KEY* Key)
{
	EFI_STATUS Status;
	EFI_KEY_DATA KeyData;

	if (Input->Extended != NULL)
	{
		Status = Input->Extended->ReadKeyStrokeEx(Input->Extended, &KeyData);
		if (EFI_ERROR(Status)) return FALSE;
		*Key = KeyData.Key;
	}
	else if (Input->Simple != NULL)
	{
		Status = Input->Simple->ReadKeyStroke(Input->Simple, Key);
		if (EFI_ERROR(Status)) return FALSE;
	}
	else
	{
		return FALSE;
	}

	// A change of shift state alone is not a button
	return Key->ScanCode != 0 || Key->UnicodeChar != 0;
}

EFI_STATUS BootMenuRun(
	BOOT_MENU_ENTRY* Entries,
	UINTN Count,
	UINTN DefaultIndex,
	UINTN TimeoutSeconds,
	UINTN* Selected
)
{
	EFI_STATUS Status;
	MENU_SCREEN Screen;
	MENU_INPUT Input;
	EFI_INPUT_KEY Key;
	UINTN Current;
	UINTN SecondsLeft;
	UINTN Polls = 0;
	BOOLEAN IsCounting;

	if (Entries == NULL || Selected == NULL || Count == 0 || Count > BOOT_MENU_MAX_ENTRIES)
	{
		return EFI_INVALID_PARAMETER;
	}

	Status = OpenScreen(&Screen);
	if (EFI_ERROR(Status)) return Status;

	OpenInput(&Input);

	// With no buttons to wait for, waiting forever would never end
	if (Input.Extended == NULL && Input.Simple == NULL && TimeoutSeconds == 0)
	{
		TimeoutSeconds = BOOT_MENU_DEFAULT_TIMEOUT;
	}

	Current = DefaultIndex < Count ? DefaultIndex : 0;
	SecondsLeft = TimeoutSeconds;
	IsCounting = TimeoutSeconds != 0;

	LayoutScreen(&Screen, Entries, Count);
	DrawAll(&Screen, Entries, Count, Current);
	DrawCountdown(&Screen, SecondsLeft, IsCounting);

	// A button still held from power on must not choose anything
	for (UINTN Index = 0; Index < 32 && ReadKey(&Input, &Key); Index++) { }

	for (;;)
	{
		if (ReadKey(&Input, &Key))
		{
			if (Key.ScanCode == SCAN_UP || Key.ScanCode == SCAN_DOWN)
			{
				// Start the countdown over rather than stopping it
				if (IsCounting)
				{
					Polls = 0;
					SecondsLeft = TimeoutSeconds;
					DrawCountdown(&Screen, SecondsLeft, TRUE);
				}

				UINTN Previous = Current;

				if (Key.ScanCode == SCAN_UP)
				{
					Current = Current == 0 ? Count - 1 : Current - 1;
				}
				else
				{
					Current = Current + 1 == Count ? 0 : Current + 1;
				}

				if (Current != Previous)
				{
					DrawRow(&Screen, &Entries[Previous], Previous, FALSE);
					DrawRow(&Screen, &Entries[Current], Current, TRUE);
				}

				continue;
			}

			break;
		}

		gBS->Stall(MENU_POLL_MICROSECONDS);

		if (IsCounting && ++Polls >= MENU_POLLS_PER_SECOND)
		{
			Polls = 0;
			SecondsLeft--;
			if (SecondsLeft == 0) break;
			DrawCountdown(&Screen, SecondsLeft, TRUE);
		}
	}

	// Leave a clean screen for the text that follows
	FillRect(&Screen, 0, 0, Screen.Width, Screen.Height, &mColorBackground);
	if (gST->ConOut != NULL)
	{
		gST->ConOut->ClearScreen(gST->ConOut);
	}

	*Selected = Current;
	return EFI_SUCCESS;
}
