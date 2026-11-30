#include "PowerOn.h"
#include "Log.h"

#ifdef _ARM
#include <armintr.h>
#define PowerOnBarrier()  __dmb(_ARM_BARRIER_SY)
#else
#define PowerOnBarrier()
#endif

// The DSDT's OEM table ID in the firmware of the Lumia 950 and 950 XL
static CONST char* mKnownChips[] = { "MSM8992 ", "MSM8994 " };

#define ACPI_HEADER_LENGTH      36
#define ACPI_OEM_TABLE_ID       16
// A bound against a broken table; firmware has a dozen or two
#define ACPI_MAX_TABLES         256
#define FADT_DSDT               40
#define FADT_X_DSDT             140

// Both phones reach their PM8994 over SPMI. Microsoft's ACPI tables put the
// SPMI controller at 0xFC4C0000. Its PMIC arbiter has the first register
// layout, and the application processor uses channel 0, as Lumia950XLPkg's
// SpmiDxe and Linux's spmi-pmic-arb do on these chips.
#define PMIC_ARB_CORE           0xFC4CF000
#define PMIC_ARB_VERSION        (PMIC_ARB_CORE + 0x000)
// From this version on the registers are elsewhere
#define PMIC_ARB_VERSION_2      0x20010000
#define PMIC_ARB_CMD            (PMIC_ARB_CORE + 0x800)
#define PMIC_ARB_STATUS         (PMIC_ARB_CMD + 0x008)
#define PMIC_ARB_RDATA0         (PMIC_ARB_CMD + 0x018)

#define PMIC_ARB_OPCODE_READ    1
// The other status bits are failure, denied and dropped
#define PMIC_ARB_STATUS_DONE    1
// One read takes microseconds; this is far longer
#define PMIC_ARB_MAX_POLLS      100000

// PM8994's power-on (PON) block
#define PON_SLAVE               0
#define PON_REASON1             0x808
#define PON_WARM_RESET_REASON1  0x80A

// PON_REASON1
#define PON_HARD_RESET          0x01
#define PON_DC_CHARGER          0x08
#define PON_USB_CHARGER         0x10
// The PMI8994 next to it, which has the charger
#define PON_PON1                0x20
#define PON_CABLE               0x40
#define PON_POWER_KEY           0x80
#define PON_ANY_CHARGER         (PON_DC_CHARGER | PON_USB_CHARGER | PON_PON1 | PON_CABLE)

static EFI_GUID mAcpi20Guid = ACPI_20_TABLE_GUID;
static EFI_GUID mAcpi10Guid = ACPI_TABLE_GUID;

static BOOLEAN SameBytes(CONST VOID* First, CONST VOID* Second, UINTN Length)
{
	CONST UINT8* A = First;
	CONST UINT8* B = Second;

	for (UINTN Index = 0; Index < Length; Index++)
	{
		if (A[Index] != B[Index]) return FALSE;
	}

	return TRUE;
}

// ACPI tables are packed, so their numbers are read a byte at a time
static UINT32 Read32(CONST UINT8* Bytes)
{
	return (UINT32) Bytes[0] | ((UINT32) Bytes[1] << 8) | ((UINT32) Bytes[2] << 16) | ((UINT32) Bytes[3] << 24);
}

static UINT64 Read64(CONST UINT8* Bytes)
{
	return (UINT64) Read32(Bytes) | ((UINT64) Read32(Bytes + 4) << 32);
}

// The ACPI table at Address when it has this signature, else NULL
static CONST UINT8* AcpiTable(UINT64 Address, CONST char* Signature)
{
	CONST UINT8* Table;

	if (Address == 0 || Address > (UINT64) (UINTN) -1) return NULL;

	Table = (CONST UINT8*) (UINTN) Address;
	if (!SameBytes(Table, Signature, 4) || Read32(Table + 4) < ACPI_HEADER_LENGTH) return NULL;

	return Table;
}

