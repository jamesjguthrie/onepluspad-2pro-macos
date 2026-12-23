#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build PanVK from mesa-main (branch t30-panvk-main) for the T30 (arm64e Darwin), plus t30vk and vkver,
# inside the panvk-host image. usage: hk.sh bash build-t30-main.sh
# Uses mesa_clc and the precomp compiler from host-install-main (hk.sh bash host-main.sh first).
# Output in /panvk/out-main, all ad-hoc signed (their CDHashes go into our trust cache).
set -eu
cd /panvk; mkdir -p out-main
export PATH=/panvk/host-install-main/bin:$PATH
if [ ! -f build-main/build.ninja ]; then
  meson setup --wrap-mode=nodownload build-main mesa-main --cross-file darwin.cross -Dgallium-drivers= -Dvulkan-drivers=panfrost \
    -Dplatforms=macos -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled \
    -Dllvm=disabled -Dmesa-clc=system -Dprecomp-compiler=system -Dshared-glapi=disabled -Dxmlconfig=disabled -Dtools= \
    -Dbuild-tests=false -Dvideo-codecs= -Dvulkan-layers= -Dlibunwind=disabled -Dlmsensors=disabled -Dvalgrind=disabled \
    -Dexpat=disabled -Dzstd=disabled -Dpanfrost-rust=false -Dbuildtype=debugoptimized -Db_ndebug=false
fi
ninja -C build-main -j"${JOBS:-14}" -k 0 src/panfrost/vulkan/libvulkan_panfrost.dylib
cp build-main/src/panfrost/vulkan/libvulkan_panfrost.dylib out-main/
/opt/apple-toolchain/bin/aarch64-apple-darwin-install_name_tool -id /usr/local/t30/lib/libvulkan_panfrost.dylib out-main/libvulkan_panfrost.dylib
glslangValidator -V --vn fill_comp -o out-main/fill_comp.h t30vk/fill.comp >/dev/null
glslangValidator -V --target-env vulkan1.1 --vn fault_comp -o out-main/fault_comp.h t30vk/fault.comp >/dev/null
for s in rect.vert flat.frag attr.vert attr.frag rectz.vert tex.frag; do glslangValidator -V --vn $(echo $s | tr . _) -o out-main/$(echo $s | tr . _).h t30vk/$s >/dev/null || exit 1; done
clang -target arm64e-apple-macos14.0 -mcpu=cortex-a55+pauth -isysroot /sdk -O2 -Wall -Imesa-main/include -Iout-main -o out-main/t30vk t30vk/t30vk.c \
  --ld-path=/opt/apple-toolchain/bin/aarch64-apple-darwin-ld
clang -target arm64e-apple-macos14.0 -mcpu=cortex-a55+pauth -isysroot /sdk -O2 -Wall -Imesa-main/include -o out-main/vkver vkver.c \
  --ld-path=/opt/apple-toolchain/bin/aarch64-apple-darwin-ld
python3 t30-weak-self-binds.py out-main/libvulkan_panfrost.dylib
for f in out-main/libvulkan_panfrost.dylib out-main/t30vk out-main/vkver; do
  /opt/apple-toolchain/bin/rcodesign sign --config-file /dev/null "$f" >/dev/null 2>&1 || /opt/apple-toolchain/bin/rcodesign sign "$f"
done
ls -l out-main/libvulkan_panfrost.dylib out-main/t30vk out-main/vkver
