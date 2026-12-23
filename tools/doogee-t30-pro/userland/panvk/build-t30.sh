#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build PanVK for the T30 (arm64e Darwin) and the t30vk check, inside the panvk-host image. usage: hk.sh bash build-t30.sh
# Output in /panvk/out: libvulkan_panfrost.dylib, t30vk (both ad-hoc signed; their CDHashes go into our trust cache).
set -eu
cd /panvk; mkdir -p out
if [ ! -f build/build.ninja ]; then
  meson setup --wrap-mode=nodownload build mesa --cross-file darwin.cross -Dgallium-drivers= -Dvulkan-drivers=panfrost \
    -Dplatforms=macos -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled \
    -Dllvm=disabled -Dmesa-clc=system -Dprecomp-compiler=system -Dshared-glapi=disabled -Dxmlconfig=disabled -Dtools= \
    -Dbuild-tests=false -Dvideo-codecs= -Dvulkan-layers= -Dlibunwind=disabled -Dlmsensors=disabled -Dvalgrind=disabled \
    -Dexpat=disabled -Dzstd=disabled -Dbuildtype=debugoptimized -Db_ndebug=false
fi
ninja -C build -j"${JOBS:-14}" src/panfrost/vulkan/libvulkan_panfrost.dylib
cp build/src/panfrost/vulkan/libvulkan_panfrost.dylib out/
install_name_tool() { /opt/apple-toolchain/bin/aarch64-apple-darwin-install_name_tool "$@"; }
install_name_tool -id /usr/local/t30/lib/libvulkan_panfrost.dylib out/libvulkan_panfrost.dylib
glslangValidator -V --vn fill_comp -o out/fill_comp.h t30vk/fill.comp >/dev/null
glslangValidator -V --target-env vulkan1.1 --vn fault_comp -o out/fault_comp.h t30vk/fault.comp >/dev/null
for s in rect.vert flat.frag attr.vert attr.frag rectz.vert tex.frag; do glslangValidator -V --vn $(echo $s | tr . _) -o out/$(echo $s | tr . _).h t30vk/$s >/dev/null || exit 1; done
clang -target arm64e-apple-macos14.0 -isysroot /sdk -O2 -Wall -Imesa/include -Iout -o out/t30vk t30vk/t30vk.c \
  --ld-path=/opt/apple-toolchain/bin/aarch64-apple-darwin-ld
python3 t30-weak-self-binds.py out/libvulkan_panfrost.dylib
for f in out/libvulkan_panfrost.dylib out/t30vk; do
  /opt/apple-toolchain/bin/rcodesign sign --config-file /dev/null "$f" >/dev/null 2>&1 || /opt/apple-toolchain/bin/rcodesign sign "$f"
done
ls -l out/libvulkan_panfrost.dylib out/t30vk
