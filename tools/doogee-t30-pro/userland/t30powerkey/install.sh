#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# install.sh          the button's helper on the tablet, over the USB command line. Only on an image that has kern.t30_powerkey. From then on a short press locks.
#                     Stops if macOS does not ask for the password at once after the display went off: the button would only darken then.
# install.sh lock     only looks at that setting
# install.sh remove   takes the helper away; first the panel's light is left on again (without the button nothing could light it if macOS hangs)
set -e; cd "$(dirname "$0")/../.."; H=userland/t30powerkey; T=/private/var/tmp; L=org.t30.powerkey; F=/Library/LaunchDaemons/$L.plist; B=/usr/local/t30/t30powerkey.sh
u() { local t=$1; shift; python3 tools/usb-shell.py -t "$t" "$*" < /dev/null | tr -d '\r'; return "${PIPESTATUS[0]}"; }; stop() { echo "STOP: $1"; exit 1; }
if [ "${1:-}" = remove ]; then
  u 15 "sysctl -w machdep.t30_light=0 2> /dev/null; launchctl bootout system/$L 2> /dev/null; sysctl -w kern.t30_powerkey=0; rm -f $F $B; sync; ls $F $B 2> /dev/null | wc -l | tr -d ' '" | tail -1 | grep -qx 0 || stop "something is left"
  echo "removed, the button is not read any more"; exit
fi
# the setting belongs to the user at the screen, so it is asked as that user; the name is not shown
now=$(u 25 'C=$(stat -f %Su /dev/console); if [ "$C" = root ]; then echo "LK nobody is logged in"; else launchctl asuser $(id -u "$C") sudo -u "$C" sysadminctl -screenLock status 2>&1 | grep -o "screenLock.*" | sed "s/^/LK /"; fi' | grep '^LK ' | tail -1 | cut -c4-) || true
echo "tablet: ${now:-no answer about the screen lock}"
[ "$now" = "screenLock delay is immediate" ] || stop "a short press would not lock at once. The user sets System Settings > Lock Screen > Require password after ... display is turned off: Immediately"
[ "${1:-}" != lock ] || exit 0
u 10 "sysctl -n kern.t30_powerkey_state" | grep -q '^v1 ' || stop "this image has no kern.t30_powerkey_state"
for f in t30powerkey.sh $L.plist; do
  python3 tools/usb-push.py $H/$f $T/$f.in < /dev/null | tail -1
  u 15 "shasum -a 256 $T/$f.in | cut -c1-64" | grep -qx "$(shasum -a 256 $H/$f | cut -c1-64)" || stop "$f arrived wrong"
done
u 15 "launchctl bootout system/$L 2> /dev/null; mkdir -p /usr/local/t30; chown root:wheel $T/t30powerkey.sh.in $T/$L.plist.in; chmod 755 $T/t30powerkey.sh.in; chmod 644 $T/$L.plist.in; echo GOOD" | grep -q '^GOOD' || stop "owner and modes"
u 15 "mv $T/t30powerkey.sh.in $B && mv $T/$L.plist.in $F && sync && echo GOOD" | grep -q '^GOOD' || stop "putting the files in place"
u 20 "launchctl bootstrap system $F; echo rc \$?" | grep '^rc 0' || stop "launchctl bootstrap"
for i in 1 2 3 4 5 6; do sleep 2; u 10 "sysctl -n kern.t30_powerkey_state" | grep 'mode=2 .*helper=1' && break; [ $i -lt 6 ]; done || stop "the helper does not wait in the kernel"
echo "installed"
