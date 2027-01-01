#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# test.sh   the start-up script against an invented sysctl, on this Mac
set -u; cd "$(dirname "$0")"; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; bad=0
cat > "$T/sysctl" <<'S'
#!/bin/bash
d=$(dirname "$0"); [ -e "$d/none" ] && exit 1
case "$*" in "-n vm.global_user_wire_limit") cat "$d/limit" 2>/dev/null; exit;; "-w vm.global_user_wire_limit="*) echo "${2#*=}" > "$d/limit"; echo x >> "$d/lw"; exit;; esac
if [ "$1" = -w ]; then echo "${2#*=}" >> "$d/calls"; [ -e "$d/k/trying" ] || echo unguarded >> "$d/calls"; [ -e "$d/hang" ] && kill -9 $PPID; n=$(cat "$d/fails" 2>/dev/null || echo 0); [ "$n" -gt 0 ] && { echo $((n-1)) > "$d/fails"; echo -1 > "$d/r"; exit 1; }; echo 1 > "$d/r"; exit; fi
case "$2" in kern.t30_audio) cat "$d/r";; *) echo "state $(cat "$d/r" 2>/dev/null)";; esac
S
chmod +x "$T/sysctl"; run() { T30SOUND=$T/k SYSCTL=$T/sysctl PAUSE=0 WAIT=0 bash ./t30sound.sh "$@" > "$T/out" 2>&1; }
new() { rm -rf "$T/k" "$T/calls" "$T/fails" "$T/hang" "$T/none" "$T/r"; mkdir "$T/k"; }
is() { local got; got=$(tr '\n' ' ' < "$T/calls" 2>/dev/null); local g=false; [ -e "$T/k/trying" ] && g=true; if [ "$got" = "$2" ] && [ $g = "${3:-false}" ]; then echo "good   $1"; else echo "WRONG  $1: calls '$got', trying $g"; bad=1; fi; }
new; run run; is "a start" "70 "
new; echo 2 > "$T/fails"; run run; is "good at the third try" "70 70 70 "
new; echo 9 > "$T/fails"; run run; is "never good: three tries, then an end" "70 70 70 "
new; : > "$T/hang"; run run; is "the tablet freezes in the try" "70 " true; rm "$T/hang" "$T/calls"; run run; is "the next start leaves it alone" "" true; run on; is "on tries again" "70 "
new; : > "$T/none"; run run; is "an image without the driver" ""
new; run off; rm -f "$T/calls"; run run; is "switched off stays off" ""; run on; run run; is "and on again" "70 70 "
lim() { local g w; g=$(cat "$T/limit" 2>/dev/null); w=$(wc -l < "$T/lw" 2>/dev/null | tr -d ' '); if [ "$g" = "$2" ] && [ "${w:-0}" = "$3" ]; then echo "good   $1"; else echo "WRONG  $1: limit '$g', written ${w:-0} times"; bad=1; fi; }
nl() { new; rm -f "$T/limit" "$T/lw"; }
nl; echo 3407452569 > "$T/limit"; run run; lim "the limit for locked memory is raised" 5200000000 1; is "and the sound comes on" "70 "
nl; echo 6000000000 > "$T/limit"; run run; lim "a higher limit stays" 6000000000 0
nl; echo 3407452569 > "$T/limit"; run off; run run; lim "raised with our sound off too" 5200000000 1
nl; run run; lim "no such limit: nothing written" "" 0; is "and the sound comes on" "70 "
[ $bad = 0 ] && echo "ALL GOOD" || echo "NOT GOOD"; exit $bad
