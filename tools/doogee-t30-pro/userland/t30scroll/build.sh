#!/bin/bash
# SPDX-License-Identifier: MIT
# build.sh OUTDIR   t30scroll: a window that tells which scroll events and clicks it gets
set -e; H=$(cd "$(dirname "$0")" && pwd); O=${1:?outdir}; mkdir -p "$O"
clang -O2 -Wall -Wextra -fobjc-arc -arch arm64 -mcpu=cortex-a55 -mmacosx-version-min=26.0 "$H/t30scroll.m" -framework AppKit -framework QuartzCore -o "$O/t30scroll"
codesign -f -s - "$O/t30scroll" 2>/dev/null; export PATH="$(dirname "$(xcrun -f llvm-objdump)"):$PATH"
codesign -dvvv "$O/t30scroll" 2>&1 | grep ^CDHash; I="$H/../../tools/isa-check.py"; [ -f "$I" ] || I="$H/../../../../../tools/isa-check.py"; python3 "$I" "$O/t30scroll" | tail -1
