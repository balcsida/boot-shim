#pragma once
#ifndef _BOOT_MENU_H_
#define _BOOT_MENU_H_

#include <efi.h>
#include <efilib.h>

// A chooser sized for phone screens. The Windows Boot Manager draws its own
// menu as a fixed 80x25 grid of at most 30 pixel high characters, which is
// about a millimetre per line on a 1440x2560 panel. This one scales with the
// screen instead.

#define BOOT_MENU_MAX_ENTRIES       8
#define BOOT_MENU_DEFAULT_TIMEOUT   5

typedef struct _BOOT_MENU_ENTRY {
	CHAR16* Title;
	CHAR16* Detail;
} BOOT_MENU_ENTRY;

// Shows the entries and waits for a choice.
//
// The buttons arrive the way the Windows Boot Manager expects them from phone
// firmware: volume up and down as the up and down arrows. Any other button
// starts the highlighted entry. Without input, the highlighted entry starts
// after TimeoutSeconds, and moving starts the countdown over; 0 waits for a
// button. The countdown never stops for good, so the menu cannot get stuck on
// a phone whose firmware reports only the volume buttons.
//
// Returns EFI_UNSUPPORTED when the firmware offers no usable display, and
// leaves the choice to the caller.
EFI_STATUS BootMenuRun(
	BOOT_MENU_ENTRY* Entries,
	UINTN Count,
	UINTN DefaultIndex,
	UINTN TimeoutSeconds,
	UINTN* Selected
);

#endif
