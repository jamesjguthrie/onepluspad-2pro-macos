#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# install.sh [check | remove]   the keyboard case's service on the tablet, over the USB command line.. No image, no restart.
# It switches NOTHING on: the setting is "cable" afterwards, also when it was another one before. On: t30case auto, its own yes.
# check: only looks: are these files the ones on the tablet, does the service run, what does it say. remove: port to the cable, service and files away; the 5 V proof stays (it was measured, not installed).
set -e; cd "$(dirname "$0")"; S=$PWD; O=$S/build; cd "${ROOT:-../..}"; T=/private/var/tmp; L=org.t30.case; P=/Library/LaunchDaemons/$L.plist; B=/usr/local/t30/t30cased; C=/usr/local/bin/t30case; K=/private/var/t30case
u() { local t=$1; shift; python3 tools/usb-shell.py -t "$t" "$*" < /dev/null | tr -d '\r'; return "${PIPESTATUS[0]}"; }
stop() { echo "STOP: $1"; exit 1; }
sum() { shasum -a 256 "$1" | cut -c1-64; }
same() { u 15 "shasum -a 256 $2 | cut -c1-64" | grep -qx "$(sum "$1")"; }
out() { u 25 "launchctl bootout system/$L 2> /dev/null; for i in 1 2 3 4 5 6 7 8 9 10 11 12; do launchctl print system/$L > /dev/null 2>&1 || break; sleep 1; done; launchctl print system/$L > /dev/null 2>&1 || echo OUT" | grep -q '^OUT' || stop "the old service does not end"; }
check() {
  same "$O/t30cased" $B || stop "$B is not the file built here"; same "$S/$L.plist" $P || stop "$P is not ours"
  u 15 "launchctl print system/$L 2> /dev/null | grep -v 'job state' | grep -c 'state = running'" | grep -qx 1 || stop "the service does not run"
  u 15 "$C status" || stop "the service does not write its status"
}
case "${1:-}" in
  check) check; echo "the service is there"; exit;;
  remove)
    u 15 "[ -x $C ] && $C cable > /dev/null; true" || stop "no answer from the tablet"
    out      # its end sends "stop" and takes the guard file away
    u 10 "rm -f $P $B $C $K/setting $K/trying $K/crashes $K/*.new" || stop "files 1"
    u 10 "rm -f /private/var/run/t30case.status /private/var/run/t30case.status.new /private/var/run/t30cased.lock /private/var/log/t30case.log /private/var/log/t30case.log.1; sync" || stop "files 2"
    u 10 "ls $P $B $C $K/setting $K/trying $K/crashes 2> /dev/null | wc -l | tr -d ' '" | grep -qx 0 || stop "something is left"
    echo "removed"; exit;;
  "") ;;
  *) stop "usage: install.sh [check | remove]";;
esac
bash "$S/build.sh"
u 10 "sysctl -n kern.t30_dock_wait | cut -c1-7" | grep -q '^v1 seq=' || stop "this image has no kern.t30_dock_wait: the service could do nothing"
for f in "$O/t30cased" "$S/$L.plist"; do
  n=$T/$(basename "$f").in; python3 tools/usb-push.py "$f" "$n" < /dev/null | tail -1; same "$f" "$n" || stop "$n arrived wrong"
done
u 15 "codesign --verify --strict $T/t30cased.in && plutil -lint $T/$L.plist.in > /dev/null && echo GOOD" | grep -q '^GOOD' || stop "signature or plist"
old=$(u 10 "cut -d' ' -f1 $K/setting 2> /dev/null | sed 's/^/WAS /'" | grep '^WAS ' | tail -1) || true
out
u 15 "mkdir -p /usr/local/t30 /usr/local/bin $K && chmod 755 $K && echo cable installed > $K/setting && chmod 644 $K/setting && sync && echo GOOD" | grep -q '^GOOD' || stop "the setting"      # before the service can read another one
u 15 "chown root:wheel $K $K/setting $T/t30cased.in $T/$L.plist.in && chmod 755 $T/t30cased.in && chmod 644 $T/$L.plist.in && echo GOOD" | grep -q '^GOOD' || stop "owner and modes"
# removed first: a new file, never new bytes in a file that has run (the kernel keeps the old signature)
u 15 "rm -f $B $P && mv $T/t30cased.in $B && mv $T/$L.plist.in $P && ln -sfh $B $C && sync && echo GOOD" | grep -q '^GOOD' || stop "putting the files in place"
u 20 "launchctl enable system/$L; launchctl bootstrap system $P; echo rc \$?" | grep '^rc 0' || stop "launchctl bootstrap"
sleep "${PAUSE:-3}"; check
u 10 "cat $K/setting" | grep -qx 'cable installed' || stop "the setting is not cable"
case "$old" in "" | "WAS cable") ;; *) echo "before, the setting was ${old#WAS }";; esac
echo "installed, nothing is switched on. On: t30case auto (as root on the tablet)"
