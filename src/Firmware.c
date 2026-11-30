#include "Firmware.h"

static EFI_GUID mDisplayPowerGuid = BOOT_DISPLAY_POWER_PROTOCOL_GUID;

BOOLEAN InFirmwareMemory(UINTN Address, UINTN Length, BOOLEAN CodeOnly)
{
	EFI_STATUS Status;
	EFI_MEMORY_DESCRIPTOR* Map = NULL;
	UINTN MapSize = 0;
	UINTN MapKey;
	UINTN DescriptorSize = 0;
	UINT32 DescriptorVersion;
	BOOLEAN Found = FALSE;

	if (Address == 0 || Address + Length < Address) return FALSE;

	Status = gBS->GetMemoryMap(&MapSize, NULL, &MapKey, &DescriptorSize, &DescriptorVersion);
	if (Status != EFI_BUFFER_TOO_SMALL || DescriptorSize < sizeof(EFI_MEMORY_DESCRIPTOR)) return FALSE;

	// Room for the descriptors the allocation itself may add
	MapSize += 4 * DescriptorSize;
	Status = gBS->AllocatePool(EfiLoaderData, MapSize, (VOID**) &Map);
	if (EFI_ERROR(Status) || Map == NULL) return FALSE;

	Status = gBS->GetMemoryMap(&MapSize, Map, &MapKey, &DescriptorSize, &DescriptorVersion);
	if (!EFI_ERROR(Status))
	{
		for (UINTN Offset = 0; Offset + DescriptorSize <= MapSize; Offset += DescriptorSize)
		{
			EFI_MEMORY_DESCRIPTOR* Descriptor = (EFI_MEMORY_DESCRIPTOR*) ((UINT8*) Map + Offset);
			UINT64 Start = Descriptor->PhysicalStart;
			UINT64 End = Start + Descriptor->NumberOfPages * EFI_PAGE_SIZE;

			if ((UINT64) Address < Start || (UINT64) Address + Length > End) continue;

			switch (Descriptor->Type)
			{
			case EfiLoaderCode:
			case EfiBootServicesCode:
			case EfiRuntimeServicesCode:
				Found = TRUE;
				break;
			case EfiLoaderData:
			case EfiBootServicesData:
			case EfiRuntimeServicesData:
				Found = !CodeOnly;
				break;
			default:
				Found = FALSE;
				break;
			}

			break;
		}
	}

	gBS->FreePool(Map);
	return Found;
}

BOOLEAN IsFirmwareFunction(VOID* Function)
{
	return InFirmwareMemory((UINTN) Function & ~(UINTN) 1, 4, TRUE);
}

BOOT_DISPLAY_POWER_PROTOCOL* OpenDisplayPower(VOID)
{
	EFI_STATUS Status;
	BOOT_DISPLAY_POWER_PROTOCOL* Protocol = NULL;

	Status = gBS->LocateProtocol(&mDisplayPowerGuid, NULL, (VOID**) &Protocol);
	if (EFI_ERROR(Status) || Protocol == NULL) return NULL;

	if (!InFirmwareMemory((UINTN) Protocol, sizeof(BOOT_DISPLAY_POWER_PROTOCOL) - sizeof(VOID*), FALSE) ||
		!IsFirmwareFunction((VOID*) Protocol->SetDisplayPowerState))
	{
		return NULL;
	}

	return Protocol;
}

VOID SetDisplayPower(BOOT_DISPLAY_POWER_PROTOCOL* DisplayPower, BOOLEAN On)
{
	if (DisplayPower == NULL) return;

	DisplayPower->SetDisplayPowerState(
		DisplayPower,
		On ? BOOT_DISPLAY_POWER_ON : BOOT_DISPLAY_POWER_OFF
	);
}
