#include "Screen.h"
#include "Font16x32.h"

#if FONT_GLYPH_WIDTH != SCREEN_GLYPH_WIDTH || FONT_GLYPH_HEIGHT != SCREEN_GLYPH_HEIGHT
#error Screen.h and Font16x32.h disagree on the glyph size
#endif

const SCREEN_COLOR gScreenBlack = { 0x00, 0x00, 0x00 };

// See ScreenReadableScale
#define SCREEN_PIXELS_PER_SCALE_STEP  480

static UINTN mScreenGeneration = 0;

UINTN ScreenTextLength(CHAR16* Text)
{
	UINTN Length = 0;

	if (Text == NULL) return 0;
	while (Text[Length] != 0) Length++;
	return Length;
}

UINTN ScreenTextWidth(CHAR16* Text, UINTN Scale)
{
	return ScreenTextLength(Text) * FONT_GLYPH_WIDTH * Scale;
}

UINTN ScreenTextHeight(UINTN Scale)
{
	return FONT_GLYPH_HEIGHT * Scale;
}

UINTN ScreenReadableScale(SCREEN* Screen)
{
	UINTN ShortSide = Screen->Width < Screen->Height ? Screen->Width : Screen->Height;
	UINTN Scale = ShortSide / SCREEN_PIXELS_PER_SCALE_STEP;

	return Scale < 1 ? 1 : Scale;
}

UINTN ScreenDetailScale(UINTN TitleScale)
{
	return TitleScale >= 3 ? TitleScale - 1 : TitleScale;
}

UINTN ScreenGeneration(VOID)
{
	return mScreenGeneration;
}

EFI_STATUS ScreenFill(
	SCREEN* Screen,
	UINTN X,
	UINTN Y,
	UINTN Width,
	UINTN Height,
	const SCREEN_COLOR* Color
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

VOID ScreenDrawText(
	SCREEN* Screen,
	CHAR16* Text,
	UINTN X,
	UINTN Y,
	UINTN Scale,
	const SCREEN_COLOR* Color
)
{
	UINTN Length = ScreenTextLength(Text);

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

				ScreenFill(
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

VOID ScreenDrawTextCentered(
	SCREEN* Screen,
	CHAR16* Text,
	UINTN Y,
	UINTN Scale,
	const SCREEN_COLOR* Color
)
{
	UINTN Width = ScreenTextWidth(Text, Scale);
	UINTN X = Width < Screen->Width ? (Screen->Width - Width) / 2 : 0;

	ScreenDrawText(Screen, Text, X, Y, Scale, Color);
}

EFI_STATUS ScreenOpen(SCREEN* Screen)
{
	EFI_STATUS Status;
	EFI_GRAPHICS_OUTPUT_MODE_INFORMATION* Info;

	// Whatever another screen drew is about to go
	mScreenGeneration++;

	SetMem(Screen, sizeof(SCREEN), 0);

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
	Status = ScreenFill(Screen, 0, 0, Screen->Width, Screen->Height, &gScreenBlack);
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

VOID ScreenOpenInput(SCREEN_INPUT* Input)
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

BOOLEAN ScreenReadKey(SCREEN_INPUT* Input, EFI_INPUT_KEY* Key)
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
