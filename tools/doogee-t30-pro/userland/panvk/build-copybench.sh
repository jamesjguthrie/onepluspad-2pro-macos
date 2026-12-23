#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# hk.sh bash build-copybench.sh   metal29's copy benchmark: for the tablet (arm64e) and for this host
set -eu; cd /panvk
glslangValidator -V --target-env vulkan1.1 --vn cb_fetch -o out-main/cb_fetch.h cb_fetch.frag > /dev/null
glslangValidator -V --vn kr_two -o out-main/kr_two.h kr_two.frag > /dev/null
clang -target arm64e-apple-macos14.0 -mcpu=cortex-a55+pauth -isysroot /sdk -O2 -Wall -Imesa-main/include -Iout-main -o out-main/copybench copybench.c --ld-path=/opt/apple-toolchain/bin/aarch64-apple-darwin-ld
/opt/apple-toolchain/bin/rcodesign sign --config-file /dev/null out-main/copybench >/dev/null 2>&1 || /opt/apple-toolchain/bin/rcodesign sign out-main/copybench
clang -O2 -Wall -D_GNU_SOURCE -Imesa-main/include -Iout-main -o copybench.host copybench.c -ldl -lm
