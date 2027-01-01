#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# menu.sh 0 | 1 | 2   what en1 is for macOS on the tablet, over the USB command line (only the session that owns the USB shell may run this).
#   0  an Ethernet interface, as always (default). From the next start of macOS on
#   1  a real Wi-Fi interface to look at: symbol, list, strength. The service joins as before, macOS can not leave, join or switch off
#   2  macOS decides. From 1 to 2 and back at once; from 0 and to 0 at the next start of macOS
# Needs an image whose T30Conn has kern.t30_wifi_menu, and the service of userland/t30wifi from the same day (install.sh).
set -e; cd "$(dirname "$0")/../.."
u() { local t=$1; shift; python3 tools/usb-shell.py -t "$t" "$*" < /dev/null | tr -d '\r'; return "${PIPESTATUS[0]}"; }
case "${1:-}" in
  0 | 1 | 2) ;;
  *) echo "usage: menu.sh 0 | 1 | 2"; exit 64;;
esac
u 10 "sysctl -n kern.t30_wifi_menu_state | cut -c1-3" | grep -q '^v1 ' || { echo "STOP: this image's driver has no menu part"; exit 1; }
u 10 "/usr/local/bin/t30wifi menu $1; echo rc \$?" | tee /dev/stderr 2>&1 | grep -q '^rc 0' || { echo "STOP: the service's program did not take it (is it the new one? userland/t30wifi/install.sh)"; exit 1; }
sleep 2; u 10 "sysctl -n kern.t30_wifi_menu_state; grep -E '^(state|why|menu)=' /private/var/run/t30wifi.status"
