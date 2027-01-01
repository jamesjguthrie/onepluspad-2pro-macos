#!/bin/bash
# SPDX-License-Identifier: MIT
# build.sh OUTDIR [mac]   cachecheck for the tablet (arm64e: the Metal plugin is), or for this Mac
set -e; H=$(cd "$(dirname "$0")" && pwd); O=${1:?outdir}; mkdir -p "$O"; N=cachecheck; A="-arch arm64e -mcpu=cortex-a55+pauth"; [ "${2:-}" = mac ] && { N=cachecheck-mac; A="-arch arm64"; }
rm -f "$O/$N"; xcrun clang++ -std=c++20 -fobjc-arc -O2 -Wall -Wextra -Wno-undeclared-selector -Wno-arc-performSelector-leaks $A -mmacosx-version-min=14.0 "$H/cachecheck.mm" -framework Foundation -framework IOKit -framework Metal -framework IOSurface -o "$O/$N"
codesign -f -s - "$O/$N" 2>/dev/null; [ $N = cachecheck ] || exit 0
export PATH="$(dirname "$(xcrun -f llvm-objdump)"):$PATH"; codesign -dvvv "$O/$N" 2>&1 | grep ^CDHash; python3 "$H/../../tools/isa-check.py" "$O/$N" | tail -1
