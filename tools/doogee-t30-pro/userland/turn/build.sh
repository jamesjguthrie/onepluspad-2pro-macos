#!/bin/bash
# SPDX-License-Identifier: MIT
# hk.sh bash turn/build.sh   turnbench for the tablet (arm64e, as the PanVK it loads) and for this host
set -eu; cd /panvk; mkdir -p out-main/turn
for b in 4 8; do for o in 0 1 2; do glslangValidator -V --target-env vulkan1.2 -DB=$b -DORDER=$o --vn turn_$b$o -o out-main/turn/turn_$b$o.h turn/turn.comp > /dev/null; done; done
clang -target arm64e-apple-macos14.0 -mcpu=cortex-a55+pauth -isysroot /sdk -O2 -Wall -Imesa-main/include -Iout-main/turn -o out-main/turnbench turn/turnbench.c --ld-path=/opt/apple-toolchain/bin/aarch64-apple-darwin-ld
/opt/apple-toolchain/bin/rcodesign sign --config-file /dev/null out-main/turnbench >/dev/null 2>&1 || /opt/apple-toolchain/bin/rcodesign sign out-main/turnbench
clang -O2 -Wall -D_GNU_SOURCE -Imesa-main/include -Iout-main/turn -o turnbench.host turn/turnbench.c -ldl -lm
