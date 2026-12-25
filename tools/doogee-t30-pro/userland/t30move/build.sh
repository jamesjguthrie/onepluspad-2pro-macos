#!/bin/bash
# SPDX-License-Identifier: MIT
# build.sh OUTDIR   t30move: moves a window of its own in a circle, to compare how smooth the desktop is
set -e; H=$(cd "$(dirname "$0")" && pwd); O=${1:?outdir}; mkdir -p "$O"
clang -O2 -Wall -Wextra -fobjc-arc -arch arm64 -mcpu=cortex-a55 -mmacosx-version-min=26.0 "$H/t30move.m" -framework AppKit -framework QuartzCore -o "$O/t30move"
codesign -f -s - "$O/t30move" 2>/dev/null; export PATH="$(dirname "$(xcrun -f llvm-objdump)"):$PATH"
codesign -dvvv "$O/t30move" 2>&1 | grep ^CDHash; python3 "$H/../../tools/isa-check.py" "$O/t30move" | tail -1
