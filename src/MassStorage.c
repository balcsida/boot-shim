#include "MassStorage.h"
#include "UsbFnIo.h"
#include "Screen.h"
#include "Firmware.h"
#include "Charge.h"
#include "Log.h"

// The PC can read and write every partition of the eMMC, as with the Developer
// Menu's mass storage. Set to 0 to offer it read-only: the PC is then told the
// disk is write protected and writes are refused.
#define MASS_STORAGE_WRITABLE       1

// Endpoints as in Microsoft's descriptors: bulk OUT is 1, bulk IN is 2
#define UMS_ENDPOINT_CONTROL        0
#define UMS_ENDPOINT_BULK_OUT       1
#define UMS_ENDPOINT_BULK_IN        2
#define UMS_ENDPOINT_COUNT          3

#define UMS_OUT                     EfiUsbEndpointDirectionHostOut
#define UMS_IN                      EfiUsbEndpointDirectionHostIn

// Microsoft's: a transfer that has not finished in 10 s is given up
#define UMS_TRANSFER_TIMEOUT        (10 * 10000000ULL)
// Microsoft's asks the controller how much one transfer may move, and uses
// at most 2 MB. It refuses less than 64 KB; this takes down to 4 KB.
#define UMS_TRANSFER_MAX            0x200000
#define UMS_TRANSFER_MIN            0x1000
#define UMS_CONTROL_BUFFER_SIZE     0x1000

// The screen
#define UMS_TICK_MS                 20
#define UMS_SCREEN_ON_MS            10000
#define UMS_REDRAW_MS               1000
#define UMS_BATTERY_MS              5000
// Firmware repeats the power button while it is held. Events closer together
// than the gap belong to one press; a press this long leaves.
#define UMS_LONG_PRESS_MS           2000
#define UMS_REPEAT_GAP_MS           600
// After the PC ejects the disk, the phone restarts on its own after this long
// unless a button is pressed
#define UMS_EJECT_RESTART_MS        3000

// On the volume Boot Shim was started from (the EFIESP): when it is there at
// start, Boot Shim removes it and goes straight to mass storage
#define UMS_REQUEST_PATH            L"\\EFI\\boot\\BootShim.ums"

// Bulk-only transport
#define UMS_CBW_SIGNATURE           0x43425355
#define UMS_CSW_SIGNATURE           0x53425355
#define UMS_CBW_LENGTH              31
#define UMS_CSW_LENGTH              13
#define UMS_CBW_DATA_IN             0x80
#define UMS_CSW_PASSED              0
#define UMS_CSW_FAILED              1
#define UMS_CSW_PHASE_ERROR         2

// SCSI commands
#define SCSI_TEST_UNIT_READY        0x00
#define SCSI_REQUEST_SENSE          0x03
#define SCSI_INQUIRY                0x12
#define SCSI_MODE_SENSE_6           0x1A
#define SCSI_START_STOP_UNIT        0x1B
#define SCSI_PREVENT_ALLOW_REMOVAL  0x1E
#define SCSI_READ_FORMAT_CAPACITIES 0x23
#define SCSI_READ_CAPACITY_10       0x25
#define SCSI_READ_10                0x28
#define SCSI_WRITE_10               0x2A
#define SCSI_VERIFY_10              0x2F
#define SCSI_SYNCHRONIZE_CACHE_10   0x35
#define SCSI_MODE_SENSE_10          0x5A
#define SCSI_READ_16                0x88
#define SCSI_WRITE_16               0x8A
#define SCSI_SYNCHRONIZE_CACHE_16   0x91
#define SCSI_SERVICE_ACTION_IN_16   0x9E
#define SCSI_READ_CAPACITY_16       0x10

// Sense keys and additional sense codes
#define SENSE_NO_SENSE              0x00
#define SENSE_MEDIUM_ERROR          0x03
#define SENSE_ILLEGAL_REQUEST       0x05
#define SENSE_DATA_PROTECT          0x07
#define ASC_WRITE_ERROR             0x0C
#define ASC_UNRECOVERED_READ_ERROR  0x11
#define ASC_INVALID_COMMAND         0x20
#define ASC_LBA_OUT_OF_RANGE        0x21
#define ASC_INVALID_FIELD_IN_CDB    0x24
#define ASC_WRITE_PROTECTED         0x27

// USB requests
#define USB_REQUEST_TYPE_MASK       0x60
#define USB_REQUEST_TYPE_STANDARD   0x00
#define USB_REQUEST_TYPE_CLASS      0x20
#define USB_RECIPIENT_MASK          0x1F
#define USB_RECIPIENT_ENDPOINT      0x02
#define USB_DEVICE_TO_HOST          0x80
#define USB_GET_STATUS              0x00
#define USB_CLEAR_FEATURE           0x01
#define USB_SET_FEATURE             0x03
#define USB_GET_DESCRIPTOR          0x06
#define USB_GET_CONFIGURATION       0x08
#define USB_SET_CONFIGURATION       0x09
#define USB_GET_INTERFACE           0x0A
#define USB_FEATURE_ENDPOINT_HALT   0
#define USB_DESCRIPTOR_DEVICE       1
#define USB_DESCRIPTOR_CONFIG       2
#define USB_DESCRIPTOR_STRING       3
#define USB_DESCRIPTOR_QUALIFIER    6
#define UMS_GET_MAX_LUN             0xFE
#define UMS_RESET                   0xFF

#define UMS_STRING_COUNT            4
#define UMS_STRING_CHARS            63

#pragma pack(1)

typedef struct {
	UINT32 Signature;
	UINT32 Tag;
	UINT32 DataTransferLength;
	UINT8 Flags;
	UINT8 Lun;
	UINT8 CommandLength;
	UINT8 Command[16];
} UMS_CBW;

typedef struct {
	UINT32 Signature;
	UINT32 Tag;
	UINT32 DataResidue;
	UINT8 Status;
} UMS_CSW;

#pragma pack()

typedef enum {
	UmsTransferIdle = 0,
	UmsTransferActive,
	UmsTransferDone,
	UmsTransferAborted,
	UmsTransferFailed
} UMS_TRANSFER_STATE;

typedef struct {
	UMS_TRANSFER_STATE State;
	UINTN Requested;
	UINTN Transferred;
	EFI_USBFN_ENDPOINT_DIRECTION Direction;
} UMS_ENDPOINT;

typedef enum {
	// Nothing posted: the next command block is asked for once the host has
	// configured the phone and nothing is halted
	BotReady = 0,
	BotWaitCommand,
	// A bulk endpoint was halted; the status goes out once the host clears it
	BotWaitClear,
	BotSendStatus
} UMS_BOT_STATE;

typedef struct _UMS {
	EFI_USBFN_IO_PROTOCOL* UsbFn;
	BOOLEAN Started;

	EFI_BLOCK_IO_PROTOCOL* BlockIo;
	UINT32 MediaId;
	UINT32 BlockSize;
	EFI_LBA LastBlock;
	BOOLEAN ReadOnly;

	// From the controller
	UINT8* ControlBuffer;
	UINT8* OutBuffer;
	UINT8* InBuffer;
	UINTN OutSize;
	UINTN InSize;
	// For the disk, page aligned. ChunkSize is what one transfer moves, a
	// whole number of blocks.
	UINT8* DiskBuffer;
	UINTN DiskPages;
	UINTN ChunkSize;

	UMS_ENDPOINT Endpoints[UMS_ENDPOINT_COUNT];
	EFI_USB_BUS_SPEED Speed;

	BOOLEAN Configured;
	BOOLEAN WasConfigured;
	// The host suspended the bus: asleep, or the cable is out
	BOOLEAN Suspended;
	// Requests arriving while one is answered wait, as with Microsoft's
	BOOLEAN InSetup;
	BOOLEAN SetupPending;
	EFI_USB_DEVICE_REQUEST PendingSetup;

	UMS_BOT_STATE Bot;
	BOOLEAN HaltedIn;
	BOOLEAN HaltedOut;
	BOOLEAN StatusAfterClear;
	UMS_CBW Command;
	UMS_CSW Status;

	UINT8 SenseKey;
	UINT8 SenseCode;

	UINT64 BytesRead;
	UINT64 BytesWritten;
	// A write went to the disk, even one that failed partway
	BOOLEAN Written;
	BOOLEAN Ejected;
	// Goes up whenever the screen has news: connected, disconnected, ejected
	UINTN Changes;
} UMS;

typedef struct _UMS_UI {
	SCREEN Screen;
	BOOLEAN HasScreen;
	SCREEN_INPUT Input;
	BOOT_DISPLAY_POWER_PROTOCOL* DisplayPower;
	CHARGE_BATTERY Battery;
	BOOLEAN HasBattery;
	BOOLEAN ScreenOn;
	UINT32 Seed;

	UINTN TitleScale;
	UINTN TextScale;
	UINTN BlockWidth;
	UINTN BlockHeight;
	UINTN BlockX;
	UINTN BlockY;
	BOOLEAN BlockDrawn;

	CHAR16 DiskLine[48];
	// Seconds left before the restart that follows an eject, 0 when none
	UINTN Countdown;
} UMS_UI;

static EFI_GUID mUsbFnGuid = EFI_USBFN_IO_PROTOCOL_GUID;

// Dim, like the charging screen
static const SCREEN_COLOR mColorTitle = { 0x58, 0x58, 0x58 };
static const SCREEN_COLOR mColorText = { 0x40, 0x40, 0x40 };
static const SCREEN_COLOR mColorError = { 0xFF, 0x60, 0x60 };
static const SCREEN_COLOR mColorBright = { 0xFF, 0xFF, 0xFF };

static CHAR16* mTitle = L"Mass storage";
static CHAR16* mHint = L"Hold power: restart";
// The widest lines, to size the block
static CHAR16* mWidestStatus = L"Ejected, safe to restart";
static CHAR16* mWidestCountdown = L"Restarting in 9 s, any button: stay";
static CHAR16* mWidestCounts = L"Read 9999999 MB, written 9999999 MB";

// Microsoft's mass storage identity from developermenu.efi, so that a PC
// which has seen the Developer Menu's mass storage knows it: USB 2.0, VID
// 045E, PID 9006, one bulk-only SCSI interface with bulk OUT 1 and bulk IN 2,
// bus powered at 2 mA. The packet sizes come from the controller, as with
// Microsoft's.
#define UMS_DEVICE_MAX_PACKET_0     7
#define UMS_DEVICE_SERIAL           16

static union {
	UINT8 Bytes[18];
	UINT32 Align;
} mDevice = { {
	18, USB_DESCRIPTOR_DEVICE, 0x00, 0x02, 0x00, 0x00, 0x00, 0,
	0x5E, 0x04, 0x06, 0x90, 0x00, 0x00, 1, 2, 3, 1
} };

// Configuration, interface and both endpoints, in the order a host reads them
#define UMS_CONFIG_INTERFACE        9
#define UMS_CONFIG_BULK_OUT         18
#define UMS_CONFIG_BULK_IN          25

