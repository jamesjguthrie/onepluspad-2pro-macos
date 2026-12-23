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
- **Metal:** metal2vulkan at `46e7cc96a284` with this repository's `userland/metal/patches`, then `userland/t30metal/m2v-patches` (`git apply`); `userland/t30metal/build.sh` builds the plugin.
- **Video:** `userland/t30vt/build.sh` builds the VideoToolbox plug-in. See [its README](../../tools/doogee-t30-pro/userland/t30vt/README.md).

The scripts expect the directory layout of the build machine they were written on, so read them before running them. macOS itself comes from Apple's own restore image and is not part of this repository.
