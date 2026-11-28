#include "Menu.h"
#include "Screen.h"

// One step of the input loop, and how often the countdown is redrawn
#define MENU_POLL_MICROSECONDS      20000
#define MENU_POLLS_PER_SECOND       (1000000 / MENU_POLL_MICROSECONDS)

// The text is scaled in whole steps so that about 30 title characters fit
// across the short side of the screen: 3x on 1440 pixels, 2x on 1080, 1x on 720.
#define MENU_PIXELS_PER_SCALE_STEP  480

static const SCREEN_COLOR mColorBackground = { 0x00, 0x00, 0x00 };
static const SCREEN_COLOR mColorText = { 0xFF, 0xFF, 0xFF };
static const SCREEN_COLOR mColorDim = { 0xA0, 0xA0, 0xA0 };
static const SCREEN_COLOR mColorSelected = { 0x00, 0x78, 0xD7 };

typedef struct _MENU_SCREEN {
	SCREEN Base;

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

static VOID DrawTextCentered(
	MENU_SCREEN* Screen,
	CHAR16* Text,
	UINTN Y,
	UINTN Scale,
	const SCREEN_COLOR* Color
)
{
	UINTN Width = ScreenTextWidth(Text, Scale);
	UINTN X = Width < Screen->Base.Width ? (Screen->Base.Width - Width) / 2 : 0;

	ScreenDrawText(&Screen->Base, Text, X, Y, Scale, Color);
}

static CHAR16* mHeaderTitle = L"Boot Shim";
static CHAR16* mHeaderDetail = L"Choose what to start";
static CHAR16* mHintMove = L"Volume up / down: move";
static CHAR16* mHintStart = L"Any other button: start";
// The longest countdown text, used to size the text
static CHAR16* mCountdownSample = L"Starting in 9999 s";

static UINTN LongestLength(CHAR16* A, CHAR16* B)
{
	UINTN LengthA = ScreenTextLength(A);
	UINTN LengthB = ScreenTextLength(B);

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
	UINTN ShortSide = Screen->Base.Width < Screen->Base.Height ? Screen->Base.Width : Screen->Base.Height;

	Screen->TitleScale = TitleScale;
	Screen->DetailScale = DetailScale;
	Screen->Margin = ShortSide / 24;
	Screen->Padding = 8 * TitleScale;
	Screen->RowHeight = SCREEN_GLYPH_HEIGHT * TitleScale + SCREEN_GLYPH_HEIGHT * DetailScale + 3 * Screen->Padding;
	Screen->RowGap = Screen->Padding;

	// Title and subtitle at the top; countdown and two hint lines at the bottom
	*HeaderHeight = 2 * Screen->Margin + SCREEN_GLYPH_HEIGHT * TitleScale + Screen->Padding +
		SCREEN_GLYPH_HEIGHT * DetailScale + Screen->Margin;
	*FooterHeight = Screen->Margin + 3 * SCREEN_GLYPH_HEIGHT * DetailScale + 3 * Screen->Padding +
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
	UINTN ShortSide = Screen->Base.Width < Screen->Base.Height ? Screen->Base.Width : Screen->Base.Height;
	UINTN LongestTitle = ScreenTextLength(mHeaderTitle);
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
		if (ScreenTextLength(Entries[Index].Title) > LongestTitle) LongestTitle = ScreenTextLength(Entries[Index].Title);
		if (ScreenTextLength(Entries[Index].Detail) > LongestDetail) LongestDetail = ScreenTextLength(Entries[Index].Detail);
	}

	if (TitleScale < 1) TitleScale = 1;

	for (; TitleScale >= 1 && !Fits; TitleScale--)
	{
		for (DetailScale = TitleScale >= 3 ? TitleScale - 1 : TitleScale; DetailScale >= 1; DetailScale--)
		{
			UINTN Sides;

			MeasureLayout(Screen, TitleScale, DetailScale, Count, &HeaderHeight, &FooterHeight, &RowsHeight);
			Sides = 2 * Screen->Margin + 4 * Screen->Padding;

			if (LongestTitle * SCREEN_GLYPH_WIDTH * TitleScale + Sides <= Screen->Base.Width &&
				LongestDetail * SCREEN_GLYPH_WIDTH * DetailScale + Sides <= Screen->Base.Width &&
				HeaderHeight + RowsHeight + FooterHeight <= Screen->Base.Height)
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
	Screen->HintTop = Screen->Base.Height > FooterHeight ?
		Screen->Base.Height - Screen->Margin - 2 * SCREEN_GLYPH_HEIGHT * Screen->DetailScale - Screen->Padding : 0;
	Screen->CountdownTop = Screen->HintTop > SCREEN_GLYPH_HEIGHT * Screen->DetailScale + 2 * Screen->Padding ?
		Screen->HintTop - SCREEN_GLYPH_HEIGHT * Screen->DetailScale - 2 * Screen->Padding : 0;

	// Rows sit in the middle of what is left between header and footer
	Available = Screen->Base.Height > HeaderHeight + FooterHeight ?
		Screen->Base.Height - HeaderHeight - FooterHeight : 0;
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
	UINTN Width = Screen->Base.Width - 2 * Screen->Margin;
	UINTN TextLeft = Left + 2 * Screen->Padding;

	ScreenFill(&Screen->Base, Left, Top, Width, Screen->RowHeight, IsSelected ? &mColorSelected : &mColorBackground);

	ScreenDrawText(
		&Screen->Base,
		Entry->Title,
		TextLeft,
		Top + Screen->Padding,
		Screen->TitleScale,
		&mColorText
	);

	ScreenDrawText(
		&Screen->Base,
		Entry->Detail,
		TextLeft,
		Top + 2 * Screen->Padding + SCREEN_GLYPH_HEIGHT * Screen->TitleScale,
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

	ScreenFill(
		&Screen->Base,
		0,
		Screen->CountdownTop,
		Screen->Base.Width,
		SCREEN_GLYPH_HEIGHT * Screen->DetailScale,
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
	ScreenFill(&Screen->Base, 0, 0, Screen->Base.Width, Screen->Base.Height, &mColorBackground);

	DrawTextCentered(Screen, mHeaderTitle, Screen->HeaderTop, Screen->TitleScale, &mColorText);
	DrawTextCentered(
		Screen,
		mHeaderDetail,
		Screen->HeaderTop + SCREEN_GLYPH_HEIGHT * Screen->TitleScale + Screen->Padding,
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
		Screen->HintTop + SCREEN_GLYPH_HEIGHT * Screen->DetailScale + Screen->Padding,
		Screen->DetailScale,
		&mColorDim
	);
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
	SCREEN_INPUT Input;
	EFI_INPUT_KEY Key;
	UINTN Current;
	UINTN SecondsLeft;
	UINTN Polls = 0;
	BOOLEAN IsCounting;

	if (Entries == NULL || Selected == NULL || Count == 0 || Count > BOOT_MENU_MAX_ENTRIES)
	{
		return EFI_INVALID_PARAMETER;
	}

	Status = ScreenOpen(&Screen.Base);
	if (EFI_ERROR(Status)) return Status;

	ScreenOpenInput(&Input);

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
	for (UINTN Index = 0; Index < 32 && ScreenReadKey(&Input, &Key); Index++) { }

	for (;;)
	{
		if (ScreenReadKey(&Input, &Key))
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
	ScreenFill(&Screen.Base, 0, 0, Screen.Base.Width, Screen.Base.Height, &mColorBackground);
	if (gST->ConOut != NULL)
	{
		gST->ConOut->ClearScreen(gST->ConOut);
	}

	*Selected = Current;
	return EFI_SUCCESS;
}
