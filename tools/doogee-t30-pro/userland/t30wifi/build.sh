#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# build.sh [test]   build/t30wifi/t30wifid for the tablet: arm64e, nothing newer than its processor, no pointer authentication left, signed ad hoc.
# test: builds and runs the tests on this Mac instead (rules, random days in 10 processes, the real binary in dry mode); about a minute.
set -e; cd "$(dirname "$0")/../.."; O=build/t30wifi; S=userland/t30wifi; mkdir -p $O; W="-Wall -Wextra -Werror -Wshadow -Wno-unused-function"; L="-framework CoreFoundation -framework IOKit"
if [ "${1:-}" = test ]; then
  N="-fsanitize=address,undefined -fno-sanitize-recover=all -g"
  clang++ -std=c++20 -O2 $W $S/test.cpp -o $O/test & a=$!; clang++ -std=c++20 -O1 $N $W $S/test.cpp -o $O/test-san & b=$!; clang -O1 $N $W -include $S/test-trace.h $S/t30wifid.c $L -o $O/t30wifid-san & c=$!
  wait $a; wait $b; wait $c; bad=0
  $O/test rules || bad=1; $O/test-san rules > /dev/null || { echo "rules WRONG with sanitizers"; bad=1; }
  pids=; for i in $(seq 10); do $O/test days $i "${DAYS:-1100}" > $O/days$i.txt 2>&1 & pids="$pids $!"; done; $O/test-san days 99 60 > $O/days-san.txt 2>&1 & pids="$pids $!"
  for p in $pids; do wait $p || bad=1; done; cat $O/days*.txt
  D=$(mktemp -d $PWD/$O/dry.XXXXXX); D=$(cd "$D"; pwd -P); $O/test-san live "$D" "$PWD/$O/t30wifid-san" && rm -rf "$D" || { echo "dry run WRONG, its files: $D"; bad=1; }
  bash $S/test-install.sh || bad=1
  [ $bad = 0 ] && echo "ALL GOOD" || echo "NOT GOOD"; exit $bad
fi
T=$O/t30wifid; rm -f $T; clang -arch arm64e -mcpu=cortex-a55+pauth -mmacosx-version-min=14.0 -Os $W $S/t30wifid.c $L -o $T
codesign --remove-signature $T; python3 userland/t30vt/plain.py $T; codesign -f -s - -i org.t30.wifi $T; codesign --verify --strict $T
OBJDUMP=${OBJDUMP:-/opt/homebrew/opt/llvm/bin/llvm-objdump} python3 tools/isa-check.py $T
plutil -lint $S/org.t30.wifi.plist > /dev/null; shasum -a 256 $T