static union {
	UINT8 Bytes[32];
	UINT32 Align;
} mConfiguration = { {
	9, USB_DESCRIPTOR_CONFIG, 32, 0, 1, 1, 0, 0x80, 1,
	9, 4, 0, 0, 2, 0x08, 0x06, 0x50, 0,
	7, 5, 0x01, 0x02, 0, 0, 0,
	7, 5, 0x82, 0x02, 0, 0, 0
} };

static UINT8 mStrings[UMS_STRING_COUNT][2 + 2 * UMS_STRING_CHARS];

static EFI_USB_ENDPOINT_DESCRIPTOR* mEndpointTable[2];
static EFI_USB_INTERFACE_INFO mInterfaceInfo;
static EFI_USB_INTERFACE_INFO* mInterfaceInfoTable[1];
static EFI_USB_CONFIG_INFO mConfigInfo;
static EFI_USB_CONFIG_INFO* mConfigInfoTable[1];
static EFI_USB_DEVICE_INFO mDeviceInfo;

static VOID UmsPoll(UMS* Ums);

static UINT16 ReadBe16(UINT8* Bytes)
{
	return (UINT16) ((Bytes[0] << 8) | Bytes[1]);
}

static UINT32 ReadBe32(UINT8* Bytes)
{
	return ((UINT32) Bytes[0] << 24) | ((UINT32) Bytes[1] << 16) | ((UINT32) Bytes[2] << 8) | Bytes[3];
}

static UINT64 ReadBe64(UINT8* Bytes)
{
	return ((UINT64) ReadBe32(Bytes) << 32) | ReadBe32(Bytes + 4);
}

static VOID WriteBe16(UINT8* Bytes, UINT16 Value)
{
	Bytes[0] = (UINT8) (Value >> 8);
	Bytes[1] = (UINT8) Value;
}

static VOID WriteBe32(UINT8* Bytes, UINT32 Value)
{
	Bytes[0] = (UINT8) (Value >> 24);
	Bytes[1] = (UINT8) (Value >> 16);
	Bytes[2] = (UINT8) (Value >> 8);
	Bytes[3] = (UINT8) Value;
}

static VOID WriteBe64(UINT8* Bytes, UINT64 Value)
{
	WriteBe32(Bytes, (UINT32) (Value >> 32));
	WriteBe32(Bytes + 4, (UINT32) Value);
}

// Space padded, as SCSI wants its identification strings
static VOID CopyPadded(UINT8* Out, CONST CHAR8* Text, UINTN Size)
{
	UINTN Index = 0;

	for (; Index < Size && Text[Index] != 0; Index++) Out[Index] = (UINT8) Text[Index];
	for (; Index < Size; Index++) Out[Index] = ' ';
}

// ---------------------------------------------------------------------------
// Finding the controller and the disk

// Microsoft's checks the revision only. The functions are checked too, as
// with the battery protocol, whose Revision field holds garbage on the 950.
static BOOLEAN UsbFnUsable(EFI_USBFN_IO_PROTOCOL* UsbFn)
{
	VOID* Functions[13];

	if (UsbFn == NULL) return FALSE;
	if (!InFirmwareMemory((UINTN) UsbFn, sizeof(EFI_USBFN_IO_PROTOCOL), FALSE)) return FALSE;
	if (UsbFn->Revision < EFI_USBFN_IO_PROTOCOL_REVISION) return FALSE;

	Functions[0] = (VOID*) UsbFn->ConfigureEnableEndpoints;
	Functions[1] = (VOID*) UsbFn->GetEndpointMaxPacketSize;
	Functions[2] = (VOID*) UsbFn->GetDeviceInfo;
	Functions[3] = (VOID*) UsbFn->AbortTransfer;
	Functions[4] = (VOID*) UsbFn->GetEndpointStallState;
	Functions[5] = (VOID*) UsbFn->SetEndpointStallState;
	Functions[6] = (VOID*) UsbFn->EventHandler;
	Functions[7] = (VOID*) UsbFn->Transfer;
	Functions[8] = (VOID*) UsbFn->AllocateTransferBuffer;
	Functions[9] = (VOID*) UsbFn->FreeTransferBuffer;
	Functions[10] = (VOID*) UsbFn->StartController;
	Functions[11] = (VOID*) UsbFn->StopController;
	Functions[12] = (VOID*) UsbFn->GetEndpointPolicy;

	for (UINTN Index = 0; Index < sizeof(Functions) / sizeof(Functions[0]); Index++)
	{
		if (!IsFirmwareFunction(Functions[Index])) return FALSE;
	}

	return IsFirmwareFunction((VOID*) UsbFn->SetEndpointPolicy);
}

// Microsoft's takes the last controller the firmware lists
static EFI_USBFN_IO_PROTOCOL* FindController(VOID)
{
	EFI_STATUS Status;
	EFI_HANDLE* Handles = NULL;
	UINTN Count = 0;
	EFI_USBFN_IO_PROTOCOL* Found = NULL;

	Status = gBS->LocateHandleBuffer(ByProtocol, &mUsbFnGuid, NULL, &Count, &Handles);
	if (EFI_ERROR(Status) || Handles == NULL) return NULL;

	for (UINTN Index = Count; Index > 0 && Found == NULL; Index--)
	{
		EFI_USBFN_IO_PROTOCOL* UsbFn = NULL;

		Status = gBS->HandleProtocol(Handles[Index - 1], &mUsbFnGuid, (VOID**) &UsbFn);
		if (!EFI_ERROR(Status) && UsbFnUsable(UsbFn)) Found = UsbFn;
	}

	gBS->FreePool(Handles);
	return Found;
}

BOOLEAN MassStorageAvailable(VOID)
{
	return FindController() != NULL;
}

// TRUE when Child is Parent's path followed by a hard drive node: a partition
// of the disk Parent describes
static BOOLEAN IsPartitionOf(EFI_DEVICE_PATH* Parent, EFI_DEVICE_PATH* Child)
{
	UINTN Nodes = 0;

	while (!IsDevicePathEnd(Parent))
	{
		UINTN Length = DevicePathNodeLength(Parent);

		if (IsDevicePathEnd(Child) || Length < 4 || Length != DevicePathNodeLength(Child)) return FALSE;
		if (CompareMem(Parent, Child, Length) != 0) return FALSE;

		Parent = NextDevicePathNode(Parent);
		Child = NextDevicePathNode(Child);
		if (++Nodes > 64) return FALSE;
	}

	return Nodes != 0 &&
		DevicePathType(Child) == MEDIA_DEVICE_PATH &&
		DevicePathSubType(Child) == MEDIA_HARDDRIVE_DP;
}

// The phone's eMMC: the disk that the volume Boot Shim came from is a
// partition of. The Windows Boot Manager starts from the EFIESP, so its
// image's device path is the eMMC's path plus one hard drive node.
// Microsoft's takes the first block device the firmware lists, which is the
// same disk on a Lumia 950; that is the fallback.
static EFI_BLOCK_IO_PROTOCOL* FindDisk(EFI_HANDLE ImageHandle, BOOLEAN* ByBootVolume)
{
	EFI_STATUS Status;
	EFI_LOADED_IMAGE* Image = NULL;
	EFI_DEVICE_PATH* BootPath = NULL;
	EFI_HANDLE* Handles = NULL;
	UINTN Count = 0;
	EFI_BLOCK_IO_PROTOCOL* Found = NULL;
	EFI_BLOCK_IO_PROTOCOL* First = NULL;

	*ByBootVolume = FALSE;

	Status = gBS->HandleProtocol(ImageHandle, &LoadedImageProtocol, (VOID**) &Image);
	if (!EFI_ERROR(Status) && Image != NULL && Image->DeviceHandle != NULL)
	{
		BootPath = DevicePathFromHandle(Image->DeviceHandle);
	}

	Status = gBS->LocateHandleBuffer(ByProtocol, &BlockIoProtocol, NULL, &Count, &Handles);
	if (EFI_ERROR(Status) || Handles == NULL) return NULL;

	for (UINTN Index = 0; Index < Count && Found == NULL; Index++)
	{
		EFI_BLOCK_IO_PROTOCOL* BlockIo = NULL;
		EFI_DEVICE_PATH* Path;

		Status = gBS->HandleProtocol(Handles[Index], &BlockIoProtocol, (VOID**) &BlockIo);
		if (EFI_ERROR(Status) || BlockIo == NULL || BlockIo->Media == NULL) continue;
		if (BlockIo->Media->LogicalPartition || !BlockIo->Media->MediaPresent) continue;

		if (Index == 0) First = BlockIo;
		if (BootPath == NULL) continue;

		Path = DevicePathFromHandle(Handles[Index]);
		if (Path != NULL && IsPartitionOf(Path, BootPath)) Found = BlockIo;
	}

	gBS->FreePool(Handles);

	if (Found != NULL)
	{
		*ByBootVolume = TRUE;
		return Found;
	}

	return First;
}

// ---------------------------------------------------------------------------
// Transfers

static EFI_STATUS StartTransfer(
	UMS* Ums,
	UINT8 Endpoint,
	EFI_USBFN_ENDPOINT_DIRECTION Direction,
	VOID* Buffer,
	UINTN Length
)
{
	UMS_ENDPOINT* State = &Ums->Endpoints[Endpoint];
	UINTN Size = Length;
	EFI_STATUS Status;

	State->Requested = Length;
	State->Transferred = 0;
	State->Direction = Direction;
	State->State = UmsTransferActive;

	Status = Ums->UsbFn->Transfer(Ums->UsbFn, Endpoint, Direction, &Size, Buffer);
	if (EFI_ERROR(Status)) State->State = UmsTransferFailed;

	return Status;
}

static VOID AbortTransfer(UMS* Ums, UINT8 Endpoint)
{
	UMS_ENDPOINT* State = &Ums->Endpoints[Endpoint];

	if (State->State != UmsTransferActive) return;

	Ums->UsbFn->AbortTransfer(Ums->UsbFn, Endpoint, State->Direction);
	State->State = UmsTransferAborted;
}

// Handles events until the transfer is over. A timer of its own for every
// wait, as with Microsoft's: requests answered while waiting wait on their
// own transfers.
static EFI_STATUS WaitTransfer(UMS* Ums, UINT8 Endpoint)
{
	UMS_ENDPOINT* State = &Ums->Endpoints[Endpoint];
	EFI_EVENT Timer = NULL;
	EFI_STATUS Status;

	if (State->State == UmsTransferActive)
	{
		Status = gBS->CreateEvent(EVT_TIMER, 0, NULL, NULL, &Timer);
		if (!EFI_ERROR(Status))
		{
			Status = gBS->SetTimer(Timer, TimerRelative, UMS_TRANSFER_TIMEOUT);
		}

		if (EFI_ERROR(Status))
		{
			if (Timer != NULL) gBS->CloseEvent(Timer);
			AbortTransfer(Ums, Endpoint);
			return Status;
		}

		while (State->State == UmsTransferActive)
		{
			UmsPoll(Ums);

			if (State->State == UmsTransferActive && gBS->CheckEvent(Timer) == EFI_SUCCESS)
			{
				AbortTransfer(Ums, Endpoint);
				gBS->CloseEvent(Timer);
				return EFI_TIMEOUT;
			}
		}

		gBS->CloseEvent(Timer);
	}

	return State->State == UmsTransferDone ? EFI_SUCCESS : EFI_ABORTED;
}

