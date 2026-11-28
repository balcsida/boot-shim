#pragma once
#ifndef _ARM_PROC_SUPPORT_H_
#define _ARM_PROC_SUPPORT_H_

#define CACHE_LINE 64

UINTN
EFIAPI
ArmReadCntFrq(
	VOID
);

extern void ArmDeInitialize(void);

// Asks TrustZone to restart this core in AArch64 EL1 with the state described
// by the el1_system_param block at the given physical address. Does not return.
extern void ArmSwitchToAArch64(unsigned int El1ParamAddress);
extern void ArmCleanInvalidateCacheRange(addr_t start, size_t len);

#endif