#!/bin/bash
# SPDX-License-Identifier: MIT
# build.sh OUTDIR   t30race: one GPU connection used, mapped and closed by many threads at once
set -e; H=$(cd "$(dirname "$0")" && pwd); O=${1:?outdir}; mkdir -p "$O"
clang++ -std=c++20 -fblocks -O2 -Wall -Wextra -arch arm64 -mcpu=cortex-a55 -mmacosx-version-min=26.0 "$H/t30race.cpp" -framework IOKit -framework CoreFoundation -o "$O/t30race"
codesign -f -s - "$O/t30race" 2>/dev/null; export PATH="$(dirname "$(xcrun -f llvm-objdump)"):$PATH"
codesign -dvvv "$O/t30race" 2>&1 | grep ^CDHash; python3 "$H/../../tools/isa-check.py" "$O/t30race" | tail -1
