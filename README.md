Boot Shim (UEFI Variant)
=======================================

Boot Shim is a small ARM32 Windows Boot Manager Application that intended to 
chain-load ARM64 UEFI [hacked Lumias](http://wpinternals.net), and particularly Lumia 950/950 XL.
It can also start an ARM32 LK (Little Kernel) build instead.

It is based on [UEFI-Simple](https://github.com/pbatard/uefi-simple). 
IDE-debugging is not supported.

This is the `unified` branch: upstream `msm8994-pcie` plus the useful parts of
its forks, pull requests and issues. See [Credits](#credits).

## For final-users

You can download latest upstream BootShim for UEFI chainload by clicking the Azure Pipelines button below.

[![Build Status](https://dev.azure.com/LumiaWoA/Boot%20Shim/_apis/build/status/UEFI%20PreLoader%20Build?branchName=msm8994-pcie)](https://dev.azure.com/LumiaWoA/Boot%20Shim/_build/latest?definitionId=3&branchName=msm8994-pcie)

Builds of this branch are produced by the GitHub Actions workflow in `.github/workflows/build.yml`. They are not signed.

## Payloads

Boot Shim looks in the root of every volume the firmware can read, for these files, in this order:

| File | Kind | What happens |
|---|---|---|
| `UEFI.elf` | ELF64, AArch64 | PCIe is initialized, the PreLoader environment is written, and the processor is switched to AArch64 |
| `emmc_appsboot.mbn` | ELF32, ARM | Started directly in ARM32 |
| `lk_s.elf` | ELF32, ARM | Started directly in ARM32 |

The ELF class of the file decides how it is started, not its name.

## Boot menu

When more than one of these files is found, Boot Shim shows a menu sized for the
screen, with one entry per file, then:

* **Mass storage** when the firmware has a USB function controller (see below)
* **Developer Menu** when it is set up (see below)
* **Restart** and **Shut down**
* **Factory reset** when the phone has Windows 10 Mobile's boot configuration (see below)

On phones:

* **Volume up / down** moves the highlight.
* **Any other button** (power, camera) starts the highlighted entry.
* Without input, the highlighted entry starts after 5 seconds. Moving starts the
  countdown over.

With a single file, nothing is shown and it starts straight away, as before. Without
a usable display, the first file starts.

**Restart** reboots the phone. There is no plain "back to the Windows Boot Manager"
entry: with Boot Shim as its default and no timeout, it would start Boot Shim again
straight away.

### Developer Menu

The phone's Developer Menu (`developermenu.efi`: mass storage, factory reset, UEFI
variables, battery drain) is a Windows boot application that only the Windows Boot
Manager can start. Boot Shim's
**Developer Menu** entry therefore returns to the boot manager and asks it to start
the entries in the `recoverysequence` of Boot Shim's own BCD entry. Point that at the
boot manager's Developer Menu entry, and keep the boot manager from starting it on
its own after a failure:

```
bcdedit /store BCD /set {id} recoverysequence {developer-menu-id}
bcdedit /store BCD /set {id} recoveryenabled no
```

The entry only appears when `recoverysequence` is set. The boot manager starts the
sequence when asked this way whatever `recoveryenabled` says; this was read from the
ARM32 boot managers of Windows 10 Mobile 10.0.10573 and 10.0.15054.

The Windows Boot Manager's own menu cannot be made larger: it draws a fixed 80x25
text grid with at most 30 pixel high characters, which is about a millimetre per line
on the 1440x2560 screen of a Lumia 950 or 950 XL.

For the same reason Boot Shim does not write its messages (loading the payload,
errors) to the firmware's text console. It draws them with the menu's font, as big
as the line under each menu entry (2x on those phones), and falls back to the
console only when there is no usable display.

The payload has to be an executable ELF whose `LOAD` segment starts at the entry point
and has the same physical and virtual address. That segment must lie below 4GB.

## Charge-only mode

When plugging in the charger switched the phone on, Boot Shim shows the battery level
instead of booting:

* The level is shown large and dim, and moves to a new spot every time it appears,
  so the OLED panel does not wear in one place.
* The screen turns off after 10 seconds. **Any button** shows the level again.
* **Volume up or down**, or **holding power** for 2 seconds, goes on with the boot
  (the menu or the payload, as usual).
* **Unplugging the charger** switches the phone off, once the battery has been
  running it for 10 seconds.

On the Lumia 950 and 950 XL, Boot Shim asks the PMIC why the phone was switched on,
the way Qualcomm's LK bootloader does before its charging screen. Switched on with the
power button, or restarted, while on a charger or a PC, the phone boots as usual. On
other phones the firmware cannot tell Boot Shim why the phone was switched on, so any
start while the battery is charging shows the level; press a volume button to go on.
A full battery draws almost no current and does not count as charging.
`custom:26133704 off` turns the mode off.

It uses the battery charging and display power interfaces of Windows 10 Mobile's
firmware, the ones the phone's own boot applications use. Boot Shim only calls them
after checking against the firmware's memory map that they point into firmware code;
otherwise it boots as usual. While the protocol is there, one line about the battery
is printed during boot.

## Mass storage

**Mass storage** shows the phone's whole internal storage (the eMMC, every partition)
to a PC over USB, like the Developer Menu's USB Mass Storage Mode. It follows
Microsoft's implementation in `developermenu.efi` 10.0.15063: the same USB identity
(VID 045E, PID 9006, one bulk-only SCSI interface) and the same use of the firmware's
USB function protocol, so a PC that knows the Developer Menu's mass storage knows this
one.

* The screen says whether a PC is connected, and shows the storage size, how much the
  PC read and wrote, and the battery level. It is dim, turns off after 10 seconds and
  comes back, in a new spot, on a button press or when the connection changes.
* **Holding power** for 2 seconds restarts the phone. Eject the disk on the PC first.
* **Ejecting the disk** on the PC ("Safely remove") restarts the phone after a 3 second
  countdown. Any button calls it off, and so does the PC using the disk again. Pulling
  the cable out without ejecting does not restart it.
* As with Microsoft's, leaving always restarts: the firmware only sees what the PC
  changed after that.

The disk is the one the volume Boot Shim was started from is a partition of; Microsoft's
takes the first disk the firmware lists, which is only a fallback here. The PC can write
to it too, as with the Developer Menu's, so the same care applies: a wrong write to the
partitions the phone starts from can leave it unable to boot. Setting
`MASS_STORAGE_WRITABLE` in `src/MassStorage.c` to 0 offers the disk read-only (the PC
then sees it write protected).

To go straight to mass storage at the next start, without the menu, put a file named
`\EFI\boot\BootShim.ums` on the EFIESP (its content doesn't matter). Boot Shim removes
it first, so it works once, and if it can't remove it, it doesn't start mass storage.
From the phone's Windows, for example:

```
mountvol X: /s
echo.> X:\EFI\boot\BootShim.ums
mountvol X: /d
shutdown /r /t 0
```

With the restart on eject, a PC can copy files to the phone and have it start them,
without anyone touching it.

The entry only shows when the firmware has the USB function protocol
(`EFI_USBFN_IO_PROTOCOL`, revision 1.1 or later) and its functions point into firmware
code.

## Factory reset

**Factory reset** starts Windows 10 Mobile's own factory reset, the way the Developer
Menu's **Reset Phone** and `resetphone.efi` start it:

1. It asks for their button sequence: volume up, volume down, power, volume down, with
   30 seconds for each. Waiting longer cancels, and so does a wrong button once
   volume up was pressed; as with theirs, other buttons before it do nothing.
2. It sets the boot scenario in the Windows Boot Manager's BCD store to 2: element
   `0x25000aaa` of `{globalsettings}`, bits 0 to 10 to 2 and bits 11 to 21 to 1, as
   their `BfSetScenario(2, 1)` does. Only those 8 bytes of the store file change, in
   place.
3. It restarts. Windows 10 Mobile's Mobile Startup App (`mobilestartup.efi`, in the
   boot manager's boot sequence) picks the scenario up at the next start and goes on
   with the reset.

It needs Windows 10 Mobile's boot files on the phone to get anywhere. The entry only
shows when the store has the element. Nothing is changed when another scenario is
already pending, or when the store's logs hold changes that are not in the file yet.
`custom:26000206 off` hides the entry; Microsoft's apps read the same option from their
own entries.

## Boot options

These options are read from the BCD entry of Boot Shim. They are all optional. The
first three are passed on to the UEFI when `UEFI.elf` is started.

| BCD element | Type | Default | Meaning |
|---|---|---|---|
| `custom:25133701` | integer | `0` | Boot mode: `0` PSCI, `1` MPPark, `2` MPPark EL2 |
| `custom:26133701` | boolean | `on` | Enable SD card boot |
| `custom:26133702` | boolean | `off` | Use the quad core configuration (for MPPark EL2) |
| `custom:26133703` | boolean | not set | Boot menu: `on` always shows it, `off` never does. When not set, it shows when there is more than one file |
| `custom:25133702` | integer | `5` | Seconds before the menu starts the highlighted entry; `0` waits for a button |
| `custom:26133704` | boolean | `on` | Charge-only mode: `off` never shows the battery level, even while charging |
| `custom:26000206` | boolean | `on` | Factory reset: `off` leaves the entry out of the menu |

For example, with the BCD store of the device mounted and `{id}` being the entry of Boot Shim:

```
bcdedit /store BCD /set {id} custom:25133701 1
bcdedit /store BCD /set {id} custom:26133701 on
bcdedit /store BCD /set {id} custom:26133703 on
```

## Prerequisites

* [Visual Studio 2022](https://www.visualstudio.com/vs/community/) with ARM support
* Windows SDK 10.0.22621, the last one that supports ARM32
* Git

## Sub-Module initialization

For convenience, the project relies on the gnu-efi library, so you need to initialize the git
submodule either through git commandline with:
```
git submodule init
git submodule update
```
Or, if using a UI client (such as TortoiseGit) by selecting _Submodule Update_ in the context menu.

## Compilation and testing

Only Visual Studio is supported in this branch. Do not use `Release` mode, it won't work.

```
msbuild "Boot Shim.sln" /p:Configuration=Debug /p:Platform=ARM
```

The result is `build\BootShim\ARM\Debug\BootShim.efi`.

The binary is not signed unless you ask for it. To sign it with a certificate from the
computer certificate store, pass its SHA-1 thumbprint:

```
msbuild "Boot Shim.sln" /p:Configuration=Debug /p:Platform=ARM /p:BootShimSignCertSha1=<thumbprint>
```

Upstream uses a well-known certificate from Windows Kits. You can use yours.

## Visual Studio 2022 and ARM support

Please be mindful that, to enable ARM compilation support in Visual Studio
2022, you __MUST__ go to the _Individual components_ screen in the setup application
and select _MSVC v143 - VS 2022 C++ ARM build tools_ there, as it does __NOT__ appear in
the default _Workloads_ screen. Visual Studio 2022 is the last version that offers it.

## Credits

* [imbushuo](https://github.com/imbushuo/boot-shim): Boot Shim itself
* [gus33000](https://github.com/gus33000): boot options for newer UEFI releases
* [Spleen](https://github.com/fcambus/spleen) by Frederic Cambus: the boot menu's font
  (BSD 2-Clause, see `include/Font16x32.h`)
* [Mainline4Lumia](https://github.com/Mainline4Lumia/boot-shim) and
  [sonic011gamer](https://github.com/sonic011gamer/boot-shim): ARM32 LK loading, which this branch
  offers next to the AArch64 path instead of replacing it
