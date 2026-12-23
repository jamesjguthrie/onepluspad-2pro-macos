#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# hk.sh bash build-halfload.sh   metal28's compiler test: for the tablet (arm64e) and for this host
set -eu; cd /panvk
for n in widen ssbo ubo; do glslangValidator -V --target-env vulkan1.1 --vn hl_$n -o out-main/hl_$n.h hl_$n.comp > /dev/null; done
clang -target arm64e-apple-macos14.0 -mcpu=cortex-a55+pauth -isysroot /sdk -O2 -Wall -Imesa-main/include -Iout-main -o out-main/halfload halfload.c --ld-path=/opt/apple-toolchain/bin/aarch64-apple-darwin-ld
/opt/apple-toolchain/bin/rcodesign sign --config-file /dev/null out-main/halfload >/dev/null 2>&1 || /opt/apple-toolchain/bin/rcodesign sign out-main/halfload
clang -O2 -Wall -D_GNU_SOURCE -Imesa-main/include -Iout-main -o halfload.host halfload.c -ldl -lm
