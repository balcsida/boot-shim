#pragma once
#ifndef _BOOT_SCREEN_H_
#define _BOOT_SCREEN_H_

#include <efi.h>
#include <efilib.h>

// Drawing and button input shared by the boot menu and the charging screen.
// Text uses the 16x32 Spleen font, scaled in whole steps.

// Size of one character at scale 1
#define SCREEN_GLYPH_WIDTH   16
#define SCREEN_GLYPH_HEIGHT  32

typedef struct _SCREEN_COLOR {
	UINT8 Red;
	UINT8 Green;
	UINT8 Blue;
} SCREEN_COLOR;

typedef struct _SCREEN {
	EFI_GRAPHICS_OUTPUT_PROTOCOL* Gop;
	// Set when the firmware refuses Blt and the frame buffer is written instead
	UINT32* FrameBuffer;
	UINTN PixelsPerScanLine;
	BOOLEAN FrameBufferIsBgr;
	UINTN Width;
	UINTN Height;
} SCREEN;

typedef struct _SCREEN_INPUT {
	EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL* Extended;
	SIMPLE_INPUT_INTERFACE* Simple;
} SCREEN_INPUT;

extern const SCREEN_COLOR gScreenBlack;

// Finds the display and clears it to black. EFI_UNSUPPORTED when there is no
// usable display.
EFI_STATUS ScreenOpen(SCREEN* Screen);

// Fills a rectangle, clipped to the screen.
EFI_STATUS ScreenFill(
	SCREEN* Screen,
	UINTN X,
	UINTN Y,
	UINTN Width,
	UINTN Height,
	const SCREEN_COLOR* Color
);

// Draws text with its top left corner at X, Y. The background is left alone,
// so the caller clears the area first. Text that does not fit is cut off.
VOID ScreenDrawText(
	SCREEN* Screen,
	CHAR16* Text,
	UINTN X,
	UINTN Y,
	UINTN Scale,
	const SCREEN_COLOR* Color
);

UINTN ScreenTextLength(CHAR16* Text);
UINTN ScreenTextWidth(CHAR16* Text, UINTN Scale);
UINTN ScreenTextHeight(UINTN Scale);

// Opens the console input the way the Windows Boot Manager does
VOID ScreenOpenInput(SCREEN_INPUT* Input);

// TRUE when a button was read. A change of shift state alone is not a button.
BOOLEAN ScreenReadKey(SCREEN_INPUT* Input, EFI_INPUT_KEY* Key);

#endif
