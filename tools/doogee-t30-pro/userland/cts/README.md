<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Vulkan CTS for the T30 (deqp-vk on arm64e macOS, PanVK on the Mali)

Build host nas `~/doogee-macos/cts`, in the panvk-host image. Test tool only; nothing here ships in the system.
- `fetch.sh`: VK-GL-CTS vulkan-cts-1.4.7.1 + the 3 backports Mesa CI uses, and its external sources.
- `t30-osx-headless.patch`: lets the `vulkan_headless` target (Linux platform code, Vulkan only) build for Darwin.
- `darwin-toolchain.cmake` + `build-darwin.sh`: deqp-vk for arm64e-apple-macos14.0 with `-mcpu=cortex-a55+pauth` (the T30's ISA;
  the apple-m1 default put BCAX into deqp-vk's CPU-side ASTC decoder: SIGILL on the tablet).
- `mklists.py`: `lists/t1.txt` (api.info, version_check, device_init, smoke, info: 10,773) and `lists/t2.txt` (fixed-stride samples of
  the 1.1/1.2/1.3 feature groups and the draw paths: 12,072), from mustpass main/vk-default minus Mesa CI's PanVK and G52 skips.
- `mkbundle.sh [BUILD]`: strip + ad-hoc sign deqp-vk into out/, then `cts-bundle.tar.xz` (deqp-vk, vulkan/ data, `tools/cts-run.sh`,
  lists, NAME with the CDHash). deqp-vk's CDHash must be in the boot image's trust cache (`TCEXTRA` of `panvk/mkpay-main.sh`).
- On the tablet: `tools/usb-push.py` the bundle to `/private/var/t30cts`, unpack, run `cts-run.sh LIST OUT` detached in the USB shell
  (`( trap "" HUP; exec sh ./cts-run.sh ... ) > LOG 2>&1 < /dev/null & disown`; macOS nohup fails there).
- `ctscmp.py RESULTS`: marks each non-passing case as known (in Mesa CI's g52/g610/g925 fails or flakes) or new.
