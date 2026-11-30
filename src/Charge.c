#include "Charge.h"
#include "Screen.h"
#include "Log.h"
#include "PowerOn.h"

// The power button. UEFI's SCAN_SUSPEND; gnu-efi does not define it. The
// Windows boot library turns this scan code into its own power key.
#ifndef SCAN_SUSPEND
#define SCAN_SUSPEND                0x0102
#endif

// Above this the battery counts as charging, below the negative one as
// running the phone: no charger. In between (a full battery on its charger)
// nothing changes.
#define CHARGE_CHARGING_MA          50
#define CHARGE_DISCHARGING_MA       (-50)

// Microsoft's apps fill the current in with this before asking, to notice a
// firmware that leaves it alone
#define CHARGE_CURRENT_UNSET        (-8888)

#define CHARGE_STEP_MS              20
#define CHARGE_SCREEN_ON_MS         10000
#define CHARGE_POLL_SCREEN_ON_MS    1000
#define CHARGE_POLL_SCREEN_OFF_MS   5000
#define CHARGE_UNPLUGGED_MS         10000
// Firmware repeats the power button while it is held. Events closer together
// than the gap belong to one press; a press this long continues to boot.
#define CHARGE_LONG_PRESS_MS        2000
#define CHARGE_REPEAT_GAP_MS        600

static EFI_GUID mBatteryGuid = BOOT_BATTERY_CHARGING_PROTOCOL_GUID;
static EFI_GUID mDisplayPowerGuid = BOOT_DISPLAY_POWER_PROTOCOL_GUID;

// Dim: about 2 to 4 percent of full brightness on an OLED
static const SCREEN_COLOR mChargeColorLevel = { 0x58, 0x58, 0x58 };
static const SCREEN_COLOR mChargeColorText = { 0x40, 0x40, 0x40 };

static CHAR16* mChargeLabel = L"Charging";
static CHAR16* mChargeHint = L"Volume, or hold power: start";

typedef struct _CHARGE_UI {
	SCREEN Screen;
	BOOT_DISPLAY_POWER_PROTOCOL* DisplayPower;
	BOOLEAN ScreenOn;
	UINT32 Seed;

	UINTN LevelScale;
	UINTN TextScale;
	UINTN BlockWidth;
	UINTN BlockHeight;
	UINTN BlockX;
	UINTN BlockY;
	BOOLEAN BlockDrawn;
} CHARGE_UI;

// TRUE when [Address, Address + Length) lies in memory the firmware describes
// as code (CodeOnly) or as code or data of a loaded image or driver
static BOOLEAN InFirmwareMemory(UINTN Address, UINTN Length, BOOLEAN CodeOnly)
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

// Thumb function addresses have their lowest bit set
static BOOLEAN IsFirmwareFunction(VOID* Function)
{
	return InFirmwareMemory((UINTN) Function & ~(UINTN) 1, 4, TRUE);
}

static EFI_STATUS ReadBattery(CHARGE_BATTERY* Battery)
{
	EFI_STATUS Status;
	UINT32 StateOfCharge = 0xFFFFFFFF;
	UINT32 RatedCapacity = 0;
	INT32 Current = CHARGE_CURRENT_UNSET;

	Status = Battery->Battery->GetBatteryStatus(Battery->Battery, &StateOfCharge, &RatedCapacity, &Current);
	if (EFI_ERROR(Status)) return Status;

	if (StateOfCharge > 100 || Current == CHARGE_CURRENT_UNSET) return EFI_DEVICE_ERROR;

	Battery->StateOfCharge = StateOfCharge;
	Battery->CurrentIntoBattery = Current;
	return EFI_SUCCESS;
}