static EFI_STATUS Transfer(
	UMS* Ums,
	UINT8 Endpoint,
	EFI_USBFN_ENDPOINT_DIRECTION Direction,
	VOID* Buffer,
	UINTN Length
)
{
	EFI_STATUS Status = StartTransfer(Ums, Endpoint, Direction, Buffer, Length);

	if (EFI_ERROR(Status)) return Status;
	return WaitTransfer(Ums, Endpoint);
}

static VOID TransferChanged(UMS* Ums, EFI_USBFN_TRANSFER_RESULT* Result)
{
	UMS_ENDPOINT* State;

	if (Result->EndpointIndex >= UMS_ENDPOINT_COUNT) return;

	// News of a transfer already given up on, which a newer one must not take
	State = &Ums->Endpoints[Result->EndpointIndex];
	if (State->State != UmsTransferActive) return;

	State->Transferred = Result->BytesTransferred;

	switch (Result->TransferStatus)
	{
	case UsbTransferStatusComplete:
		// A short packet ends a bulk OUT transfer early, which is how the host
		// sends less than was asked for. The others are done when all went.
		if (Result->EndpointIndex == UMS_ENDPOINT_BULK_OUT || State->Transferred >= State->Requested)
		{
			State->State = UmsTransferDone;
		}
		break;
	case UsbTransferStatusAborted:
		State->State = UmsTransferAborted;
		break;
	default:
		break;
	}
}

// ---------------------------------------------------------------------------
// The control endpoint

static VOID ReadPacketSizes(UMS* Ums)
{
	UINT16 Control = 0;
	UINT16 Bulk = 0;
	EFI_STATUS Status;

	Status = Ums->UsbFn->GetEndpointMaxPacketSize(Ums->UsbFn, UsbEndpointControl, Ums->Speed, &Control);
	if (EFI_ERROR(Status) || Control == 0) Control = 64;

	Status = Ums->UsbFn->GetEndpointMaxPacketSize(Ums->UsbFn, UsbEndpointBulk, Ums->Speed, &Bulk);
	if (EFI_ERROR(Status) || Bulk == 0) Bulk = 512;

	// Above 255 only SuperSpeed's exponent fits
	mDevice.Bytes[UMS_DEVICE_MAX_PACKET_0] = Control <= 255 ? (UINT8) Control : 9;

	mConfiguration.Bytes[UMS_CONFIG_BULK_OUT + 4] = (UINT8) Bulk;
	mConfiguration.Bytes[UMS_CONFIG_BULK_OUT + 5] = (UINT8) (Bulk >> 8);
	mConfiguration.Bytes[UMS_CONFIG_BULK_IN + 4] = (UINT8) Bulk;
	mConfiguration.Bytes[UMS_CONFIG_BULK_IN + 5] = (UINT8) (Bulk >> 8);
}

// The status stage of a request without data, or of one not answered: the
// direction opposite to the request's
static VOID ControlStatus(UMS* Ums, EFI_USB_DEVICE_REQUEST* Request)
{
	Transfer(
		Ums,
		UMS_ENDPOINT_CONTROL,
		(Request->RequestType & USB_DEVICE_TO_HOST) ? UMS_OUT : UMS_IN,
		Ums->ControlBuffer,
		0
	);
}

static VOID ControlIn(UMS* Ums, EFI_USB_DEVICE_REQUEST* Request, VOID* Data, UINTN Length)
{
	if (Length > Request->Length) Length = Request->Length;
	if (Length > UMS_CONTROL_BUFFER_SIZE) return;

	CopyMem(Ums->ControlBuffer, Data, Length);
	if (EFI_ERROR(Transfer(Ums, UMS_ENDPOINT_CONTROL, UMS_IN, Ums->ControlBuffer, Length))) return;

	// The host ends it with a zero length packet
	Transfer(Ums, UMS_ENDPOINT_CONTROL, UMS_OUT, Ums->ControlBuffer, 0);
}

static VOID SetString(UINTN Index, CHAR16* Text, UINTN Length)
{
	UINT8* Descriptor = mStrings[Index];

	if (Length > UMS_STRING_CHARS) Length = UMS_STRING_CHARS;

	Descriptor[0] = (UINT8) (2 + 2 * Length);
	Descriptor[1] = USB_DESCRIPTOR_STRING;
	for (UINTN Char = 0; Char < Length; Char++)
	{
		Descriptor[2 + 2 * Char] = (UINT8) Text[Char];
		Descriptor[3 + 2 * Char] = (UINT8) (Text[Char] >> 8);
	}
}

// The firmware's text for the string, as Microsoft's asks for it, or the
// fallback. Without either the string is left out.
static VOID LoadString(UMS* Ums, UINTN Index, EFI_USBFN_DEVICE_INFO_ID Id, CHAR16* Fallback)
{
	CHAR16 Text[128];
	UINTN Size = sizeof(Text) - sizeof(CHAR16);
	UINTN Length = 0;
	EFI_STATUS Status;

	SetMem(Text, sizeof(Text), 0);

	Status = Ums->UsbFn->GetDeviceInfo(Ums->UsbFn, Id, &Size, Text);
	if (!EFI_ERROR(Status))
	{
		UINTN Most = Size / sizeof(CHAR16);

		if (Most > sizeof(Text) / sizeof(CHAR16) - 1) Most = sizeof(Text) / sizeof(CHAR16) - 1;
		while (Length < Most && Text[Length] != 0) Length++;
	}

	if (Length != 0)
	{
		SetString(Index, Text, Length);
	}
	else if (Fallback != NULL)
	{
		SetString(Index, Fallback, StrLen(Fallback));
	}
	else
	{
		mStrings[Index][0] = 0;
	}
}

static VOID GetDescriptor(UMS* Ums, EFI_USB_DEVICE_REQUEST* Request)
{
	UINT8 Type = (UINT8) (Request->Value >> 8);
	UINT8 Index = (UINT8) Request->Value;
	UINT8 Qualifier[10];

	switch (Type)
	{
	case USB_DESCRIPTOR_DEVICE:
		ControlIn(Ums, Request, mDevice.Bytes, sizeof(mDevice.Bytes));
		return;

	case USB_DESCRIPTOR_CONFIG:
		ControlIn(Ums, Request, mConfiguration.Bytes, sizeof(mConfiguration.Bytes));
		return;

	case USB_DESCRIPTOR_STRING:
		if (Index < UMS_STRING_COUNT && mStrings[Index][0] != 0)
		{
			ControlIn(Ums, Request, mStrings[Index], mStrings[Index][0]);
			return;
		}
		break;

	case USB_DESCRIPTOR_QUALIFIER:
		// Built from the device descriptor, as Microsoft's is
		Qualifier[0] = sizeof(Qualifier);
		Qualifier[1] = USB_DESCRIPTOR_QUALIFIER;
		CopyMem(&Qualifier[2], &mDevice.Bytes[2], 6);
		Qualifier[8] = mDevice.Bytes[17];
		Qualifier[9] = 0;
		ControlIn(Ums, Request, Qualifier, sizeof(Qualifier));
		return;

	default:
		break;
	}

	// Not answered. Microsoft's ends such a request with its status stage.
	ControlStatus(Ums, Request);
}

static VOID GetStatus(UMS* Ums, EFI_USB_DEVICE_REQUEST* Request)
{
	UINT8 Status[2] = { 0, 0 };
	UINT8 Endpoint = (UINT8) (Request->Index & 0x0F);

	// Bus powered and no remote wakeup, so only an endpoint has news: halted
	if ((Request->RequestType & USB_RECIPIENT_MASK) == USB_RECIPIENT_ENDPOINT &&
		(Endpoint == UMS_ENDPOINT_BULK_IN || Endpoint == UMS_ENDPOINT_BULK_OUT))
	{
		BOOLEAN Halted = Endpoint == UMS_ENDPOINT_BULK_IN ? Ums->HaltedIn : Ums->HaltedOut;

		Ums->UsbFn->GetEndpointStallState(
			Ums->UsbFn,
			Endpoint,
			Endpoint == UMS_ENDPOINT_BULK_IN ? UMS_IN : UMS_OUT,
			&Halted
		);

		Status[0] = Halted ? 1 : 0;
	}

	ControlIn(Ums, Request, Status, sizeof(Status));
}

// Halts a bulk endpoint. FALSE when the controller will not.
static BOOLEAN Halt(UMS* Ums, UINT8 Endpoint)
{
	EFI_STATUS Status;

	Status = Ums->UsbFn->SetEndpointStallState(
		Ums->UsbFn,
		Endpoint,
		Endpoint == UMS_ENDPOINT_BULK_IN ? UMS_IN : UMS_OUT,
		TRUE
	);

	if (EFI_ERROR(Status)) return FALSE;

	if (Endpoint == UMS_ENDPOINT_BULK_IN) Ums->HaltedIn = TRUE;
	else Ums->HaltedOut = TRUE;

	return TRUE;
}

// The host clears a halt, which also resets the endpoint's data toggle. A
// transfer waiting there, a command block being asked for, is asked for again.
static VOID ClearHalt(UMS* Ums, UINT8 Address)
{
	UINT8 Endpoint = Address & 0x0F;

	if (Endpoint != UMS_ENDPOINT_BULK_IN && Endpoint != UMS_ENDPOINT_BULK_OUT) return;

	AbortTransfer(Ums, Endpoint);
	if (Endpoint == UMS_ENDPOINT_BULK_OUT && Ums->Bot == BotWaitCommand) Ums->Bot = BotReady;

	Ums->UsbFn->SetEndpointStallState(
		Ums->UsbFn,
		Endpoint,
		Endpoint == UMS_ENDPOINT_BULK_IN ? UMS_IN : UMS_OUT,
		FALSE
	);

	if (Endpoint == UMS_ENDPOINT_BULK_IN) Ums->HaltedIn = FALSE;
	else Ums->HaltedOut = FALSE;
}

static VOID AbortBulk(UMS* Ums)
{
	AbortTransfer(Ums, UMS_ENDPOINT_BULK_OUT);
	AbortTransfer(Ums, UMS_ENDPOINT_BULK_IN);
	Ums->Bot = BotReady;
	Ums->StatusAfterClear = FALSE;
}

