#!/bin/bash
# SPDX-License-Identifier: MIT
# build.sh OUTDIR   t30wins: lists the windows on the screen
set -e; H=$(cd "$(dirname "$0")" && pwd); O=${1:?outdir}; mkdir -p "$O"
clang -O2 -Wall -Wextra -fobjc-arc -arch arm64 -mcpu=cortex-a55 -mmacosx-version-min=26.0 "$H/t30wins.m" -framework AppKit -framework QuartzCore -o "$O/t30wins"
codesign -f -s - "$O/t30wins" 2>/dev/null; export PATH="$(dirname "$(xcrun -f llvm-objdump)"):$PATH"
codesign -dvvv "$O/t30wins" 2>&1 | grep ^CDHash; python3 "$H/../../tools/isa-check.py" "$O/t30wins" | tail -1
