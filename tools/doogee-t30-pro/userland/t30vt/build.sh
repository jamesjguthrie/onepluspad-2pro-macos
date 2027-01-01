#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# build.sh OUTDIR   T30VideoDecoder.bundle (arm64e, for VTDecoderXPCService and Safari's graphics process) and vtcheck (arm64) for the tablet's Cortex-A55, ad hoc signed, instructions checked
set -e; H=$(cd "$(dirname "$0")" && pwd); O=${1:?outdir}; mkdir -p "$O"; O=$(cd "$O" && pwd); W="-std=c++17 -O2 -Wall -Wextra -Wno-multichar -Wno-four-char-constants -Wno-misleading-indentation -mmacosx-version-min=26.0"
F="-framework VideoToolbox -framework CoreMedia -framework CoreVideo -framework CoreFoundation"; B=$O/T30VideoDecoder.bundle; mkdir -p "$B/Contents/MacOS"
clang++ $W -arch arm64e -mcpu=cortex-a55+pauth -fvisibility=hidden -bundle "$H/T30VideoDecoder.cpp" $F -framework IOKit -Wl,-no_adhoc_codesign -o "$B/Contents/MacOS/T30VideoDecoder" &
clang++ $W -arch arm64 -mcpu=cortex-a55 "$H/vtcheck.cpp" $F -o "$O/vtcheck" & 
wait %1; wait %2; cp "$B/Contents/MacOS/T30VideoDecoder" "$O/T30VideoDecoder.pac"; python3 "$H/plain.py" "$B/Contents/MacOS/T30VideoDecoder"      # plain.py says why
cp "$H/Info.plist" "$B/Contents/Info.plist"; plutil -lint -s "$B/Contents/Info.plist"; codesign -f -s - "$B" 2>/dev/null; codesign -f -s - "$O/vtcheck" 2>/dev/null
codesign --verify --strict "$B"; export PATH="$(dirname "$(xcrun -f llvm-objdump)"):$PATH"
for f in "$B/Contents/MacOS/T30VideoDecoder" "$O/vtcheck"; do lipo -archs "$f"; python3 "$H/../../tools/isa-check.py" "$f" | tail -1; codesign -dvvv "$f" 2>&1 | grep -E "^CDHash|flags"; done
nm -gU "$B/Contents/MacOS/T30VideoDecoder"
