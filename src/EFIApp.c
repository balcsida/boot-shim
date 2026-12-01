#include "EFIApp.h"
#include "scm.h"
#include "PCIe.h"
#include "PreloaderEnvironment.h"
#include "BlBootConfiguration.h"
#include "application.h"
#include "Menu.h"
#include "Charge.h"
#include "MassStorage.h"
#include "FactoryReset.h"
#include "Log.h"

// Moves the LOAD segment to the address it was linked for.
// Boot services are gone by the time this runs.
static VOID PlacePayload(
	PAYLOAD_LOAD_SEGMENT* Segment
)
{
	UINT32 PayloadAddress32 = (UINT32) Segment->Address;
	UINT32 PayloadFileLength32 = (UINT32) Segment->FileLength;
	UINT32 PayloadMemLength32 = (UINT32) Segment->MemLength;

	SetMem(
		(VOID*) PayloadAddress32,
		PayloadMemLength32,
		0xFF);

	CopyMem(
		(VOID*) PayloadAddress32,
		Segment->Data,
		PayloadFileLength32
	);

	// Whatever the file does not provide is zero-initialized data
	if (PayloadMemLength32 > PayloadFileLength32)
	{
		SetMem(
			(VOID*) (PayloadAddress32 + PayloadFileLength32),
			PayloadMemLength32 - PayloadFileLength32,
			0x00);
	}
}

// TrustZone reads the EL1 parameter block during the switch SMC, so it can sit
// anywhere below 4GB that the payload will not be copied over. The address all
// earlier builds used is tried first.
static EFI_STATUS AllocateEl1Param(
	PAYLOAD_LOAD_SEGMENT* Segment,
	EFI_PHYSICAL_ADDRESS* ParamAddress
)
{
	EFI_STATUS Status;
	EFI_PHYSICAL_ADDRESS Address = EL1_PARAM_PREFERRED_ADDR;
	EFI_PHYSICAL_ADDRESS Rejected[EL1_PARAM_MAX_ATTEMPTS];
	EFI_PHYSICAL_ADDRESS PayloadStart = Segment->Address;
	EFI_PHYSICAL_ADDRESS PayloadEnd = Segment->Address + Segment->MemLength;
	UINTN RejectedCount = 0;
	BOOLEAN Found = FALSE;

	Status = gBS->AllocatePages(
		AllocateAddress,
		EfiRuntimeServicesData,
		1,
		&Address
	);

	if (!EFI_ERROR(Status))
	{
		*ParamAddress = Address;
		return EFI_SUCCESS;
	}

	LogPrint(L"EL1 Param preferred address is taken (%r), looking for another page\n", Status);

	while (RejectedCount < EL1_PARAM_MAX_ATTEMPTS)
	{
		Address = UINT32_MAX;
		Status = gBS->AllocatePages(
			AllocateMaxAddress,
			EfiRuntimeServicesData,
			1,
			&Address
		);

		if (EFI_ERROR(Status)) break;

		if (Address + EFI_PAGE_SIZE <= PayloadStart || Address >= PayloadEnd)
		{
			Found = TRUE;
			break;
		}

		// Inside the payload's destination. Keep it allocated for now so the
		// next attempt returns a different page.
		Rejected[RejectedCount++] = Address;
	}

	for (UINTN index = 0; index < RejectedCount; index++)
	{
		gBS->FreePages(Rejected[index], 1);
	}

	if (!Found)
	{
		return EFI_ERROR(Status) ? Status : EFI_OUT_OF_RESOURCES;
	}

	*ParamAddress = Address;
	return EFI_SUCCESS;
}

VOID JumpToAddressAArch64(
	EFI_HANDLE ImageHandle,
	PAYLOAD_LOAD_SEGMENT* Segment
)
{

	EFI_STATUS Status;
	UINTN MemMapSize = 0;
	EFI_MEMORY_DESCRIPTOR* MemMap = 0;
	UINTN MapKey = 0;
	UINTN DesSize = 0;
	UINT32 DesVersion = 0;

	EFI_PHYSICAL_ADDRESS DynamicEl1ParamAddress = 0;
	el1_system_param* DynamicEl1Param;

	Status = AllocateEl1Param(
		Segment,
		&DynamicEl1ParamAddress
	);

	if (EFI_ERROR(Status))
	{
		LogPrint(L"EL1 Param allocation failed! \n");
		return;
	}

	SetMem(
		(VOID*) DynamicEl1ParamAddress,
		EFI_PAGE_SIZE,
		0xFF
	);

	DynamicEl1Param = (VOID*) DynamicEl1ParamAddress;
	DynamicEl1Param->el1_x0 = 0;
	DynamicEl1Param->el1_elr = Segment->EntryPoint;

	LogPrint(L"EL1 Param set at 0x%llx \n", DynamicEl1ParamAddress);

	gBS->GetMemoryMap(
		&MemMapSize,
		MemMap,
		&MapKey,
		&DesSize,
		&DesVersion
	);

	/* Shutdown */
	Status = gBS->ExitBootServices(
		ImageHandle,
		MapKey
	);

	if (EFI_ERROR(Status))
	{
		LogPrint(L"Failed to exit BS\n");
		return;
	}

	/* Move LOAD section to actual location */
	PlacePayload(Segment);

	/* De-initialize */
	ArmDeInitialize();

	/* Disable GIC */
	writel(0, GIC_DIST_CTRL);

	/* SMC */
	ArmSwitchToAArch64((UINT32) DynamicEl1ParamAddress);

	// You should not reach here
	while (TRUE) { }
}

