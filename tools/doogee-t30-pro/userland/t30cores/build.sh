#!/bin/bash
# SPDX-License-Identifier: MIT
# build.sh OUTDIR   t30cores: which cores a process's threads run on
set -e; H=$(cd "$(dirname "$0")" && pwd); O=${1:?outdir}; mkdir -p "$O"
clang -O2 -Wall -Wextra -arch arm64 -mcpu=cortex-a55 -mmacosx-version-min=26.0 "$H/t30cores.c" -o "$O/t30cores"
codesign -f -s - "$O/t30cores" 2>/dev/null; export PATH="$(dirname "$(xcrun -f llvm-objdump)"):$PATH"
codesign -dvvv "$O/t30cores" 2>&1 | grep ^CDHash; python3 "$H/../../tools/isa-check.py" "$O/t30cores" | tail -1
