#!/bin/bash
# SPDX-License-Identifier: MIT
# build.sh OUTDIR   t30wall: tells or sets the wallpaper
set -e; H=$(cd "$(dirname "$0")" && pwd); O=${1:?outdir}; mkdir -p "$O"
clang -O2 -Wall -Wextra -fobjc-arc -arch arm64 -mcpu=cortex-a55 -mmacosx-version-min=26.0 "$H/t30wall.m" -framework AppKit -framework QuartzCore -o "$O/t30wall"
codesign -f -s - "$O/t30wall" 2>/dev/null; export PATH="$(dirname "$(xcrun -f llvm-objdump)"):$PATH"
codesign -dvvv "$O/t30wall" 2>&1 | grep ^CDHash; python3 "$H/../../tools/isa-check.py" "$O/t30wall" | tail -1