static VOID SetConfiguration(UMS* Ums, UINT8 Value)
{
	BOOLEAN Configured = Value != 0;

	if (Configured == Ums->Configured) return;

	AbortBulk(Ums);
	Ums->HaltedIn = FALSE;
	Ums->HaltedOut = FALSE;
	Ums->Configured = Configured;
	if (Configured) Ums->WasConfigured = TRUE;
	Ums->Changes++;
}

static VOID HandleSetup(UMS* Ums, EFI_USB_DEVICE_REQUEST* Request)
{
	UINT8 Type = Request->RequestType & USB_REQUEST_TYPE_MASK;
	UINT8 Recipient = Request->RequestType & USB_RECIPIENT_MASK;
	UINT8 Value;

	if (Type == USB_REQUEST_TYPE_STANDARD)
	{
		switch (Request->Request)
		{
		case USB_GET_STATUS:
			GetStatus(Ums, Request);
			return;

		case USB_CLEAR_FEATURE:
			if (Recipient == USB_RECIPIENT_ENDPOINT && Request->Value == USB_FEATURE_ENDPOINT_HALT)
			{
				ClearHalt(Ums, (UINT8) Request->Index);
			}
			ControlStatus(Ums, Request);
			return;

		case USB_SET_FEATURE:
			if (Recipient == USB_RECIPIENT_ENDPOINT && Request->Value == USB_FEATURE_ENDPOINT_HALT)
			{
				Value = (UINT8) (Request->Index & 0x0F);
				if (Value == UMS_ENDPOINT_BULK_IN || Value == UMS_ENDPOINT_BULK_OUT) Halt(Ums, Value);
			}
			ControlStatus(Ums, Request);
			return;

		case USB_GET_DESCRIPTOR:
			GetDescriptor(Ums, Request);
			return;

		case USB_GET_CONFIGURATION:
			Value = Ums->Configured ? 1 : 0;
			ControlIn(Ums, Request, &Value, 1);
			return;

		case USB_SET_CONFIGURATION:
			SetConfiguration(Ums, (UINT8) Request->Value);
			ControlStatus(Ums, Request);
			return;

		case USB_GET_INTERFACE:
			Value = 0;
			ControlIn(Ums, Request, &Value, 1);
			return;

		default:
			// SET_ADDRESS when the controller passes it on, SET_INTERFACE
			ControlStatus(Ums, Request);
			return;
		}
	}

	if (Type == USB_REQUEST_TYPE_CLASS)
	{
		switch (Request->Request)
		{
		case UMS_GET_MAX_LUN:
			// One disk
			Value = 0;
			ControlIn(Ums, Request, &Value, 1);
			return;

		case UMS_RESET:
			AbortBulk(Ums);
			ControlStatus(Ums, Request);
			return;

		default:
			break;
		}
	}

	ControlStatus(Ums, Request);
}

static VOID SetupArrived(UMS* Ums, EFI_USB_DEVICE_REQUEST* Request)
{
	if (Ums->InSetup)
	{
		// A new request ends the one being answered, as with Microsoft's
		Ums->PendingSetup = *Request;
		Ums->SetupPending = TRUE;

		if (Ums->Endpoints[UMS_ENDPOINT_CONTROL].State == UmsTransferActive)
		{
			Ums->UsbFn->AbortTransfer(Ums->UsbFn, UMS_ENDPOINT_CONTROL, UMS_OUT);
			Ums->UsbFn->AbortTransfer(Ums->UsbFn, UMS_ENDPOINT_CONTROL, UMS_IN);
		}
		return;
	}

	Ums->InSetup = TRUE;
	HandleSetup(Ums, Request);

	while (Ums->SetupPending)
	{
		EFI_USB_DEVICE_REQUEST Next = Ums->PendingSetup;

		Ums->SetupPending = FALSE;
		HandleSetup(Ums, &Next);
	}

	Ums->InSetup = FALSE;
}

// Detach or reset: the host is gone until it configures the phone again.
// Microsoft's counts a suspend as this too; here a suspended host keeps its
// configuration, so that it can go on after it resumes without a reset.
static VOID BusLost(UMS* Ums)
{
	if (Ums->Configured)
	{
		Ums->Configured = FALSE;
		Ums->Changes++;
	}
	Ums->Suspended = FALSE;

	Ums->UsbFn->AbortTransfer(Ums->UsbFn, UMS_ENDPOINT_CONTROL, UMS_IN);
	Ums->UsbFn->AbortTransfer(Ums->UsbFn, UMS_ENDPOINT_CONTROL, UMS_OUT);
	if (Ums->Endpoints[UMS_ENDPOINT_CONTROL].State == UmsTransferActive)
	{
		Ums->Endpoints[UMS_ENDPOINT_CONTROL].State = UmsTransferAborted;
	}

	AbortBulk(Ums);
	Ums->HaltedIn = FALSE;
	Ums->HaltedOut = FALSE;

	ReadPacketSizes(Ums);
}

static VOID UmsPoll(UMS* Ums)
{
	EFI_USBFN_MESSAGE Message = EfiUsbMsgNone;
	EFI_USBFN_MESSAGE_PAYLOAD Payload;
	UINTN PayloadSize = sizeof(Payload);
	EFI_STATUS Status;

	SetMem(&Payload, sizeof(Payload), 0);

	Status = Ums->UsbFn->EventHandler(Ums->UsbFn, &Message, &PayloadSize, &Payload);
	if (EFI_ERROR(Status)) return;

	switch (Message)
	{
	case EfiUsbMsgSetupPacket:
		SetupArrived(Ums, &Payload.udr);
		break;

	case EfiUsbMsgEndpointStatusChangedRx:
	case EfiUsbMsgEndpointStatusChangedTx:
		TransferChanged(Ums, &Payload.utr);
		break;

	case EfiUsbMsgBusEventDetach:
	case EfiUsbMsgBusEventReset:
		BusLost(Ums);
		break;

	case EfiUsbMsgBusEventSuspend:
	case EfiUsbMsgBusEventResume:
		if (Ums->Suspended != (Message == EfiUsbMsgBusEventSuspend))
		{
			Ums->Suspended = Message == EfiUsbMsgBusEventSuspend;
			if (Ums->Configured) Ums->Changes++;
		}
		break;

	case EfiUsbMsgBusEventSpeed:
		Ums->Speed = Payload.ubs;
		ReadPacketSizes(Ums);
		break;

	default:
		break;
	}
}

// ---------------------------------------------------------------------------
// Bulk-only transport

static VOID Sense(UMS* Ums, UINT8 Key, UINT8 Code)
{
	Ums->SenseKey = Key;
	Ums->SenseCode = Code;
	Ums->Status.Status = UMS_CSW_FAILED;
}

// Takes the rest of what the host sends and drops it. An error means the
// transfer was given up, by a reset or a timeout; the host ending early is
// not one.
static EFI_STATUS DiscardOut(UMS* Ums, UINTN Length)
{
	EFI_STATUS Status;

	while (Length != 0)
	{
		UINTN Chunk = Length < Ums->OutSize ? Length : Ums->OutSize;

		Status = Transfer(Ums, UMS_ENDPOINT_BULK_OUT, UMS_OUT, Ums->OutBuffer, Chunk);
		if (EFI_ERROR(Status)) return Status;
		if (Ums->Endpoints[UMS_ENDPOINT_BULK_OUT].Transferred < Chunk) return EFI_SUCCESS;

		Length -= Chunk;
	}

	return EFI_SUCCESS;
}

// Without a halt, zeros make up what the host still waits for
static EFI_STATUS PadIn(UMS* Ums, UINTN Length)
{
	EFI_STATUS Status;

	SetMem(Ums->InBuffer, Length < Ums->InSize ? Length : Ums->InSize, 0);

	while (Length != 0)
	{
		UINTN Chunk = Length < Ums->InSize ? Length : Ums->InSize;

		Status = Transfer(Ums, UMS_ENDPOINT_BULK_IN, UMS_IN, Ums->InBuffer, Chunk);
		if (EFI_ERROR(Status)) return Status;

		Length -= Chunk;
	}

	return EFI_SUCCESS;
}

// After Sent bytes went to the host. The host waits for as many bytes as its
// command block said; when that was less, the IN endpoint is halted and the
// status follows once the host clears it, as with Microsoft's.
static VOID FinishIn(UMS* Ums, UINTN Sent)
{
	UINT32 Expected = Ums->Command.DataTransferLength;

	Ums->Status.DataResidue = Expected - (UINT32) Sent;

	if (Sent < Expected)
	{
		if (Halt(Ums, UMS_ENDPOINT_BULK_IN))
		{
			Ums->StatusAfterClear = TRUE;
			Ums->Bot = BotWaitClear;
			return;
		}

		// Given up: the host reset the transport or left, no status is owed
		if (EFI_ERROR(PadIn(Ums, Expected - Sent)))
		{
			Ums->Bot = BotReady;
			return;
		}
	}

	Ums->Bot = BotSendStatus;
}

// After Received bytes came from the host; the rest it still sends is taken
// and dropped
static VOID FinishOut(UMS* Ums, UINTN Received)
{
	UINT32 Expected = Ums->Command.DataTransferLength;

	// Given up: the host reset the transport or left, no status is owed
	if (Received < Expected && EFI_ERROR(DiscardOut(Ums, Expected - Received)))
	{
		Ums->Bot = BotReady;
		return;
	}

	Ums->Status.DataResidue = Expected - (UINT32) Received;
	Ums->Bot = BotSendStatus;
}

// For a command that moves no data, or that failed before any
static VOID FinishNoData(UMS* Ums)
{
	if (Ums->Command.DataTransferLength == 0)
	{
		Ums->Bot = BotSendStatus;
	}
	else if (Ums->Command.Flags & UMS_CBW_DATA_IN)
	{
		FinishIn(Ums, 0);
	}
	else
	{
		FinishOut(Ums, 0);
	}
}

// Sends what a command prepared in InBuffer
static VOID Respond(UMS* Ums, UINTN Length)
{
	UINT32 Expected = Ums->Command.DataTransferLength;

	if (Ums->Status.Status != UMS_CSW_PASSED)
	{
		FinishNoData(Ums);
		return;
	}

	// The host does not want data, or wants to send some instead
	if (Expected == 0 || !(Ums->Command.Flags & UMS_CBW_DATA_IN))
	{
		Ums->Status.Status = UMS_CSW_PHASE_ERROR;
		FinishNoData(Ums);
		return;
	}

	if (Length > Expected) Length = Expected;

	if (Length != 0 && EFI_ERROR(Transfer(Ums, UMS_ENDPOINT_BULK_IN, UMS_IN, Ums->InBuffer, Length)))
	{
		// The host left or reset the phone; it starts over
		Ums->Bot = BotReady;
		return;
	}

	FinishIn(Ums, Length);
}

static UINTN RequestSense(UMS* Ums, UINT8* Command)
{
	UINT8* Out = Ums->InBuffer;
	UINTN Length = 18;

	SetMem(Out, Length, 0);
	Out[0] = 0x70;
	Out[2] = Ums->SenseKey;
	Out[7] = 10;
	Out[12] = Ums->SenseCode;

	Ums->SenseKey = SENSE_NO_SENSE;
	Ums->SenseCode = 0;

	return Command[4] < Length ? Command[4] : Length;
}

