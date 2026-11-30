#pragma once
#ifndef _BOOT_LOG_H_
#define _BOOT_LOG_H_

#include <efi.h>
#include <efilib.h>

// Prints a message like Print does, but draws it with the boot menu's font at
// a size readable on a phone screen. The firmware's text console draws its font
// 1:1, which is about 1 mm tall there. Falls back to the console when there is
// no usable display. A message ends its line even without a final \n.
VOID LogPrint(IN CONST CHAR16* Format, ...);

#endif
