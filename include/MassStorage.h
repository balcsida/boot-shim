#pragma once
#ifndef _BOOT_MASS_STORAGE_H_
#define _BOOT_MASS_STORAGE_H_

#include <efi.h>
#include <efilib.h>

// USB mass storage: the phone's whole eMMC shows up on a PC as a disk, like the
// Developer Menu's "USB Mass Storage Mode". It follows Microsoft's
// implementation in developermenu.efi (10.0.15063): the same USB identity
// (VID 045E, PID 9006, one bulk-only SCSI interface), the same controller
// setup through the USB function protocol and the same handling of its
// events. The screen stays dark unless a button is pressed or the connection
// changes, against OLED burn-in. Leaving restarts the phone, as Microsoft's
// does: the firmware does not see what the PC changed until then.

// TRUE when the firmware has a USB function controller this can drive
BOOLEAN MassStorageAvailable(VOID);

// TRUE when \EFI\boot\BootShim.ums is on the volume ImageHandle was started
// from, and it could be removed: a one-time request, for example from the
// phone's Windows, to go straight to mass storage. When it can't be removed,
// FALSE, so that it can't bring the phone back to mass storage at every start.
BOOLEAN MassStorageRequested(EFI_HANDLE ImageHandle);

// Runs mass storage mode. ImageHandle is the image Boot Shim was started
// through: the eMMC is the disk its volume is on. Restarts the phone when the
// user leaves, or a few seconds after the PC ejects the disk unless a button
// is pressed; returns only when mass storage could not start, after saying
// why.
VOID MassStorageRun(EFI_HANDLE ImageHandle);

#endif