static UINTN Inquiry(UMS* Ums, UINT8* Command)
{
	UINT8* Out = Ums->InBuffer;
	UINTN Allocation = ReadBe16(&Command[3]);
	UINTN Length;

	if (Command[1] & 0x01)
	{
		// Only the list of supported pages, which is itself
		if (Command[2] != 0x00)
		{
			Sense(Ums, SENSE_ILLEGAL_REQUEST, ASC_INVALID_FIELD_IN_CDB);
			return 0;
		}

		SetMem(Out, 5, 0);
		Out[3] = 1;
		Length = 5;
	}
	else
	{
		// A disk that cannot be removed, SPC-3, as Microsoft's says
		Length = 36;
		SetMem(Out, Length, 0);
		Out[2] = 0x05;
		Out[3] = 0x02;
		Out[4] = (UINT8) (Length - 5);
		CopyPadded(&Out[8], (CONST CHAR8*) "BootShim", 8);
		CopyPadded(&Out[16], (CONST CHAR8*) "Phone eMMC", 16);
		CopyPadded(&Out[32], (CONST CHAR8*) "1.0", 4);
	}

	return Allocation < Length ? Allocation : Length;
}

static UINTN ModeSense(UMS* Ums, UINT8* Command)
{
	UINT8* Out = Ums->InBuffer;
	UINT8 WriteProtect = Ums->ReadOnly ? 0x80 : 0x00;
	UINTN Allocation;
	UINTN Length;

	// The header alone: no block descriptors, no pages
	if (Command[0] == SCSI_MODE_SENSE_6)
	{
		Allocation = Command[4];
		Length = 4;
		SetMem(Out, Length, 0);
		Out[0] = (UINT8) (Length - 1);
		Out[2] = WriteProtect;
	}
	else
	{
		Allocation = ReadBe16(&Command[7]);
		Length = 8;
		SetMem(Out, Length, 0);
		WriteBe16(&Out[0], (UINT16) (Length - 2));
		Out[3] = WriteProtect;
	}

	return Allocation < Length ? Allocation : Length;
}

static UINTN ReadFormatCapacities(UMS* Ums, UINT8* Command)
{
	UINT8* Out = Ums->InBuffer;
	UINTN Allocation = ReadBe16(&Command[7]);
	UINTN Length = 12;
	UINT64 Blocks = Ums->LastBlock + 1;

	SetMem(Out, Length, 0);
	Out[3] = 8;
	WriteBe32(&Out[4], Blocks > 0xFFFFFFFF ? 0xFFFFFFFF : (UINT32) Blocks);
	// Formatted media
	Out[8] = 0x02;
	Out[9] = (UINT8) (Ums->BlockSize >> 16);
	Out[10] = (UINT8) (Ums->BlockSize >> 8);
	Out[11] = (UINT8) Ums->BlockSize;

	return Allocation < Length ? Allocation : Length;
}

static UINTN ReadCapacity10(UMS* Ums)
{
	UINT8* Out = Ums->InBuffer;

	WriteBe32(&Out[0], Ums->LastBlock > 0xFFFFFFFF ? 0xFFFFFFFF : (UINT32) Ums->LastBlock);
	WriteBe32(&Out[4], Ums->BlockSize);

	return 8;
}

static UINTN ReadCapacity16(UMS* Ums, UINT8* Command)
{
	UINT8* Out = Ums->InBuffer;
	UINTN Allocation = ReadBe32(&Command[10]);
	UINTN Length = 32;
	EFI_BLOCK_IO_MEDIA* Media = Ums->BlockIo->Media;

	if ((Command[1] & 0x1F) != SCSI_READ_CAPACITY_16)
	{
		Sense(Ums, SENSE_ILLEGAL_REQUEST, ASC_INVALID_COMMAND);
		return 0;
	}

	SetMem(Out, Length, 0);
	WriteBe64(&Out[0], Ums->LastBlock);
	WriteBe32(&Out[8], Ums->BlockSize);

	// Logical blocks per physical block, as a power of two
	if (Ums->BlockIo->Revision >= EFI_BLOCK_IO_PROTOCOL_REVISION2 && Media->LogicalBlocksPerPhysicalBlock > 1)
	{
		UINT8 Exponent = 0;

		while (Exponent < 15 && (1U << (Exponent + 1)) <= Media->LogicalBlocksPerPhysicalBlock) Exponent++;
		Out[13] = Exponent;
	}

	return Allocation < Length ? Allocation : Length;
}

static BOOLEAN InRange(UMS* Ums, UINT64 Lba, UINT32 Blocks)
{
	return Lba <= Ums->LastBlock && (UINT64) Blocks - 1 <= Ums->LastBlock - Lba;
}

static VOID ReadBlocks(UMS* Ums, UINT64 Lba, UINT32 Blocks)
{
	UINT32 Expected = Ums->Command.DataTransferLength;
	UINT64 Bytes = (UINT64) Blocks * Ums->BlockSize;
	UINT64 Sent = 0;
	EFI_STATUS Status;

	if (Expected != 0 && !(Ums->Command.Flags & UMS_CBW_DATA_IN))
	{
		Ums->Status.Status = UMS_CSW_PHASE_ERROR;
		FinishNoData(Ums);
		return;
	}

	if (Blocks == 0)
	{
		FinishNoData(Ums);
		return;
	}

	if (!InRange(Ums, Lba, Blocks))
	{
		Sense(Ums, SENSE_ILLEGAL_REQUEST, ASC_LBA_OUT_OF_RANGE);
		FinishNoData(Ums);
		return;
	}

	// More than the host takes
	if (Bytes > Expected)
	{
		Ums->Status.Status = UMS_CSW_PHASE_ERROR;
		FinishNoData(Ums);
		return;
	}

	Ums->Ejected = FALSE;

	while (Sent < Bytes)
	{
		UINTN Chunk = Bytes - Sent < Ums->ChunkSize ? (UINTN) (Bytes - Sent) : Ums->ChunkSize;

		Status = Ums->BlockIo->ReadBlocks(Ums->BlockIo, Ums->MediaId, Lba, Chunk, Ums->DiskBuffer);
		if (EFI_ERROR(Status))
		{
			Sense(Ums, SENSE_MEDIUM_ERROR, ASC_UNRECOVERED_READ_ERROR);
			break;
		}

		CopyMem(Ums->InBuffer, Ums->DiskBuffer, Chunk);

		if (EFI_ERROR(Transfer(Ums, UMS_ENDPOINT_BULK_IN, UMS_IN, Ums->InBuffer, Chunk)))
		{
			Ums->Bot = BotReady;
			return;
		}

		Sent += Chunk;
		Lba += Chunk / Ums->BlockSize;
		Ums->BytesRead += Chunk;
	}

	FinishIn(Ums, (UINTN) Sent);
}

static VOID WriteBlocks(UMS* Ums, UINT64 Lba, UINT32 Blocks)
{
	UINT32 Expected = Ums->Command.DataTransferLength;
	UINT64 Bytes = (UINT64) Blocks * Ums->BlockSize;
	UINT64 Received = 0;
	EFI_STATUS Status;

	if (Expected != 0 && (Ums->Command.Flags & UMS_CBW_DATA_IN))
	{
		Ums->Status.Status = UMS_CSW_PHASE_ERROR;
		FinishNoData(Ums);
		return;
	}

	if (Blocks == 0)
	{
		FinishNoData(Ums);
		return;
	}

	if (Ums->ReadOnly)
	{
		Sense(Ums, SENSE_DATA_PROTECT, ASC_WRITE_PROTECTED);
		FinishNoData(Ums);
		return;
	}

	if (!InRange(Ums, Lba, Blocks))
	{
		Sense(Ums, SENSE_ILLEGAL_REQUEST, ASC_LBA_OUT_OF_RANGE);
		FinishNoData(Ums);
		return;
	}

	// More than the host sends
	if (Bytes > Expected)
	{
		Ums->Status.Status = UMS_CSW_PHASE_ERROR;
		FinishNoData(Ums);
		return;
	}

	Ums->Ejected = FALSE;

	while (Received < Bytes)
	{
		UINTN Chunk = Bytes - Received < Ums->ChunkSize ? (UINTN) (Bytes - Received) : Ums->ChunkSize;

		if (EFI_ERROR(Transfer(Ums, UMS_ENDPOINT_BULK_OUT, UMS_OUT, Ums->OutBuffer, Chunk)))
		{
			Ums->Bot = BotReady;
			return;
		}

		// The host stopped short of what its command said
		if (Ums->Endpoints[UMS_ENDPOINT_BULK_OUT].Transferred < Chunk)
		{
			Received += Ums->Endpoints[UMS_ENDPOINT_BULK_OUT].Transferred;
			Ums->Status.Status = UMS_CSW_PHASE_ERROR;
			Ums->Status.DataResidue = Expected - (UINT32) Received;
			Ums->Bot = BotSendStatus;
			return;
		}

		CopyMem(Ums->DiskBuffer, Ums->OutBuffer, Chunk);

		Ums->Written = TRUE;
		Status = Ums->BlockIo->WriteBlocks(Ums->BlockIo, Ums->MediaId, Lba, Chunk, Ums->DiskBuffer);
		Received += Chunk;
		if (EFI_ERROR(Status))
		{
			Sense(Ums, SENSE_MEDIUM_ERROR, ASC_WRITE_ERROR);
			break;
		}

		Lba += Chunk / Ums->BlockSize;
		Ums->BytesWritten += Chunk;
	}

	// Microsoft's flushes after every write
	if (EFI_ERROR(Ums->BlockIo->FlushBlocks(Ums->BlockIo)) && Ums->Status.Status == UMS_CSW_PASSED)
	{
		Sense(Ums, SENSE_MEDIUM_ERROR, ASC_WRITE_ERROR);
	}

	FinishOut(Ums, (UINTN) Received);
}

