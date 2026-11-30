#include "Log.h"
#include "Screen.h"

// Lines kept to draw again after the menu or the charging screen used the display
#define LOG_KEPT_LINES     64
// Characters per line at most, whatever the screen
#define LOG_MAX_COLUMNS    128
// One formatted message
#define LOG_MESSAGE_CHARS  512

static const SCREEN_COLOR mColorText = { 0xFF, 0xFF, 0xFF };
static const SCREEN_COLOR mColorError = { 0xFF, 0x60, 0x60 };

typedef struct _LOG_LINE {
	CHAR16 Text[LOG_MAX_COLUMNS + 1];
	BOOLEAN Error;
} LOG_LINE;

typedef struct _LOG {
	// Opening the display was tried, and whether it worked
	BOOLEAN Opened;
	BOOLEAN Usable;
	// ScreenGeneration when the log took the display
	UINTN Generation;

	SCREEN Screen;
	UINTN Scale;
	UINTN Margin;
	UINTN LineHeight;
	UINTN Columns;
	UINTN Rows;

	// Lines so far; line N is kept in Lines[N % LOG_KEPT_LINES]
	UINTN Count;
	// How many of the newest lines are on the screen, from the top
	UINTN Shown;
	LOG_LINE Lines[LOG_KEPT_LINES];
} LOG;

static LOG mLog;
static CHAR16 mMessage[LOG_MESSAGE_CHARS];
static CHAR16 mFormat[LOG_MESSAGE_CHARS];

static LOG_LINE* KeptLine(UINTN Number)
{
	return &mLog.Lines[Number % LOG_KEPT_LINES];
}

static VOID DrawLine(UINTN Row, LOG_LINE* Line)
{
	ScreenDrawText(
		&mLog.Screen,
		Line->Text,
		mLog.Margin,
		mLog.Margin + Row * mLog.LineHeight,
		mLog.Scale,
		Line->Error ? &mColorError : &mColorText
	);
}

// Draws the newest lines from the top of a cleared screen. Half a screen at
// most, so that the lines that come next have room.
static VOID DrawNewest(VOID)
{
	UINTN Keep = mLog.Rows / 2;

	if (Keep < 1) Keep = 1;
	if (Keep > LOG_KEPT_LINES) Keep = LOG_KEPT_LINES;
	if (Keep > mLog.Count) Keep = mLog.Count;

	for (UINTN Row = 0; Row < Keep; Row++)
	{
		DrawLine(Row, KeptLine(mLog.Count - Keep + Row));
	}

	mLog.Shown = Keep;
}

// Takes the display for the first message, and again when the menu or the
// charging screen has drawn on it since. FALSE when there is nothing to draw on.
static BOOLEAN ScreenReady(VOID)
{
	UINTN ShortSide;

	if (mLog.Opened && !mLog.Usable) return FALSE;
	if (mLog.Opened && mLog.Generation == ScreenGeneration()) return TRUE;

	mLog.Opened = TRUE;
	mLog.Usable = FALSE;

	// This clears the screen
	if (EFI_ERROR(ScreenOpen(&mLog.Screen))) return FALSE;
	mLog.Generation = ScreenGeneration();

	ShortSide = mLog.Screen.Width < mLog.Screen.Height ? mLog.Screen.Width : mLog.Screen.Height;
	// As big as the line under each menu entry
	mLog.Scale = ScreenDetailScale(ScreenReadableScale(&mLog.Screen));
	mLog.Margin = ShortSide / 48;
	mLog.LineHeight = ScreenTextHeight(mLog.Scale) + 4 * mLog.Scale;
	mLog.Columns = (mLog.Screen.Width - 2 * mLog.Margin) / (SCREEN_GLYPH_WIDTH * mLog.Scale);
	mLog.Rows = (mLog.Screen.Height - 2 * mLog.Margin) / mLog.LineHeight;

	if (mLog.Columns > LOG_MAX_COLUMNS) mLog.Columns = LOG_MAX_COLUMNS;
	if (mLog.Columns == 0 || mLog.Rows == 0) return FALSE;

	mLog.Usable = TRUE;
	DrawNewest();

	return TRUE;
}

