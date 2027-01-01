#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# test-live.sh BINARY   the real binary in its dry mode, in a folder of its own: files, signals, the command, the status. The kernel is the files line, refuse and commands there
B=$1; D=$(cd "$(mktemp -d)" && pwd -P); trap 'kill $P 2> /dev/null; rm -rf "$D"' EXIT; mkdir -p "$D"/private/var/{run,log}; K=$D/private/var/t30case; n=0; bad=0; q=1
t() { "$B" --dry "$D" "$@"; }
is() { n=$((n+1)); [ "$2" = "$3" ] || { bad=1; echo "  WRONG (live, $1): \"$2\", wanted \"$3\""; tail -3 "$D/private/var/log/t30case.log"; }; }
line() { q=$((q+1)); echo "v1 seq=$q case=$1 cable=$2 plug=$3 setups=$4 resets=$4 port=$5 left-ms=0 quiet-ms=${Q:-99999} proved=$6 cut=${7:-0} last=${L:-none} fails=0 backfeed=${8:-0}" > "$D/line.new"; mv "$D/line.new" "$D/line"; }
see() { for _ in $(seq 60); do grep -q "$2" "$D/$1" 2> /dev/null && return; sleep 0.1; done; is "never seen in $1: $2" no yes; }      # 6 s
f=private/var/run/t30case.status
start() { "$B" --dry "$D" run --after 0 & P=$!; }
stop() { kill -TERM $P; wait $P; is "ends with 0" $? 0; }
echo START-1 > "$D/boot"; echo 50 > "$D/battery"; t status > /dev/null; is "status without a service" $? 1
t run --after x 2> /dev/null; is "bad number" $? 64; t sometimes 2> /dev/null; is "bad word" $? 64
start; see $f state=no-kernel-part; see $f setting-why=nothing-set-yet; t status | grep -q 'does nothing'; is "status says so" $? 0; t run 2> /dev/null; is "a second one" $? 75
line 1 0 0 0 cable 0; see $f state=cable; is "nothing set: no command" "$(cat "$D/commands" 2> /dev/null)" ""
t auto | grep -q '5 V proof is missing'; is "auto says what is missing" $? 0; see $f why=5-volt-proof-missing; is "no command" "$(cat "$D/commands" 2> /dev/null)" ""
echo "proved 2027-01-01 test" > "$K/proved"; see commands passed-before; line 1 0 0 0 cable 1; see commands everyday; is "commands" "$(tr '\n' ',' < "$D/commands")" "passed-before,everyday 60,"; is "guard" "$(cat "$K/trying")" "v1 start=START-1 kind=trying"
line 1 0 0 0 case 1; see $f state=keyboard; line 1 1 1 0 case 1; see commands 'look 10'; line 1 1 1 1 looking 1; see $f on-the-cable=computer; see commands stop; line 1 1 1 1 cable 1; see $f why=a-computer-is-on-the-cable
: > "$D/commands"; line 1 0 1 0 cable 1; see commands everyday; line 1 0 1 0 case 1; see $f state=keyboard; Q=5 line 1 1 2 0 case 1; sleep 1; cat "$D/$f" "$D"/private/var/log/t30case.log | grep -qE "quiet|pause|typ"; is "when somebody typed is not told" $? 1; line 1 0 2 0 case 1
stop; is "stop at the end" "$(tail -1 "$D/commands")" stop; is "guard gone" "$(ls "$K" | sort)" "$(printf 'proved\nsetting')"
# killed hard in the first minute, then another start
line 1 0 0 0 cable 1; start; see "private/var/t30case/trying" START-1; kill -KILL $P; wait $P 2> /dev/null; echo START-2 > "$D/boot"; : > "$D/commands"; start; see $f why=crashed-last-time; is "crashes" "$(cat "$K/crashes")" "v1 early=1 skip=START-2 n=0 0 0 0"; is "no command" "$(cat "$D/commands")" ""
stop; start; sleep 1; see $f why=crashed-last-time; is "still none" "$(cat "$D/commands")" ""; t keyboard > /dev/null; is "setting" "$(cat "$K/setting")" "keyboard START-2"; see commands everyday; is "crashes away" "$(ls "$K/crashes" 2> /dev/null)" ""
line 1 0 0 0 case 1; see $f state=keyboard; t cable > /dev/null; see commands stop; line 1 0 0 0 cable 1; see $f state=cable; stop
# nearly empty in the first minute: the next start stays with the cable, nothing is counted. Then a kernel that says "full"
# ... unless it has been charged since: then the keyboard comes on at once
printf 'v1 start=OLD0 kind=low-trying\n' > "$K/trying"; echo auto > "$K/setting"; : > "$D/commands"; line 1 0 0 0 cable 1; start; see commands everyday; line 1 0 0 0 case 1; see $f state=keyboard; is "low-trying, charged: not skipped, not counted" "$(cut -d' ' -f2-4 "$K/crashes")" "early=0 skip=- n=0"; line 1 0 0 0 cable 1; stop
echo 4 > "$D/battery"; printf 'v1 start=OLD0 kind=low-trying\n' > "$K/trying"; echo auto > "$K/setting"; line 1 0 0 0 cable 1; start; see $f why=crashed-last-time; is "low-trying: skipped, not counted" "$(cut -d' ' -f2-4 "$K/crashes")" "early=0 skip=START-2 n=0"; : > "$D/commands"; t auto > /dev/null; see commands everyday; line 1 0 0 0 case 1; see $f state=keyboard
L=full line 1 0 0 0 cable 1; see $f why=too-many-old; t status | grep -q "too many devices"; is "full: status says restart" $? 0; stop
# the setting "keyboard" in the next start; a cut; voltage
t keyboard > /dev/null; echo START-3 > "$D/boot"; line 0 0 0 0 cable 1; start; see $f setting=auto; line 1 0 0 0 cable 0 1; see $f why=cut-until; t status | grep -q restart; is "cut: status says restart" $? 0
line 1 0 0 0 cable 0 1 1; see $f setting=cable; is "proof away" "$(ls "$K/proved" 2> /dev/null)" ""; is "why" "$(cat "$K/setting")" "cable voltage-came-back"; echo nonsense > "$D/line"; see $f why=kernel-line; stop
printf 'v1 start=OLD1 kind=good\n' > "$K/trying"; t auto > /dev/null; is "an old guard goes" "$(ls "$K/trying" 2> /dev/null)" ""; printf 'v1 start=OLD1 kind=low\n' > "$K/trying"; echo junk > "$K/setting"; line 1 0 0 0 cable 1; start; see $f setting-why=file-not-readable; is "empty battery: not counted" "$(cut -d' ' -f2,4 "$K/crashes")" "early=0 n=0"; stop
chmod 500 "$K"; t auto > /dev/null 2>&1; r=$?; chmod 755 "$K"; is "can not write" $r 74
[ $bad = 0 ] && echo "live: $n checks, 0 wrong"; exit $bad
