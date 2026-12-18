#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Make macOS the tablet's default start, with its system at the start of userdata. ASK THE USER FIRST: it ends Android's data in userdata.
# usage: macos-default.sh DISK IMAGE   from Android (adb) or from fastboot, in one fastboot session:
#   1. DISK (the system disk, e.g. work/sh.img) to userdata from 0 MiB   2. IMAGE (boot image with t30-ufs-window=userdata:...) to boot_a
#   3. misc: slot a priority 15, successful; slot b unbootable. Then the bootloader restarts into macOS.
# The disk is writable, so its hash is not checked at start; the driver only starts it if it is a disk of ours (GPT at the window start). Way back: android-restore.sh go (and super-restore.sh android if needed).
set -u
P=$(cd "$(dirname "$0")/../.." && pwd); W=$P/work; D=$W/android-restore
[ $# = 2 ] && [ -s "$1" ] && [ -s "$2" ] && [ -s "$D/misc-macos.bin" ] || { sed -n 2,6p "$0"; exit 2; }
[ "$(head -c 8 "$2")" = 'ANDROID!' ] && [ "$(stat -f %z "$2")" -le $((64 << 20)) ] || { echo "not a boot image"; exit 1; }
L=$D/macos.log; rm -f "$L"
if [ -n "$(adb devices | sed 1d | tr -d '[:space:]')" ]; then adb reboot bootloader; else echo "no Android: the tablet must be in fastboot"; fi
for x in userdata:"$1" boot_a:"$2"; do
  NOREBOOT=1 python3 "$P/tools/flash/fbsparse.py" "${x%%:*}" 0="${x#*:}" 2>&1 | tee "$L.part" | grep -vE '^[<>] getvar'; cat "$L.part" >> "$L"
  tail -1 "$L.part" | grep -q "FLASH OK" || { echo "STOPPED at ${x%%:*}; the tablet is still in fastboot"; exit 1; }; done
"$W/mtkenv/bin/python" "$P/tools/flash/fbmisc.py" "$D/misc-macos.bin" 2>&1 | tee "$L.part"; cat "$L.part" >> "$L"
grep -q "FLASH OK" "$L.part" || { echo "misc NOT written; the tablet is probably still in fastboot"; exit 1; }
echo "written; the tablet now starts macOS from userdata"