VOID JumpToAddressAArch32(
	EFI_HANDLE ImageHandle,
	PAYLOAD_LOAD_SEGMENT* Segment
)
{

	EFI_STATUS Status;
	UINTN MemMapSize = 0;
	EFI_MEMORY_DESCRIPTOR* MemMap = 0;
	UINTN MapKey = 0;
	UINTN DesSize = 0;
	UINT32 DesVersion = 0;

	/* Entry */
	VOID(*entry)() = (VOID*) (UINT32) Segment->EntryPoint;

	LogPrint(L"Exiting boot services... \n");

	gBS->GetMemoryMap(
		&MemMapSize,
		MemMap,
		&MapKey,
		&DesSize,
		&DesVersion
	);

	/* Shutdown */
	Status = gBS->ExitBootServices(
		ImageHandle,
		MapKey
	);

	if (EFI_ERROR(Status))
	{
		LogPrint(L"Failed to exit BS\n");
		return;
	}

	/* Move LOAD section to actual location */
	PlacePayload(Segment);

	/* De-initialize */
	ArmDeInitialize();

	/* Lets go */
	entry();

}

// Warns when the entry point is not usable memory. Not fatal: the payload is
// placed after boot services exit, so the allocation is only a probe.
static VOID ProbeEntryPoint(
	EFI_PHYSICAL_ADDRESS ElfEntryPoint
)
{
	EFI_STATUS Status;

	Status = gBS->AllocatePages(
		AllocateAddress,
		EfiLoaderCode,
		1,
		&ElfEntryPoint
	);

	if (EFI_ERROR(Status))
	{
		LogPrint(L"%EFail: Invalid entry point. Boot may fail!%N\n");
	}
	else
	{
		// Free page allocated
		gBS->FreePages(
			ElfEntryPoint,
			1
		);
	}
}

static BOOLEAN CheckElfIdent(UINT8* Ident)
{
	// Sanity check: Signature
	if (Ident[EI_MAG0] != ELFMAG0 ||
		Ident[EI_MAG1] != ELFMAG1 ||
		Ident[EI_MAG2] != ELFMAG2 ||
		Ident[EI_MAG3] != ELFMAG3)
	{
		LogPrint(L"Fail: Invalid ELF magic\n");
		return FALSE;
	}

	return TRUE;
}

BOOLEAN CheckElf64Header(Elf64_Ehdr * bl_elf_hdr)
{

	if (bl_elf_hdr == NULL) return FALSE;

	if (!CheckElfIdent(bl_elf_hdr->e_ident)) return FALSE;

	// Sanity check: Architecture
	if (bl_elf_hdr->e_machine != EM_AARCH64)
	{
		LogPrint(L"Fail: Not AArch64 architecture ELF64 file\n");
		return FALSE;
	}

	// Sanity check: exec
	if (bl_elf_hdr->e_type != ET_EXEC)
	{
		LogPrint(L"Fail: Not EXEC ELF\n");
		return FALSE;
	}

	// Sanity check: entry point and size
	ProbeEntryPoint(bl_elf_hdr->e_entry);

	// Sanity check: program header entries. At least one should present.
	if (bl_elf_hdr->e_phnum < 1)
	{
		LogPrint(L"Fail: Less than one program header entry found\n");
		return FALSE;
	}

	return TRUE;
}

BOOLEAN CheckElf32Header(Elf32_Ehdr * bl_elf_hdr)
{

	if (bl_elf_hdr == NULL) return FALSE;

	if (!CheckElfIdent(bl_elf_hdr->e_ident)) return FALSE;

	// Sanity check: Architecture
	if (bl_elf_hdr->e_machine != EM_ARM)
	{
		LogPrint(L"Fail: Not ARM architecture ELF32 file\n");
		return FALSE;
	}

	// Sanity check: exec
	if (bl_elf_hdr->e_type != ET_EXEC)
	{
		LogPrint(L"Fail: Not EXEC ELF\n");
		return FALSE;
	}

	// Sanity check: entry point and size
	ProbeEntryPoint(bl_elf_hdr->e_entry);

	// Sanity check: program header entries. At least one should present.
	if (bl_elf_hdr->e_phnum < 1)
	{
		LogPrint(L"Fail: Less than one program header entry found\n");
		return FALSE;
	}

	return TRUE;
}

// Checks one program header and fills in Segment if it is the LOAD segment
// that holds the entry point.
static BOOLEAN InspectProgramHeader(
	UINTN Index,
	UINT32 Type,
	UINT64 PhysicalAddress,
	UINT64 VirtualAddress,
	UINT64 Offset,
	UINT64 FileLength,
	UINT64 MemLength,
	VOID* FileBuffer,
	UINTN FileBufferSize,
	PAYLOAD_LOAD_SEGMENT* Segment
)
{
	// Check if it is LOAD section
	if (Type != PT_LOAD)
	{
		LogPrint(L"Section %d skipped because it is not LOAD, it is 0x%x\n", Index, Type);
		return FALSE;
	}

	// Sanity check: PA = VA, PA = entry_point, memory size = file size
	if (PhysicalAddress != VirtualAddress)
	{
		LogPrint(L"LOAD section %d skipped due to identity mapping vioaltion\n", Index);
		return FALSE;
	}

	if (FileLength != MemLength)
	{
		LogPrint(L"%ELOAD section %d size inconsistent; use with caution%N\n", Index);
	}

	if (PhysicalAddress != Segment->EntryPoint)
	{
		LogPrint(L"LOAD section %d skipped due to entry point violation\n", Index);
		return FALSE;
	}

	if (Offset == 0 || MemLength == 0 || FileLength > MemLength)
	{
		LogPrint(L"LOAD section %d skipped because it is empty or malformed\n", Index);
		return FALSE;
	}

	if (Offset > FileBufferSize || FileLength > FileBufferSize - Offset)
	{
		LogPrint(L"LOAD section %d skipped because it lies outside the file\n", Index);
		return FALSE;
	}

	Segment->Address = PhysicalAddress;
	Segment->Data = (VOID*)(((UINTN) FileBuffer) + (UINTN) Offset);
	Segment->Offset = Offset;
	Segment->FileLength = FileLength;
	Segment->MemLength = MemLength;

	return TRUE;
}

