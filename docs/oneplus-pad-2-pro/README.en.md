<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
> This is the README of the original project, [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos), at v0.13.0. It applies to the OnePlus Pad 2 Pro only, not to the Doogee T30 Pro. For this fork see the [front page](../../README.md).

<div align="center">

# Native macOS on the OnePlus Pad 2 Pro

The OnePlus Pad 2 Pro runs macOS 27.3 directly: the XNU kernel drives the hardware itself, with no virtual machine; the touchscreen, the stylus, the magnetic keyboard and its trackpad all work.

[![release](https://img.shields.io/github/v/release/yzddmr6/onepluspad-2pro-macos?include_prereleases&label=release&color=orange)](https://github.com/yzddmr6/onepluspad-2pro-macos/releases) ![macOS](https://img.shields.io/badge/macOS-27.3-lightgrey) [![license](https://img.shields.io/badge/license-BSD--2--Clause--Patent-blue)](../../LICENSES/)

[Status](#status) · [Install](#install) · [FAQ](#faq) · [How it works](#how-it-works) · [Sponsor](#sponsor) · [中文](README.md)

</div>

> **Preview release**: some features are still in development. A fresh installation erases all data on the tablet; back it up first and read the [disclaimer](#disclaimer) at the end.

Supports the OnePlus Pad 2 Pro (OPD2413) with 12 GB or 16 GB of RAM and 256 GB or 512 GB of storage. macOS can share the tablet with stock Android and Ubuntu; choose a system in the menu at power-on, or switch from a running system with `boot-switch`. All project code is open source; a source build pins every external dependency by version and SHA-256.

Technical background (in Chinese): [安卓平板移植 macOS：你的下一台 Mac，何必是 Mac？](https://mp.weixin.qq.com/s/4pZE2k48yLtNTpnrZCMwJA). Demonstrations and progress updates are posted on Xiaohongshu as [yzddmr6](https://xhslink.cn/o/7ioJZ8wAado).

## Status

✅ Supported　🟡 Partial　❌ Not yet supported

| Status | Feature | Notes |
| :---: | --- | --- |
| ✅ | System | macOS 27.3 (26C62), boots straight to the desktop; runs arm64 apps, including ad-hoc signed ones |
| ✅ | Performance | All eight CPU cores enabled; about 14.8 GiB usable on 16 GB models |
| ✅ | Storage | Installed on the internal storage; data persists across restarts |
| ✅ | Display and graphics | Adreno 830 hardware acceleration, 120 Hz, hardware cursor and [five HiDPI scales](../hidpi.en.md) |
| ✅ | Brightness and rotation | Brightness control, native automatic brightness and automatic rotation in all four orientations, with touch input following; orientation lock in the menu bar menu |
| ✅ | Touchscreen | Native multi-touch: direct finger input, momentum scrolling, pinch zoom and multi-finger gestures; the on-screen keyboard appears when the keyboard cover is detached and no external keyboard is connected, and hides when it is reattached, also at the lock screen and login window |
| ✅ | Stylus | Writing, pressure and tilt; charges while attached to the tablet |
| ✅ | Keyboard cover | Mac key layout (Command on both sides of the space bar, Option outside them, the magnifier key as fn), media keys, Caps Lock indicator and trackpad |
| ✅ | Trackpad | The keyboard cover's trackpad works as a native trackpad: tap, drag, secondary click, momentum scrolling and zoom; three- or four-finger swipes between desktops and into Mission Control; adjustable under Trackpad in System Settings |
| ✅ | Wi‑Fi | Open, WPA2, WPA3 and enterprise (802.1X) networks on 5 GHz through the system Wi‑Fi menu |
| ✅ | Audio | Playback on six speakers; recording from the two built-in microphones, 48 kHz stereo |
| ✅ | Battery and charging | Battery level, a low-battery warning and automatic sleep before the battery runs out; the original 67 W SUPERVOOC charger and USB PD chargers with PPS charge directly through two charge pumps, other USB PD and QC chargers at 9 V; charging stops when full, and the charging voltage and current follow the cell temperature. A computer's USB port cannot supply enough power, so the level still drops while connected |
| ✅ | Low Power Mode | When turned on in System Settings, both CPU clusters run at up to about 2.4 GHz (the prime cluster about 2.25 GHz) and the GPU at up to 342 MHz |
| 🟡 | Sleep and wake | Deep sleep with the SoC's core power domain off and the display and its link shut down; Wi‑Fi reconnects after wake; closing the keyboard cover turns the screen off. Only the power key wakes the tablet; wakes scheduled by the system do not happen yet |
| ✅ | Thermal protection | Reads the hardware temperatures and lowers clocks when hot |
| 🟡 | Camera | The front camera is a system camera usable by FaceTime, Photo Booth, browsers and other apps; the rear camera takes photos only in the ErhaiCamera app; fixed focus |
| ✅ | Torch | `erhai-torch on` in Terminal turns it on, `erhai-torch off` turns it off |
| ✅ | Multi-boot | Coexists with Ubuntu and Android; switch with the bilingual (Chinese/English) touch boot menu UniXNU, the menu bar or `boot-switch` |
| ✅ | Menu bar | An icon menu bar item showing CPU, memory, charging protocol and power, and the other hardware readings; one-click restart into Ubuntu or Android; update check |
| 🟡 | USB-C peripherals | External USB devices and docks (keyboards, mice, flash drives), 5 V OTG power and self-powered docks; some docks and wired keyboards or mice can trigger a hardware reset |
| ✅ | Bluetooth | Classic and Low Energy; pairs keyboards, mice and headphones, with pairings kept across restarts |
| 🟡 | AirDrop | Sends and receives files with nearby Macs and iPhones; requires signing out of the Apple Account on the tablet, and connects only in Everyone mode with a 6-digit code |
| ✅ | Video playback | Hardware decoding of H.264, HEVC (8- and 10-bit), VP9 and AV1, up to 4K, offered to apps through VideoToolbox; Safari uses it by default, and so does Chrome 159 or later for H.264; Chrome 158 and earlier decode in software |
| ✅ | Video encoding | Hardware encoding of H.264 (avc1), HEVC 8-bit (hvc1) and HEVC 10-bit Main 10 (P010), from 640×480 to 4K, offered to the system and apps through VideoToolbox |
| ✅ | Apple Account and iCloud | Sign in to the Apple Account, the App Store and core iCloud services (push, Calendar, Find My, iCloud Drive and others); Advanced Data Protection, which relies on Apple's security chip, is not supported |
| ❌ | External display | No picture output yet |
| ❌ | Over-the-air system updates, FileVault | Not supported yet |
| ❌ | x86 apps | Only arm64 apps run |

**Planned**: scheduled wake; external displays.

## Install

> [!IMPORTANT]
> **Upgrading to 0.13.0 from 0.12.x or earlier**: 0.13.0 changes the system to the macOS 27.3 release (26C62), and `tools/install update` refuses. [Reinstall macOS only](../INSTALL.en.md#reinstalling-macos-only) (keeps Android and Linux, erases the files on macOS) or install afresh; see [Upgrading to 0.13.0](../INSTALL.en.md#upgrading-to-0130-from-012x-or-earlier).

Five things to know first:

1. A fresh installation erases all data of Android, Linux and macOS on the tablet. The installer backs up only the partition table and the boot partitions; back up your files yourself first.
2. The tablet needs an unlocked bootloader and slot A active; do not move to ColorOS 17. Requirements are under [Tablet](../INSTALL.en.md#tablet).
3. You build the bundle on your own computer: x86_64 Linux with KVM, Python 3.12 and 35 GiB of free space. Installation works from Linux or macOS with Python 3.11 and fastboot; on Linux, install the udev rule once.
4. On the 256 GB model the build needs `--disk-gib 256`; the install command does not.
5. The bundle contains Apple's files, so it cannot be distributed and you have to build it; the first build downloads about 13 GiB of system files from Apple.

The installed system defaults to Simplified Chinese, and Wi‑Fi follows China's rules; to use it in another country, set the language and region before building as [Language and region](../INSTALL.en.md#building-the-bundle) describes.

The full procedure, the output of each step and error handling are in [Installation, upgrades and recovery](../INSTALL.en.md). Below are the three steps for macOS only (`--layout macos`).

**1. Get the source** (the `main` branch is the latest Release):

```sh
mkdir -p ~/erhai-macos && cd ~/erhai-macos
git clone --branch main https://github.com/yzddmr6/onepluspad-2pro-macos.git
cd onepluspad-2pro-macos
```

**2. Build the bundle**:

```sh
tools/build bundle --prebuilt auto --layout macos \
  --inputs ~/erhai-macos/inputs --output ~/erhai-macos/build
```

**3. Install**: put the tablet in bootloader fastboot, connect it, and replace `SERIAL` with the serial number shown by `fastboot devices`. Preview first; this writes nothing:

```sh
python3 tools/install --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --layout macos --work ~/erhai-macos/install-1
```

When the preview is right, execute it; this erases the tablet:

```sh
python3 tools/install --serial SERIAL --bundle ~/erhai-macos/build/bundle-macos \
  --layout macos --work ~/erhai-macos/install-1 --erase-android
```

The installed system logs in to the default account automatically; the account and password are in the [FAQ](../FAQ.en.md#what-are-the-default-account-and-password). Change the password soon.

**Letting an AI assistant do it**: send it the text below.

```text
Read https://raw.githubusercontent.com/yzddmr6/onepluspad-2pro-macos/main/docs/AGENT-INSTALL.en.md in full and follow its procedure to build and install native macOS for my OnePlus Pad 2 Pro on this computer. Before touching the tablet, ask me about my model, the operation and the layout; get my confirmation before erasing any data.
```

## FAQ

- [Which devices are supported](../FAQ.en.md#which-devices-are-supported)
- [Will it erase my data, and can I go back to Android](../FAQ.en.md#will-it-erase-my-data-and-can-i-go-back-to-android)
- [Why do I have to build it myself instead of downloading it](../FAQ.en.md#why-do-i-have-to-build-it-myself-instead-of-downloading-it)
- [Can I use the App Store and iCloud](../FAQ.en.md#can-i-use-the-app-store-and-icloud)
- [How to upgrade](../INSTALL.en.md#upgrade)
- [How do I rescue a broken installation](../FAQ.en.md#how-do-i-rescue-a-broken-installation)

More answers are in the [FAQ](../FAQ.en.md). To report a problem, open an [issue](https://github.com/yzddmr6/onepluspad-2pro-macos/issues); to contribute, read [CONTRIBUTING](../../CONTRIBUTING.en.md); for security issues, see [SECURITY](../../SECURITY.en.md).

## How it works

The tablet's stock bootloaders are left unchanged. Stage 0 in `boot_a` starts the board UEFI and the UniXNU boot menu, which hands a self-built XNU kernel and this project's native drivers to the hardware through DarwinBoot and starts the macOS desktop. On the computer, `tools/build` assembles Apple's system files and this project's components into a bundle locally, and `tools/install` writes it over USB to the tablet's dedicated macOS partitions.

The drivers follow this device's mainline Linux port, [linux-sm8750](https://github.com/yzddmr6/linux-sm8750). The boot chain, why each part is built the way it is, the repository layout and the subsystems are described in [Architecture](../ARCHITECTURE.en.md).

## Sponsor

Porting macOS to a new mobile platform means implementing kernel patches and device drivers from scratch and debugging them repeatedly on real hardware, which takes substantial effort. This project is developed and maintained independently by its author. If it is useful to you, a donation helps accelerate its development. Entirely voluntary; thank you for your support.

Thank you to everyone who has donated; see the [sponsor list](../../SPONSORS.md).

Technical articles are published on the WeChat official account 熵减矩阵.

<div align="center">
<table>
<tr><th>WeChat tip</th><th>WeChat official account: 熵减矩阵</th></tr>
<tr>
<td align="center"><img src="../images/sponsor-wechat.png" height="260" alt="WeChat tip code"></td>
<td align="center"><img src="../images/wechat-official-account.png" height="260" alt="WeChat official account: 熵减矩阵"></td>
</tr>
</table>
</div>

## Acknowledgements

This project uses code or designs from UniXNU, Leo Zhang's UniXNU-xiaomipad8pro, Droid-VM, Mesa (Turnip), SunUEFI and community ports to several SM8750 devices. Sources and licences in full are in [NOTICE](../../NOTICE).

## License

Original code is BSD-2-Clause-Patent, XNU patches APSL-2.0, code taken from Linux GPL-2.0-only, Mesa/Turnip patches MIT, project images CC-BY-4.0. The SPDX identifier in each file is authoritative; full texts are in [LICENSES/](../../LICENSES/), and third-party sources and the bundled stock firmware are described in [NOTICE](../../NOTICE). Final assembled images containing Apple files or GPL/APSL-linked outputs (`kernelcollection.bin`, `BOOT.BIN`, system disks and bundles) must not be distributed; see the [FAQ](../FAQ.en.md) for why.

## Disclaimer

<details>
<summary>By downloading, building, installing or using this project you confirm that you have read and agree to these terms (click to expand)</summary>

- This project is an experimental preview provided "as is", without warranty of any kind, express or implied, including but not limited to the warranties of merchantability, fitness for a particular purpose and non-infringement.
- Unlocking the bootloader, repartitioning and installing a third-party system carry risks, including total data loss, an unbootable tablet, a void warranty or other damage. Decide for yourself whether you accept these risks, and back up before installing.
- In no event shall the authors or contributors be liable for any direct or indirect damage arising from installing or using this project, and no after-sales support is provided.
- If you do not agree with these terms, do not install.
- This project is not affiliated with or endorsed by Apple, Qualcomm or OnePlus. macOS is a trademark of Apple Inc. This repository neither contains nor distributes Apple binaries or macOS system files; you obtain the system files from Apple locally, must comply with Apple's software license agreements when using them, and are responsible for confirming that you do.

</details>
