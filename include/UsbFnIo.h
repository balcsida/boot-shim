#pragma once
#ifndef _BOOT_USBFN_IO_H_
#define _BOOT_USBFN_IO_H_

#include <efi.h>

// The USB function I/O protocol: the phone's side of a USB connection. It is
// the UEFI specification's EFI_USBFN_IO_PROTOCOL (Microsoft's design, revision
// 1.1); gnu-efi does not have it. Windows 10 Mobile's mass storage mode in
// developermenu.efi and mobilestartup.efi drives the Lumia 950's USB controller
// through it.

#define EFI_USBFN_IO_PROTOCOL_GUID \
	{ 0x32D2963A, 0xFE5D, 0x4F30, { 0xB6, 0x33, 0x6E, 0x5D, 0xC5, 0x58, 0x03, 0xCC } }

#define EFI_USBFN_IO_PROTOCOL_REVISION  0x00010001

typedef struct _EFI_USBFN_IO_PROTOCOL EFI_USBFN_IO_PROTOCOL;

#pragma pack(1)

typedef struct {
	UINT8 RequestType;
	UINT8 Request;
	UINT16 Value;
	UINT16 Index;
	UINT16 Length;
} EFI_USB_DEVICE_REQUEST;

typedef struct {
	UINT8 Length;
	UINT8 DescriptorType;
	UINT16 BcdUSB;
	UINT8 DeviceClass;
	UINT8 DeviceSubClass;
	UINT8 DeviceProtocol;
	UINT8 MaxPacketSize0;
	UINT16 IdVendor;
	UINT16 IdProduct;
	UINT16 BcdDevice;
	UINT8 StrManufacturer;
	UINT8 StrProduct;
	UINT8 StrSerialNumber;
	UINT8 NumConfigurations;
} EFI_USB_DEVICE_DESCRIPTOR;

typedef struct {
	UINT8 Length;
	UINT8 DescriptorType;
	UINT16 TotalLength;
	UINT8 NumInterfaces;
	UINT8 ConfigurationValue;
	UINT8 Configuration;
	UINT8 Attributes;
	UINT8 MaxPower;
} EFI_USB_CONFIG_DESCRIPTOR;

typedef struct {
	UINT8 Length;
	UINT8 DescriptorType;
	UINT8 InterfaceNumber;
	UINT8 AlternateSetting;
	UINT8 NumEndpoints;
	UINT8 InterfaceClass;
	UINT8 InterfaceSubClass;
	UINT8 InterfaceProtocol;
	UINT8 Interface;
} EFI_USB_INTERFACE_DESCRIPTOR;

typedef struct {
	UINT8 Length;
	UINT8 DescriptorType;
	UINT8 EndpointAddress;
	UINT8 Attributes;
	UINT16 MaxPacketSize;
	UINT8 Interval;
} EFI_USB_ENDPOINT_DESCRIPTOR;

#pragma pack()

typedef struct {
	EFI_USB_INTERFACE_DESCRIPTOR* InterfaceDescriptor;
	EFI_USB_ENDPOINT_DESCRIPTOR** EndpointDescriptorTable;
} EFI_USB_INTERFACE_INFO;

typedef struct {
	EFI_USB_CONFIG_DESCRIPTOR* ConfigDescriptor;
	EFI_USB_INTERFACE_INFO** InterfaceInfoTable;
} EFI_USB_CONFIG_INFO;

typedef struct {
	EFI_USB_DEVICE_DESCRIPTOR* DeviceDescriptor;
	EFI_USB_CONFIG_INFO** ConfigInfoTable;
} EFI_USB_DEVICE_INFO;

typedef enum {
	EfiUsbUnknownPort = 0,
	EfiUsbStandardDownstreamPort,
	EfiUsbChargingDownstreamPort,
	EfiUsbDedicatedChargingPort,
	EfiUsbInvalidDedicatedChargingPort
} EFI_USBFN_PORT_TYPE;

typedef enum {
	UsbEndpointControl = 0x00,
	UsbEndpointBulk = 0x02
} EFI_USB_ENDPOINT_TYPE;

typedef enum {
	EfiUsbDeviceInfoUnknown = 0,
	EfiUsbDeviceInfoSerialNumber,
	EfiUsbDeviceInfoManufacturerName,
	EfiUsbDeviceInfoProductName
} EFI_USBFN_DEVICE_INFO_ID;