static BOOLEAN FindLoadSegment64(
	VOID* FileBuffer,
	UINTN FileBufferSize,
	PAYLOAD_LOAD_SEGMENT* Segment
)
{
	Elf64_Ehdr* Ehdr = FileBuffer;
	Elf64_Phdr* Phdr;

	if (FileBufferSize < sizeof(Elf64_Ehdr) || !CheckElf64Header(Ehdr))
	{
		return FALSE;
	}

	// Check overlapping
	if (Ehdr->e_phoff < sizeof(Elf64_Ehdr))
	{
		LogPrint(L"ELF header has overlapping\n");
		return FALSE;
	}

	if (Ehdr->e_phoff > FileBufferSize ||
		(UINTN) Ehdr->e_phnum * sizeof(Elf64_Phdr) > FileBufferSize - Ehdr->e_phoff)
	{
		LogPrint(L"ELF program headers lie outside the file\n");
		return FALSE;
	}

	Segment->EntryPoint = Ehdr->e_entry;
	Phdr = (VOID*)(((UINTN) FileBuffer) + (UINTN) Ehdr->e_phoff);

	LogPrint(L"%d sections will be inspected.\n", Ehdr->e_phnum);

	// Determine LOAD section. Exit on the first result
	for (UINTN ph_idx = 0; ph_idx < Ehdr->e_phnum; ph_idx++)
	{
		if (InspectProgramHeader(
			ph_idx,
			Phdr[ph_idx].p_type,
			Phdr[ph_idx].p_paddr,
			Phdr[ph_idx].p_vaddr,
			Phdr[ph_idx].p_offset,
			Phdr[ph_idx].p_filesz,
			Phdr[ph_idx].p_memsz,
			FileBuffer,
			FileBufferSize,
			Segment))
		{
			return TRUE;
		}
	}

	return FALSE;
}

static BOOLEAN FindLoadSegment32(
	VOID* FileBuffer,
	UINTN FileBufferSize,
	PAYLOAD_LOAD_SEGMENT* Segment
)
{
	Elf32_Ehdr* Ehdr = FileBuffer;
	Elf32_Phdr* Phdr;

	if (FileBufferSize < sizeof(Elf32_Ehdr) || !CheckElf32Header(Ehdr))
	{
		return FALSE;
	}

	// Check overlapping
	if (Ehdr->e_phoff < sizeof(Elf32_Ehdr))
	{
		LogPrint(L"ELF header has overlapping\n");
		return FALSE;
	}

	if (Ehdr->e_phoff > FileBufferSize ||
		(UINTN) Ehdr->e_phnum * sizeof(Elf32_Phdr) > FileBufferSize - Ehdr->e_phoff)
	{
		LogPrint(L"ELF program headers lie outside the file\n");
		return FALSE;
	}

	Segment->EntryPoint = Ehdr->e_entry;
	Phdr = (VOID*)(((UINTN) FileBuffer) + Ehdr->e_phoff);

	LogPrint(L"%d sections will be inspected.\n", Ehdr->e_phnum);

	// Determine LOAD section. Exit on the first result
	for (UINTN ph_idx = 0; ph_idx < Ehdr->e_phnum; ph_idx++)
	{
		if (InspectProgramHeader(
			ph_idx,
			Phdr[ph_idx].p_type,
			Phdr[ph_idx].p_paddr,
			Phdr[ph_idx].p_vaddr,
			Phdr[ph_idx].p_offset,
			Phdr[ph_idx].p_filesz,
			Phdr[ph_idx].p_memsz,
			FileBuffer,
			FileBufferSize,
			Segment))
		{
			return TRUE;
		}
	}

	return FALSE;
}

// Tells whether a volume has the file in its root, without reading it.
static BOOLEAN VolumeHasFile(
	EFI_HANDLE VolumeHandle,
	CHAR16* FileName
)
{
	EFI_STATUS Status;
	EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *EfiSfsProtocol = NULL;
	EFI_FILE_PROTOCOL *FileProtocol = NULL;
	EFI_FILE_PROTOCOL *PayloadFileProtocol = NULL;

	Status = gBS->HandleProtocol(
		VolumeHandle,
		&gEfiSimpleFileSystemProtocolGuid,
		(VOID**) &EfiSfsProtocol
	);

	if (EFI_ERROR(Status)) return FALSE;

	Status = EfiSfsProtocol->OpenVolume(
		EfiSfsProtocol,
		&FileProtocol
	);

	if (EFI_ERROR(Status)) return FALSE;

	Status = FileProtocol->Open(
		FileProtocol,
		&PayloadFileProtocol,
		FileName,
		EFI_FILE_MODE_READ,
		EFI_FILE_READ_ONLY | EFI_FILE_HIDDEN | EFI_FILE_SYSTEM
	);

	if (!EFI_ERROR(Status))
	{
		PayloadFileProtocol->Close(PayloadFileProtocol);
	}

	FileProtocol->Close(FileProtocol);

	return !EFI_ERROR(Status);
}