static VOID RunCommand(UMS* Ums)
{
	UINT8* Command = Ums->Command.Command;

	Ums->Status.Signature = UMS_CSW_SIGNATURE;
	Ums->Status.Tag = Ums->Command.Tag;
	Ums->Status.DataResidue = 0;
	Ums->Status.Status = UMS_CSW_PASSED;

	switch (Command[0])
	{
	case SCSI_TEST_UNIT_READY:
	case SCSI_PREVENT_ALLOW_REMOVAL:
	case SCSI_VERIFY_10:
		FinishNoData(Ums);
		return;

	case SCSI_START_STOP_UNIT:
		// Eject: the host is done with the disk
		if ((Command[4] & 0x03) == 0x02 && !Ums->Ejected)
		{
			Ums->Ejected = TRUE;
			Ums->Changes++;
		}
		FinishNoData(Ums);
		return;

	case SCSI_SYNCHRONIZE_CACHE_10:
	case SCSI_SYNCHRONIZE_CACHE_16:
		if (EFI_ERROR(Ums->BlockIo->FlushBlocks(Ums->BlockIo))) Sense(Ums, SENSE_MEDIUM_ERROR, ASC_WRITE_ERROR);
		FinishNoData(Ums);
		return;

	case SCSI_REQUEST_SENSE:
		Respond(Ums, RequestSense(Ums, Command));
		return;

	case SCSI_INQUIRY:
		Respond(Ums, Inquiry(Ums, Command));
		return;

	case SCSI_MODE_SENSE_6:
	case SCSI_MODE_SENSE_10:
		Respond(Ums, ModeSense(Ums, Command));
		return;

	case SCSI_READ_FORMAT_CAPACITIES:
		Respond(Ums, ReadFormatCapacities(Ums, Command));
		return;

	case SCSI_READ_CAPACITY_10:
		Respond(Ums, ReadCapacity10(Ums));
		return;

	case SCSI_SERVICE_ACTION_IN_16:
		Respond(Ums, ReadCapacity16(Ums, Command));
		return;

	case SCSI_READ_10:
		ReadBlocks(Ums, ReadBe32(&Command[2]), ReadBe16(&Command[7]));
		return;

	case SCSI_READ_16:
		ReadBlocks(Ums, ReadBe64(&Command[2]), ReadBe32(&Command[10]));
		return;

	case SCSI_WRITE_10:
		WriteBlocks(Ums, ReadBe32(&Command[2]), ReadBe16(&Command[7]));
		return;

	case SCSI_WRITE_16:
		WriteBlocks(Ums, ReadBe64(&Command[2]), ReadBe32(&Command[10]));
		return;

	default:
		Sense(Ums, SENSE_ILLEGAL_REQUEST, ASC_INVALID_COMMAND);
		FinishNoData(Ums);
		return;
	}
}

static VOID SendStatus(UMS* Ums)
{
	CopyMem(Ums->InBuffer, &Ums->Status, UMS_CSW_LENGTH);
	Ums->Bot = BotReady;
	Transfer(Ums, UMS_ENDPOINT_BULK_IN, UMS_IN, Ums->InBuffer, UMS_CSW_LENGTH);
}

static BOOLEAN CommandValid(UMS* Ums)
{
	UMS_CBW* Block = (UMS_CBW*) Ums->OutBuffer;

	return Ums->Endpoints[UMS_ENDPOINT_BULK_OUT].Transferred == UMS_CBW_LENGTH &&
		Block->Signature == UMS_CBW_SIGNATURE &&
		Block->CommandLength >= 1 &&
		Block->CommandLength <= 16;
}

static VOID ServiceBot(UMS* Ums)
{
	UMS_ENDPOINT* Out = &Ums->Endpoints[UMS_ENDPOINT_BULK_OUT];

	if (!Ums->Configured) return;

	switch (Ums->Bot)
	{
	case BotReady:
		if (Ums->HaltedIn || Ums->HaltedOut) return;

		if (!EFI_ERROR(StartTransfer(Ums, UMS_ENDPOINT_BULK_OUT, UMS_OUT, Ums->OutBuffer, UMS_CBW_LENGTH)))
		{
			Ums->Bot = BotWaitCommand;
		}
		return;

	case BotWaitCommand:
		if (Out->State == UmsTransferActive) return;

		if (Out->State != UmsTransferDone)
		{
			Ums->Bot = BotReady;
			return;
		}

		if (!CommandValid(Ums))
		{
			// Both stay halted until the host resets the transport (BOT 6.6.1)
			Halt(Ums, UMS_ENDPOINT_BULK_IN);
			Halt(Ums, UMS_ENDPOINT_BULK_OUT);
			Ums->StatusAfterClear = FALSE;
			Ums->Bot = BotWaitClear;
			return;
		}

		CopyMem(&Ums->Command, Ums->OutBuffer, UMS_CBW_LENGTH);
		RunCommand(Ums);
		if (Ums->Bot == BotSendStatus) SendStatus(Ums);
		return;

	case BotWaitClear:
		if (Ums->HaltedIn || Ums->HaltedOut) return;

		Ums->Bot = Ums->StatusAfterClear ? BotSendStatus : BotReady;
		Ums->StatusAfterClear = FALSE;
		if (Ums->Bot == BotSendStatus) SendStatus(Ums);
		return;

	case BotSendStatus:
		SendStatus(Ums);
		return;
	}
}

// ---------------------------------------------------------------------------
// Starting and stopping

static VOID FreeTransferBuffer(UMS* Ums, UINT8** Buffer)
{
	if (*Buffer == NULL) return;

	Ums->UsbFn->FreeTransferBuffer(Ums->UsbFn, *Buffer);
	*Buffer = NULL;
}

static VOID StopUms(UMS* Ums)
{
	if (Ums->UsbFn != NULL)
	{
		// The PC sees the phone go at once
		if (Ums->Started) Ums->UsbFn->StopController(Ums->UsbFn);
		Ums->Started = FALSE;

		FreeTransferBuffer(Ums, &Ums->ControlBuffer);
		FreeTransferBuffer(Ums, &Ums->OutBuffer);
		FreeTransferBuffer(Ums, &Ums->InBuffer);
	}

	if (Ums->DiskBuffer != NULL)
	{
		gBS->FreePages((EFI_PHYSICAL_ADDRESS) (UINTN) Ums->DiskBuffer, Ums->DiskPages);
		Ums->DiskBuffer = NULL;
	}
}

// Turns off zero length termination on a bulk endpoint, as Microsoft's does:
// the transport knows its lengths
static VOID NoZeroLengthPackets(UMS* Ums, UINT8 Endpoint, EFI_USBFN_ENDPOINT_DIRECTION Direction)
{
	BOOLEAN Enabled = FALSE;
	UINTN Size = sizeof(Enabled);
	EFI_STATUS Status;

	Status = Ums->UsbFn->GetEndpointPolicy(Ums->UsbFn, Endpoint, Direction,
		EfiUsbPolicyZeroLengthTermination, &Size, &Enabled);

	if (!EFI_ERROR(Status) && Enabled)
	{
		Enabled = FALSE;
		Ums->UsbFn->SetEndpointPolicy(Ums->UsbFn, Endpoint, Direction,
			EfiUsbPolicyZeroLengthTermination, sizeof(Enabled), &Enabled);
	}
}

// What one transfer on the endpoint may move
static UINTN MaxTransfer(UMS* Ums, UINT8 Endpoint, EFI_USBFN_ENDPOINT_DIRECTION Direction)
{
	UINT32 Policy = 0;
	UINTN Size = sizeof(Policy);
	UINTN Most = 0;
	EFI_STATUS Status;

	Status = Ums->UsbFn->GetEndpointPolicy(Ums->UsbFn, Endpoint, Direction,
		EfiUsbPolicyMaxTransactionSize, &Size, &Policy);

	if (!EFI_ERROR(Status) && Policy != 0)
	{
		Most = Policy;
	}
	else if (Ums->UsbFn->GetMaxTransferSize != NULL &&
		IsFirmwareFunction((VOID*) Ums->UsbFn->GetMaxTransferSize) &&
		EFI_ERROR(Ums->UsbFn->GetMaxTransferSize(Ums->UsbFn, &Most)))
	{
		Most = 0;
	}

	if (Most > UMS_TRANSFER_MAX) Most = UMS_TRANSFER_MAX;

	// Whole packets
	return Most & ~(UINTN) 0x1FF;
}

static EFI_STATUS StartUms(UMS* Ums, EFI_HANDLE ImageHandle, CHAR16** Problem)
{
	EFI_STATUS Status;
	EFI_BLOCK_IO_MEDIA* Media;
	EFI_PHYSICAL_ADDRESS Pages;
	BOOLEAN ByBootVolume;
	UINTN Chunk;

	Ums->UsbFn = FindController();
	if (Ums->UsbFn == NULL)
	{
		*Problem = L"The firmware has no USB function controller";
		return EFI_UNSUPPORTED;
	}

	Ums->BlockIo = FindDisk(ImageHandle, &ByBootVolume);
	if (Ums->BlockIo == NULL)
	{
		*Problem = L"The phone's storage was not found";
		return EFI_NOT_FOUND;
	}

	Media = Ums->BlockIo->Media;
	Ums->MediaId = Media->MediaId;
	Ums->BlockSize = Media->BlockSize;
	Ums->LastBlock = Media->LastBlock;
	Ums->ReadOnly = !MASS_STORAGE_WRITABLE || Media->ReadOnly;

	if (Ums->BlockSize < 512 || Ums->BlockSize > 4096 || (Ums->BlockSize & (Ums->BlockSize - 1)) != 0 ||
		Ums->LastBlock == 0)
	{
		*Problem = L"The phone's storage reports an odd size";
		return EFI_UNSUPPORTED;
	}

	// The strings, as Microsoft's asks the firmware for them
	SetString(0, L"\x0409", 1);
	LoadString(Ums, 1, EfiUsbDeviceInfoManufacturerName, L"Microsoft");
	LoadString(Ums, 2, EfiUsbDeviceInfoProductName, L"Lumia");
	LoadString(Ums, 3, EfiUsbDeviceInfoSerialNumber, NULL);
	mDevice.Bytes[UMS_DEVICE_SERIAL] = mStrings[3][0] != 0 ? 3 : 0;

	mEndpointTable[0] = (EFI_USB_ENDPOINT_DESCRIPTOR*) &mConfiguration.Bytes[UMS_CONFIG_BULK_OUT];
	mEndpointTable[1] = (EFI_USB_ENDPOINT_DESCRIPTOR*) &mConfiguration.Bytes[UMS_CONFIG_BULK_IN];
	mInterfaceInfo.InterfaceDescriptor = (EFI_USB_INTERFACE_DESCRIPTOR*) &mConfiguration.Bytes[UMS_CONFIG_INTERFACE];
	mInterfaceInfo.EndpointDescriptorTable = mEndpointTable;
	mInterfaceInfoTable[0] = &mInterfaceInfo;
	mConfigInfo.ConfigDescriptor = (EFI_USB_CONFIG_DESCRIPTOR*) mConfiguration.Bytes;
	mConfigInfo.InterfaceInfoTable = mInterfaceInfoTable;
	mConfigInfoTable[0] = &mConfigInfo;
	mDeviceInfo.DeviceDescriptor = (EFI_USB_DEVICE_DESCRIPTOR*) mDevice.Bytes;
	mDeviceInfo.ConfigInfoTable = mConfigInfoTable;

	// Microsoft's order: stop the controller, set the endpoint policies,
	// start it, get the transfer buffers, then give it the descriptors
	Ums->UsbFn->StopController(Ums->UsbFn);

	NoZeroLengthPackets(Ums, UMS_ENDPOINT_BULK_IN, UMS_IN);
	NoZeroLengthPackets(Ums, UMS_ENDPOINT_BULK_OUT, UMS_OUT);

	Ums->OutSize = MaxTransfer(Ums, UMS_ENDPOINT_BULK_OUT, UMS_OUT);
	Ums->InSize = MaxTransfer(Ums, UMS_ENDPOINT_BULK_IN, UMS_IN);
	if (Ums->OutSize < UMS_TRANSFER_MIN || Ums->InSize < UMS_TRANSFER_MIN)
	{
		*Problem = L"The USB controller takes too little per transfer";
		return EFI_UNSUPPORTED;
	}

	Status = Ums->UsbFn->StartController(Ums->UsbFn);
	if (EFI_ERROR(Status))
	{
		*Problem = L"The USB controller did not start";
		return Status;
	}
	Ums->Started = TRUE;

	Status = Ums->UsbFn->AllocateTransferBuffer(Ums->UsbFn, UMS_CONTROL_BUFFER_SIZE, (VOID**) &Ums->ControlBuffer);
	if (!EFI_ERROR(Status))
	{
		Status = Ums->UsbFn->AllocateTransferBuffer(Ums->UsbFn, Ums->OutSize, (VOID**) &Ums->OutBuffer);
	}
	if (!EFI_ERROR(Status))
	{
		Status = Ums->UsbFn->AllocateTransferBuffer(Ums->UsbFn, Ums->InSize, (VOID**) &Ums->InBuffer);
	}
	if (EFI_ERROR(Status) || Ums->ControlBuffer == NULL || Ums->OutBuffer == NULL || Ums->InBuffer == NULL)
	{
		*Problem = L"No memory for USB transfers";
		return EFI_ERROR(Status) ? Status : EFI_OUT_OF_RESOURCES;
	}

	// Whole blocks per transfer
	Chunk = Ums->OutSize < Ums->InSize ? Ums->OutSize : Ums->InSize;
	Ums->ChunkSize = Chunk - Chunk % Ums->BlockSize;
	Ums->DiskPages = EFI_SIZE_TO_PAGES(Ums->ChunkSize);

	Pages = UINT32_MAX;
	Status = gBS->AllocatePages(AllocateMaxAddress, EfiBootServicesData, Ums->DiskPages, &Pages);
	if (EFI_ERROR(Status))
	{
		*Problem = L"No memory for the disk";
		return Status;
	}
	Ums->DiskBuffer = (UINT8*) (UINTN) Pages;

	if (Media->IoAlign > EFI_PAGE_SIZE)
	{
		*Problem = L"The phone's storage wants odd buffers";
		return EFI_UNSUPPORTED;
	}

	// As with Microsoft's, the controller gets the descriptors with their
	// packet sizes still 0, and they are filled in from it afterwards, for
	// the speed the host has not told yet
	Status = Ums->UsbFn->ConfigureEnableEndpoints(Ums->UsbFn, &mDeviceInfo);
	if (EFI_ERROR(Status))
	{
		*Problem = L"The USB controller refused the descriptors";
		return Status;
	}

	Ums->Speed = UsbBusSpeedUnknown;
	ReadPacketSizes(Ums);

	if (!ByBootVolume)
	{
		LogPrint(L"Mass storage: offering the first disk the firmware lists\n");
	}

	return EFI_SUCCESS;
}

