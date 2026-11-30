#pragma once
#ifndef _BOOT_POWER_ON_H_
#define _BOOT_POWER_ON_H_

#include <efi.h>
#include <efilib.h>

// Why the phone was switched on, as its PMIC recorded it. Only asked on the
// Lumia 950 and 950 XL, whose firmware names the chip (MSM8992 or MSM8994) in
// its ACPI tables: the PMIC's address is only known for those.
typedef enum _POWER_ON_REASON {
	// Another phone, or the PMIC did not answer
	PowerOnUnknown = 0,
	// Plugging in a charger or a USB cable
	PowerOnCharger,
	// The power button
	PowerOnButton,
	// A restart: a warm reset, or a hard reset such as holding power
	PowerOnRestart,
	// Anything else, such as an alarm
	PowerOnOther
} POWER_ON_REASON;

// Registers receives what the PMIC said, for the log: PON_REASON1 in the
// lowest byte, then WARM_RESET_REASON1 and 2. 0 when the reason is unknown.
POWER_ON_REASON PowerOnReason(UINT32* Registers);

#endif