// Reads a whole file from the root of one volume into a pool buffer.
// EFI_NOT_FOUND means the volume simply does not have it.
static EFI_STATUS ReadPayloadFromVolume(
	EFI_HANDLE VolumeHandle,
	CHAR16* PayloadFileName,
	VOID** PayloadFileBuffer,
	UINTN* PayloadFileBufferSize
)
{
	EFI_STATUS Status;
	EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *EfiSfsProtocol = NULL;
	EFI_FILE_PROTOCOL *FileProtocol = NULL;
	EFI_FILE_PROTOCOL *PayloadFileProtocol = NULL;
	EFI_FILE_INFO *PayloadFileInformation = NULL;
	UINTN PayloadFileInformationSize = 0;
	VOID* Buffer = NULL;
	UINTN BufferSize = 0;

	Status = gBS->HandleProtocol(
		VolumeHandle,
		&gEfiSimpleFileSystemProtocolGuid,
		(VOID**) &EfiSfsProtocol
	);

	if (EFI_ERROR(Status))
	{
		LogPrint(L"Failed to invoke HandleProtocol.\n");
		return EFI_NOT_FOUND;
	}

	Status = EfiSfsProtocol->OpenVolume(
		EfiSfsProtocol,
		&FileProtocol
	);

	if (EFI_ERROR(Status))
	{
		LogPrint(L"Fail to get file protocol handle\n");
		return EFI_NOT_FOUND;
	}

	Status = FileProtocol->Open(
		FileProtocol,
		&PayloadFileProtocol,
		PayloadFileName,
		EFI_FILE_MODE_READ,
		EFI_FILE_READ_ONLY | EFI_FILE_HIDDEN | EFI_FILE_SYSTEM
	);

	if (EFI_ERROR(Status))
	{
		// Not on this volume
		PayloadFileProtocol = NULL;
		Status = EFI_NOT_FOUND;
		goto local_cleanup;
	}

	// Read image
	LogPrint(L"Opened payload image %s\n", PayloadFileName);

	Status = PayloadFileProtocol->GetInfo(
		PayloadFileProtocol,
		&gEfiFileInfoGuid,
		&PayloadFileInformationSize,
		(VOID *) PayloadFileInformation
	);

	if (Status == EFI_BUFFER_TOO_SMALL)
	{
		Status = gBS->AllocatePool(
			EfiLoaderData,
			PayloadFileInformationSize,
			&PayloadFileInformation
		);

		if (EFI_ERROR(Status))
		{
			LogPrint(L"Failed to allocate pool for file info: %r\n", Status);
			PayloadFileInformation = NULL;
			goto local_cleanup;
		}

		SetMem(
			(VOID *) PayloadFileInformation,
			PayloadFileInformationSize,
			0xFF
		);

		Status = PayloadFileProtocol->GetInfo(
			PayloadFileProtocol,
			&gEfiFileInfoGuid,
			&PayloadFileInformationSize,
			(VOID *)PayloadFileInformation
		);
	}

	if (EFI_ERROR(Status) || PayloadFileInformation == NULL)
	{
		LogPrint(L"Failed to stat payload image: %r\n", Status);
		if (!EFI_ERROR(Status)) Status = EFI_DEVICE_ERROR;
		goto local_cleanup;
	}

	LogPrint(L"Payload image size: 0x%llx\n", PayloadFileInformation->FileSize);
	if (PayloadFileInformation->FileSize > UINT32_MAX)
	{
		LogPrint(L"Payload image is too large\n");
		Status = EFI_BAD_BUFFER_SIZE;
		goto local_cleanup;
	}

	BufferSize = (UINTN) PayloadFileInformation->FileSize;

	/* Allocate pool for reading file */
	Status = gBS->AllocatePool(
		EfiLoaderData,
		BufferSize,
		&Buffer
	);

	if (EFI_ERROR(Status))
	{
		LogPrint(L"Failed to allocate pool for file: %r\n", Status);
		Buffer = NULL;
		goto local_cleanup;
	}

	SetMem(
		Buffer,
		BufferSize,
		0xFF);

	/* Read file */
	Status = PayloadFileProtocol->Read(
		PayloadFileProtocol,
		&BufferSize,
		Buffer
	);

	if (EFI_ERROR(Status))
	{
		LogPrint(L"Failed to read file: %r\n", Status);
		gBS->FreePool(Buffer);
		goto local_cleanup;
	}

	LogPrint(L"Payload loaded into memory at 0x%x.\n", Buffer);

	*PayloadFileBuffer = Buffer;
	*PayloadFileBufferSize = BufferSize;

local_cleanup:
	if (PayloadFileInformation != NULL)
	{
		gBS->FreePool((VOID *) PayloadFileInformation);
	}

	if (PayloadFileProtocol != NULL)
	{
		PayloadFileProtocol->Close(PayloadFileProtocol);
	}

	FileProtocol->Close(FileProtocol);

	return Status;
}