// ---------------------------------------------------------------------------
// The screen

static UINT32 NextRandom(UMS_UI* Ui)
{
	Ui->Seed = Ui->Seed * 1103515245 + 12345;
	return (Ui->Seed >> 16) & 0x7FFF;
}

// Binary units with one decimal, as Windows shows sizes
static VOID FormatSize(CHAR16* Out, UINTN OutSize, UMS* Ums)
{
	UINT64 Bytes = (Ums->LastBlock + 1) * Ums->BlockSize;
	UINT32 Tenths = (UINT32) ((Bytes >> 20) * 10 / 1024);

	UnicodeSPrint(
		Out,
		OutSize,
		L"Phone storage %u.%u GB%s",
		Tenths / 10,
		Tenths % 10,
		Ums->ReadOnly ? L", read-only" : L""
	);
}

static VOID LayoutUi(UMS_UI* Ui)
{
	UINTN Widest;

	Ui->TitleScale = ScreenReadableScale(&Ui->Screen);
	Ui->TextScale = ScreenDetailScale(Ui->TitleScale);

	// Shrink the small text until the widest line fits
	while (Ui->TextScale > 1 &&
		(ScreenTextWidth(mWidestCounts, Ui->TextScale) > Ui->Screen.Width - Ui->Screen.Width / 10 ||
		ScreenTextWidth(mWidestCountdown, Ui->TextScale) > Ui->Screen.Width - Ui->Screen.Width / 10))
	{
		Ui->TextScale--;
	}

	Widest = ScreenTextWidth(mTitle, Ui->TitleScale);
	if (ScreenTextWidth(mWidestCounts, Ui->TextScale) > Widest) Widest = ScreenTextWidth(mWidestCounts, Ui->TextScale);
	if (ScreenTextWidth(Ui->DiskLine, Ui->TextScale) > Widest) Widest = ScreenTextWidth(Ui->DiskLine, Ui->TextScale);
	if (ScreenTextWidth(mWidestStatus, Ui->TextScale) > Widest) Widest = ScreenTextWidth(mWidestStatus, Ui->TextScale);
	if (ScreenTextWidth(mWidestCountdown, Ui->TextScale) > Widest) Widest = ScreenTextWidth(mWidestCountdown, Ui->TextScale);

	Ui->BlockWidth = Widest;
	Ui->BlockHeight = ScreenTextHeight(Ui->TitleScale) + 7 * ScreenTextHeight(Ui->TextScale);
}

static CHAR16* StatusText(UMS* Ums)
{
	if (Ums->Configured && !Ums->Suspended) return Ums->Ejected ? mWidestStatus : L"Connected to a PC";
	return Ums->WasConfigured ? L"Disconnected" : L"Waiting for a PC";
}

// Draws the block. A new place each time the screen comes on spreads the wear
// over the panel.
static VOID DrawUi(UMS_UI* Ui, UMS* Ums, BOOLEAN NewPlace)
{
	CHAR16 Counts[48];
	CHAR16 Battery[24];
	CHAR16 Countdown[48];
	CHAR16* Status = StatusText(Ums);
	UINTN Line;

	if (!Ui->HasScreen) return;

	if (Ui->BlockDrawn)
	{
		ScreenFill(&Ui->Screen, Ui->BlockX, Ui->BlockY, Ui->BlockWidth, Ui->BlockHeight, &gScreenBlack);
	}

	if (NewPlace || !Ui->BlockDrawn)
	{
		UINTN RangeX = Ui->Screen.Width > Ui->BlockWidth ? Ui->Screen.Width - Ui->BlockWidth : 0;
		UINTN RangeY = Ui->Screen.Height > Ui->BlockHeight ? Ui->Screen.Height - Ui->BlockHeight : 0;

		Ui->BlockX = RangeX != 0 ? NextRandom(Ui) % (RangeX + 1) : 0;
		Ui->BlockY = RangeY != 0 ? NextRandom(Ui) % (RangeY + 1) : 0;
	}

	UnicodeSPrint(
		Counts,
		sizeof(Counts),
		L"Read %u MB, written %u MB",
		(UINT32) (Ums->BytesRead >> 20),
		(UINT32) (Ums->BytesWritten >> 20)
	);

	if (Ui->HasBattery)
	{
		UnicodeSPrint(Battery, sizeof(Battery), L"Battery %u%%", Ui->Battery.StateOfCharge);
	}
	else
	{
		Battery[0] = 0;
	}

	if (Ui->Countdown != 0)
	{
		UnicodeSPrint(Countdown, sizeof(Countdown), L"Restarting in %u s, any button: stay", (UINT32) Ui->Countdown);
		Status = Countdown;
	}

	Line = Ui->BlockY;
	ScreenDrawText(&Ui->Screen, mTitle, Ui->BlockX, Line, Ui->TitleScale, &mColorTitle);
	Line += ScreenTextHeight(Ui->TitleScale) + ScreenTextHeight(Ui->TextScale) / 2;
	ScreenDrawText(&Ui->Screen, Status, Ui->BlockX, Line, Ui->TextScale, &mColorText);
	Line += ScreenTextHeight(Ui->TextScale);
	ScreenDrawText(&Ui->Screen, Ui->DiskLine, Ui->BlockX, Line, Ui->TextScale, &mColorText);
	Line += ScreenTextHeight(Ui->TextScale);
	ScreenDrawText(&Ui->Screen, Counts, Ui->BlockX, Line, Ui->TextScale, &mColorText);
	Line += ScreenTextHeight(Ui->TextScale);
	ScreenDrawText(&Ui->Screen, Battery, Ui->BlockX, Line, Ui->TextScale, &mColorText);
	Line += ScreenTextHeight(Ui->TextScale) + ScreenTextHeight(Ui->TextScale) / 2;
	ScreenDrawText(&Ui->Screen, mHint, Ui->BlockX, Line, Ui->TextScale, &mColorText);

	Ui->BlockDrawn = TRUE;
}

static VOID ScreenOnUi(UMS_UI* Ui, UMS* Ums)
{
	if (Ui->HasBattery) ChargeReadBattery(&Ui->Battery);

	// Nothing else stays on the screen, messages included
	if (Ui->HasScreen)
	{
		ScreenFill(&Ui->Screen, 0, 0, Ui->Screen.Width, Ui->Screen.Height, &gScreenBlack);
	}
	Ui->BlockDrawn = FALSE;

	if (!Ui->ScreenOn) SetDisplayPower(Ui->DisplayPower, TRUE);
	Ui->ScreenOn = TRUE;
	DrawUi(Ui, Ums, TRUE);
}

// Black pixels are off on an OLED, and the panel goes off too when the
// firmware lets it
static VOID ScreenOffUi(UMS_UI* Ui)
{
	if (Ui->HasScreen)
	{
		ScreenFill(&Ui->Screen, 0, 0, Ui->Screen.Width, Ui->Screen.Height, &gScreenBlack);
	}

	Ui->BlockDrawn = FALSE;
	SetDisplayPower(Ui->DisplayPower, FALSE);
	Ui->ScreenOn = FALSE;
}

