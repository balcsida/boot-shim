#pragma once
#ifndef _BOOT_FACTORY_RESET_H_
#define _BOOT_FACTORY_RESET_H_

#include <efi.h>
#include <efilib.h>

// Windows 10 Mobile's factory reset, started the way its Developer Menu
// ("Reset Phone") and resetphone.efi start it: after the same button sequence
// (volume up, volume down, power, volume down), the boot scenario in the boot
// manager's BCD store is set to 2 and the phone restarts. Windows 10 Mobile's
// Mobile Startup App (mobilestartup.efi) then sees the scenario and has the
// boot manager start the Windows Update OS, which does the reset.
//
// The scenario is in element 0x25000aaa of {globalsettings}: bits 0 to 10
// are the scenario, bits 11 to 21 a second field that both of Microsoft's
// apps set to 1 (BfSetScenario(2, 1)). The bits above are left alone.

// TRUE when the boot manager's BCD store has the element, so the reset can be
// asked for. ImageHandle is the image Boot Shim was started through; the
// store is on the volume it came from.
BOOLEAN FactoryResetAvailable(EFI_HANDLE ImageHandle);

// Asks for the button sequence, then sets the scenario and restarts. Returns
// when the user did not confirm, or the scenario could not be set, after
// saying so.
VOID FactoryResetRun(EFI_HANDLE ImageHandle);

#endif