// Fills in the environment block the AArch64 UEFI picks up, and brings up PCIe
// for it.
static EFI_STATUS PrepareUefiEnvironment(
	PBOOT_APPLICATION_PARAMETER_BLOCK BootAppParameters
)
{
	EFI_STATUS Status = EFI_SUCCESS;

	QCOM_PCIE_PROTOCOL *PCIExpressProtocol;

	PRELOADER_ENVIRONMENT_VERSION_2 PreloaderEnv;
	UINT32 PreloaderEnvCrc32;
	UINTN VarSize;
	VOID* PreloaderEnvFinalDest;
	EFI_PHYSICAL_ADDRESS PreloaderEnvAddr = PRELOADER_ENV_ADDR;

	BL_LOADED_APPLICATION_ENTRY BlpApplicationEntry;
	UINT64 BcdIntegerValue = 0;
	BOOLEAN BcdBoolValue = FALSE;

	// Make sure PCIe is initialized
	Status = gBS->LocateProtocol(
		&gQcomPcieInitProtocolGuid,
		NULL,
		(VOID**)&PCIExpressProtocol
	);

	ASSERT(Status == EFI_SUCCESS);
	Status = PCIExpressProtocol->PCIeInitHardware(PCIExpressProtocol);
	ASSERT(Status == EFI_SUCCESS);

	LogPrint(L"PCI Express initialized \n");

	// Configure environment HOB
	PreloaderEnv.Header = PRELOADER_HEADER;
	PreloaderEnv.PreloaderVersion = PRELOADER_VERSION;
	CopyMem(PreloaderEnv.PreloaderRelease, PRELOADER_RELEASE, sizeof(PRELOADER_RELEASE));
	Status = gRT->GetTime(&PreloaderEnv.BootTimeEpoch, NULL);
	if (EFI_ERROR(Status))
	{
		LogPrint(L"Time retrieval failed \n");
		return Status;
	}

	VarSize = sizeof(PreloaderEnv.UefiDisplayInfo);
	Status = gRT->GetVariable(
		L"UEFIDisplayInfo",
		&gEfiGraphicsOutputProtocolGuid,
		NULL,
		&VarSize,
		&PreloaderEnv.UefiDisplayInfo
	);
	if (EFI_ERROR(Status))
	{
		LogPrint(L"Variable retrieval failed \n");
		return Status;
	}

	PreloaderEnv.BootMode = BOOT_MODE_PSCI;
	PreloaderEnv.EnablePlatformSdCardBoot = 1;
	PreloaderEnv.UseQuadCoreConfiguration = 0;

	if (BootAppParameters != NULL)
	{
		BlGetLoadedApplicationEntry(BootAppParameters,
			&BlpApplicationEntry);

		// Boot mode
		Status = BlGetBootOptionInteger(BlpApplicationEntry.BcdData,
			BCD_OPTION_BOOT_MODE,
			(UINT64*)&BcdIntegerValue);
		if (!EFI_ERROR(Status))
		{
			if (BcdIntegerValue >= 0 && BcdIntegerValue < BOOT_MODE_MAX)
			{
				PreloaderEnv.BootMode = (UINT32)BcdIntegerValue;
			}
		}

		// Sd card support
		Status = BlGetBootOptionBoolean(BlpApplicationEntry.BcdData,
			BCD_OPTION_ENABLE_SD_CARD_BOOT,
			(BOOLEAN*)&BcdBoolValue);
		if (!EFI_ERROR(Status))
		{
			PreloaderEnv.EnablePlatformSdCardBoot = BcdBoolValue;
		}

		// Force Quad Core for MPPARK EL2
		Status = BlGetBootOptionBoolean(BlpApplicationEntry.BcdData,
			BCD_OPTION_USE_QUAD_CORE,
			(BOOLEAN*)&BcdBoolValue);
		if (!EFI_ERROR(Status))
		{
			PreloaderEnv.UseQuadCoreConfiguration = BcdBoolValue;
		}
	}

	PreloaderEnv.Crc32 = 0x0;
	PreloaderEnv.Crc32v2 = 0x0;

	Status = gBS->CalculateCrc32(
		&PreloaderEnv,
		sizeof(PRELOADER_ENVIRONMENT_VERSION_1),
		&PreloaderEnvCrc32
	);
	if (EFI_ERROR(Status))
	{
		LogPrint(L"CRC32 calc failed \n");
		return Status;
	}
	PreloaderEnv.Crc32 = PreloaderEnvCrc32;

	Status = gBS->CalculateCrc32(
		&PreloaderEnv,
		sizeof(PreloaderEnv),
		&PreloaderEnvCrc32
	);
	if (EFI_ERROR(Status))
	{
		LogPrint(L"CRC32v2 calc failed \n");
		return Status;
	}
	PreloaderEnv.Crc32v2 = PreloaderEnvCrc32;

	// Relocate HOB
	Status = gBS->AllocatePages(
		AllocateAddress,
		EfiLoaderData,
		1,
		&PreloaderEnvAddr
	);

	// Copy HOB for PEI pickup
	if (EFI_ERROR(Status))
	{
		LogPrint(L"Page allocation failed \n");
		return Status;
	}

	PreloaderEnvFinalDest = (VOID*)PreloaderEnvAddr;
	CopyMem(PreloaderEnvFinalDest, &PreloaderEnv, sizeof(PreloaderEnv));

	return EFI_SUCCESS;
}

typedef enum _BOOT_MENU_POLICY {
	// Shown only when there is more than one payload to choose from
	BootMenuAutomatic = 0,
	BootMenuAlways,
	BootMenuNever
} BOOT_MENU_POLICY;

typedef enum _BOOT_MENU_ACTION {
	BootActionPayload = 0,
	BootActionMassStorage,
	BootActionDeveloperMenu,
	BootActionRestart,
	BootActionShutdown,
	BootActionFactoryReset
} BOOT_MENU_ACTION;

typedef struct _BOOT_MENU {
	BOOT_MENU_ENTRY Entries[BOOT_MENU_MAX_ENTRIES];
	BOOT_MENU_ACTION Actions[BOOT_MENU_MAX_ENTRIES];
	// For BootActionPayload, which payload
	UINTN Payloads[BOOT_MENU_MAX_ENTRIES];
	UINTN Count;
} BOOT_MENU;