static VOID AddLine(CONST CHAR16* Text, UINTN Length, BOOLEAN Error)
{
	LOG_LINE* Line = KeptLine(mLog.Count);

	if (Length > LOG_MAX_COLUMNS) Length = LOG_MAX_COLUMNS;
	for (UINTN Index = 0; Index < Length; Index++)
	{
		Line->Text[Index] = Text[Index];
	}
	Line->Text[Length] = 0;
	Line->Error = Error;
	mLog.Count++;

	// A full screen starts over, with the newest lines at the top
	if (mLog.Shown >= mLog.Rows)
	{
		ScreenFill(&mLog.Screen, 0, 0, mLog.Screen.Width, mLog.Screen.Height, &gScreenBlack);
		DrawNewest();
		return;
	}

	DrawLine(mLog.Shown, Line);
	mLog.Shown++;
}

// Splits one line of a message into lines that fit across the screen, at a
// space where there is one
static VOID AddWrapped(CONST CHAR16* Text, UINTN Length, BOOLEAN Error)
{
	BOOLEAN Added = FALSE;

	while (Length > mLog.Columns)
	{
		UINTN Break = mLog.Columns;

		while (Break > 0 && Text[Break] != L' ') Break--;
		if (Break == 0) Break = mLog.Columns;

		AddLine(Text, Break, Error);
		Added = TRUE;

		Text += Break;
		Length -= Break;
		while (Length > 0 && *Text == L' ')
		{
			Text++;
			Length--;
		}
	}

	// An empty line on its own stays, an empty rest of a wrapped one does not
	if (Length > 0 || !Added) AddLine(Text, Length, Error);
}

// Copies Format without gnu-efi's %E, %H and %N. They set the console's colors,
// and formatting into a string they would print '?' in place of the character
// that follows them. TRUE when there was a %E: the message is an error.
static BOOLEAN PlainFormat(CONST CHAR16* Format, CHAR16* Plain, UINTN Size)
{
	BOOLEAN Error = FALSE;
	UINTN Length = 0;

	while (Format[0] != 0 && Length + 2 < Size)
	{
		if (Format[0] == L'%' && (Format[1] == L'E' || Format[1] == L'H' || Format[1] == L'N'))
		{
			if (Format[1] == L'E') Error = TRUE;
			Format += 2;
			continue;
		}

		// %% stays as it is, so that its second % does not start a new one
		if (Format[0] == L'%' && Format[1] == L'%') Plain[Length++] = *Format++;
		Plain[Length++] = *Format++;
	}
	Plain[Length] = 0;

	return Error;
}

VOID LogPrint(IN CONST CHAR16* Format, ...)
{
	va_list Args;
	BOOLEAN Error;
	CHAR16* Read;
	CHAR16* Write;
	CHAR16* Start;

	Error = PlainFormat(Format, mFormat, LOG_MESSAGE_CHARS);

	va_start(Args, Format);
	UnicodeVSPrint(mMessage, sizeof(mMessage), mFormat, Args);
	va_end(Args);

	if (!ScreenReady())
	{
		Print(Error ? L"%E%s%N" : L"%s", mMessage);
		return;
	}

	// Lines end with \n alone here, and the font has no tab
	for (Read = Write = mMessage; *Read != 0; Read++)
	{
		if (*Read == L'\r') continue;
		*Write++ = *Read == L'\t' ? L' ' : *Read;
	}
	*Write = 0;

	// Every \n ends a line, and so does the end of the message
	for (Start = Read = mMessage; ; Read++)
	{
		if (*Read != L'\n' && *Read != 0) continue;
		if (*Read == 0 && Read == Start) break;

		AddWrapped(Start, (UINTN) (Read - Start), Error);

		if (*Read == 0) break;
		Start = Read + 1;
	}
}
