#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# install.sh [remove]   the sound service on the tablet, over the USB command line. It does not switch sound on now: that is `t30sound on`, or the next start.
set -e; cd "$(dirname "$0")/../.."; S=userland/t30sound; T=/private/var/tmp; L=org.t30.sound; P=/Library/LaunchDaemons/$L.plist; B=/usr/local/t30/t30sound; K=/private/var/t30sound
u() { local t=$1; shift; python3 tools/usb-shell.py -t "$t" "$*" < /dev/null | tr -d '\r'; return "${PIPESTATUS[0]}"; }
stop() { echo "STOP: $1"; exit 1; }
if [ "${1:-}" = remove ]; then u 20 "launchctl bootout system/$L 2> /dev/null; rm -f $P $B /usr/local/bin/t30sound; rm -rf $K; sync; sysctl -w kern.t30_audio=0 > /dev/null; echo REMOVED" | grep '^REMOVED' || stop "remove"; exit; fi
bash $S/test.sh > /dev/null 2>&1 || stop "the script's own test"
u 10 "ls $P $B 2> /dev/null | wc -l | tr -d ' '" | grep -qx 0 || echo "an older one is replaced"
for f in t30sound.sh $L.plist; do python3 tools/usb-push.py "$S/$f" "$T/$f.in" < /dev/null | grep 'matches' || stop "$f did not arrive"; done
u 15 "plutil -lint $T/$L.plist.in > /dev/null && bash -n $T/t30sound.sh.in && echo GOOD" | grep -q '^GOOD' || stop "syntax"
u 15 "mkdir -p /usr/local/t30 /usr/local/bin $K && chmod 755 $K && chown root:wheel $T/t30sound.sh.in $T/$L.plist.in $K && chmod 755 $T/t30sound.sh.in && chmod 644 $T/$L.plist.in && echo GOOD" | grep -q '^GOOD' || stop "owner and mode"
u 15 "rm -f $B $P && mv $T/t30sound.sh.in $B && mv $T/$L.plist.in $P && ln -sfh $B /usr/local/bin/t30sound && launchctl enable system/$L && sync && echo GOOD" | grep -q '^GOOD' || stop "putting the files in place"
u 10 "ls -ln $B $P /usr/local/bin/t30sound"; echo "installed: begins at the next start"
