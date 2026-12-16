<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# macOS on the Doogee T30 Pro

An experiment to run macOS directly on the Doogee T30 Pro, an Android tablet with a MediaTek Helio G99 (MT6789).

> **There is nothing to install.** The tablet starts Apple's kernel and a few of Apple's command-line programs, then restarts into Android. There is no desktop, touch, storage, USB or network. Everything here is for development, has been tried on one tablet only, and can leave a tablet unable to start.

**This is a fork of [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos)**, which runs macOS on the OnePlus Pad 2 Pro. That project did the groundwork this one stands on: the XNU patches for non-Apple hardware, the kernel build and the kernel collection linker. This fork branched off at its v0.10.3. Its own README is kept in [English](docs/oneplus-pad-2-pro/README.en.md) and [Chinese](docs/oneplus-pad-2-pro/README.md). **Never flash its images to a Doogee**, and please do not report Doogee problems to that project.

[Status](#status) · [Milestones](#milestones) · [Known issues](#known-issues) · [How it works](#how-it-works) · [Building](#building) · [Licensing](#licensing)

## Status

As of 16 December 2026, with macOS 27.3 (build 26C5035r) and XNU 12377.121.6:

| What | In the emulator (QEMU) | On the tablet |
| --- | --- | --- |
| XNU starts, with Apple's own kernel extensions | ✅ 16 of 16 starts | ✅ Filmed |
| Mounts an APFS memory disk and restarts cleanly into Android | ✅ 16 of 16 starts | ✅ Filmed, one run |
| Apple's `echo`, `uname`, `ls`, `bash` and `sh` | ✅ 8 of 8 starts | ✅ Filmed, one run |
| Apple's `launchd` starts a test service (restore mode) | ✅ 8 of 8 starts | ✅ Filmed, one run |
| `launchd` finishes its normal start-up, with 19 optional tasks skipped | ✅ 8 of 8 starts | ❌ Not tried: disk image too large |
| `syslogd` and `notifyd` | ✅ 8 of 8 starts | ❌ Not tried |
| `logd`, read back with `log show` | ✅ 8 of 8 starts | ❌ Not tried |
| Desktop, touch, internal storage, USB, network, sound | ❌ | ❌ |

Emulator results are split evenly between an emulated Cortex-A55 and Cortex-A76, the two core types in the Helio G99. Apple's programs run unmodified and code signature checks stay on.

**Not all of this is in the repository yet.** Published so far is what the first three milestones below need: the survey, the first test program, the loader and three kernel patches. You cannot reproduce the later results from this repository today.

## Milestones

| | Milestone | Published here |
| :---: | --- | :---: |
| ✅ | **Survey and access**: identify the hardware, unlock the bootloader, read the partitions for backup ([survey](docs/doogee-t30-pro/SURVEY.md)) | Yes |
| ✅ | **First code**: our own test program starts from `boot_a` and draws on the screen | Yes |
| ✅ | **First XNU start**: Apple's kernel, built without pointer authentication, starts on the tablet ([build](docs/doogee-t30-pro/BUILD.md)) | Yes |
| ✅ | **Kernel extensions**: Apple's extensions, rewritten for these cores, start and pass `corecrypto`'s self-tests | Not yet |
| ✅ | **Root disk**: APFS memory disk, and a timed restart into Android | Not yet |
| ✅ | **Apple's programs**: command-line tools with the shared cache, on the tablet | Not yet |
| ✅ | **`launchd`**: starts services, on the tablet in restore mode and in the emulator in normal mode | Not yet |
| ✅ | **First services**: `syslogd`, `notifyd` and `logd`, in the emulator | Not yet |
| 🟡 | **Full start-up**: the programs of the 19 start-up tasks that are still skipped. **This is next** | |
| ⬜ | **All eight cores**: one core is used today | |
| ⬜ | **Internal storage**: a UFS driver, needed before the larger system can start on the tablet at all | |
| ⬜ | **USB and touch** | |
| ⬜ | **Desktop** with software rendering | |
| ⬜ | **Remaining hardware**: graphics acceleration, display control, Wi-Fi, Bluetooth, sound, battery and sleep | |

There are no dates: this is a spare-time experiment and any of the open steps may turn out not to work.

## Known issues

**Blocking**

- **The system no longer fits the boot partition.** The boot partition holds 64 MB. The emulator's disk image is 236 MB with `syslogd` and 646 MB with `logd`. Without a storage driver the tablet can only start what fits in the boot image.
- **One core only.** The device tree describes a single core. Background work in XNU is meant for efficiency cores, so with none present it never ran and programs hung. This is fixed in our kernel, but real multi-core start-up is untested.
- **The emulator is not the tablet.** QEMU has none of the MediaTek hardware. The newest results say nothing about how the tablet behaves.

**Open faults**

- **Restart loop.** After one test the tablet restarted every 25 seconds for about 13 minutes with a dark screen, then recovered by itself. The loop has not come back since restarts go through the MediaTek watchdog, but that is only a few runs.
- **Early log messages can be unreadable.** If a short program logs while `logd_helper` is still starting, `log show` prints `<compose failure [UUID]>` until that program logs again. The cause is not known.
- **`log stats` prints `(null)`** in place of its numbers. Not investigated.
- **Slow cryptography.** `corecrypto` checks its own code, so its missing instructions are emulated one at a time. Its self-test takes about 13 seconds in the emulator.
- **No crash log from the tablet.** The bootloader does not save one, so results are read from video of the screen.

**By design, for now**

- **Less protection than on a Mac.** These cores have no pointer authentication, and the instructions for it are removed or ignored. Do not use this for anything that needs to be secure.
- **`libignition`, an early start-up step, is switched off**, because the test disk does not have the volumes it expects.
- **Graphics will need new work.** The Mali-G57 cannot use the OnePlus port's Adreno driver. Mesa's PanVK is the candidate and has not been tried.

## How it works

- **Kernel.** XNU is built from Apple's source for ARMv8.2 without pointer authentication, with the OnePlus project's patches and a few more.
- **Kernel extensions.** Apple's binaries are rewritten one instruction for one on the developer's own computer, following [ProjectMalum](https://github.com/Cam396/ProjectMalum), which targets the Cortex-A76 in the Raspberry Pi 5.
- **Programs.** Apple's programs stay as they are. The kernel replaces or emulates pointer authentication instructions as it reaches them, using the OnePlus project's `arm64e-compat`.
- **Start-up.** A small loader takes the place of the Linux kernel in the tablet's own boot image. Android stays in the other slot.
- **What does not carry over.** The Snapdragon drivers in this repository are for the OnePlus. Storage, USB, power, display, touch, Wi-Fi and sound need MediaTek drivers.

## Building

[BUILD.md](docs/doogee-t30-pro/BUILD.md) builds the first published kernel and runs it in QEMU. It stops in a panic early in start-up; that is expected for that version. The Doogee files are in [`tools/doogee-t30-pro/`](tools/doogee-t30-pro/) and [`docs/doogee-t30-pro/`](docs/doogee-t30-pro/). The rest of the repository comes from the OnePlus project.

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
| Mesa and Turnip patches | [MIT](LICENSES/MIT.txt) |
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
- [HelioDarwin](https://github.com/squeeeezy/HelioDarwin) and the mainline Linux work on MT6789, as references for MediaTek hardware
