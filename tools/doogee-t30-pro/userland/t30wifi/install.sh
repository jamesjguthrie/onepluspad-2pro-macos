#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# install.sh [adopt | remove]   the Wi-Fi service on the tablet, over the USB command line. No image, no restart. It does NOT switch Wi-Fi on: that is `t30wifi on`.
# If Wi-Fi runs already by hand (on.sh), the new service would switch it off, because nobody has asked it for Wi-Fi: this stops and says so. adopt: does what `t30wifi on` does
# before the service begins, so that it takes the running connection over.
# remove: radio off, service and all its files away; the network that was stored, the supplicant and the firmware files stay.
# Each command is short and ends by itself: the tablet's terminal holds 1 KB while one runs.
set -e; cd "$(dirname "$0")/../.."; O=build/t30wifi; S=userland/t30wifi; T=/private/var/tmp; L=org.t30.wifi; P=/Library/LaunchDaemons/$L.plist; B=/usr/local/t30/t30wifid; K=/private/var/t30wifi
u() { local t=$1; shift; python3 tools/usb-shell.py -t "$t" "$*" < /dev/null | tr -d '\r'; return "${PIPESTATUS[0]}"; }
stop() { echo "STOP: $1"; exit 1; }
if [ "${1:-}" = remove ]; then
  u 15 "[ -x $B ] && $B off; true" || stop "no answer from the tablet"
  for i in $(seq 15); do u 10 "sysctl -n kern.t30_wifi_link | cut -d' ' -f2" | grep -q '^off' && break; sleep 2; done      # a start-up under way ends first
  u 20 "launchctl bootout system/$L 2> /dev/null; for i in 1 2 3 4 5 6 7 8; do launchctl print system/$L > /dev/null 2>&1 || break; sleep 1; done; pkill -x t30supplicant; true" || stop "bootout"
  u 40 "sysctl -w kern.t30_wifi=0 > /dev/null && echo RADIO OFF" | grep '^RADIO OFF' || stop "the radio did not take 0: look at kern.t30_wifi_state (a restart switches it off too)"
  u 10 "rm -f $P $B /usr/local/bin/t30wifi $K/on $K/trying $K/starts; rm -f $K/on.new $K/trying.new $K/starts.new" || stop "files 1"
  u 10 "rm -f $K/menu $K/menu-trying $K/menu-off $K/menu-owner; rm -f $K/menu.new $K/menu-trying.new $K/menu-off.new $K/menu-owner.new" || stop "files 3"      # en1 is an Ethernet interface again from the next start of macOS on
  u 10 "rm -f /private/var/run/t30wifi.status /private/var/run/t30wifid.lock /private/var/log/t30wifi.log /private/var/log/t30wifi.log.1; sync" || stop "files 2"
  u 10 "ls $P $B /usr/local/bin/t30wifi 2> /dev/null | wc -l | tr -d ' '" | grep -qx 0 || stop "something is left"
  echo "removed"; exit
fi
[ -z "${1:-}" ] || [ "$1" = adopt ] || stop "usage: install.sh [adopt | remove]"
link() { u 10 "sysctl -n kern.t30_wifi_link" | grep '^v1 ' | tail -1; }
wantedOrOff() {      # LINE: the radio is off, or Wi-Fi is wanted, or we are told to make it so
  case "$1" in "v1 off "*) return;; "v1 "*) ;; *) stop "kern.t30_wifi_link can not be read";; esac
  [ "${2:-}" = adopt ] || u 10 "ls $K/on 2> /dev/null | wc -l | tr -d ' '" | grep -qx 1 || stop "Wi-Fi runs by hand ($(cut -d' ' -f2 <<< "$1")) and the service would switch it off. Take it over: install.sh adopt. Or switch it off first: net.sh off"
}
bash $S/build.sh
u 10 "sysctl -n kern.t30_wifi_link | cut -c1-3" | grep -q '^v1 ' || stop "this image's driver has no kern.t30_wifi_link: the service could do nothing"
u 10 "ls $K/t30supplicant | wc -l | tr -d ' '" | grep -qx 1 || stop "$K/t30supplicant is not on the tablet"
wantedOrOff "$(link)" "${1:-}"      # before anything is sent
for f in "$O/t30wifid" "$S/$L.plist"; do
  n=$T/$(basename "$f").in; python3 tools/usb-push.py "$f" "$n" < /dev/null | tail -1
  u 15 "shasum -a 256 $n | cut -c1-64" | grep -qx "$(shasum -a 256 "$f" | cut -c1-64)" || stop "$n arrived wrong"
done
u 15 "codesign --verify --strict $T/t30wifid.in && plutil -lint $T/$L.plist.in > /dev/null && echo GOOD" | grep -q '^GOOD' || stop "signature or plist"
# Not in the middle of a start-up of the old service: its command would go on in the kernel with nobody watching.
for i in $(seq 40); do
  l=$(link); s=$(u 10 "launchctl print system/$L > /dev/null 2>&1 && grep -c '^state=starting' /private/var/run/t30wifi.status 2> /dev/null; true" | tail -1)
  case "$l" in *" busy=1"* | "v1 radio "* | "v1 firmware "*) ;; "v1 "*) [ "$s" = 1 ] || break;; esac
  [ $i -lt 40 ] || stop "a start-up of the radio does not end: t30wifi off, then again"
  sleep "${PAUSE:-2}"
done
wantedOrOff "$l" "${1:-}"      # somebody may have joined by hand meanwhile
u 20 "launchctl bootout system/$L 2> /dev/null; for i in 1 2 3 4 5 6 7 8; do launchctl print system/$L > /dev/null 2>&1 || break; sleep 1; done; true" || stop "bootout of the old one"      # the radio stays as it is meanwhile
u 15 "mkdir -p /usr/local/t30 /usr/local/bin && chown root:wheel $T/t30wifid.in $T/$L.plist.in && chmod 755 $T/t30wifid.in && chmod 644 $T/$L.plist.in && echo GOOD" | grep -q '^GOOD' || stop "owner and modes"
# removed first: a new file, never new bytes in a file that has run (the kernel keeps the old signature)
u 15 "rm -f $B $P && mv $T/t30wifid.in $B && mv $T/$L.plist.in $P && ln -sfh $B /usr/local/bin/t30wifi && sync && echo GOOD" | grep -q '^GOOD' || stop "putting the files in place"
[ "${1:-}" != adopt ] || u 10 "echo on > $K/on && chmod 644 $K/on && sync && echo GOOD" | grep -q '^GOOD' || stop "the file on"      # before the service looks for it the first time
u 20 "launchctl enable system/$L; launchctl bootstrap system $P; echo rc \$?" | grep '^rc 0' || stop "launchctl bootstrap"
sleep 3; u 10 "ls -ln $B $P /usr/local/bin/t30wifi | cut -c1-24; /usr/local/bin/t30wifi status" || stop "the service does not write its status"
[ "${1:-}" = adopt ] && echo "installed; Wi-Fi is wanted, the service takes the radio over" || echo "installed. Wi-Fi on: t30wifi on (as root on the tablet)"
