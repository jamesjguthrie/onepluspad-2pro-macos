<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Doogee T30 Pro hardware survey (2026-12-15)

Read-only, over adb as the unprivileged shell user, plus fastboot queries that restarted the tablet. Nothing was flashed. The survey was done while locked; the bootloader was unlocked afterwards (see the end). Serial numbers omitted. Results are from one tablet.

## Build and lock state
- Device `P3Pro`, board `M100`, platform MT6789 (`mt8781`)
- Build `DOOGEE-T30Pro-NOEEA-Android13.0-20230803`, security patch 2023-08-05
- Fingerprint `DOOGEE/P3Pro/P3Pro:13/TP1A.220624.014/1690515342:user/release-keys`
- Kernel 5.10.149-android12-9 (GKI)
- Bootloader locked (`flash.locked=1`, vbmeta `locked`, verified boot `green`); OEM unlocking allowed (`sys.oem_unlock_allowed=1`)
- Active slot `_b`; virtual A/B with compression
- No root; SELinux enforcing

## CPU and memory
- 6x Cortex-A55 r2p0 (MIDR 0x412fd050), 2.0 GHz, cpu0-5
- 2x Cortex-A76 r4p1 (MIDR 0x414fd0b0), 2.2 GHz, cpu6-7
- Features: fp asimd aes pmull sha1 sha2 crc32 atomics fphp asimdhp asimdrdm lrcpc dcpop asimddp
- No pointer authentication (paca/pacg), sha3, sha512, jscvt, fcma, flagm or ilrcpc
- MemTotal 7,908,680 kB

## Hardware (bound driver unless noted)
| Part | Identified | Evidence |
|---|---|---|
| Panel | `m100t_it6112_xzgrn0819a_wqxga`, 1600x2560 (native portrait), 60 Hz | `lcm.driver.name` |
| Display bridge | GM8773C (bootloader tries IT6112 first and logs `Can not find IT6112B0 Device`, then `gm8773c_init`); a Linux `it6112` driver is still bound at i2c 3-0056 | boot logs in `expdb` |
| Panel bias | RT4831, i2c 6-0011 | bound `gate_ic_i2c_rt4831` |
| Touch | FocalTech, i2c 0-0038 | bound `fts_ts`; gt9xx and jadard nodes unbound |
| GPU | Mali-G57 MC2; stock driver r32p1, Vulkan 1.3 | SurfaceFlinger, vkjson |
| Storage | UFS 2.2, SK hynix, 238 GiB, 4 KiB blocks, controller at 0x11270000; see "Storage controller" | bootloader log, `ro.boot.boot_devices` |
| PMIC | MT6366 | device tree, modules |
| USB-C / charger | MT6375 (i2c 5-0034) and SC8989x (i2c 6-006a) | both bound |
| USB data | MUSB (`musb-hdrc`) | `/sys/class/udc` |
| Speaker amps | 4x AW87xxx, i2c 1-0058/0059 and 6-0058/0059 | bound `aw87xxx_pa` |
| Audio codec | MT6366 | sound card name |
| Wi-Fi/BT/GPS | CONNSYS 0x6789, RF die MT6631, `wlan_drv_gen4m_6789` | properties, modules |
| Accelerometer | MC3416 (sensor hub) | sensorservice |
| Light/proximity | STK3x1x (sensor hub) | sensorservice |

