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
| Storage | UFS at 0x11270000; partitions on `sdc` | `ro.boot.boot_devices` |
| PMIC | MT6366 | device tree, modules |
| USB-C / charger | MT6375 (i2c 5-0034) and SC8989x (i2c 6-006a) | both bound |
| USB data | MUSB (`musb-hdrc`) | `/sys/class/udc` |
| Speaker amps | 4x AW87xxx, i2c 1-0058/0059 and 6-0058/0059 | bound `aw87xxx_pa` |
| Audio codec | MT6366 | sound card name |
| Wi-Fi/BT/GPS | CONNSYS 0x6789, RF die MT6631, `wlan_drv_gen4m_6789` | properties, modules |
| Accelerometer | MC3416 (sensor hub) | sensorservice |
| Light/proximity | STK3x1x (sensor hub) | sensorservice |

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
- The full list of memory regions reserved by the firmware at kernel entry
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
