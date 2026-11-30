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
screen, with one entry per file, a **Developer Menu** entry when it is set up (see
below), and a **Restart** entry. On phones:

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

The phone's Developer Menu (`developermenu.efi`: mass storage, flashing, reset) is a
Windows boot application that only the Windows Boot Manager can start. Boot Shim's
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
