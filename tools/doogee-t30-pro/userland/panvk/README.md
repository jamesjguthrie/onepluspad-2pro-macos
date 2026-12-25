<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# PanVK for the T30's Mali-G57 on XNU

Mesa's PanVK (Vulkan for Mali), Valhall v9 with the job manager, built for arm64e macOS and run on the T30Mali kernel driver.

- Mesa base: merge request !40244 ("panfrost: WIP: Initial work at enabling Vulkan on G57"), head `aa29f5a24d1`
  (`git fetch https://gitlab.freedesktop.org/mesa/mesa.git refs/merge-requests/40244/head`), then `mesa-patches/` (`git apply`, in
  name order). That was the first version. **The one in use** is Mesa main at `6e089a555ae` with `mesa-main-patches/` (`build-t30-main.sh`).
- `src/t30drm` (in the patches): the libdrm API that panfrost kmod, PanVK's job-manager queue and the Vulkan runtime's syncobj code
  use, answered by T30Mali's IOKit user client (`drivers/T30MaliABI.h`). DRM syncobjs are emulated on T30Mali's fences.
- Build host (nas, `~/doogee-macos/panvk`): `panvk-host.Dockerfile` (native mesa_clc + panfrost_compile with LLVM 18, clang 21,
  cctools-port ld64 and rcodesign as upstream's toolchain), `hk.sh` runs commands in it, `build-t30.sh` builds
  `out/libvulkan_panfrost.dylib` and the check `out/t30vk`. The native tools come from a host build of the same tree
  (`host-build/`, `host18.native`, `-Dmesa-clc=enabled -Dinstall-mesa-clc=true -Dprecomp-compiler=enabled -Dinstall-precomp-compiler=true`).
- `t30-weak-self-binds.py`: upstream's `macho-weak-self-binds.py`, also binding the missing weak Vulkan entrypoints to the image
  itself (they resolve to NULL without dyld searching every loaded image).
- Delivery: `mkpay.sh NAME` makes a boot-image RAM disk (tar | xz) with its trust cache (`mktc.py`); `data/` holds the Data volume's
  `org.t30.payload` job that unpacks and runs it, and the USB shell job.
- `drm-shim-t30-test.patch`: test only, never committed: lets Mesa's panfrost drm-shim export a sync file, so the x86 build runs
  t30vk on a fake G57 (`PAN_GPU_ID=9093`).
- `t30vk/`: the check run on the tablet. `t30vk.c`: device, buffers, fill, compute dispatch, copy, 100 submits, then a second
  device whose shader writes to an unmapped address must be lost (VK_ERROR_DEVICE_LOST) while the first keeps working.
  `draw.c` (included by it): a 64x64 RGBA8 render pass (clear only, two triangles from gl_VertexIndex, a vertex buffer with a
  varying, 50 passes in a row), read back and checked pixel by pixel. Shaders are compiled by `build-t30.sh` with glslangValidator.
  `draw2.c`: depth, stencil, blending, a texture uploaded with vkCmdCopyBufferToImage (read back and sampled), 4x MSAA with resolve,
  dynamic rendering + synchronization2, a 1600x2560 target. On a mismatch small images print a per-pixel map.
- Mesa patch 0007 fixes gl_Layer on v9 with the job manager (the Valhall compiler stored it over another vertex's position):
  it broke every vk_meta draw, so every copy into an AFBC image.

## Mesa main (since 2026-12-20 evening)
- Branch `t30-panvk-main` on Mesa main `6e089a555ae`: `mesa-main-patches/` (git am), where Mesa's own rule reports Vulkan 1.3 for v9
  (no version override anywhere). `host-main.sh` (Linux build, mesa_clc + precomp into host-install-main), `build-t30-main.sh`
  (Darwin -> out-main/, also t30vk and `vkver.c`), `mkpay-main.sh NAME` (payload: vkver, t30vk, the translator check;
  `TCEXTRA=../cts/out/deqp-vk` adds the CTS binary to the payload's trust cache). The CTS side is in `../cts/`.
- **CPU:** every arm64e build here passes `-mcpu=cortex-a55+pauth` (`darwin.cross`, `build-t30-main.sh`, `../cts/darwin-toolchain.cmake`,
  `../m2vprobe/build.sh`). Clang's default CPU for arm64(e)-apple-macos is apple-m1, which emits SHA3 (EOR3/BCAX), LRCPC2
  (LDAPUR/STLUR with an offset) and more that the A55/A76 lack: deqp-vk died on BCAX (SIGILL); PanVK's STLURs and EOR3s trapped
  into the kernel's emulation on every use. `tools/isa-check.py` lists such instructions in a binary (0 for everything in vkm4).

## Release build with a profile (since 2026-12-24, the one on the tablet)
- `build-t30-rel.sh [rel|gen|pgo] [CROSS FILE]` makes the same PanVK without assertions and debug information (18.6 -> 13.2 MB). `gen` with
  `darwin-gen.cross` (through `hk-gen.sh`) counts on the tablet which code runs; `pgo` with `darwin-pgo.cross` uses those counts.
  `../t30metal/build.sh` does the same for the Metal translator (`RF="-Cprofile-generate=..."`, then `RF="-Cprofile-use=..."`).
- The profiles themselves are not published: record your own with `../cabench`. clang 21 needs the profile runtime of LLVM 21.1.8 built for
  arm64e, Rust's nightly-2026-09-05 that of LLVM 23.1.x.
- `cabench` on the tablet, processor time for one frame, the same picture from every build: 8.0 ms before, 4.45 with the translator's profile,
  4.25 with both.