static VOID AddMenuEntry(
	BOOT_MENU* Menu,
	CHAR16* Title,
	CHAR16* Detail,
	BOOT_MENU_ACTION Action,
	UINTN Payload
)
{
	if (Menu->Count >= BOOT_MENU_MAX_ENTRIES) return;

	Menu->Entries[Menu->Count].Title = Title;
	Menu->Entries[Menu->Count].Detail = Detail;
	Menu->Actions[Menu->Count] = Action;
	Menu->Payloads[Menu->Count] = Payload;
	Menu->Count++;
}

// Reads the boot menu options from the BCD entry of this application.
// HasRecoverySequence tells whether the boot manager has something to start
// when Boot Shim hands back to it (see StartRecoverySequence).
static VOID ReadMenuOptions(
	PBOOT_APPLICATION_PARAMETER_BLOCK BootAppParameters,
	BOOT_MENU_POLICY* Policy,
	UINTN* TimeoutSeconds,
	BOOLEAN* HasRecoverySequence
)
{
	EFI_STATUS Status;
	BL_LOADED_APPLICATION_ENTRY BlpApplicationEntry;
	UINT64 BcdIntegerValue = 0;
	BOOLEAN BcdBoolValue = FALSE;

	*Policy = BootMenuAutomatic;
	*TimeoutSeconds = BOOT_MENU_DEFAULT_TIMEOUT;
	*HasRecoverySequence = FALSE;

	if (BootAppParameters == NULL) return;

	BlGetLoadedApplicationEntry(BootAppParameters,
		&BlpApplicationEntry);

	*HasRecoverySequence = BlBootOptionExists(BlpApplicationEntry.BcdData,
		BCD_OPTION_RECOVERY_SEQUENCE);

	Status = BlGetBootOptionBoolean(BlpApplicationEntry.BcdData,
		BCD_OPTION_SHOW_BOOT_MENU,
		(BOOLEAN*)&BcdBoolValue);
	if (!EFI_ERROR(Status))
	{
		*Policy = BcdBoolValue ? BootMenuAlways : BootMenuNever;
	}

	// Seconds before the highlighted entry starts on its own, 0 to wait
	Status = BlGetBootOptionInteger(BlpApplicationEntry.BcdData,
		BCD_OPTION_BOOT_MENU_TIMEOUT,
		(UINT64*)&BcdIntegerValue);
	if (!EFI_ERROR(Status) && BcdIntegerValue <= 9999)
	{
		*TimeoutSeconds = (UINTN)BcdIntegerValue;
	}
}

// Charge mode is on unless the BCD entry of this application turns it off
static BOOLEAN ChargeModeAllowed(
	PBOOT_APPLICATION_PARAMETER_BLOCK BootAppParameters
)
{
	BL_LOADED_APPLICATION_ENTRY BlpApplicationEntry;
	BOOLEAN BcdBoolValue = TRUE;

	if (BootAppParameters == NULL) return TRUE;

	BlGetLoadedApplicationEntry(BootAppParameters,
		&BlpApplicationEntry);

	if (EFI_ERROR(BlGetBootOptionBoolean(BlpApplicationEntry.BcdData,
		BCD_OPTION_CHARGE_MODE,
		(BOOLEAN*)&BcdBoolValue)))
	{
		return TRUE;
	}

	return BcdBoolValue;
}

// The factory reset is offered unless the BCD entry of this application turns
// it off, the way Microsoft's apps read the option from theirs
static BOOLEAN FactoryResetAllowed(
	PBOOT_APPLICATION_PARAMETER_BLOCK BootAppParameters
)
{
	BL_LOADED_APPLICATION_ENTRY BlpApplicationEntry;
	BOOLEAN BcdBoolValue = TRUE;

	if (BootAppParameters == NULL) return TRUE;

	BlGetLoadedApplicationEntry(BootAppParameters,
		&BlpApplicationEntry);

	if (EFI_ERROR(BlGetBootOptionBoolean(BlpApplicationEntry.BcdData,
		BCD_OPTION_FACTORY_RESET,
		(BOOLEAN*)&BcdBoolValue)))
	{
		return TRUE;
	}

	return BcdBoolValue;
}

// Asks the Windows Boot Manager, once Boot Shim returns, to start the entries
// listed in the recoverysequence of Boot Shim's BCD entry. Pointing that at
// the boot manager's own Developer Menu entry is how the menu reaches it:
// developermenu.efi is a Windows boot application only the boot manager can
// start.
static VOID StartRecoverySequence(
	PBOOT_APPLICATION_PARAMETER_BLOCK BootAppParameters
)
{
	PBL_RETURN_ARGUMENTS ReturnArguments;

	// The boot manager places them inside the block it describes with Size
	if (BootAppParameters->ReturnArgumentsOffset == 0 ||
		BootAppParameters->Size < sizeof(BL_RETURN_ARGUMENTS) ||
		BootAppParameters->ReturnArgumentsOffset > BootAppParameters->Size - sizeof(BL_RETURN_ARGUMENTS))
	{
		return;
	}

	ReturnArguments = (PBL_RETURN_ARGUMENTS)((UINTN)BootAppParameters +
		BootAppParameters->ReturnArgumentsOffset);

	ReturnArguments->Version = BL_RETURN_ARGUMENTS_VERSION;
	ReturnArguments->Status = 0;
	ReturnArguments->Flags |= BL_RETURN_ARGUMENTS_START_RECOVERY_FLAG;
}

// This is the actual entrypoint.
// Application entrypoint (must be set to 'efi_main' for gnu-efi crt0 compatibility)
EFI_STATUS efi_main(
	EFI_HANDLE ImageHandle,
	EFI_SYSTEM_TABLE *SystemTable
)
{
	return EFIApp_Main(ImageHandle, SystemTable, NULL);
}

