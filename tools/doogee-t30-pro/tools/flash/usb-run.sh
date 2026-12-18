#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# One start of slot a with the live log over USB. ASK THE USER BEFORE. usage: usb-run.sh NAME   (after run-on-tablet.sh write IMAGE)
# LIMIT=SECONDS (default 480): how long to wait for Android, more for an image with a later restart
# The log goes to work/usb/live.log (the user follows it with tail -F), afterwards a copy to work/usb/NAME.log
cd "$(dirname "$0")/../.." || exit 1; [ -n "${1:-}" ] && [ ! -e "work/usb/$1.log" ] || { echo "a new NAME is needed"; exit 2; }
: > work/usb/live.log; rm -f work/usb/live.log.before; python3 tools/usb-log.py work/usb/live.log $((${LIMIT:-480}-20)) > /dev/null 2> work/usb/live.err & r=$!
LIMIT=${LIMIT:-480} tools/flash/run-on-tablet.sh boot 2>&1 | tail -4; kill $r 2>/dev/null; wait $r 2>/dev/null
cp work/usb/live.log "work/usb/$1.log"; chmod 600 work/usb/*.log*; cat work/usb/live.err; grep -aE 'TEST: (PASSED|FAILED)|^panic|REFUSED|saving the log|WRITABLE|not allowed|UFSWRITE' "work/usb/$1.log" | cut -c1-180
