#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# build-t30-rel.sh   PanVK as build-t30-main.sh makes it, but release: asserts off (b_ndebug), no debug info; own folder build-rel, output out-$V/
set -eu
cd /panvk; V=${1:-rel}; X=${2:-darwin.cross}; mkdir -p out-$V; export PATH=/panvk/host-install-main/bin:$PATH
if [ ! -f build-$V/build.ninja ]; then
  meson setup --wrap-mode=nodownload build-$V mesa-main --cross-file $X -Dgallium-drivers= -Dvulkan-drivers=panfrost \
    -Dplatforms=macos -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled \
    -Dllvm=disabled -Dmesa-clc=system -Dprecomp-compiler=system -Dshared-glapi=disabled -Dxmlconfig=disabled -Dtools= \
    -Dbuild-tests=false -Dvideo-codecs= -Dvulkan-layers= -Dlibunwind=disabled -Dlmsensors=disabled -Dvalgrind=disabled \
    -Dexpat=disabled -Dzstd=disabled -Dpanfrost-rust=false -Dbuildtype=release -Doptimization=2 -Db_ndebug=true ${MESONX:-}
fi
ninja -C build-$V -j"${JOBS:-8}" src/panfrost/vulkan/libvulkan_panfrost.dylib
cp build-$V/src/panfrost/vulkan/libvulkan_panfrost.dylib out-$V/
/opt/apple-toolchain/bin/aarch64-apple-darwin-install_name_tool -id /usr/local/t30/lib/libvulkan_panfrost.dylib out-$V/libvulkan_panfrost.dylib
python3 t30-weak-self-binds.py out-$V/libvulkan_panfrost.dylib
/opt/apple-toolchain/bin/rcodesign sign --config-file /dev/null out-$V/libvulkan_panfrost.dylib > /dev/null 2>&1 || /opt/apple-toolchain/bin/rcodesign sign out-$V/libvulkan_panfrost.dylib
ls -l out-main/libvulkan_panfrost.dylib out-$V/libvulkan_panfrost.dylib