// Says why mass storage did not start, until a button or 30 seconds
static VOID ShowProblem(UMS_UI* Ui, CHAR16* Problem, EFI_STATUS Status)
{
	CHAR16 Code[48];
	EFI_INPUT_KEY Key;
	UINTN Top;

	if (!Ui->HasScreen)
	{
		LogPrint(L"%EMass storage did not start: %s (%r)%N\n", Problem, Status);
		gBS->Stall(5 * 1000000);
		return;
	}

	if (!Ui->ScreenOn) SetDisplayPower(Ui->DisplayPower, TRUE);
	ScreenFill(&Ui->Screen, 0, 0, Ui->Screen.Width, Ui->Screen.Height, &gScreenBlack);

	UnicodeSPrint(Code, sizeof(Code), L"(%r)", Status);

	Top = Ui->Screen.Height / 3;
	ScreenDrawTextCentered(&Ui->Screen, L"Mass storage did not start", Top, Ui->TextScale, &mColorBright);
	Top += 2 * ScreenTextHeight(Ui->TextScale);
	ScreenDrawTextCentered(&Ui->Screen, Problem, Top, Ui->TextScale, &mColorError);
	Top += ScreenTextHeight(Ui->TextScale);
	ScreenDrawTextCentered(&Ui->Screen, Code, Top, Ui->TextScale, &mColorError);
	Top += 2 * ScreenTextHeight(Ui->TextScale);
	ScreenDrawTextCentered(&Ui->Screen, L"Any button: back to the menu", Top, Ui->TextScale, &mColorBright);

	// The press that chose mass storage is not an answer
	for (UINTN Index = 0; Index < 32 && ScreenReadKey(&Ui->Input, &Key); Index++) { }

	for (UINTN Waited = 0; Waited < 30000; Waited += UMS_TICK_MS)
	{
		if (ScreenReadKey(&Ui->Input, &Key)) break;
		gBS->Stall(UMS_TICK_MS * 1000);
	}
}

static VOID ShowLeaving(UMS_UI* Ui)
{
	if (!Ui->HasScreen) return;

	if (!Ui->ScreenOn) SetDisplayPower(Ui->DisplayPower, TRUE);
	Ui->ScreenOn = TRUE;
	ScreenFill(&Ui->Screen, 0, 0, Ui->Screen.Width, Ui->Screen.Height, &gScreenBlack);
	ScreenDrawTextCentered(&Ui->Screen, L"Restarting", Ui->Screen.Height / 2, Ui->TextScale, &mColorTitle);
}

BOOLEAN MassStorageRequested(EFI_HANDLE ImageHandle)
{
	EFI_STATUS Status;
	EFI_LOADED_IMAGE* Image = NULL;
	EFI_SIMPLE_FILE_SYSTEM_PROTOCOL* FileSystem = NULL;
	EFI_FILE_PROTOCOL* Root = NULL;
	EFI_FILE_PROTOCOL* File = NULL;
	BOOLEAN Requested = FALSE;

	Status = gBS->HandleProtocol(ImageHandle, &LoadedImageProtocol, (VOID**) &Image);
	if (EFI_ERROR(Status) || Image == NULL || Image->DeviceHandle == NULL) return FALSE;

	Status = gBS->HandleProtocol(Image->DeviceHandle, &gEfiSimpleFileSystemProtocolGuid, (VOID**) &FileSystem);
	if (EFI_ERROR(Status) || FileSystem == NULL) return FALSE;

	if (EFI_ERROR(FileSystem->OpenVolume(FileSystem, &Root))) return FALSE;

	Status = Root->Open(Root, &File, UMS_REQUEST_PATH, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
	if (Status == EFI_NOT_FOUND)
	{
		Root->Close(Root);
		return FALSE;
	}

	// Removed first, so that it is only once whatever happens next. Delete
	// closes the file, and only EFI_SUCCESS means it is gone: a file that
	// stayed would bring the phone back here at every start.
	if (!EFI_ERROR(Status))
	{
		Status = File->Delete(File);
		if (Status == EFI_SUCCESS)
		{
			Root->Flush(Root);

			Status = Root->Open(Root, &File, UMS_REQUEST_PATH, EFI_FILE_MODE_READ, 0);
			if (Status == EFI_NOT_FOUND)
			{
				Requested = TRUE;
			}
			else
			{
				if (!EFI_ERROR(Status)) File->Close(File);
				Status = EFI_WARN_DELETE_FAILURE;
			}
		}
	}

	Root->Close(Root);

	if (!Requested)
	{
		LogPrint(L"%EMass storage was asked for, but %s could not be removed (%r)%N\n", UMS_REQUEST_PATH, Status);
	}

	return Requested;
}

VOID MassStorageRun(EFI_HANDLE ImageHandle)
{
	EFI_STATUS Status;
	UMS* Ums = NULL;
	UMS_UI Ui;
	EFI_EVENT Tick = NULL;
	EFI_INPUT_KEY Key;
	CHAR16* Problem = L"Out of memory";
	UINT64 Now = 0;
	UINT64 ScreenOnAt = 0;
	UINT64 LastRedraw = 0;
	UINT64 LastBattery = 0;
	UINT64 PressStart = 0;
	UINT64 LastPress = 0;
	BOOLEAN Pressing = FALSE;
	UINTN SeenChanges;
	// The restart after an eject: counting down since EjectAt, or called off
	// with a button until the PC uses the disk again
	BOOLEAN Counting = FALSE;
	BOOLEAN Stayed = FALSE;
	UINT64 EjectAt = 0;

	// A long copy must not be cut short by the firmware's watchdog, in case it
	// is still running: the UEFI boot manager gives every boot application it
	// starts 5 minutes
	gBS->SetWatchdogTimer(0, 0, 0, NULL);

	SetMem(&Ui, sizeof(Ui), 0);
	Ui.HasScreen = !EFI_ERROR(ScreenOpen(&Ui.Screen));
	ScreenOpenInput(&Ui.Input);
	Ui.DisplayPower = OpenDisplayPower();
	Ui.HasBattery = ChargeOpenBattery(&Ui.Battery);
	Ui.ScreenOn = TRUE;
	if (Ui.HasScreen) LayoutUi(&Ui);

	Status = gBS->AllocatePool(EfiBootServicesData, sizeof(UMS), (VOID**) &Ums);
	if (EFI_ERROR(Status) || Ums == NULL)
	{
		ShowProblem(&Ui, Problem, EFI_OUT_OF_RESOURCES);
		return;
	}
	SetMem(Ums, sizeof(UMS), 0);

	Status = StartUms(Ums, ImageHandle, &Problem);
	if (!EFI_ERROR(Status))
	{
		Status = gBS->CreateEvent(EVT_TIMER, 0, NULL, NULL, &Tick);
		if (!EFI_ERROR(Status)) Status = gBS->SetTimer(Tick, TimerPeriodic, UMS_TICK_MS * 10000);
		if (EFI_ERROR(Status)) Problem = L"No timer for the screen";
	}

	if (EFI_ERROR(Status))
	{
		if (Tick != NULL) gBS->CloseEvent(Tick);
		StopUms(Ums);
		gBS->FreePool(Ums);
		ShowProblem(&Ui, Problem, Status);
		return;
	}

	FormatSize(Ui.DiskLine, sizeof(Ui.DiskLine), Ums);
	if (Ui.HasScreen) LayoutUi(&Ui);
	Ui.Seed = (UINT32) Ums->LastBlock * 2654435761U + Ui.Battery.StateOfCharge;

	// The press that chose mass storage is not a request
	for (UINTN Index = 0; Index < 32 && ScreenReadKey(&Ui.Input, &Key); Index++) { }

	Ui.ScreenOn = FALSE;
	ScreenOnUi(&Ui, Ums);
	SeenChanges = Ums->Changes;

	for (;;)
	{
		UmsPoll(Ums);
		ServiceBot(Ums);

		if (gBS->CheckEvent(Tick) != EFI_SUCCESS) continue;
		Now += UMS_TICK_MS;

		while (ScreenReadKey(&Ui.Input, &Key))
		{
			if (Key.ScanCode == SCAN_SUSPEND)
			{
				if (!Pressing || Now - LastPress > UMS_REPEAT_GAP_MS)
				{
					Pressing = TRUE;
					PressStart = Now;
				}

				LastPress = Now;
				if (Now - PressStart >= UMS_LONG_PRESS_MS) goto Leave;
			}

			// Any button calls off the restart after an eject
			if (Counting)
			{
				Counting = FALSE;
				Stayed = TRUE;
				Ui.Countdown = 0;
				if (Ui.ScreenOn) DrawUi(&Ui, Ums, FALSE);
			}

			// Any button shows the screen
			if (!Ui.ScreenOn) ScreenOnUi(&Ui, Ums);
			ScreenOnAt = Now;
		}

		// Only an eject, the PC saying it is done with the disk, starts the
		// countdown; a cable pulled out does not. The PC reading or writing
		// again calls it off.
		if (!Ums->Ejected)
		{
			if (Counting)
			{
				Counting = FALSE;
				Ui.Countdown = 0;
				if (Ui.ScreenOn) DrawUi(&Ui, Ums, FALSE);
			}
			Stayed = FALSE;
		}
		else if (!Counting && !Stayed)
		{
			Counting = TRUE;
			EjectAt = Now;
		}

		if (Counting)
		{
			UINTN Left;

			if (Now - EjectAt >= UMS_EJECT_RESTART_MS) goto Leave;

			Left = (UINTN) ((UMS_EJECT_RESTART_MS - (Now - EjectAt) + 999) / 1000);
			if (Left != Ui.Countdown)
			{
				Ui.Countdown = Left;
				if (!Ui.ScreenOn) ScreenOnUi(&Ui, Ums);
				else DrawUi(&Ui, Ums, FALSE);
				ScreenOnAt = Now;
			}
		}

		if (Pressing && Now - LastPress > UMS_REPEAT_GAP_MS) Pressing = FALSE;

		// News is shown for a while
		if (Ums->Changes != SeenChanges)
		{
			SeenChanges = Ums->Changes;
			if (!Ui.ScreenOn) ScreenOnUi(&Ui, Ums);
			else DrawUi(&Ui, Ums, FALSE);
			ScreenOnAt = Now;
		}

		if (!Ui.ScreenOn) continue;

		if (Now - ScreenOnAt >= UMS_SCREEN_ON_MS)
		{
			ScreenOffUi(&Ui);
		}
		else if (Now - LastRedraw >= UMS_REDRAW_MS)
		{
			LastRedraw = Now;
			if (Ui.HasBattery && Now - LastBattery >= UMS_BATTERY_MS)
			{
				LastBattery = Now;
				ChargeReadBattery(&Ui.Battery);
			}
			DrawUi(&Ui, Ums, FALSE);
		}
	}

Leave:
	ShowLeaving(&Ui);
	gBS->CloseEvent(Tick);
	StopUms(Ums);

	gRT->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, NULL);

	// The firmware did not restart. After the PC wrote to the disk, what the
	// firmware has cached of it can be out of date, and going on could load old
	// files or write over new ones. So try the other ways out, and failing
	// those stay on "Restarting" until the phone is reset by holding volume
	// down and power for about 10 seconds.
	if (Ums->Written)
	{
		gRT->ResetSystem(EfiResetWarm, EFI_SUCCESS, 0, NULL);
		gRT->ResetSystem(EfiResetShutdown, EFI_SUCCESS, 0, NULL);
		for (;;) gBS->Stall(1000000);
	}

	// Back to the menu
	gBS->FreePool(Ums);
}