// The DSDT the firmware hands to the operating system, or NULL
static CONST UINT8* FindDsdt(VOID)
{
	CONST UINT8* Rsdp = NULL;
	CONST UINT8* Root = NULL;
	UINTN EntrySize = 8;
	UINTN Count;

	for (UINTN Index = 0; Index < gST->NumberOfTableEntries; Index++)
	{
		EFI_CONFIGURATION_TABLE* Entry = &gST->ConfigurationTable[Index];

		if (SameBytes(&Entry->VendorGuid, &mAcpi20Guid, sizeof(EFI_GUID)) ||
			(Rsdp == NULL && SameBytes(&Entry->VendorGuid, &mAcpi10Guid, sizeof(EFI_GUID))))
		{
			Rsdp = Entry->VendorTable;
		}
	}

	if (Rsdp == NULL || !SameBytes(Rsdp, "RSD PTR ", 8)) return NULL;

	// ACPI 2.0 and later have the XSDT, with 64-bit addresses
	if (Rsdp[15] >= 2) Root = AcpiTable(Read64(Rsdp + 24), "XSDT");
	if (Root == NULL)
	{
		Root = AcpiTable(Read32(Rsdp + 16), "RSDT");
		EntrySize = 4;
	}
	if (Root == NULL) return NULL;

	Count = (Read32(Root + 4) - ACPI_HEADER_LENGTH) / EntrySize;
	for (UINTN Index = 0; Index < Count && Index < ACPI_MAX_TABLES; Index++)
	{
		CONST UINT8* Entry = Root + ACPI_HEADER_LENGTH + Index * EntrySize;
		CONST UINT8* Fadt = AcpiTable(EntrySize == 8 ? Read64(Entry) : Read32(Entry), "FACP");
		CONST UINT8* Dsdt = NULL;

		if (Fadt == NULL) continue;

		// X_DSDT, when the FADT is long enough to have it and it is set
		if (Read32(Fadt + 4) >= FADT_X_DSDT + 8) Dsdt = AcpiTable(Read64(Fadt + FADT_X_DSDT), "DSDT");
		if (Dsdt == NULL) Dsdt = AcpiTable(Read32(Fadt + FADT_DSDT), "DSDT");
		return Dsdt;
	}

	return NULL;
}

static BOOLEAN KnownChip(VOID)
{
	CONST UINT8* Dsdt = FindDsdt();

	if (Dsdt == NULL) return FALSE;

	for (UINTN Index = 0; Index < sizeof(mKnownChips) / sizeof(mKnownChips[0]); Index++)
	{
		if (SameBytes(Dsdt + ACPI_OEM_TABLE_ID, mKnownChips[Index], 8)) return TRUE;
	}

	return FALSE;
}

static UINT32 MmioRead(UINTN Address)
{
	UINT32 Value = *(volatile UINT32*) Address;

	PowerOnBarrier();
	return Value;
}

static VOID MmioWrite(UINTN Address, UINT32 Value)
{
	PowerOnBarrier();
	*(volatile UINT32*) Address = Value;
	PowerOnBarrier();
}

// The arbiter command that reads Count (1 to 4) registers from Address on
static UINT32 PmicReadCommand(UINT32 Slave, UINT32 Address, UINT32 Count)
{
	return (PMIC_ARB_OPCODE_READ << 27) |
		((Slave & 0xF) << 20) |
		(((Address >> 8) & 0xFF) << 12) |
		((Address & 0xFF) << 4) |
		((Count - 1) & 0x7);
}

// Reads Count (1 to 4) PMIC registers from Address on, the first one into the
// lowest byte of Value
static BOOLEAN PmicRead(UINT32 Slave, UINT32 Address, UINT32 Count, UINT32* Value)
{
	EFI_TPL OldTpl;
	UINT32 Status = 0;

	// The firmware's timer callbacks use the same channel: keep them out
	// until this read is done
	OldTpl = gBS->RaiseTPL(TPL_HIGH_LEVEL);

	MmioWrite(PMIC_ARB_CMD, PmicReadCommand(Slave, Address, Count));
	for (UINTN Poll = 0; Poll < PMIC_ARB_MAX_POLLS && Status == 0; Poll++)
	{
		Status = MmioRead(PMIC_ARB_STATUS);
	}
	if (Status == PMIC_ARB_STATUS_DONE) *Value = MmioRead(PMIC_ARB_RDATA0);

	gBS->RestoreTPL(OldTpl);
	return Status == PMIC_ARB_STATUS_DONE;
}

// The rule Qualcomm's LK bootloader uses on these chips before it shows its
// charging screen: a cold boot that a charger caused and the power key did not
static POWER_ON_REASON Classify(UINT32 Reason, UINT32 WarmReset)
{
	if (WarmReset != 0 || (Reason & PON_HARD_RESET) != 0) return PowerOnRestart;
	if ((Reason & PON_POWER_KEY) != 0) return PowerOnButton;
	if ((Reason & PON_ANY_CHARGER) != 0) return PowerOnCharger;

	return Reason != 0 ? PowerOnOther : PowerOnUnknown;
}

POWER_ON_REASON PowerOnReason(UINT32* Registers)
{
	UINT32 Reason = 0;
	UINT32 WarmReset = 0;

	*Registers = 0;

	if (!KnownChip()) return PowerOnUnknown;

	if (MmioRead(PMIC_ARB_VERSION) >= PMIC_ARB_VERSION_2 ||
		!PmicRead(PON_SLAVE, PON_REASON1, 1, &Reason) ||
		!PmicRead(PON_SLAVE, PON_WARM_RESET_REASON1, 2, &WarmReset))
	{
		LogPrint(L"Power-on reason: the PMIC could not be read\n");
		return PowerOnUnknown;
	}

	Reason &= 0xFF;
	WarmReset &= 0xFFFF;
	*Registers = Reason | (WarmReset << 8);

	return Classify(Reason, WarmReset);
}