// Switched on with the power button, or restarted, the phone boots as usual
// even on a charger or a PC. Where the PMIC cannot be asked, charging alone
// decides, as before.
static BOOLEAN SwitchedOnByCharger(VOID)
{
	UINT32 Registers = 0;

	switch (PowerOnReason(&Registers))
	{
	case PowerOnCharger:
		LogPrint(L"Charge mode: switched on by the charger (PMIC 0x%x)\n", (UINTN) Registers);
		return TRUE;
	case PowerOnButton:
		LogPrint(L"Charge mode: switched on with the power button (PMIC 0x%x), skipped\n", (UINTN) Registers);
		return FALSE;
	case PowerOnRestart:
		LogPrint(L"Charge mode: restarted (PMIC 0x%x), skipped\n", (UINTN) Registers);
		return FALSE;
	case PowerOnOther:
		LogPrint(L"Charge mode: not switched on by a charger (PMIC 0x%x), skipped\n", (UINTN) Registers);
		return FALSE;
	default:
		return TRUE;
	}
}

BOOLEAN ChargeModeDetect(CHARGE_BATTERY* Battery)
{
	EFI_STATUS Status;
	BOOT_BATTERY_CHARGING_PROTOCOL* Protocol = NULL;

	SetMem(Battery, sizeof(CHARGE_BATTERY), 0);

	Status = gBS->LocateProtocol(&mBatteryGuid, NULL, (VOID**) &Protocol);
	if (EFI_ERROR(Status) || Protocol == NULL) return FALSE;

	if (!InFirmwareMemory((UINTN) Protocol, sizeof(VOID*), FALSE) ||
		!IsFirmwareFunction((VOID*) Protocol->GetBatteryStatus))
	{
		LogPrint(L"Charge mode: battery interface not in firmware memory, skipped\n");
		return FALSE;
	}

	Battery->Battery = Protocol;
	Status = ReadBattery(Battery);
	if (EFI_ERROR(Status))
	{
		LogPrint(L"Charge mode: battery not readable (%r), skipped\n", Status);
		return FALSE;
	}

	LogPrint(L"Charge mode: battery %d%%, %d mA\n", Battery->StateOfCharge, Battery->CurrentIntoBattery);

	return Battery->CurrentIntoBattery > CHARGE_CHARGING_MA && SwitchedOnByCharger();
}

static VOID OpenDisplayPower(CHARGE_UI* Ui)
{
	EFI_STATUS Status;
	BOOT_DISPLAY_POWER_PROTOCOL* Protocol = NULL;

	Ui->DisplayPower = NULL;

	Status = gBS->LocateProtocol(&mDisplayPowerGuid, NULL, (VOID**) &Protocol);
	if (EFI_ERROR(Status) || Protocol == NULL) return;

	if (!InFirmwareMemory((UINTN) Protocol, sizeof(BOOT_DISPLAY_POWER_PROTOCOL) - sizeof(VOID*), FALSE) ||
		!IsFirmwareFunction((VOID*) Protocol->SetDisplayPowerState))
	{
		return;
	}

	Ui->DisplayPower = Protocol;
}

// Without the display power protocol, a black screen is the next best thing on
// an OLED: black pixels are off
static VOID SetPanel(CHARGE_UI* Ui, BOOLEAN On)
{
	if (!On)
	{
		ScreenFill(&Ui->Screen, 0, 0, Ui->Screen.Width, Ui->Screen.Height, &gScreenBlack);
		Ui->BlockDrawn = FALSE;
	}

	if (Ui->DisplayPower != NULL)
	{
		Ui->DisplayPower->SetDisplayPowerState(
			Ui->DisplayPower,
			On ? BOOT_DISPLAY_POWER_ON : BOOT_DISPLAY_POWER_OFF
		);
	}

	Ui->ScreenOn = On;
}

static UINT32 NextRandom(CHARGE_UI* Ui)
{
	Ui->Seed = Ui->Seed * 1103515245 + 12345;
	return (Ui->Seed >> 16) & 0x7FFF;
}

static VOID FormatNumber(CHAR16* Out, UINTN* Length, INT32 Value, BOOLEAN WithSign)
{
	CHAR16 Digits[12];
	UINTN Count = 0;
	UINT32 Magnitude = Value < 0 ? (UINT32) (-(Value + 1)) + 1 : (UINT32) Value;

	if (Value < 0) Out[(*Length)++] = L'-';
	else if (WithSign) Out[(*Length)++] = L'+';

	do
	{
		Digits[Count++] = (CHAR16) (L'0' + Magnitude % 10);
		Magnitude /= 10;
	} while (Magnitude != 0);

	while (Count != 0) Out[(*Length)++] = Digits[--Count];
	Out[*Length] = 0;
}

