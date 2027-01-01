#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# The power button's helper (LaunchDaemon org.t30.powerkey, as root). T30Battery decides what a press means; this only does the one step the kernel has no call for:
# display sleep, which locks because the password is asked at once. Without this running a short press does nothing.
# Nobody else may read kern.t30_powerkey_wait: coming back to it tells the driver that the last command has ended.
# Off until the next start: sysctl -w machdep.t30_light=0, then sysctl -w kern.t30_powerkey=0. Off for good: launchctl disable system/org.t30.powerkey
K=kern.t30_powerkey
for i in {1..18}; do      # the driver may offer it later than launchd starts this. After 90 s: an image without it, end for good (exit 0: launchd leaves it)
  /usr/sbin/sysctl -n $K > /dev/null 2>&1 && break
  [ $i -lt 18 ] || exit 0
  /bin/sleep 5
done
/usr/sbin/sysctl -w $K=2 > /dev/null || exit 1      # launchd starts it again after 10 s
/usr/sbin/sysctl -w machdep.t30_light=2 > /dev/null 2>&1      # the panel's light goes off with the display. ONLY after the button works: it is what lights the panel if macOS hangs. An image without it: no matter
while :; do
  r=$(/usr/sbin/sysctl -n ${K}_wait 2> /dev/null) || { /bin/sleep 5; continue; }      # waits in the kernel, up to 60 s
  case $r in
    # neither command may take the button with it if it hangs: a signal after 20 or 10 s, 2 s later the hard one (the driver counts on 22 s at most, T30PowerKey.h kWakeStaleMs)
    1) /usr/bin/timeout -k 2 20 /usr/bin/pmset displaysleepnow;;
    2) /usr/bin/timeout -k 2 10 /usr/bin/caffeinate -u -t 2;;      # only if the display was still dark 1 s after the button
    0) ;;
    *) /bin/sleep 5;;
  esac
done
