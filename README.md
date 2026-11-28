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

A file found under an earlier name wins, whichever volume it is on. The ELF class
of the file decides how it is started, not its name.

The payload has to be an executable ELF whose `LOAD` segment starts at the entry point
and has the same physical and virtual address. That segment must lie below 4GB.

## Boot options

When `UEFI.elf` is started, these options are read from the BCD entry of Boot Shim
and passed on to the UEFI. They are optional.

| BCD element | Type | Default | Meaning |
|---|---|---|---|
| `custom:25133701` | integer | `0` | Boot mode: `0` PSCI, `1` MPPark, `2` MPPark EL2 |
| `custom:26133701` | boolean | `on` | Enable SD card boot |
| `custom:26133702` | boolean | `off` | Use the quad core configuration (for MPPark EL2) |

For example, with the BCD store of the device mounted and `{id}` being the entry of Boot Shim:

```
bcdedit /store BCD /set {id} custom:25133701 1
bcdedit /store BCD /set {id} custom:26133701 on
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
* [Mainline4Lumia](https://github.com/Mainline4Lumia/boot-shim) and
  [sonic011gamer](https://github.com/sonic011gamer/boot-shim): ARM32 LK loading, which this branch
  offers next to the AArch64 path instead of replacing it