// Sizes the text so that "100%" takes about half the short side of the screen
static VOID LayoutBlock(CHARGE_UI* Ui)
{
	UINTN ShortSide = Ui->Screen.Width < Ui->Screen.Height ? Ui->Screen.Width : Ui->Screen.Height;
	UINTN Widest;

	Ui->LevelScale = ShortSide / (2 * 4 * SCREEN_GLYPH_WIDTH);
	if (Ui->LevelScale < 1) Ui->LevelScale = 1;
	Ui->TextScale = Ui->LevelScale / 5;
	if (Ui->TextScale < 1) Ui->TextScale = 1;

	// The hint is the widest small line; shrink the small text until it fits
	while (Ui->TextScale > 1 && ScreenTextWidth(mChargeHint, Ui->TextScale) > Ui->Screen.Width - Ui->Screen.Width / 10)
	{
		Ui->TextScale--;
	}

	Widest = ScreenTextWidth(L"100%", Ui->LevelScale);
	if (ScreenTextWidth(mChargeHint, Ui->TextScale) > Widest) Widest = ScreenTextWidth(mChargeHint, Ui->TextScale);

	Ui->BlockWidth = Widest;
	Ui->BlockHeight = ScreenTextHeight(Ui->LevelScale) + 4 * ScreenTextHeight(Ui->TextScale);
}

// Draws the level. A new place each time the screen comes on spreads the wear
// over the panel.
static VOID DrawLevel(CHARGE_UI* Ui, CHARGE_BATTERY* Battery, BOOLEAN NewPlace)
{
	CHAR16 Level[8];
	CHAR16 Current[16];
	UINTN Length = 0;
	UINTN Line;
	UINTN RangeX;
	UINTN RangeY;

	if (NewPlace || !Ui->BlockDrawn)
	{
		if (Ui->BlockDrawn)
		{
			ScreenFill(&Ui->Screen, Ui->BlockX, Ui->BlockY, Ui->BlockWidth, Ui->BlockHeight, &gScreenBlack);
		}

		RangeX = Ui->Screen.Width > Ui->BlockWidth ? Ui->Screen.Width - Ui->BlockWidth : 0;
		RangeY = Ui->Screen.Height > Ui->BlockHeight ? Ui->Screen.Height - Ui->BlockHeight : 0;
		Ui->BlockX = RangeX != 0 ? NextRandom(Ui) % (RangeX + 1) : 0;
		Ui->BlockY = RangeY != 0 ? NextRandom(Ui) % (RangeY + 1) : 0;
	}
	else
	{
		ScreenFill(&Ui->Screen, Ui->BlockX, Ui->BlockY, Ui->BlockWidth, Ui->BlockHeight, &gScreenBlack);
	}

	FormatNumber(Level, &Length, (INT32) Battery->StateOfCharge, FALSE);
	Level[Length++] = L'%';
	Level[Length] = 0;

	Length = 0;
	FormatNumber(Current, &Length, Battery->CurrentIntoBattery, TRUE);
	Current[Length++] = L' ';
	Current[Length++] = L'm';
	Current[Length++] = L'A';
	Current[Length] = 0;

	Line = Ui->BlockY;
	ScreenDrawText(&Ui->Screen, Level, Ui->BlockX, Line, Ui->LevelScale, &mChargeColorLevel);
	Line += ScreenTextHeight(Ui->LevelScale) + ScreenTextHeight(Ui->TextScale) / 2;
	ScreenDrawText(&Ui->Screen, mChargeLabel, Ui->BlockX, Line, Ui->TextScale, &mChargeColorText);
	Line += ScreenTextHeight(Ui->TextScale);
	ScreenDrawText(&Ui->Screen, Current, Ui->BlockX, Line, Ui->TextScale, &mChargeColorText);
	Line += ScreenTextHeight(Ui->TextScale) + ScreenTextHeight(Ui->TextScale) / 2;
	ScreenDrawText(&Ui->Screen, mChargeHint, Ui->BlockX, Line, Ui->TextScale, &mChargeColorText);

	Ui->BlockDrawn = TRUE;
}

