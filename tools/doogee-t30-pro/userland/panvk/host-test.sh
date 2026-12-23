#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Host build of the panfrost compiler unit tests (separate dir; fetches googletest by meson wrap)
set -eu
cd /panvk; export PATH=/panvk/host-install-main/bin:$PATH
if [ ! -f host-build-test/build.ninja ]; then
  meson setup host-build-test mesa-main -Dgallium-drivers= -Dvulkan-drivers=panfrost -Dplatforms= -Dglx=disabled \
    -Degl=disabled -Dgbm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dllvm=disabled -Dmesa-clc=system \
    -Dprecomp-compiler=system -Dbuild-tests=true -Dvideo-codecs= -Dvalgrind=disabled -Dlibunwind=disabled \
    -Dzstd=disabled -Dbuildtype=debugoptimized -Db_ndebug=false -Dpanfrost-rust=false --native-file=host18.native
fi
T=$(ninja -C host-build-test -t targets all | grep -oE "^src/panfrost/compiler/bifrost[^ :]*(bifrost|valhall)_tests" | sort -u)
echo "targets: $T"; ninja -C host-build-test -j7 $T | tail -3
for t in $T; do ./host-build-test/$t 2>&1 | grep -E "^\[  (PASSED|FAILED)|SetTest" ; done
