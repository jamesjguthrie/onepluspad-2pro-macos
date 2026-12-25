#!/bin/bash
# SPDX-License-Identifier: MIT
# build.sh OUTDIR   syncbench: cache maintenance of a screen-sized import, by one and by several threads
set -e; H=$(cd "$(dirname "$0")" && pwd); O=${1:?outdir}; mkdir -p "$O"
clang++ -std=c++20 -fblocks -O2 -Wall -Wextra -arch arm64 -mcpu=cortex-a55 -mmacosx-version-min=26.0 "$H/syncbench.cpp" -framework IOKit -framework CoreFoundation -o "$O/syncbench"
codesign -f -s - "$O/syncbench" 2>/dev/null; export PATH="$(dirname "$(xcrun -f llvm-objdump)"):$PATH"
codesign -dvvv "$O/syncbench" 2>&1 | grep ^CDHash; python3 "$H/../../tools/isa-check.py" "$O/syncbench" | tail -1
