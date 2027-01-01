#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# guards.sh   the real t30wifid.c (sanitizers, --dry) with real files: both guards of one earlier start, of two different ones, a broken one; `t30wifi menu N` with and without a driver that has the menu. No radio: /link says ready-made lines.
# Every case has a new folder of its own; they stay in the system's temporary folder, which macOS clears itself.
set -u; cd "$(dirname "$0")/../../.."; T=$(mktemp -d) || exit 1; T=$(cd "$T" && pwd -P); P=; bad=0; n=0; S=userland/t30wifi
clang -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all $S/t30wifid.c -framework CoreFoundation -framework IOKit -o "$T/t30wifi" || exit 1
is() { n=$((n + 1)); [ "$2" = "$3" ] || { bad=1; echo "  WRONG (guards, $1): \"$2\", wanted \"$3\""; }; }
new() {      # TRYING MENU-TRYING
  c=$((${c:-0} + 1)); D=$T/$c; K=$D/private/var/t30wifi; mkdir -p "$K" "$D/private/var/run" "$D/private/var/log"
  printf '#!/bin/sh\necho $1 >> "%s/commands"\n' "$D" > "$D/driver"; chmod 755 "$D/driver"; echo "THIS 5000 0" > "$D/boot"; echo 2500 > "$D/temperature"
  echo "v1 off gen=0 lost=0 reason=0 in=0 left=0 busy=0" > "$D/link"; echo "v1 mode=0 net=0 power=1 air=0 powers=0 asks=0 joins=0 want=-" > "$D/menu"
  [ -z "$1" ] || echo "$1" > "$K/trying"; [ -z "$2" ] || echo "$2" > "$K/menu-trying"; }
look() {      # NAME TRYING MENU-TRYING state-wanted files-left
  new "$2" "$3"; echo on > "$K/on"; printf 'ssid=x\n' > "$K/profile"; echo 1 > "$K/menu"
  "$T/t30wifi" run --dry "$D" --after 9999999 2> "$D/err" & P=$!; sleep 1; kill $P; wait $P 2> /dev/null
  is "$1: state" "$(sed -n 's/^state=//p' "$D/private/var/run/t30wifi.status")" "$4"; is "$1: files" "$([ -e "$K/trying" ] && echo t)$([ -e "$K/menu-trying" ] && echo m)" "$5"; is "$1: errors" "$(cat "$D/err")" ""; }
A="v1 boottime=100 start=AAAA at=5" B="v1 boottime=200 start=BBBB at=5"
look "one earlier start" "$A" "$A" waiting m
look "one earlier start, the clock was set between" "$A" "v1 boottime=101 start=AAAA at=9" waiting m
look "two earlier starts" "$B" "$A" frozen-guard tm
look "the same second, another name" "$A" "v1 boottime=100 start=CCCC at=5" frozen-guard tm
look "no names, the same time" "v1 boottime=100 start=- at=5" "v1 boottime=100 start=- at=7" waiting m
look "only the radio's" "$A" "" frozen-guard t
look "a broken one" "$A" "nonsense" frozen-guard tm
look "two broken ones" "x" "x" frozen-guard tm
cli() { new "$2" "$3"; [ -z "${4:-}" ] || mv "$D/menu" "$D/menu.away"; out=$("$T/t30wifi" --dry "$D" menu "$1" 2>&1); rc=$?; files=$(ls "$K" | tr '\n' ' '); }
cli 1 "$A" "$A"; is "menu 1" "$rc $(cat "$K/menu") $files" "0 1 menu trying "; is "menu 1 speaks of on" "$(grep -c 't30wifi on' <<< "$out")" 1
cli 1 "" ""; is "menu 1, no block" "$rc $(grep -c 't30wifi on' <<< "$out")" "0 0"
cli 1 "" "$A" away; is "menu 1 without the driver's part" "$rc $files" "69 menu-trying "
cli 2 "" "" away; is "menu 2 without it" "$rc $files" "69 "
cli 0 "" "" away; is "menu 0 without it" "$rc $(cat "$K/menu")" "0 0"
[ $bad = 0 ] && echo "guards: $n checks, 0 wrong"; exit $bad
