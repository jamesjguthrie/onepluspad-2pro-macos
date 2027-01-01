#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# run.sh [TREE T30CASE]   the kernel's side and the service together (joined.cpp), at most 4 processes. Without arguments this repository's drivers and userland/t30case. DAYS=N: invented days for each of 3 processes
cd "$(dirname "$0")"; here=$PWD; D=${1:-$here/../../..}; T=${2:-$here/../../../../userland/t30case}; O=$(mktemp -d "${TMPDIR:-/tmp}/joined.XXXXXX"); trap 'rm -rf "$O"' EXIT; export O; mkdir -p "$O/s/tests"
cp "$D"/*.h "$O/s"; cp ../{bench,musb-model,mac-model}.h clock.h joined.cpp "$O/s/tests"
for f in dockRun dockWait; do sed -n "/^int $f(/,/^}/p" "$D/T30Usb.cpp"; done > "$O/s/tests/sysctls.inc"; [ "$(grep -c '^int dock' "$O/s/tests/sysctls.inc")" = 2 ] || { echo "the two sysctls are not in T30Usb.cpp"; exit 1; }
N="-fsanitize=address,undefined -fno-sanitize-recover=all -g"; F="-Wall -Wextra -Werror -Wno-unused-function -Wno-gnu-anonymous-struct"; L="-framework CoreFoundation -framework IOKit"
b() { clang -fexceptions -O1 $2 -Wall -Wextra -Wno-unused-function -I"$T" -c user.c -o "$O/$1.o" && clang++ -std=c++20 -O2 $2 $F -I"$D" -I"$T" "$O/s/tests/joined.cpp" "$O/$1.o" $L -o "$O/$1" || touch "$O/bad"; }
b joined "" & b joined-san "$N" & wait; [ -e "$O/bad" ] && exit 1
{ n=$("$O/joined"); for i in $(seq 0 $((n - 1))); do echo "joined-san $i"; done; for i in 1 2 3; do echo "joined days $i ${DAYS:-8}"; done; echo "joined-san days 4 1"; } |
  xargs -P 4 -L 1 sh -c 'f="$O/$(echo "$0 $*" | tr " " .).txt"; "$O/$0" "$@" > "$f" 2>&1 || { echo "$0 $* FAILED"; grep -m1 FAILED "$f"; grep -vE "^ *$|host: (conf|rep)" "$f" | tail -75 | cut -c1-260; touch "$O/bad"; }'
cat "$O"/joined*.txt | grep -E "passed|^  [a-zA-Z.]"; [ -e "$O/bad" ] && { echo "JOINED TEST: FAILED"; exit 1; }; echo "JOINED TEST: PASSED"
