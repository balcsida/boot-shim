#pragma once
#ifndef _EFIAPP_H_

#include <efi.h>
#include <efilib.h>

#include "lk.h"
#include "elf.h"
#include "ProcessorSupport.h"

// Util for Stall
#ifndef _EFI_STALL_UTIL_
#define _EFI_STALL_UTIL_
#define SECONDS_TO_MICROSECONDS(x) x * 1000000
#endif

/* low level macros for accessing memory mapped hardware registers */
#define REG64(addr) ((volatile uint64_t *)(addr))
#define REG32(addr) ((volatile uint32_t *)(addr))
#define REG16(addr) ((volatile uint16_t *)(addr))
#define REG8(addr) ((volatile uint8_t *)(addr))

#define writel(v, a) (*REG32(a) = (v))
#define readl(a) (*REG32(a))

#define KPSS_BASE                   0xF9000000

#define MSM_GIC_DIST_BASE           KPSS_BASE
#define GIC_DIST_REG(off)           (MSM_GIC_DIST_BASE + (off))

#define GIC_DIST_CTRL               GIC_DIST_REG(0x000)

// Where TrustZone is handed the EL1 entry state from. Any page below 4GB that
// the payload does not cover works; this one is what all earlier builds used.
#define EL1_PARAM_PREFERRED_ADDR    0xA0000000
#define EL1_PARAM_MAX_ATTEMPTS      16

// BCD options read from the boot entry of this application
#define BCD_OPTION_BOOT_MODE              0x25133701
#define BCD_OPTION_ENABLE_SD_CARD_BOOT    0x26133701
#define BCD_OPTION_USE_QUAD_CORE          0x26133702
#define BCD_OPTION_BOOT_MENU_TIMEOUT      0x25133702
#define BCD_OPTION_SHOW_BOOT_MENU         0x26133703
#define BCD_OPTION_CHARGE_MODE            0x26133704
// Standard element: the entries the boot manager starts when asked to recover
#define BCD_OPTION_RECOVERY_SEQUENCE      0x14000008
// What Windows 10 Mobile's Developer Menu and resetphone.efi read from their
// own BCD entries before they offer the factory reset: set to No, it is off
#define BCD_OPTION_FACTORY_RESET          0x26000206

// The LOAD segment of the payload that holds its entry point
typedef struct _PAYLOAD_LOAD_SEGMENT {
	EFI_PHYSICAL_ADDRESS EntryPoint;
	EFI_PHYSICAL_ADDRESS Address;
	VOID* Data;
	UINT64 Offset;
	UINT64 FileLength;
	UINT64 MemLength;
} PAYLOAD_LOAD_SEGMENT;

BOOLEAN CheckElf64Header(Elf64_Ehdr * bl_elf_hdr);
BOOLEAN CheckElf32Header(Elf32_Ehdr * bl_elf_hdr);

VOID JumpToAddressAArch64(
	EFI_HANDLE ImageHandle,
	PAYLOAD_LOAD_SEGMENT* Segment
);

VOID JumpToAddressAArch32(
	EFI_HANDLE ImageHandle,
	PAYLOAD_LOAD_SEGMENT* Segment
);

#endif