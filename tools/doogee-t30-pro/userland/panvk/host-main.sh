#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Linux host build of mesa-main (t30-panvk-main): every PanVK arch, plus mesa_clc and the
# precomp compiler that the Darwin build uses. usage: hk.sh bash host-main.sh
set -eu
cd /panvk
export PATH=/panvk/host-install-main/bin:$PATH
if [ ! -f host-build-main/build.ninja ]; then
  meson setup host-build-main mesa-main -Dgallium-drivers= -Dvulkan-drivers=panfrost -Dplatforms= -Dglx=disabled \
    -Degl=disabled -Dgbm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dllvm=enabled -Dmesa-clc=enabled \
    -Dinstall-mesa-clc=true -Dprecomp-compiler=enabled -Dinstall-precomp-compiler=true -Dbuild-tests=false \
    -Dvideo-codecs= -Dvalgrind=disabled -Dlibunwind=disabled -Dzstd=disabled -Dbuildtype=debugoptimized \
    -Db_ndebug=false -Dpanfrost-rust=false -Dtools=drm-shim -Dprefix=/panvk/host-install-main -Dwrap_mode=nodownload --native-file=host18.native
fi
ninja -C host-build-main -j"${JOBS:-14}" -k 0
ninja -C host-build-main install >/dev/null
echo rc=0
