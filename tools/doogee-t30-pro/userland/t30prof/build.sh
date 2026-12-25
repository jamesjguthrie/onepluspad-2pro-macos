#!/bin/bash
# SPDX-License-Identifier: MIT
# build.sh OUTDIR   t30prof: one thread's call stacks, a thousand times a second
set -e; H=$(cd "$(dirname "$0")" && pwd); O=${1:?outdir}; mkdir -p "$O"
clang -O2 -Wall -Wextra -arch arm64 -mcpu=cortex-a55 -mmacosx-version-min=26.0 "$H/t30prof.c" -o "$O/t30prof"
codesign -f -s - "$O/t30prof" 2>/dev/null; export PATH="$(dirname "$(xcrun -f llvm-objdump)"):$PATH"
codesign -dvvv "$O/t30prof" 2>&1 | grep ^CDHash; python3 "$H/../../tools/isa-check.py" "$O/t30prof" | tail -1
