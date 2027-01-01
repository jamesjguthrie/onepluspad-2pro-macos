#!/bin/bash
# SPDX-License-Identifier: MIT
# build.sh OUTDIR   t30mode: lists and switches the desktop's sizes
set -e; H=$(cd "$(dirname "$0")" && pwd); O=${1:?outdir}; mkdir -p "$O"
clang -O2 -Wall -Wextra -arch arm64 -mcpu=cortex-a55 -mmacosx-version-min=26.0 "$H/t30mode.c" -framework CoreGraphics -framework CoreFoundation -o "$O/t30mode"
codesign -f -s - "$O/t30mode" 2>/dev/null; export PATH="$(dirname "$(xcrun -f llvm-objdump)"):$PATH"
python3 "$H/../../tools/isa-check.py" "$O/t30mode" | tail -1
