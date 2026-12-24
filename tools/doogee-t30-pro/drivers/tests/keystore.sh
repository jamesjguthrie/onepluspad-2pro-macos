#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# keystore.sh REPO OUTDIR   upstream's host tests of the software AppleKeyStore (REPO/drivers/common/platform/tests) run against our copy, drivers/keystore
set -e; H=$(cd "$(dirname "$0")/.." && pwd); R=$(cd "$1" && pwd); mkdir -p "$2"; O=$(cd "$2" && pwd); T=$R/drivers/common/platform/tests; S=${SSL:-/opt/homebrew/opt/openssl@3}
mkdir -p "$O/common/tests" "$O"/host/{IOKit,kern,libkern/c++,libkern/crypto,mach,sys}; cp "$T"/*.h "$T/keystore.cpp" "$O/common/tests/"; cp "$H/keystore/KeyStoreStandIn.cpp" "$O/common/"
for h in $(grep -o '#include <[^>]*>' "$H/keystore/KeyStoreStandIn.cpp" | sed 's/.*<//; s/>//' | grep -v '^string.h$'); do mkdir -p "$O/host/$(dirname "$h")"; echo '#include "KeyStoreHostFixture.h"' > "$O/host/$h"; done
clang++ -std=c++17 -Wall -Wextra -Werror -Wno-macro-redefined -DKEYSTORE_HOST_TEST -pthread -fsanitize=address,undefined -fno-sanitize-recover=all -I"$O/host" -I"$O/common/tests" -I"$S/include" "$O/common/tests/keystore.cpp" -L"$S/lib" -lcrypto -o "$O/t"
cd "$R"; "$O/t"; echo "key store host tests: passed"