## Storage controller (UFS, studied 2026-12-17, read-only)
Sources: the tablet's device tree, its own `ufs-mediatek-mod.ko` (2023 `vendor_boot_b`, disassembled), Android's sysfs, the bootloader log, and HelioDarwin (XNU on another MT6789 device)
- Registers 0x11270000, size 0x2300, `mediatek,mt8183-ufshci`. Interrupt SPI 137 = GIC 169, level (Android shows the same)
- No IOMMU and no `dma-coherent` in the node: physical addresses go to the controller as they are, and the driver must clean and invalidate the caches itself
- Three units of 4 KiB blocks: LU 0 and LU 1 (4 MiB each, preloader), LU 2 (62,480,384 blocks, 238 GiB) with the GPT. After a reset each answers the first command with UNIT ATTENTION (ASC 29)
- The bootloader runs the link at HS gear 3, rate B, and leaves clocks, power and reference clock on (the last point is seen on HelioDarwin's device, not measured here)
- MediaTek's own steps, read from the module:
  - Device reset: secure call 0xc2000276 with (2, 0), wait 10 us, (2, 1), wait 10 ms
  - Reference clock: register 0x144, bit 0 request, bit 1 answer; secure call (8, 1) before switching on
  - Before enabling the controller: resets in infracfg (0x130 bit 15, 0x140 bit 7, 0x150 bit 21; clear registers +4), then set bit 7 of register 0x140
  - Before link start: attributes 0xd0a8 = 0, 0x155e = 0, clear bit 6 of 0xd0a6
  - After link start: only clock gating (0xd0a6 |= 0xd, clear bit 5 of 0xd0a1); can be left out

## Firmware environment
- Trusty and Nebula (GenieZone) nodes present; `gz` partition and modules in use
- PSCI and GICv3
- Reserved memory includes a bootloader framebuffer and pstore

## Fastboot check
**Bootloader fastboot (`adb reboot bootloader`): works with `tools/doogee-t30-pro/fbq.py`, not with the standard macOS `fastboot`.**
- `fastboot` 36.0.2 failed 3 of 3 times on an M4 Pro Mac (twice through a dock, once directly connected): it reported errors clearing the USB pipes, then a write error, and the tablet went back to Android by itself
- `tools/doogee-t30-pro/fbq.py` skips the pipe-clearing step and worked first time (direct connection). That step is the likely cause, but this was not isolated further. The script only sends `getvar` queries and `reboot`
- USB IDs: bootloader fastboot 0e8d:201c; a MediaTek preloader port, 0e8d:2000, appeared for about 2 s during restart

| Bootloader variable | Value |
|---|---|
| product | `tb8781p1_64` |
| version-bootloader | `tb8781p1_64_4c5cc4783ca_202308020756` |
| version-baseband | `MOLY.LR13.R2.MP.V79.5` |
| unlocked / secure | no / yes |
| max-download-size | 0x4000000 (64 MiB) |
| current slot | b |
| slots a and b | both `successful: yes`, `unbootable: no`, retry count 1 |
| `lk_a/b` | 4 MiB each |
| `dtbo_a/b`, `vbmeta_a/b` | 8 MiB each |
| `md1img_a/b` | 200 MiB each |

**Userspace fastbootd (`adb reboot fastboot`): works over the same connection.** It is part of Android, so it says nothing about what the bootloader accepts.
- `unlocked:no`, `secure:yes`, current slot b, 2 slots, snapshot status `none`, max download 256 MiB

| Partition | Size |
|---|---|
| `boot_a`, `boot_b` | 64 MiB each |
| `vendor_boot_a`, `vendor_boot_b` | 64 MiB each |
| `super` | 9 GiB |
| `userdata` | 0x38FD7F8000 (about 228 GiB) |
| `sdc` (whole disk) | 0x3B96000000 (about 238 GiB) |
| `metadata` | 32 MiB |
| `misc`, `para` | 512 KiB each |
| `preloader_raw_a`, `preloader_raw_b` | 0x3FF000 each |

- `super` lists system, vendor, product and dlkm for slot b only (plus `-cow` volumes), so slot a has no Android system to boot. `boot_a` and `vendor_boot_a` hold valid images
- fastbootd does not list nvram, nvdata, persist or proinfo

## Not determined
- Why returning from slot a to Android takes several restarts

## Stock firmware (Doogee download page, via MEGA)
- `DOOGEE-T30Pro-NOEEA-Android13.0-20260303-user.zip`, 3,013,588,435 bytes, MEGA integrity check passed
- SHA-256 `bd765b89a3ee89210a144e328c01b0e173da4ada0a7d48f617aa99b2b4779eae`
- Same type and Android version as the tablet, newer build (tablet: 20230803). Its `csci.ini` names the same panel, `m100t_it6112_xzgrn0819a_wqxga`
- Full factory set: preloader, lk, tee, gz, boot, vendor_boot, dtbo, super, scatter map, MediaTek download agent. No nvram, nvdata, persist or proinfo images
- AVB rollback index is 0 on every vbmeta checked. The bootloader also has a separate image-version check against fuses, not yet analysed, so downgrade safety is unknown

### From the 2026 `lk.img` (static analysis; the installed 2023 bootloader may differ)
- `flashing unlock` waits about 5 s for a volume button, checks the OEM-unlock flag in `frp`, then reads bit 1 of 0x11c10060 (apparently the secure-boot fuse)
  - Bit clear: no key needed; sets the lock state, then wipes userdata
  - Bit set: calls a placeholder key check that always returns an error, so the unlock fails before the lock state or data is touched
- The unlock succeeded without a key (see below), and the chip later reported secure boot disabled through the preloader port. `getvar secure` mirrors the lock state, not the fuse
- No `boot` command in the fastboot command table, so test images will probably have to be flashed to `boot_a`
- `flash:` and `erase:` are refused while locked
- Fastboot has an idle timer that restarts the tablet
- Boot and vendor_boot headers are v4; kernel load address 0x40000000; Image text offset 0; PSCI over SMC

## Bootloader unlock (2026-12-15)
- `tools/doogee-t30-pro/fbunlock.py`: unlock ability `true`; `flashing unlock` returned OKAY after a volume button press; `getvar unlocked` then returned `yes`
- This erases Android user data. OEM unlocking and USB debugging need checking again after setup
- After setup: Android 20230803 build still running from slot b, `flash.locked=0`, verified boot `orange`

## Low-level access (2026-12-15)
- mtkclient f591dcf with `--stock --loader DA_BR.bin` works from the Mac through the preloader port (0e8d:2000)
- Chip reports secure boot (SBC), SLA and DAA all disabled, no memory read/write auth
- Reads work reliably. Writing `boot_a` worked (verified after a restart), but mtkclient lost protocol sync afterwards and the tablet needed a manual power-button restart
- Backed up by reading: the GPT and everything before `super`, both preloader copies, and `super`. Such a backup contains device identifiers and calibration data; never publish it
- GPT matches the stock scatter layout. `boot_a` and `boot_b` are identical; `lk`, `tee`, `gz`, `vendor_boot`, `dtbo` differ between slots

## From the bootloader logs in `expdb`
- Boot chain: preloader -> bl2_ext (0x62F00000) -> BL31 (TF-A v2.4, built 2023-08-02) -> LK at EL1 (0x50F00000), with GenieZone at EL2 and stage 2 enabled (hcr_el2 0x80080003). Kernel entry at EL1 is confirmed below
- Framebuffer: physical 0xfce2c000, reserved 0x30d4000 bytes, set up before the kernel starts
- Reservations seen include BL31 0x48200000+0x200000, pstore 0x48090000+0xe0000, gz-log 0x7e600000, RKP 0xd0000000+0x200000, modem 0xdc000000+0x20000000
- `expdb` keeps logs across restarts and can be read with mtkclient, so it can help debug failed boots

## First code (2026-12-15)
`tools/doogee-t30-pro/probe/` ran from `boot_a` on slot a, drew correctly on the whole screen, and the tablet then returned to Android on slot b by itself. Values read from a photo of the screen:

| Item | Value |
|---|---|
| Exception level | 1, MMU off (SCTLR 0x30d00800, TCR 0) |
| Load address | 0x40000000 |
| Device tree (x0) | 0x47c80000 |
| Boot CPU | MIDR 0x412fd050 (Cortex-A55), MPIDR 0x81000000 |
| Counter frequency | 0xc65d40 (13 MHz) |
| ID_AA64MMFR0 | 0x101122: 40-bit physical addresses; 4K, 16K and 64K pages supported |
| ID_AA64ISAR1 | 0x100001: no pointer authentication |
| Watchdog at entry | MODE 0x7d, LENGTH 0xf000 (running, 30 s) |
| RAM in the device tree | 0x40000000, size 0x200000000 (8 GiB, one range) |

- Framebuffer at 0xfce2c000: 1600x2560, stride 6400 bytes, 32-bit BGRA, scanned out continuously
- Unlocked, the bootloader starts a `boot_a` whose kernel no longer matches its AVB hash (vbmeta and footer left in place)
- One-attempt boot: in `misc` at 0x800, slot a priority 15, tries 1, successful 0; slot b priority 14, tries 1, successful 1; CRC-32 updated. The bootloader accepts `flash:misc`
- A write of 0x1209 to 0x10007014 is the probe's reset; the timing fits it working

## Kernel and loader, in emulation (2026-12-15)

How to build it: [BUILD.md](BUILD.md). The results on the tablet are in the two sections after this one.

- The project's XNU 12377.121.6 tree builds as plain arm64, `-march=armv8.2-a`, with two changes (`tools/doogee-t30-pro/kernel/patches/`). The disassembly has no pointer-authentication instructions other than `xpaclri`, which is a hint and does nothing on these cores. `ArmDTPlatform` and `ArmCpu` build for arm64 unchanged
- The collection layout of the reference build (segments spread to fit Apple's collection) fails XNU's start-up checks when the kernel boots on its own. A standalone kernel needs the default contiguous layout; `build-t30.py --collection` keeps the other one
- `tools/doogee-t30-pro/loader/` starts like a Linux kernel, reads RAM and reservations from the bootloader's device tree, takes the largest free run above 4 GiB, copies the kernel there, and jumps. The 31 s watchdog stays armed, so a hang should return to Android
- QEMU `virt` with 8 GB has the tablet's RAM range, so the same addresses work. The loader was also run with the stock device tree plus the main reservations from the boot log: it chose the 0x140000000 bank
- Result on emulated Cortex-A55 and Cortex-A76: XNU brings up its page tables, VM, scheduler, threads, IOKit and NVRAM, draws its log on the framebuffer, then panics in `read_random`: no random number source is registered, because that comes from Apple's `corecrypto` extension. Going further needs a kernel collection
- Boot arguments: `vm_compression_limit=1572864` is required (the default reserves 45 GB of address space). `vc-text=1` without a serial port prints everything twice; `-v` alone is right
- Persistent log: the bootloader reports pstore at 0x48090000, size 0xe0000, console 0x40000, pmsg 0x10000. The console zone should start at 0x4811f000 if ftrace is 0x1000 (assumed). The bootloader copies the whole area to `expdb` after an abnormal restart
- Not covered by emulation: GenieZone at EL2, the real GIC, the real caches and the watchdog

## First XNU run on the tablet (2026-12-15)

- `flash:boot_a` through the bootloader works for a 64 MiB image; read back byte for byte with mtkclient
- The bootloader loaded slot a, unpacked the image (kernel part 0x6a3513) and jumped. BL31 then logged `watch dog timeout` at 38.3 s, and the tablet came back in Android on slot b about 100 s after the restart command. So the code hung until the watchdog fired; it did not reset early
- Seen on screen: the loader's coloured text and addresses, only briefly. No photo. How far XNU got is unknown
- The kernel log was not recoverable: `expdb` still holds a crash record from 2023, the bootloader restores that into the pstore area at each start and did not save a new one. Android's `dumpsys dropbox --print SYSTEM_LAST_KMSG` therefore shows the 2023 log too
- XNU prints nothing on screen before it takes over the console late in start-up, and a panic before its serial set-up spins silently. `build-t30.py --trace` draws every step, exception, interrupt and early panic from the first instruction
- With one CPU, its type must be `P`: XNU allocates one accounting slot, type `E` always uses slot 1, and the write lands outside the array (`recount_track_cpu_kind: element modified after free`, about 1 run in 4). 20 of 20 emulator runs end at the expected `read_random` panic with the fix. The first tablet run had this fault

## XNU runs on the tablet (2026-12-15, second run, filmed)

- The tracing kernel runs on the T30 Pro's boot CPU (A55): first instruction, MMU on, VM, zones, scheduler, threads, IOKit, NVRAM, then the expected panic in `read_random` (`pc 0`, `lr 0xfffffff007513310`). Same address as in the emulator: without `corecrypto` nothing provides random numbers. `PE_init_iokit` is reached at 0.349 s by XNU's clock (0.78 s in QEMU)
- The text stayed on screen until the watchdog restarted the tablet.
- The first run differed in three ways (no trace, CPU type `E`, no 5 s hold), so why its screen showed so little is not settled
- Read from the loader's screen: RAM 0x40000000-0x240000000; XNU was given 0x140000000-0x23e000000 (about 4 GB), arguments at 0x1416cc000, entry 0x140541488. The reservations match the bootloader log, plus dramc pages at 0x13ffff000 and 0x23ffff000 and TEE areas at 0x23f200000-0x23fe20000
- The bootloader's "Orange State" text overlays the framebuffer about two thirds of the way down and stays there (XNU and the loader do not draw it)
- Not tested yet: the interrupt controller and timer under XNU (the panic comes before they are needed), the other seven CPUs, the A76 cores, memory below 4 GiB

## Kernel collection, in emulation (2026-12-15)

This and the following sections record each step as it was first done, with what was true that day. The current state is in the [README](../../README.md).

Not run on the tablet yet.

- Beyond ARMv8.2 the 36 kexts of the project's desktop list use only pointer authentication, plus SHA-3 (EOR3) in FairPlayIOKit. corecrypto also has SHA-3 and SHA-512 code, which it selects from the CPU's ID registers, and the DIT and SB instructions. The list was made by disassembly; its dependencies were not all checked
- `tools/doogee-t30-pro/collection/armv82.py` replaces each of these (not SHA-3/SHA-512) with one ARMv8.2 instruction in place. 47 encodings were compared with the assembler's
- XNU without pointer authentication stops relocating at the first signed pointer in a chain, without a message, so all of them are written unsigned
- corecrypto's hash of its own code is recomputed after the rewrite, as the project already does after relocating it. All self-tests pass, 20 of 20 runs
- AppleImage4 needs `crypto-hash-method` (and gets a zero `boot-manifest-hash`) in the device tree: there is no Apple boot manifest
- With 11 kexts, the kernel finishes `bsd_init` and waits for a root disk: 8 of 8 runs on Cortex-A55 and 8 of 8 on Cortex-A76, with QEMU's interrupt controller and timer

### On the tablet (2026-12-15, filmed)

- The same collection starts on the T30 Pro, goes through `bsd_init` and ends at "Waiting on ... IOMedia", as in QEMU. So the real GICv3 and timer work under XNU, on the one CPU that is used
- After the watchdog restart the preloader hung in its "DDR reserve" path (it tries to keep memory contents over a watchdog restart) and restarted every 25 s, for about 13 minutes. It then started Android on slot b without help; why it ended is not known. Slot data and partitions were intact

## Root disk and clean restart (2026-12-15)

- With `com.apple.filesystems.apfs` added (13 kexts) XNU mounts a 24 MB APFS memory disk (`rd=md0`) as root and runs a small static program of our own as process 1. The program is listed in a trust cache that the loader passes to XNU; code signing stays on
- 16 of 16 runs (8 Cortex-A55, 8 Cortex-A76) print from that program and then restart on the timer. A deliberate panic restarts too. The values written to the watchdog were read back: 0x1971 (feed), 0x1209 (restart)
- On the tablet (one run, filmed): the same program printed 18 lines, the timer restarted the tablet at 90 s through the watchdog register (the PSCI fallback was not reached), and Android came back 152 s after the restart command, without the preloader loop

## Apple's command-line programs (emulation 2026-12-15, tablet 2026-12-16)

On the tablet (one run, filmed): all 9 commands ran to the end, as in QEMU. Every exit code that can be read in the video is 0; one is covered by leftover bootloader text. Android came back 165 s after the restart command. The bootloader starts a `boot_a` whose content is larger than the stock image, with the AVB data moved behind it.

- `echo`, `uname`, `ls`, `bash` and `sh` from macOS 27.3 run unmodified on an emulated Cortex-A55 and Cortex-A76 without pointer authentication: 8 of 8 boots, every command finishes with code 0. Signature checks stay on
- XNU did not write relocated authenticated pointers back when built without pointer authentication (`vm_shared_region_slide_page_v5`), so no shared cache with that format could work
- Replacing instructions in the shared page of a file broke the next start of small programs, whose header shares a page with code. Those pages are now left alone and the instructions emulated
- About 39 MB of the 7.2 GB shared cache is enough for these programs. Missing blocks are holes in the files; XNU refuses a page in a hole. Checking the whole cache took 72 s in QEMU, 0.4 s when the holes are skipped

## Apple's launchd (2026-12-16)

On the tablet (one run, filmed): as in emulation. launchd starts the test service, which exits with code 0 after 66 ms; Android came back 180 s after the restart command.

- The unmodified launchd of macOS 27.3 runs as process 1, starts a test service through `xpcproxy` and sees it exit with code 0: 8 of 8 boots (4 Cortex-A55, 4 Cortex-A76), signature checks on
- It starts in its restore mode, in which it skips most boot tasks (fsck, mount and others). A normal macOS start is therefore not shown by this
- dyld's early step libignition is switched off (`dyld_flags=8`), because the test disk has no Preboot volume or cryptexes. XNU did not pass that boot argument on to dyld; a small patch does

### Normal boot mode, in emulation only (2026-12-16)

- With a registered disk that has macOS's volumes, launchd finishes its boot tasks ("Early boot complete") and starts a test service: 8 of 8 boots (4 Cortex-A55, 4 Cortex-A76), signature checks on, no missing block touched. Not run on the tablet
- 19 optional boot tasks are skipped because their programs are not on the test disk, among them rootless-init and prng_seedctl
- Replacing instructions in corecrypto's code broke the hash it takes of itself in the FIPS self-test. Those instructions are now emulated and the code stays as signed
- Apple's syslogd and notifyd run unmodified and work: messages reach system.log and the database, a notification gets from one process to another. 8 of 8 boots, in emulation only. launchd starts a service as Apple's only if its files carry the "restricted" flag, as on a Mac

### logd, in emulation only (2026-12-16)

- Apple's logd and logd_helper run unmodified: a message sent with `logger` is read back with `log show`, with the kernel's messages. 8 of 8 boots (4 Cortex-A55, 4 Cortex-A76), signature checks on, no missing block touched. Not run on the tablet
- A short program that logs while logd_helper is still starting stays unreadable ("compose failure") until it logs again; the test therefore waits 15 s. The cause inside logd_helper is not known
- XNU's AMP scheduler gave utility and background work a width of 0 when the device tree has performance cores only, as ours does for now. Such workqueue requests never got a thread, and `log show` waited forever. It now uses the performance cores' count (`tools/doogee-t30-pro/kernel/patches/0010`)
- logd needs an existing `/Library/Preferences`, and for the shared cache a 183 MB file of format texts in `/private/var/db/uuidtext/dsc`. On a Mac logd_helper makes that file from the whole cache; `tools/doogee-t30-pro/userland/uuidtext.py` makes the same file, checked byte for byte against one written by Apple's helper for another cache
