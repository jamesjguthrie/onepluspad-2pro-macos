<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Building the Doogee T30 Pro test kernel

This builds XNU alone, with a small loader. It stops in a panic about a third of a second into start-up, because Apple's `corecrypto` extension is not included. It is a development test, not something to install.

All scripts are in `tools/doogee-t30-pro/`. They need Docker on an x86_64 Linux machine.

1. Make the reference kernel build for the OnePlus Pad 2 Pro with this repository's own instructions, and copy its whole build directory. Use only the copy below.
2. In the copy, apply `kernel/patches/*.patch` in name order to the XNU tree, `builder/out/k27/xnu`, with `git apply`.
3. Build the kernel. `--trace` draws every start-up step on the screen; without it, leave the option out:

   ```sh
   kernel/run-t30.sh BUILD_COPY REPOSITORY --trace
   ```

   The result is `BUILD_COPY/builder/out/k27/kernel-t30-trace.macho`, or `kernel-t30.macho`.
4. Build the emulator image once, then run the kernel in QEMU. The output directory receives the screen (`fb.png`) and the log:

   ```sh
   docker build -t doogee-qemu - < qemu.Dockerfile
   ./run-qemu.sh KERNEL REPOSITORY OUTPUT 20 cortex-a55 \
     "-v panic-spin=1 serial=3 vm_compression_limit=1572864"
   ```

5. Build the tablet's boot image. `STOCK_BOOT` is the tablet's own `boot` partition, read from that tablet; only its kernel is replaced:

   ```sh
   ./build-tablet.sh KERNEL REPOSITORY STOCK_BOOT OUTPUT \
     "-v panic-spin=1 debug=0xa -enable_kprintf_spam vm_compression_limit=1572864"
   ```

The bootloader must be unlocked, which erases the tablet. The survey describes how a single attempt is set up in `misc` so that the watchdog returns the tablet to Android. A wrong write can leave the tablet unable to start, so keep a verified backup of every partition before writing anything. Only tested on one tablet.

## The full system

The steps above are the smallest test. The desktop needs more parts, and there is no single script for all of them yet:

- **Drivers:** `drivers/build.sh NAME` compiles one against the kernel build; `collection/link.sh` links them with Apple's extensions into a kernel collection.
- **Vulkan:** Mesa main at `6e089a555ae` with `userland/panvk/mesa-main-patches/*.patch` in name order (`git apply`). See [`userland/panvk/README.md`](../../tools/doogee-t30-pro/userland/panvk/README.md).
- **Metal:** metal2vulkan at `46e7cc96a284` with this repository's `userland/metal/patches`, then `userland/t30metal/m2v-patches` (`git apply`). The frontend is this repository's `userland/metal/NativeMetal` with `userland/t30metal/frontend-patches`. `userland/t30metal/build.sh` builds the plugin.
- **Video:** `userland/t30vt/build.sh` builds the VideoToolbox plug-in. See [its README](../../tools/doogee-t30-pro/userland/t30vt/README.md).

- **Wi-Fi, sound, power button, keyboard case:** each has a driver and a small service for the running system: `userland/t30wifi`, `t30sound`, `t30powerkey`, `t30case` and `t30keys`, each with an `install.sh`. They are switched on by these services, not by the image. The keyboard case stays off after its installation: first store the result of the 5 V check, then run `t30case auto` (see `userland/t30case/README.txt`). `rootdisk/data/org.t30.lkdc.plist` goes to `/Library/LaunchDaemons` of the Data volume; it lets macOS set up its local Kerberos once.
- **Tests on a Mac:** `drivers/tests/dock/run.sh` and `drivers/tests/dock/joined/run.sh` (keyboard case), `drivers/tests/powerkey/run.sh`, `drivers/tests/battery/run.sh`, `userland/t30case/build.sh test`, `userland/t30wifi/build.sh test`.

### What the current image is made of

The kernel collection is linked with `collection/link.sh` from the kernel with `kernel/patches` (0030, which only makes the log quieter, is probably not in this one), our drivers

    T30RamDisk T30Ufs T30Usb T30Touch NativeGopDisplay T30Gpu SoftwareAES T30Net T30Mali T30Battery T30Cpufreq T30Vdec T30KeyStore T30Mdp T30Conn T30Audio

and these of Apple's extensions, with what they depend on:

    com.apple.kec.corecrypto com.apple.kec.pthread com.apple.security.AppleImage4 com.apple.security.sandbox com.apple.security.quarantine
    com.apple.driver.AppleMobileFileIntegrity com.apple.filesystems.apfs com.apple.filesystems.lifs com.apple.BootCache
    com.apple.iokit.IONetworkingFamily com.apple.iokit.IOHIDFamily com.apple.iokit.IOMobileGraphicsFamily com.apple.iokit.IOSurface
    com.apple.iokit.IOAVFamily com.apple.iokit.IOTimeSyncFamily com.apple.plugin.IOgPTPPlugin
    com.apple.AppleFSCompression.AppleFSCompressionTypeZlib com.apple.AppleFSCompression.AppleFSCompressionTypeDataless

Most drivers do nothing until a boot argument switches them on. The image of 1 January 2027 uses:

    -v panic-spin=1 debug=0xa -enable_kprintf_spam vm_compression_limit=1572864 pstore-console=0x4811f000 pstore-console-size=0x40000
    rootauth=0 cs-native4k-holes=1 arm64e-compat-keep=0x184c07c80 arm64e-compat-keep-size=0x8ca58 log-kills=2 launchd_log_serial=1
    sheng-smp=1 mtk-wdt=0x10007000 mtk-reset-after=4000000000 mtk-panic-hold=20 droidvm-timebase-hz=24000000
    t30-ufs=1 t30-ufs-disk=1 t30-ufs-window=userdata:0:233427 t30-ufs-write=1 t30-ufs-log=1 t30-ufs-stack=60 nointr_consio=1
    t30-usb=2 t30-usb-shell=1 t30-gpu=6 t30-gpu-mhz=1003 t30-gpu-timeout-ms=20000 t30-gpu-stats=1 t30-metal=1
    t30-battery=2 t30-battery-gauge=2 t30-battery-cv=4400 t30-battery-te=1 t30-rtc=2 t30-cpufreq=1 t30-cpufreq-top=2
    t30-touch=3 t30-touch-hid=2 t30-rotate=90 t30-turn=3 t30-mdp=1 t30-panel2=0xfddcc000
    native-gop-display-status=1 native-gop-display-copy=3 native-gop-display-flash=2 native-gop-display-defer=3
    t30-vdec=3 t30-vdec-mem=0xc4000000 t30-vdec-size=0xe200000 t30-vdec-kept=0

The addresses, `arm64e-compat-keep` (a place in this macOS build's shared cache) and the window in `userdata` are values of this one tablet and this one build. **A wrong window or `t30-ufs-write=1` with a wrong partition destroys data.** The image also has `t30-ufs-check=NAME/SUM`, left out above because the sum belongs to this tablet; use your own. It makes the storage driver refuse to write unless a partition of your tablet has the checksum you give. `make-adt.py` also needs 32 random bytes of your own in `KEYSTORE_ID`: make them once, keep them secret, and use the same ones in every later image.

The scripts expect the directory layout of the build machine they were written on, so read them before running them. Comments that name files under `work/` point to private notes and measurements that are not published. macOS itself comes from Apple's own restore image and is not part of this repository.
