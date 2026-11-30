#pragma once
#ifndef _BOOT_FIRMWARE_H_
#define _BOOT_FIRMWARE_H_

#include <efi.h>
#include <efilib.h>

// Checks for interfaces the firmware hands out, and the display power
// interface shared by the screens that turn the panel off.

// TRUE when [Address, Address + Length) lies in memory the firmware describes
// as code (CodeOnly) or as code or data of a loaded image or driver
BOOLEAN InFirmwareMemory(UINTN Address, UINTN Length, BOOLEAN CodeOnly);

// TRUE when the address can be a function of the firmware. Thumb function
// addresses have their lowest bit set.
BOOLEAN IsFirmwareFunction(VOID* Function);

// Microsoft's display power protocol, from Windows 10 Mobile's boot
// applications
#define BOOT_DISPLAY_POWER_PROTOCOL_GUID \
	{ 0xF352021D, 0x9593, 0x4432, { 0xBF, 0x04, 0x67, 0xB9, 0xF3, 0xB7, 0x60, 0x08 } }

typedef struct _BOOT_DISPLAY_POWER_PROTOCOL BOOT_DISPLAY_POWER_PROTOCOL;

typedef EFI_STATUS (EFIAPI *BOOT_DISPLAY_SET_POWER_STATE)(
	BOOT_DISPLAY_POWER_PROTOCOL* This,
	UINT32 State
);

struct _BOOT_DISPLAY_POWER_PROTOCOL {
	UINT32 Revision;
	BOOT_DISPLAY_SET_POWER_STATE SetDisplayPowerState;
	VOID* GetDisplayPowerState;
};

// What TurnScreenOff / TurnScreenOn in mobilestartup.efi pass
#define BOOT_DISPLAY_POWER_OFF  1
#define BOOT_DISPLAY_POWER_ON   2

// The display power protocol when the firmware has one whose function checks
// out, NULL otherwise
BOOT_DISPLAY_POWER_PROTOCOL* OpenDisplayPower(VOID);

// Switches the panel on or off. NULL leaves the panel as it is.
VOID SetDisplayPower(BOOT_DISPLAY_POWER_PROTOCOL* DisplayPower, BOOLEAN On);

#endif
