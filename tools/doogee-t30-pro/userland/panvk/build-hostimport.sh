#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# hk.sh bash build-hostimport.sh   the tablet test of host pointer imports (arm64e) and the same for this host (lavapipe)
set -eu; cd /panvk
clang -target arm64e-apple-macos14.0 -mcpu=cortex-a55+pauth -isysroot /sdk -O2 -Wall -Imesa-main/include -Iout-main -o out-main/hostimport hostimport.c --ld-path=/opt/apple-toolchain/bin/aarch64-apple-darwin-ld
/opt/apple-toolchain/bin/rcodesign sign --config-file /dev/null out-main/hostimport >/dev/null 2>&1 || /opt/apple-toolchain/bin/rcodesign sign out-main/hostimport
clang -O2 -Wall -D_GNU_SOURCE -DHOST_TEST -Imesa-main/include -Iout-main -o hostimport.host hostimport.c -ldl