// Seen from the host: Out is what the phone receives, In what it sends
typedef enum {
	EfiUsbEndpointDirectionHostOut = 0,
	EfiUsbEndpointDirectionHostIn
} EFI_USBFN_ENDPOINT_DIRECTION;

typedef enum {
	EfiUsbMsgNone = 0,
	// Payload: EFI_USB_DEVICE_REQUEST
	EfiUsbMsgSetupPacket,
	// Payload: EFI_USBFN_TRANSFER_RESULT
	EfiUsbMsgEndpointStatusChangedRx,
	EfiUsbMsgEndpointStatusChangedTx,
	EfiUsbMsgBusEventDetach,
	EfiUsbMsgBusEventAttach,
	EfiUsbMsgBusEventReset,
	EfiUsbMsgBusEventSuspend,
	EfiUsbMsgBusEventResume,
	// Payload: EFI_USB_BUS_SPEED
	EfiUsbMsgBusEventSpeed
} EFI_USBFN_MESSAGE;

typedef enum {
	UsbTransferStatusUnknown = 0,
	UsbTransferStatusComplete,
	UsbTransferStatusAborted,
	UsbTransferStatusActive,
	UsbTransferStatusNone
} EFI_USBFN_TRANSFER_STATUS;

typedef struct {
	UINTN BytesTransferred;
	EFI_USBFN_TRANSFER_STATUS TransferStatus;
	UINT8 EndpointIndex;
	EFI_USBFN_ENDPOINT_DIRECTION Direction;
	VOID* Buffer;
} EFI_USBFN_TRANSFER_RESULT;

typedef enum {
	UsbBusSpeedUnknown = 0,
	UsbBusSpeedLow,
	UsbBusSpeedFull,
	UsbBusSpeedHigh,
	UsbBusSpeedSuper
} EFI_USB_BUS_SPEED;

typedef union {
	EFI_USB_DEVICE_REQUEST udr;
	EFI_USBFN_TRANSFER_RESULT utr;
	EFI_USB_BUS_SPEED ubs;
} EFI_USBFN_MESSAGE_PAYLOAD;

typedef enum {
	EfiUsbPolicyUndefined = 0,
	EfiUsbPolicyMaxTransactionSize,
	EfiUsbPolicyZeroLengthTerminationSupport,
	EfiUsbPolicyZeroLengthTermination
} EFI_USBFN_POLICY_TYPE;

typedef EFI_STATUS (EFIAPI *EFI_USBFN_IO_DETECT_PORT)(
	EFI_USBFN_IO_PROTOCOL* This,
	EFI_USBFN_PORT_TYPE* PortType
);

typedef EFI_STATUS (EFIAPI *EFI_USBFN_IO_CONFIGURE_ENABLE_ENDPOINTS)(
	EFI_USBFN_IO_PROTOCOL* This,
	EFI_USB_DEVICE_INFO* DeviceInfo
);

typedef EFI_STATUS (EFIAPI *EFI_USBFN_IO_GET_ENDPOINT_MAXPACKET_SIZE)(
	EFI_USBFN_IO_PROTOCOL* This,
	EFI_USB_ENDPOINT_TYPE EndpointType,
	EFI_USB_BUS_SPEED BusSpeed,
	UINT16* MaxPacketSize
);

typedef EFI_STATUS (EFIAPI *EFI_USBFN_IO_GET_DEVICE_INFO)(
	EFI_USBFN_IO_PROTOCOL* This,
	EFI_USBFN_DEVICE_INFO_ID Id,
	UINTN* BufferSize,
	VOID* Buffer
);

typedef EFI_STATUS (EFIAPI *EFI_USBFN_IO_GET_VENDOR_ID_PRODUCT_ID)(
	EFI_USBFN_IO_PROTOCOL* This,
	UINT16* Vid,
	UINT16* Pid
);

typedef EFI_STATUS (EFIAPI *EFI_USBFN_IO_ABORT_TRANSFER)(
	EFI_USBFN_IO_PROTOCOL* This,
	UINT8 EndpointIndex,
	EFI_USBFN_ENDPOINT_DIRECTION Direction
);

typedef EFI_STATUS (EFIAPI *EFI_USBFN_IO_GET_ENDPOINT_STALL_STATE)(
	EFI_USBFN_IO_PROTOCOL* This,
	UINT8 EndpointIndex,
	EFI_USBFN_ENDPOINT_DIRECTION Direction,
	BOOLEAN* State
);

