#pragma once
#ifndef _BOOT_BCD_HIVE_H_
#define _BOOT_BCD_HIVE_H_

#include <efi.h>

// Finds one integer element of a BCD store in the store file itself. The
// Windows Boot Manager keeps its BCD store as a registry hive:
// Objects\{object}\Elements\{element}\Element holds an integer element as 8
// bytes of REG_BINARY in a cell of their own. Only reads; the caller writes
// the 8 bytes at Offset to change the value in place, without the hive being
// rebuilt.
//
// Refuses a hive whose base block does not check out, and one whose two
// sequence numbers differ: its logs hold changes that are not in the file
// yet, and the boot manager would replay them over a change made here.
//
// Object is the object's key name, a GUID in braces. Offset is where the
// value's 8 bytes are in Data.
EFI_STATUS BcdHiveFindInteger(
	UINT8* Data,
	UINTN Size,
	CONST CHAR8* Object,
	UINT32 Element,
	UINT64* Value,
	UINTN* Offset
);

#endif
