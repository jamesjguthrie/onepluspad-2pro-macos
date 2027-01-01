#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# install.sh          Home/End = Command and the house key = Esc for good (LaunchDaemon org.t30.keys), over the USB command line..
# (each key is listed once per input device, so different keys are counted)
# install.sh remove   takes it away again. The mapping itself stays until the next restart
set -e; cd "$(dirname "$0")/../.."; H=userland/t30keys; T=/private/var/tmp; L=org.t30.keys; F=/Library/LaunchDaemons/$L.plist; B=/usr/local/t30/t30keys.sh
u() { local t=$1; shift; python3 tools/usb-shell.py -t "$t" "$*" < /dev/null | tr -d '\r'; return "${PIPESTATUS[0]}"; }; stop() { echo "STOP: $1"; exit 1; }
if [ "${1:-}" = remove ]; then
  u 15 "launchctl bootout system/$L 2> /dev/null; rm -f $F $B; sync; ls $F $B 2> /dev/null | wc -l | tr -d ' '" | tail -1 | grep -qx 0 || stop "something is left"
  echo "removed; the keys are as printed after the next restart"; exit
fi
for f in t30keys.sh $L.plist; do
  python3 tools/usb-push.py $H/$f $T/$f.in < /dev/null | tail -1
  u 15 "shasum -a 256 $T/$f.in | cut -c1-64" | grep -qx "$(shasum -a 256 $H/$f | cut -c1-64)" || stop "$f arrived wrong"
done
u 15 "launchctl bootout system/$L 2> /dev/null; mkdir -p /usr/local/t30; chown root:wheel $T/t30keys.sh.in $T/$L.plist.in; chmod 755 $T/t30keys.sh.in; chmod 644 $T/$L.plist.in; echo GOOD" | grep -q '^GOOD' || stop "owner and modes"
u 15 "mv $T/t30keys.sh.in $B && mv $T/$L.plist.in $F && sync && echo GOOD" | grep -q '^GOOD' || stop "putting the files in place"
u 20 "launchctl bootstrap system $F; echo rc \$?" | grep '^rc 0' || stop "launchctl bootstrap"
for i in 1 2 3 4 5 6; do sleep 2; n=$(u 15 "hidutil property --get UserKeyMapping | grep Src | sort -u | wc -l | tr -d ' ' | sed 's/^/NN /'" | grep '^NN ' | tail -1); echo "mapped keys: ${n#NN }"; [ "$n" = "NN 3" ] && break; [ $i -lt 6 ]; done || stop "the three keys are not mapped"
echo "installed"
