<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# macOS on the Doogee T30 Pro

An experiment to run macOS directly on the Doogee T30 Pro, an Android tablet with a MediaTek Helio G99 (MT6789).

> **There is nothing to install, and nothing here is for daily use.** The tablet starts Apple's kernel and macOS's full system from its own storage, with all eight CPUs and a live log over USB, as far as the login window's process. There is no desktop yet (it needs the GPU), and no network or sound. Running it **replaces Android** in the tablet's data partition. Everything has been tried on one tablet only, and a wrong step can leave a tablet unable to start.

**This is a fork of [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos)**, which runs macOS on the OnePlus Pad 2 Pro. That project did the groundwork this one stands on: the XNU patches for non-Apple hardware, the kernel build and the kernel collection linker. This fork branched off at its v0.10.3. Its own README is kept in [English](docs/oneplus-pad-2-pro/README.en.md) and [Chinese](docs/oneplus-pad-2-pro/README.md). **Never flash its images to a Doogee**, and please do not report Doogee problems to that project.

[Status](#status) · [Milestones](#milestones) · [Known issues](#known-issues) · [How it works](#how-it-works) · [Building](#building) · [Licensing](#licensing)

## Status

As of 20 December 2026, with macOS 27.3 (build 26C5035r) and XNU 12377.121.6:

| What | In the emulator (QEMU) | On the tablet |
| --- | --- | --- |
| XNU with Apple's own kernel extensions | ✅ | ✅ |
| All eight CPUs (six Cortex-A55, two Cortex-A76) | ✅ 8 CPUs | ✅ |
| All 8 GiB of RAM | ✅ | ✅ `hw.memsize` 8196390912; memory test: 6656 MiB, 10 passes, no errors |
| Starts from the tablet's own storage (our UFS driver, reading and writing) | ✅ | ✅ 228 GiB APFS disk in `userdata` |
| `launchd` in normal mode, 13 of 19 optional start-up tasks | ✅ 8 of 8 starts | ✅ |
| `syslogd`, `notifyd`, `logd`, `configd`, `opendirectoryd`, `taskgated` | ✅ 8 of 8 starts each | ✅ Their tests pass |
| Live kernel log and a root command line over USB | ✅ | ✅ |
| Restart into the bootloader's fastboot from macOS | ✅ | ✅ |
| Storage driver uses the interrupt instead of polling | ✅ | ✅ One-hour write test clean |
| Storage flushed at shutdown | ✅ | ✅ |
| Storage chip powered down after that flush | ✅ | ✅ |
| Storage recovers from a failed command (tested with injected faults) | ✅ | ✅ |
| A panic's text is saved and printed at the next start | ✅ | ✅ |
| Touch screen: our I2C driver, read by interrupt, up to 10 fingers, as a macOS touch-screen input device | Input device only, with made-up touches | ✅ Apple's event driver accepts every report; no program receives touches yet |
| macOS's full system volume (Apple's 27.3 system, Preboot and Data volumes) from `userdata`, with `loginwindow` and `WindowServer` started | ✅ | ✅ No panic; no command line on this disk yet |
| Display: the bootloader's framebuffer as a macOS display (the OnePlus project's `NativeGopDisplay`) | ✅ | ✅ `WindowServer` draws on it (about 15 frames a second), with upstream's frame-presented notifications; the kernel's start-up trace stops at its first frame |
| GPU (Mali-G57 MC2): powered on, reset, interrupts, MMU, and a kernel driver that runs jobs for programs | ❌ No GPU in QEMU | ✅ Kernel driver `T30Mali` (address spaces, buffers, job submission, fences, fault recovery): 7 of 7 self-tests. Metal: an `AGXAccelerator` service and the plugin `T30MaliMetal` (upstream's Metal-to-Vulkan translator over PanVK, `userland/t30metal`), opened by `WindowServer`; the PanVK build is not in this branch yet |
| A built-in network interface `en0` (no hardware behind it yet), which `WindowServer` waits for | ✅ | Not tried |
| Battery and charger (MT6375): readings, input and charge current from what the USB-C port offers, charge LED, a battery for macOS | Made-up readings | ✅ Charges from a 1.5 A port (about 500 mA into the battery with the GPU on); LED red while charging, green when full; charge level from the fuel gauge; charges to 4.4 V and stops as Android does |
| Desktop | ❌ | Partly: `WindowServer` runs on the GPU and shows the pointer; the setup assistant hangs waiting for Bluetooth, so the next step skips it with a local account |
| Network, sound, sleep | ❌ | ❌ |

Emulator results are split between an emulated Cortex-A55 and Cortex-A76, the two core types in the Helio G99. Apple's programs run unmodified and code signature checks stay on. Most tablet results come from one or two starts.

**All the code behind these results is now in the repository**, under [`tools/doogee-t30-pro/`](tools/doogee-t30-pro/). It is the code as it runs here, not yet a build kit: see [Building](#building).

## Milestones

| | Milestone | Published here |
| :---: | --- | :---: |
| ✅ | **Survey and access**: identify the hardware, unlock the bootloader, read the partitions for backup ([survey](docs/doogee-t30-pro/SURVEY.md)) | Yes |
| ✅ | **First code**: our own test program starts from `boot_a` and draws on the screen | Yes |
| ✅ | **First XNU start**: Apple's kernel, built without pointer authentication, starts on the tablet ([build](docs/doogee-t30-pro/BUILD.md)) | Yes |
| ✅ | **Kernel extensions**: Apple's extensions, rewritten for these cores, start and pass `corecrypto`'s self-tests | Yes |
| ✅ | **Root disk**: APFS memory disk, and a clean restart | Yes |
| ✅ | **Apple's programs**: command-line tools with the shared cache | Yes |
| ✅ | **`launchd`** in normal mode, with most start-up tasks | Yes |
| ✅ | **First services**: `syslogd`, `notifyd`, `logd`, `configd`, `opendirectoryd`, `taskgated` | Yes |
| ✅ | **All eight cores**, after removing a race in the kernel's instruction rewriting | Yes |
| ✅ | **Internal storage**: a UFS driver; macOS starts from `userdata` and is the tablet's default start | Yes |
| ✅ | **USB**: a live log and a root command line, as USB serial ports | Yes |
| ✅ | **Storage safety**: flush at shutdown and at a panic, power-down of the chip, recovery from storage errors, the storage interrupt | Yes |
| ✅ | **All 8 GiB of RAM**: the loader hands macOS the memory below the kernel's range as well | Yes |
| ✅ | **Touch screen**: a driver for the FocalTech controller on the MediaTek I2C bus, with its interrupt, as a macOS multi-touch input device | Yes |
| ⬜ | **USB keyboard**, and touches reaching programs | |
| ✅ | **Full system**: Apple's complete macOS system volume in `userdata`, starting its services as far as `loginwindow` | Yes |
| ⬜ | **Desktop on the GPU**: a Mali-G57 driver and Metal on top of Vulkan, as the OnePlus project does for its Adreno | |
| ⬜ | **Remaining hardware**: display control, Wi-Fi, Bluetooth, sound, the battery's fuel gauge and sleep | |

There are no dates: this is a spare-time experiment and any of the open steps may turn out not to work.

## Known issues

**Read this before trying anything**

- **Android is replaced.** macOS takes the whole `userdata` partition and slot a becomes the default start; slot b is made unbootable, because Android would format `userdata` and erase macOS. Getting Android back needs fastboot and your own backup of the tablet's partitions (`tools/flash/android-restore.sh`). The way into fastboot without a working system: from off, hold Volume Up and power, choose "Fastboot Mode" with Volume Up, confirm with Volume Down.
- **The command line over USB has no password.** Anyone with a cable is root.
- **One tablet.** Nothing has been tried on a second T30 Pro or on other firmware.

**Open faults**

- **Storage errors are repaired, but a repair may lose recent writes.** After a fatal error the driver restarts the controller and the chip (about 0.1 s on the tablet) and repeats the commands that were running. Writes that the chip still held in its own cache may be lost in that reset; the log says how many. After 8 repairs in one start the disk is given up. Real errors have not been seen yet: the tests inject them.
- **At a panic the driver asks the chip to flush its cache.** In QEMU, after a forced panic during writes, the disk checks clean and the next start passes every test, also with everything after the last flush thrown away. On the tablet a forced panic during writes came back after about 2 minutes with every test passing; files synced before the panic were all there, files still being written were gone (APFS went back to its last checkpoint). On the tablet the flush took about 1.6 ms. A watchdog restart without a panic does not flush.
- **Restart loop.** After a watchdog restart the tablet can restart every 25 seconds for about 13 minutes with a dark screen, then recover by itself. Orderly restarts go through PSCI and have not done this.
- **A panic's text is saved once.** The driver writes the last 60 KiB of the console to the saved log at the panic, and the next start prints it to the live log. On the tablet only the first save happens before the watchdog restart, so the text may end before the backtrace.
- **The memory test covers most, not all, of the RAM.** `t30-memtest` ([`rootdisk/tests/`](tools/doogee-t30-pro/rootdisk/tests/)) wires all free memory but about 540 MiB and checks it with eight patterns: 6656 MiB, 10 passes, no errors on the tablet. The memory already in use when it starts is not tested, and a fault would be reported by virtual address only.
- **Touches do not reach programs yet.** The kernel passes them to Apple's event driver, but on macOS the window server receives them, and there is none. A program can open the device only with a plug-in (`IOHIDLib.plugin`) that is not on the disk yet; `t30-hidwatch` in [`rootdisk/tests/`](tools/doogee-t30-pro/rootdisk/tests/) waits for that
- **No desktop: `WindowServer` quits every 40 seconds.** It finds the display, then waits 30 seconds for a Metal device and stops ("No suitable Metal devices present"); `launchd` starts it again. A Metal device needs a GPU driver, which does not exist yet. There is no software fallback when there is no Metal device at all.
- **`en0` is a placeholder.** It has no hardware behind it and never has a link. It exists because macOS's time-sync service (and `WindowServer` behind it) waits for a built-in network interface. Its address is a locally administered one, the same on every tablet.
- **The full system has no command line yet.** The USB root shell lives on the earlier, smaller disk; on the full system only the live log works.
- **`mobileactivationd` is refused and retried every 10 seconds.** It needs Apple's activation identity, which only Apple hardware has. The kernel refuses to start it, as in the OnePlus project.
- **The hardware UUID is a placeholder**, the same for every tablet.
- **Early log messages can be unreadable.** If a short program logs while `logd_helper` is still starting, `log show` prints `<compose failure [UUID]>` until that program logs again. The cause is not known.
- **Slow cryptography.** `corecrypto` checks its own code, so its missing instructions are emulated one at a time. Its self-test takes about 13 seconds in the emulator.

**By design**

- **Less protection than on a Mac.** These cores have no pointer authentication, and the instructions for it are removed or ignored. Do not use this for anything that needs to be secure.
- **FairPlay cannot work.** It needs keys that exist only inside Apple's chips. Its daemon and kernel extension load and do nothing useful.
- **Graphics need new work.** The Mali-G57 cannot use the OnePlus port's Adreno driver. The GPU is powered on, takes interrupts and runs jobs through its own MMU. `drivers/T30Mali.cpp` is a panfrost-style kernel driver (per-process address spaces, buffer objects, job chains with fences, timeouts and GPU reset; user-client interface in `T30MaliABI.h`); Mesa's PanVK for this GPU generation (Valhall v9, not yet in Mesa's PanVK) is still to do.

## How it works

- **Kernel.** XNU is built from Apple's source for ARMv8.2 without pointer authentication, with the OnePlus project's patches as of its 0.10.3 and 29 more ([`kernel/patches`](tools/doogee-t30-pro/kernel/patches/)): 25 of our own and 4 taken from its 0.13.0 (the CPU's AES, PMULL, SHA1, SHA256 and SSBS features reported to programs, Inner Shareable memory, newer memory statistics).
- **Kernel extensions.** Apple's binaries are rewritten one instruction for one on the developer's own computer, following [ProjectMalum](https://github.com/Cam396/ProjectMalum). SHA-3 instructions, which have no single replacement, are moved into small stubs ([`collection/`](tools/doogee-t30-pro/collection/)).
- **Programs.** Apple's programs stay as they are. The kernel replaces or emulates pointer authentication and SHA-3 instructions as it reaches them, using the OnePlus project's `arm64e-compat`. Only the pages of the shared cache that the tested programs use are on the disk ([`userland/`](tools/doogee-t30-pro/userland/)).
- **Our drivers** ([`drivers/`](tools/doogee-t30-pro/drivers/)): `T30Ufs` for the storage, written from the UFS standards and the tablet's own Linux module; `T30Usb` for the USB serial ports; `T30RamDisk` for a memory disk; `T30Touch` for the touch screen; `T30Gpu` for the GPU's power; `T30Mali` for the GPU's jobs; `T30Battery` for the charger, battery and charge LED; `T30Net` for the placeholder `en0`. From the OnePlus project: `NativeGopDisplay` (display, kept in [`drivers/gop/`](tools/doogee-t30-pro/drivers/gop/)) and its software AES service.
- **Start-up.** A small loader takes the place of the Linux kernel in the tablet's own boot image, in `boot_a`. The system disk is in `userdata` ([`rootdisk/`](tools/doogee-t30-pro/rootdisk/)).
- **What does not carry over.** The Snapdragon drivers in this repository are for the OnePlus. Power, display, Wi-Fi and sound need MediaTek drivers; touch has one ([`drivers/T30Touch.cpp`](tools/doogee-t30-pro/drivers/T30Touch.cpp)).

## Building

[BUILD.md](docs/doogee-t30-pro/BUILD.md) builds the first published kernel and runs it in QEMU. The later code is published as it runs on the developer's machines and is **not yet a build kit**: the scripts expect an x86_64 Linux build host with Docker and this repository's OnePlus build tree, a Mac for Apple's disk tools, and Apple's files that you obtain yourself. The tablet scripts in [`tools/flash/`](tools/doogee-t30-pro/tools/flash/) expect your own partition backup (`BACKUP=`). Read each script before running it.

Unlocking the bootloader erases the tablet, and a wrong write can make it unusable. Keep a verified backup of every partition before writing anything.

## Licensing

This section is a summary, not legal advice. The SPDX identifier in each file decides, the full texts are in [LICENSES/](LICENSES/), and third-party sources are listed in [NOTICE](NOTICE).

**Source code**

| Part | Licence |
| --- | --- |
| Original code of the OnePlus project, © 2026 yzddmr6 and contributors, and the Doogee code added here | [BSD-2-Clause-Patent](LICENSE) |
| Changes to XNU | [APSL-2.0](LICENSES/APSL-2.0.txt) |
| Code taken from Linux and VoodooInput (OnePlus drivers and tools) | [GPL-2.0-only](LICENSES/GPL-2.0-only.txt) |
| Some of the tools that make APFS disk images | [GPL-2.0-or-later](LICENSES/GPL-2.0-or-later.txt) |
| Mesa and Turnip patches; for the Doogee, part of `collection/armv82.py` (from ProjectMalum) and one CPU driver patch from Droid-VM | [MIT](LICENSES/MIT.txt) |
| Smaller third-party parts (network headers, a font and others) | APSL-1.1, OFL-1.1, MIT and BSD, see [NOTICE](NOTICE) |
| Photographs in `docs/images`, from the OnePlus project | [CC-BY-4.0](LICENSES/CC-BY-4.0.txt) |
| OnePlus and Qualcomm firmware in `firmware/vendor/` | Belongs to its owners. The OnePlus entry records origin only and **grants no rights**. Not used for the Doogee |

If you reuse this code, keep the copyright notices and licence texts. The APSL also requires you to publish the source of changes to XNU that you distribute.

**Share source, not builds.** A finished kernel collection, boot image or disk image contains Apple's files, and a Doogee boot image also contains parts of the tablet's own firmware. The OnePlus build also links GPL-2.0-only code with APSL code and Apple's binaries. Nobody here can license such a combination to you, so build it yourself and do not pass it on.

**Apple's software is not included, and its licence is a real limit.** You obtain macOS from Apple yourself. Apple's macOS licence grants its use on Apple-branded computers, and this tablet is not one. Rewriting Apple's kernel extensions may also conflict with its terms. An open-source licence on this repository does not change that. Read Apple's [licence](https://www.apple.com/legal/sla/) and the law where you live, and decide for yourself.

**No affiliation.** This project is not connected with or endorsed by Apple, Doogee, MediaTek, OnePlus, Qualcomm or the original project's authors. macOS is a trademark of Apple Inc.; other names belong to their owners.

**No warranty.** Everything is provided as is. You alone carry the risk of data loss, a damaged tablet or a lost warranty.

## Credits

- [yzddmr6 and contributors](https://github.com/yzddmr6/onepluspad-2pro-macos), for the OnePlus Pad 2 Pro project this is built on, and through it UniXNU, Leo Zhang's UniXNU-xiaomipad8pro, Droid-VM, Mesa and the others in [NOTICE](NOTICE)
- [ProjectMalum](https://github.com/Cam396/ProjectMalum) by cam396 (MIT), for the method and most of the instruction table used to rewrite kernel extensions
- [HelioDarwin](https://github.com/squeeeezy/HelioDarwin) and the mainline Linux work on MT6789, as references for MediaTek hardware; HelioDarwin's storage driver showed what to copy and what to avoid (no code was taken from it)
- [Droid-VM](https://github.com/Droid-VM/macOS-DroidVM), for the fix that lets the other CPUs start
