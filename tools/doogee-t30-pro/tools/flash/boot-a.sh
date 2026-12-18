#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Put a boot image into boot_a (macOS as the default start, macos-default.sh) and start it. Nothing else is written.
# usage: boot-a.sh IMAGE   from macOS on the tablet (USB command line: orderly restart into fastboot) or from fastboot.
# Way back: the same with the image before (out/boot-xnu-userdata.img), or the key menu (Volume Up + power, "Fastboot Mode") and the same.
set -u
P=$(cd "$(dirname "$0")/../.." && pwd); L=$P/work/flash-current/boot-a.log; mkdir -p "$(dirname "$L")"
[ $# = 1 ] && [ -s "$1" ] || { sed -n 3,5p "$0"; exit 2; }
[ "$(head -c 8 "$1")" = 'ANDROID!' ] && [ "$(stat -f %z "$1")" -le $((64 << 20)) ] || { echo "not a boot image"; exit 1; }
shasum -a 256 "$1" | cut -c1-16
if [ -e /dev/cu.usbmodemT30LOG3 ]; then
  echo "macOS runs: restarting it into fastboot"; python3 "$P/tools/usb-shell.py" -t 10 'sync; sysctl -w kern.t30_restart_into=3; reboot'; sleep 5
else echo "no macOS command line: the tablet must be in fastboot"; fi
python3 "$P/tools/flash/fbsparse.py" boot_a 0="$1" 2>&1 | tee "$L" | grep -vE '^[<>] getvar'
grep -q "^FLASH OK" "$L" || { echo "NOT WRITTEN completely; the tablet is probably still in fastboot"; exit 1; }
echo "written; the bootloader restarts into macOS"
