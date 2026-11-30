#pragma once
#ifndef _BOOT_CHARGE_H_
#define _BOOT_CHARGE_H_

#include <efi.h>
#include <efilib.h>

#include "Firmware.h"

// Charge-only mode: when plugging in the charger switched the phone on, it
// shows the battery level instead of booting, turns the screen off after a
// while, shows the level again on a button press, continues to boot on a long
// press of power or any press of volume, and switches the phone off once the
// charger is unplugged. Where the PMIC cannot say why the phone was switched
// on (phones other than the Lumia 950 and 950 XL), any start while the battery
// is charging counts.
//
// The firmware interfaces are the ones Windows 10 Mobile's boot applications
// use (mobilestartup.efi 10.0.10586, resetphone.efi and ffuloader.efi
// 10.0.15063): Microsoft's battery charging protocol and display power
// protocol. Only GetBatteryStatus and SetDisplayPowerState are called, and
// only after their addresses check out against the firmware memory map: on the
// Lumia 950 the protocol's Revision field holds garbage, so the rest of its
// layout cannot be taken on trust.

#define BOOT_BATTERY_CHARGING_PROTOCOL_GUID \
	{ 0x840CB643, 0x8198, 0x428A, { 0xA8, 0xB3, 0xA0, 0x72, 0xCE, 0x57, 0xCD, 0xB9 } }

typedef struct _BOOT_BATTERY_CHARGING_PROTOCOL BOOT_BATTERY_CHARGING_PROTOCOL;

typedef EFI_STATUS (EFIAPI *BOOT_BATTERY_GET_STATUS)(
	BOOT_BATTERY_CHARGING_PROTOCOL* This,
	UINT32* StateOfCharge,
	UINT32* RatedCapacity,
	INT32* CurrentIntoBattery
);

struct _BOOT_BATTERY_CHARGING_PROTOCOL {
	BOOT_BATTERY_GET_STATUS GetBatteryStatus;
	VOID* ChargeBattery;
	UINT32 Revision;
	VOID* GetBatteryInformation;
};

// The display power protocol is in Firmware.h

typedef struct _CHARGE_BATTERY {
	BOOT_BATTERY_CHARGING_PROTOCOL* Battery;
	UINT32 StateOfCharge;
	// Milliamperes, positive while the battery is charging
	INT32 CurrentIntoBattery;
} CHARGE_BATTERY;

// Finds the battery protocol and reads the battery once. FALSE when the
// firmware has no usable one.
BOOLEAN ChargeOpenBattery(CHARGE_BATTERY* Battery);

// Reads the battery again
EFI_STATUS ChargeReadBattery(CHARGE_BATTERY* Battery);

// TRUE when the firmware reports the battery as charging and, where the PMIC
// can tell (see PowerOn.h), plugging in the charger switched the phone on.
// Prints one line about the battery when the firmware has the protocol.
BOOLEAN ChargeModeDetect(CHARGE_BATTERY* Battery);

// Shows the charging screen. Returns when the user wants to boot, or when the
// battery can no longer be read; switches the phone off when the charger is
// unplugged.
VOID ChargeModeRun(CHARGE_BATTERY* Battery);

#endif
