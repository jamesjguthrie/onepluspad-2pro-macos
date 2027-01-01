#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# compile.sh   compiles T30Usb.cpp and T30Battery.cpp on this Mac, syntax and types only, with the public SDK's kernel headers.
# NOT the build recipe of the build host: the real compile there, with the kernel's own headers and -Werror, is still to come. Warnings are compared with the unpatched files.
set -e; cd "$(dirname "$0")"; D=$(mktemp -d); trap 'rm -rf "$D"' EXIT; mkdir "$D/a"; cp -R ../.. "$D/a/drivers"; ./tree.sh "$D/b"
SDK=$(xcrun --show-sdk-path); K=$SDK/System/Library/Frameworks/Kernel.framework/Headers
mkdir -p "$D/i/IOKit/hid"; : > "$D/i/IOKit/hid/IOHIDPrivateKeys.h"      # the SDK's IOHIDDevice.h names it and does not have it
cat > "$D/shim.h" <<'H'
#include <IOKit/IOTypes.h>
#include <sys/sysctl.h>
typedef uint64_t IOPMDriverAssertionID; typedef uint32_t IOPMDriverAssertionType, IOPMDriverAssertionLevel;
#ifndef SYSCTL_OID_MANUAL
#define SYSCTL_OID_MANUAL(parent, nbr, name, kind, a1, a2, handler, fmt, descr) struct sysctl_oid sysctl_##parent##_##name = { &sysctl_##parent##_children, { nullptr }, nbr, int(kind), a1, a2, #name, handler, fmt, descr, 0, 0 }
#endif
extern struct sysctl_oid_list sysctl__kern_children;
struct selinfo { void *made_up[8]; };
H
c() { clang++ -std=gnu++20 -arch arm64e -mkernel -nostdinc++ -fno-exceptions -fno-rtti -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -D__MACTYPES__ -DTARGET_OS_OSX=1 -I"$D/i" -I"$K" -isysroot "$SDK" -include "$D/shim.h" -Wall -Wextra -Wno-unused-parameter -Wno-sign-conversion -Wno-shorten-64-to-32 \
  -Wno-inconsistent-missing-override -fsyntax-only "$D/$1/drivers/$2.cpp" 2>&1 | grep -E '[A-Za-z0-9]*\.(cpp|h):[0-9]+:[0-9]+: (warning|error)|(fatal )?error:' | sed "s|$D/./drivers/||" > "$D/$1.$2" || true; }
bad=0; for n in T30Usb T30Battery; do for s in a b; do c $s $n & done; done; wait
for n in T30Usb T30Battery; do for s in a b; do sed -E 's/:[0-9]+:[0-9]+:/:/' "$D/$s.$n" | sort > "$D/$s.$n.s"; done
  echo "$n: unpatched $(grep -c error: "$D/a.$n" || true) errors, $(grep -c warning: "$D/a.$n" || true) warnings; patched $(grep -c error: "$D/b.$n" || true) errors, $(grep -c warning: "$D/b.$n" || true) warnings"
  if grep -q error: "$D/b.$n" || [ -n "$(comm -13 "$D/a.$n.s" "$D/b.$n.s")" ]; then cat "$D/b.$n"; bad=1; fi; done
[ $bad = 0 ] && echo "COMPILETEST: PASSED (types only, SDK headers)" || { echo "COMPILETEST: FAILED"; exit 1; }
