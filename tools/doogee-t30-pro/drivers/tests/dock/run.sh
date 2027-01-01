#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# run.sh   the host tests of the keyboard case's kernel side on this Mac, about 3 minutes, at most 4 processes: the headers and drivers are the live ones (tree.sh)
cd "$(dirname "$0")"; O=$(mktemp -d "${TMPDIR:-/tmp}/pogo-d.XXXXXX"); trap 'rm -rf "$O"' EXIT; export O
./tree.sh "$O/tree" || exit 1; D=$O/tree/drivers; mkdir -p "$O/s/tests"; cp "$D"/*.h "$O/s"; cp ./*.h ./*.cpp "$O/s/tests"; bad=0
build() { clang++ -std=c++20 -O1 -g -fno-omit-frame-pointer -fsanitize=$2 -fno-sanitize-recover=all -Wall -Wextra -Werror -I"$D" -o "$O/$1-${2%%,*}" "$O/s/tests/$1.cpp" || touch "$O/bad"; }
for t in findings pogo-host faults padlock everyday; do build $t address,undefined & done; wait; for t in keys glue; do build $t thread & done; build keys address,undefined & build glue address,undefined & wait; [ -e "$O/bad" ] && exit 1
{ for t in findings faults glue everyday; do for i in $(seq 0 $(($("$O/$t-address") - 1))); do echo "$t-address $i"; done; done; for i in $(seq 0 $(($("$O/glue-address") - 1))); do echo "glue-thread $i"; done; echo pogo-host-address; echo padlock-address; echo keys-address; echo keys-thread; } |
  xargs -P 4 -L 1 sh -c 'f="$O/$0.$1.txt"; "$O/$0" $1 > "$f" 2>&1 || { echo "$0 $1 FAILED"; grep -m3 -E "FAILED|runtime error|ERROR|WARNING" "$f" | cut -c1-300; touch "$O/bad"; }'
cat "$O"/padlock*.txt "$O"/keys-*.txt "$O"/pogo-host*.txt; grep -h -c passed "$O"/glue-*.txt | awk '{n += $1} END {print n " glue cases passed"}'; grep -l . "$O"/findings-*.txt | wc -l | awk '{print $1 " findings run"}'; grep -h passed "$O"/faults-*.txt "$O"/everyday-*.txt
python3 drivers.py || bad=1; ./compile.sh || bad=1; [ -e "$O/bad" ] && bad=1
[ $bad = 0 ] && echo "ALL HOST TESTS OF THE KEYBOARD CASE (KERNEL SIDE): PASSED" || echo "HOST TESTS OF THE KEYBOARD CASE (KERNEL SIDE): FAILED"; exit $bad