EFI_STATUS EFIApp_Main(
	EFI_HANDLE ImageHandle,
	EFI_SYSTEM_TABLE* SystemTable,
	PBOOT_APPLICATION_PARAMETER_BLOCK BootAppParameters
)
{
	EFI_STATUS Status = EFI_SUCCESS;

	UINTN NumHandles = 0;
	EFI_HANDLE *SfsHandles = NULL;

	// Payloads in order of preference. The AArch64 UEFI wins over LK when a
	// device carries both and nobody chooses.
	CHAR16 *PayloadFileNames[PAYLOAD_BINARY_COUNT];
	CHAR16 *PayloadTitles[PAYLOAD_BINARY_COUNT];
	// The volume each payload was found on, NULL when it is absent
	EFI_HANDLE PayloadVolumes[PAYLOAD_BINARY_COUNT];
	UINTN PayloadCount = 0;
	UINTN PayloadIndex = PAYLOAD_BINARY_COUNT;

	// One menu entry per payload found, then the tools
	BOOT_MENU Menu;
	UINTN MenuSelected = 0;
	BOOLEAN MenuChosen;
	BOOT_MENU_POLICY MenuPolicy;
	UINTN MenuTimeout;
	BOOLEAN HasRecoverySequence;

	UINTN PayloadFileBufferSize = 0;
	VOID* PayloadFileBuffer = NULL;
	UINT8* PayloadIdent;
	BOOLEAN PayloadIsAArch64;

	PAYLOAD_LOAD_SEGMENT PayloadSegment;

#if defined(_GNU_EFI)
	InitializeLib(
		ImageHandle,
		SystemTable
	);
#endif

	PayloadFileNames[0] = PAYLOAD_BINARY_NAME;
	PayloadFileNames[1] = LK_BINARY_NAME;
	PayloadFileNames[2] = LK_ALT_BINARY_NAME;

	PayloadTitles[0] = L"Windows on ARM";
	PayloadTitles[1] = L"Android";
	PayloadTitles[2] = L"Android";

	SetMem(&PayloadSegment, sizeof(PayloadSegment), 0);

	// The charging screen and a menu without a timeout can take longer than
	// the 5 minutes the firmware's watchdog gives a boot application, should
	// the boot manager have left it running
	gBS->SetWatchdogTimer(0, 0, 0, NULL);

	// Switched on by its charger, the phone shows its battery level instead of
	// booting, until the user asks for the boot to go on
	if (ChargeModeAllowed(BootAppParameters))
	{
		CHARGE_BATTERY Battery;

		if (ChargeModeDetect(&Battery))
		{
			ChargeModeRun(&Battery);
		}
	}

	// Asked for with a file on the EFIESP, e.g. from Windows before a restart,
	// so that a PC can copy files to the phone without anyone touching it. If
	// mass storage doesn't start, the boot goes on as usual.
	if (MassStorageRequested(ImageHandle))
	{
		if (MassStorageAvailable()) MassStorageRun(ImageHandle);
		else LogPrint(L"Mass storage was asked for, but there is no USB function controller\n");
	}

	// Load payload
	Status = gBS->LocateHandleBuffer(
		ByProtocol,
		&gEfiSimpleFileSystemProtocolGuid,
		NULL,
		&NumHandles,
		&SfsHandles
	);

	if (EFI_ERROR(Status))
	{
		LogPrint(L"Fail to locate Simple File System Handles\n");
		goto exit;
	}

	// See which payloads are there before anything is read
	for (UINTN name_idx = 0; name_idx < PAYLOAD_BINARY_COUNT; name_idx++)
	{
		PayloadVolumes[name_idx] = NULL;

		for (UINTN index = 0; index < NumHandles; index++)
		{
			if (VolumeHasFile(SfsHandles[index], PayloadFileNames[name_idx]))
			{
				PayloadVolumes[name_idx] = SfsHandles[index];
				PayloadCount++;
				if (PayloadIndex == PAYLOAD_BINARY_COUNT) PayloadIndex = name_idx;
				break;
			}
		}
	}

	if (PayloadCount == 0)
	{
		LogPrint(L"No payload image found. Looked for %s, %s and %s\n",
			PayloadFileNames[0],
			PayloadFileNames[1],
			PayloadFileNames[2]);
		Status = EFI_NOT_FOUND;
		goto exit;
	}

	// Let the user choose when there is a choice, or when the BCD entry asks
	ReadMenuOptions(BootAppParameters, &MenuPolicy, &MenuTimeout, &HasRecoverySequence);

	if (MenuPolicy == BootMenuAlways ||
		(MenuPolicy == BootMenuAutomatic && PayloadCount > 1))
	{
		SetMem(&Menu, sizeof(Menu), 0);

		for (UINTN name_idx = 0; name_idx < PAYLOAD_BINARY_COUNT; name_idx++)
		{
			if (PayloadVolumes[name_idx] == NULL) continue;

			AddMenuEntry(&Menu, PayloadTitles[name_idx], PayloadFileNames[name_idx],
				BootActionPayload, name_idx);
		}

		if (MassStorageAvailable())
		{
			AddMenuEntry(&Menu, L"Mass storage", L"Use the phone's storage from a PC",
				BootActionMassStorage, 0);
		}

		// Only offered when the BCD entry says what the boot manager should start
		if (HasRecoverySequence)
		{
			AddMenuEntry(&Menu, L"Developer Menu", L"Microsoft's, with UEFI variables",
				BootActionDeveloperMenu, 0);
		}

		// Not "back to the boot manager": with a timeout of 0 and Boot Shim as
		// its default, the boot manager would start Boot Shim again at once.
		// A restart lets the boot manager see buttons held while it starts,
		// which is how its FFU loader and Developer Menu are reached.
		AddMenuEntry(&Menu, L"Restart", L"Reboot the phone", BootActionRestart, 0);
		AddMenuEntry(&Menu, L"Shut down", L"Switch the phone off", BootActionShutdown, 0);

		// Last, as it is the one to reach by mistake least
		if (FactoryResetAllowed(BootAppParameters) && FactoryResetAvailable(ImageHandle))
		{
			AddMenuEntry(&Menu, L"Factory reset", L"Windows 10 Mobile, after a restart",
				BootActionFactoryReset, 0);
		}

		// Mass storage that could not start and a reset that was not confirmed
		// come back to the menu
		MenuChosen = FALSE;
		while (!MenuChosen)
		{
			// Without a usable display the first payload starts, as it always did
			Status = BootMenuRun(Menu.Entries, Menu.Count, 0, MenuTimeout, &MenuSelected);
			if (EFI_ERROR(Status)) break;

			switch (Menu.Actions[MenuSelected])
			{
			case BootActionPayload:
				PayloadIndex = Menu.Payloads[MenuSelected];
				MenuChosen = TRUE;
				break;

			case BootActionMassStorage:
				MassStorageRun(ImageHandle);
				break;

			case BootActionDeveloperMenu:
				StartRecoverySequence(BootAppParameters);
				gBS->FreePool(SfsHandles);
				return EFI_SUCCESS;

			case BootActionRestart:
			case BootActionShutdown:
				gRT->ResetSystem(
					Menu.Actions[MenuSelected] == BootActionRestart ? EfiResetCold : EfiResetShutdown,
					EFI_SUCCESS,
					0,
					NULL
				);

				// Should the firmware not do it, hand control back
				gBS->FreePool(SfsHandles);
				return EFI_SUCCESS;

			case BootActionFactoryReset:
				FactoryResetRun(ImageHandle);
				break;
			}
		}
	}

	// Present but unreadable: stop here and let the user see why, do not
	// quietly boot something else instead.
	Status = ReadPayloadFromVolume(
		PayloadVolumes[PayloadIndex],
		PayloadFileNames[PayloadIndex],
		&PayloadFileBuffer,
		&PayloadFileBufferSize
	);

	if (EFI_ERROR(Status))
	{
		PayloadFileBuffer = NULL;
		goto exit;
	}

	// The ELF class decides how the payload is entered
	if (PayloadFileBufferSize < EI_NIDENT)
	{
		LogPrint(L"Payload image is too small to be an ELF file\n");
		Status = EFI_LOAD_ERROR;
		goto local_cleanup_file_pool;
	}

	PayloadIdent = PayloadFileBuffer;
	if (PayloadIdent[EI_CLASS] == ELFCLASS64)
	{
		PayloadIsAArch64 = TRUE;
	}
	else if (PayloadIdent[EI_CLASS] == ELFCLASS32)
	{
		PayloadIsAArch64 = FALSE;
	}
	else
	{
		LogPrint(L"Fail: Neither an ELF32 nor an ELF64 file\n");
		Status = EFI_LOAD_ERROR;
		goto local_cleanup_file_pool;
	}

	LogPrint(L"Proceeded to Payload load\n");

	if (!(PayloadIsAArch64 ?
		FindLoadSegment64(PayloadFileBuffer, PayloadFileBufferSize, &PayloadSegment) :
		FindLoadSegment32(PayloadFileBuffer, PayloadFileBufferSize, &PayloadSegment)))
	{
		LogPrint(L"Unable to find suitable LOAD section\n");
		Status = EFI_LOAD_ERROR;
		goto local_cleanup_file_pool;
	}

	LogPrint(L"ELF entry point = 0x%llx\n", PayloadSegment.EntryPoint);
	LogPrint(L"ELF offset = 0x%llx\n", PayloadSegment.Offset);
	LogPrint(L"ELF length = 0x%llx\n", PayloadSegment.MemLength);

	// Ensure loader is not located too high
	if (PayloadSegment.Address > UINT32_MAX ||
		PayloadSegment.MemLength > UINT32_MAX ||
		PayloadSegment.Address + PayloadSegment.MemLength - 1 > UINT32_MAX)
	{
		LogPrint(L"Loader located too high\n");
		Status = EFI_INVALID_PARAMETER;
		goto local_cleanup_file_pool;
	}

	if (PayloadIsAArch64)
	{
		Status = PrepareUefiEnvironment(BootAppParameters);
		if (EFI_ERROR(Status)) goto exit;

		// Jump to LOAD section entry point and never returns
		LogPrint(L"\nJump to address 0x%llx. See you in AArch64...\n", PayloadSegment.EntryPoint);
		JumpToAddressAArch64(
			ImageHandle,
			&PayloadSegment
		);
	}
	else
	{
		// Jump to LOAD section entry point and never returns
		LogPrint(L"\nJump to address 0x%llx. See you in LK...\n", PayloadSegment.EntryPoint);
		JumpToAddressAArch32(
			ImageHandle,
			&PayloadSegment
		);
	}

	// Only reached when the jump could not be made
	Status = EFI_LOAD_ERROR;

local_cleanup_file_pool:
	gBS->FreePool(PayloadFileBuffer);

exit:
	if (SfsHandles != NULL)
	{
		gBS->FreePool(SfsHandles);
	}

	// If something fails, give 5 seconds to user inspect what happened
	gBS->Stall(SECONDS_TO_MICROSECONDS(5));
	return Status;

}
