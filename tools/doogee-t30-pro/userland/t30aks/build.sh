#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# build.sh OUTDIR   t30aks (as any program) and t30aks-ent (with the entitlements of loginwindow and secd for the key store; for tests only)
set -e; H=$(cd "$(dirname "$0")" && pwd); O=${1:?outdir}; mkdir -p "$O"
clang -O2 -Wall -Wextra -arch arm64 -mcpu=cortex-a55 -mmacosx-version-min=26.0 "$H/t30aks.c" -framework IOKit -framework CoreFoundation -o "$O/t30aks"; cp "$O/t30aks" "$O/t30aks-ent"
E=$(mktemp); printf '<?xml version="1.0" encoding="UTF-8"?>\n<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">\n<plist version="1.0"><dict><key>com.apple.keystore.device</key><true/><key>com.apple.keystore.access-keychain-keys</key><true/></dict></plist>\n' > "$E"
codesign -f -s - "$O/t30aks" 2>/dev/null; codesign -f -s - --entitlements "$E" "$O/t30aks-ent" 2>/dev/null; rm -f "$E"; export PATH="$(dirname "$(xcrun -f llvm-objdump)"):$PATH"
for f in t30aks t30aks-ent; do codesign -dvvv "$O/$f" 2>&1 | grep ^CDHash; python3 "$H/../../tools/isa-check.py" "$O/$f" | tail -1; done