static VOID PowerOff(CHARGE_UI* Ui)
{
	SetPanel(Ui, FALSE);
	gRT->ResetSystem(EfiResetShutdown, EFI_SUCCESS, 0, NULL);
}

VOID ChargeModeRun(CHARGE_BATTERY* Battery)
{
	CHARGE_UI Ui;
	SCREEN_INPUT Input;
	EFI_INPUT_KEY Key;
	UINT64 Now = 0;
	UINT64 ScreenOnAt = 0;
	UINT64 LastPoll = 0;
	UINT64 PressStart = 0;
	UINT64 LastPress = 0;
	UINT64 DischargingSince = 0;
	BOOLEAN Pressing = FALSE;
	BOOLEAN Discharging = FALSE;

	if (Battery == NULL || Battery->Battery == NULL) return;

	SetMem(&Ui, sizeof(CHARGE_UI), 0);

	// Nothing to show on, or no buttons to leave with: boot as usual
	if (EFI_ERROR(ScreenOpen(&Ui.Screen))) return;
	ScreenOpenInput(&Input);
	if (Input.Extended == NULL && Input.Simple == NULL) return;

	OpenDisplayPower(&Ui);
	LayoutBlock(&Ui);
	Ui.Seed = Battery->StateOfCharge * 2654435761U + (UINT32) Battery->CurrentIntoBattery;

	// The power press that switched the phone on is not a request
	for (UINTN Index = 0; Index < 32 && ScreenReadKey(&Input, &Key); Index++) { }

	SetPanel(&Ui, TRUE);
	DrawLevel(&Ui, Battery, TRUE);

	for (;;)
	{
		while (ScreenReadKey(&Input, &Key))
		{
			if (Key.ScanCode == SCAN_UP || Key.ScanCode == SCAN_DOWN) goto Leave;

			if (Key.ScanCode == SCAN_SUSPEND)
			{
				if (!Pressing || Now - LastPress > CHARGE_REPEAT_GAP_MS)
				{
					Pressing = TRUE;
					PressStart = Now;
				}

				LastPress = Now;
				if (Now - PressStart >= CHARGE_LONG_PRESS_MS) goto Leave;
			}

			// Any button shows the level
			if (!Ui.ScreenOn)
			{
				SetPanel(&Ui, TRUE);
				DrawLevel(&Ui, Battery, TRUE);
			}

			ScreenOnAt = Now;
		}

		if (Pressing && Now - LastPress > CHARGE_REPEAT_GAP_MS) Pressing = FALSE;

		if (Now - LastPoll >= (Ui.ScreenOn ? CHARGE_POLL_SCREEN_ON_MS : CHARGE_POLL_SCREEN_OFF_MS))
		{
			LastPoll = Now;

			// The battery cannot be followed any more: boot rather than guess
			if (EFI_ERROR(ReadBattery(Battery))) goto Leave;

			if (Battery->CurrentIntoBattery < CHARGE_DISCHARGING_MA)
			{
				if (!Discharging)
				{
					Discharging = TRUE;
					DischargingSince = Now;
				}
				else if (Now - DischargingSince >= CHARGE_UNPLUGGED_MS)
				{
					PowerOff(&Ui);
					// Still here: the firmware did not switch off
					goto Leave;
				}
			}
			else
			{
				Discharging = FALSE;
			}

			if (Ui.ScreenOn) DrawLevel(&Ui, Battery, FALSE);
		}

		if (Ui.ScreenOn && Now - ScreenOnAt >= CHARGE_SCREEN_ON_MS) SetPanel(&Ui, FALSE);

		gBS->Stall(CHARGE_STEP_MS * 1000);
		Now += CHARGE_STEP_MS;
	}

Leave:
	if (!Ui.ScreenOn) SetPanel(&Ui, TRUE);
	ScreenFill(&Ui.Screen, 0, 0, Ui.Screen.Width, Ui.Screen.Height, &gScreenBlack);
	if (gST->ConOut != NULL)
	{
		gST->ConOut->ClearScreen(gST->ConOut);
	}
}
