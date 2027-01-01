#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# build.sh [test | mutants]   build/t30cased for the tablet, as userland/t30wifi/build.sh: arm64e, nothing newer than its processor, no pointer authentication left, signed ad hoc. Compiles only.
# test: the tests on this Mac instead (rules, invented days, the real binary in dry mode, the installer); at most 4 processes. mutants: deliberate mistakes that the tests must notice
set -e; cd "$(dirname "$0")"; S=$PWD; O=$S/build; R=$(cd ../..; pwd); mkdir -p "$O"; W="-Wall -Wextra -Werror -Wshadow -Wno-unused-function"; L="-framework CoreFoundation -framework IOKit"
if [ "${1:-}" = mutants ]; then exec python3 "$S/mutants.py"; fi
if [ "${1:-}" = test ]; then
  N="-fsanitize=address,undefined -fno-sanitize-recover=all -g"; bad=0
  clang++ -std=c++20 -O2 $W test.cpp -o "$O/test"; clang++ -std=c++20 -O1 $N $W test.cpp -o "$O/test-san"; clang -O1 $N $W t30case.c $L -o "$O/t30cased-san"
  "$O/test" rules || bad=1; "$O/test-san" rules > /dev/null || { echo "rules WRONG with sanitizers"; bad=1; }
  pids=; for i in 1 2 3; do "$O/test" days $i "${DAYS:-1500}" > "$O/days$i.txt" 2>&1 & pids="$pids $!"; done; "$O/test-san" days 99 150 > "$O/days-san.txt" 2>&1 & pids="$pids $!"
  for p in $pids; do wait $p || bad=1; done; cat "$O"/days[123].txt "$O/days-san.txt"
  bash test-live.sh "$O/t30cased-san" || bad=1; bash test-install.sh || bad=1
  [ $bad = 0 ] && echo "ALL GOOD" || echo "NOT GOOD"; exit $bad
fi
T=$O/t30cased; rm -f "$T"; clang -arch arm64e -mcpu=cortex-a55+pauth -mmacosx-version-min=14.0 -Os $W t30case.c $L -o "$T"
codesign --remove-signature "$T"; python3 "$R/userland/t30vt/plain.py" "$T"; codesign -f -s - -i org.t30.case "$T"; codesign --verify --strict "$T"
OBJDUMP=${OBJDUMP:-/opt/homebrew/opt/llvm/bin/llvm-objdump} python3 "$R/tools/isa-check.py" "$T"
plutil -lint org.t30.case.plist > /dev/null; shasum -a 256 "$T"