typedef EFI_STATUS (EFIAPI *EFI_USBFN_IO_SET_ENDPOINT_STALL_STATE)(
	EFI_USBFN_IO_PROTOCOL* This,
	UINT8 EndpointIndex,
	EFI_USBFN_ENDPOINT_DIRECTION Direction,
	BOOLEAN State
);

typedef EFI_STATUS (EFIAPI *EFI_USBFN_IO_EVENTHANDLER)(
	EFI_USBFN_IO_PROTOCOL* This,
	EFI_USBFN_MESSAGE* Message,
	UINTN* PayloadSize,
	EFI_USBFN_MESSAGE_PAYLOAD* Payload
);

typedef EFI_STATUS (EFIAPI *EFI_USBFN_IO_TRANSFER)(
	EFI_USBFN_IO_PROTOCOL* This,
	UINT8 EndpointIndex,
	EFI_USBFN_ENDPOINT_DIRECTION Direction,
	UINTN* BufferSize,
	VOID* Buffer
);

typedef EFI_STATUS (EFIAPI *EFI_USBFN_IO_GET_MAXTRANSFER_SIZE)(
	EFI_USBFN_IO_PROTOCOL* This,
	UINTN* MaxTransferSize
);

typedef EFI_STATUS (EFIAPI *EFI_USBFN_IO_ALLOCATE_TRANSFER_BUFFER)(
	EFI_USBFN_IO_PROTOCOL* This,
	UINTN Size,
	VOID** Buffer
);

typedef EFI_STATUS (EFIAPI *EFI_USBFN_IO_FREE_TRANSFER_BUFFER)(
	EFI_USBFN_IO_PROTOCOL* This,
	VOID* Buffer
);

typedef EFI_STATUS (EFIAPI *EFI_USBFN_IO_START_CONTROLLER)(
	EFI_USBFN_IO_PROTOCOL* This
);

typedef EFI_STATUS (EFIAPI *EFI_USBFN_IO_STOP_CONTROLLER)(
	EFI_USBFN_IO_PROTOCOL* This
);

typedef EFI_STATUS (EFIAPI *EFI_USBFN_IO_SET_ENDPOINT_POLICY)(
	EFI_USBFN_IO_PROTOCOL* This,
	UINT8 EndpointIndex,
	EFI_USBFN_ENDPOINT_DIRECTION Direction,
	EFI_USBFN_POLICY_TYPE PolicyType,
	UINTN BufferSize,
	VOID* Buffer
);

typedef EFI_STATUS (EFIAPI *EFI_USBFN_IO_GET_ENDPOINT_POLICY)(
	EFI_USBFN_IO_PROTOCOL* This,
	UINT8 EndpointIndex,
	EFI_USBFN_ENDPOINT_DIRECTION Direction,
	EFI_USBFN_POLICY_TYPE PolicyType,
	UINTN* BufferSize,
	VOID* Buffer
);

struct _EFI_USBFN_IO_PROTOCOL {
	UINT32 Revision;
	EFI_USBFN_IO_DETECT_PORT DetectPort;
	EFI_USBFN_IO_CONFIGURE_ENABLE_ENDPOINTS ConfigureEnableEndpoints;
	EFI_USBFN_IO_GET_ENDPOINT_MAXPACKET_SIZE GetEndpointMaxPacketSize;
	EFI_USBFN_IO_GET_DEVICE_INFO GetDeviceInfo;
	EFI_USBFN_IO_GET_VENDOR_ID_PRODUCT_ID GetVendorIdProductId;
	EFI_USBFN_IO_ABORT_TRANSFER AbortTransfer;
	EFI_USBFN_IO_GET_ENDPOINT_STALL_STATE GetEndpointStallState;
	EFI_USBFN_IO_SET_ENDPOINT_STALL_STATE SetEndpointStallState;
	EFI_USBFN_IO_EVENTHANDLER EventHandler;
	EFI_USBFN_IO_TRANSFER Transfer;
	EFI_USBFN_IO_GET_MAXTRANSFER_SIZE GetMaxTransferSize;
	EFI_USBFN_IO_ALLOCATE_TRANSFER_BUFFER AllocateTransferBuffer;
	EFI_USBFN_IO_FREE_TRANSFER_BUFFER FreeTransferBuffer;
	EFI_USBFN_IO_START_CONTROLLER StartController;
	EFI_USBFN_IO_STOP_CONTROLLER StopController;
	EFI_USBFN_IO_SET_ENDPOINT_POLICY SetEndpointPolicy;
	EFI_USBFN_IO_GET_ENDPOINT_POLICY GetEndpointPolicy;
};

#endif
