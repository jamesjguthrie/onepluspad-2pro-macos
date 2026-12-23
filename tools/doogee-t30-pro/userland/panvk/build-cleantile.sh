#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# hk.sh bash build-cleantile.sh   the tablet test of untouched tiles (arm64e) and the same for this host (lavapipe)
set -eu; cd /panvk
glslangValidator -V --vn ct_vert -o out-main/ct_vert.h ct.vert > /dev/null; glslangValidator -V --vn ct_frag -o out-main/ct_frag.h ct.frag > /dev/null
clang -target arm64e-apple-macos14.0 -mcpu=cortex-a55+pauth -isysroot /sdk -O2 -Wall -Imesa-main/include -Iout-main -o out-main/cleantile cleantile.c --ld-path=/opt/apple-toolchain/bin/aarch64-apple-darwin-ld
/opt/apple-toolchain/bin/rcodesign sign --config-file /dev/null out-main/cleantile >/dev/null 2>&1 || /opt/apple-toolchain/bin/rcodesign sign out-main/cleantile
clang -O2 -Wall -D_GNU_SOURCE -Imesa-main/include -Iout-main -o cleantile.host cleantile.c -ldl
