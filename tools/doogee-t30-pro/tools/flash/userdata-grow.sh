#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Put the grown system disk (rootdisk/grow-disk.sh) into userdata, where macos-default.sh put the 1 GiB one. ASK THE USER FIRST.
# usage: userdata-grow.sh HEAD TAIL TAIL_MIB   from macOS on the tablet (USB command line) or from fastboot. One fastboot session writes
#   HEAD to userdata from 0 MiB (it must cover the old disk: 1017 MiB) and TAIL (1 MiB, the backup partition table) from TAIL_MIB MiB;
#   the rest of userdata, the saved logs at its end included, is not touched. Then the bootloader restarts into macOS. boot_a and misc stay.
# Way back: write work/sh.img the same way (0=work/sh.img), or android-restore.sh go.
set -u
P=$(cd "$(dirname "$0")/../.." && pwd); L=$P/work/grow/flash.log
[ $# = 3 ] && [ -s "$1" ] && [ -s "$2" ] || { sed -n 3,7p "$0"; exit 2; }
[ "$(stat -f %z "$1")" -ge $((1017 << 20)) ] && [ "$(stat -f %z "$2")" = $((1 << 20)) ] || { echo "HEAD must be at least 1017 MiB, TAIL 1 MiB"; exit 1; }
[ "$(dd if="$1" bs=4096 skip=1 count=1 2>/dev/null | head -c 8)" = 'EFI PART' ] || { echo "HEAD has no partition table"; exit 1; }
[ "$(dd if="$2" bs=4096 skip=255 count=1 2>/dev/null | head -c 8)" = 'EFI PART' ] || { echo "TAIL does not end with the backup table"; exit 1; }
shasum -a 256 "$1" "$2" | cut -c1-16
if [ -e /dev/cu.usbmodemT30LOG3 ]; then
  echo "macOS runs: restarting it into fastboot"; python3 "$P/tools/usb-shell.py" -t 10 'sync; sysctl -w kern.t30_restart_into=3; reboot'; sleep 5
else echo "no macOS command line: the tablet must be in fastboot"; fi
python3 "$P/tools/flash/fbsparse.py" userdata 0="$1" "$3"="$2" 2>&1 | tee "$L" | grep -vE '^[<>] getvar'
grep -q "^FLASH OK" "$L" || { echo "NOT WRITTEN completely; the tablet is probably still in fastboot"; exit 1; }
echo "written; the bootloader restarts into macOS"
