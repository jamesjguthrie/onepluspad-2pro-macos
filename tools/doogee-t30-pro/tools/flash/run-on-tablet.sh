#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Write a boot image to boot_a, verify it, then (second command) boot slot a once. ASK THE USER BEFORE EITHER COMMAND.
# usage: run-on-tablet.sh write IMAGE | run-on-tablet.sh boot
set -u
P=$(cd "$(dirname "$0")/../.." && pwd); W=$P/work; B=${BACKUP:-~/doogee-t30pro-backup}; D=$W/flash-current; mkdir -p "$D"; cd "$D" || exit 1
PY=$W/mtkenv/bin/python
mt(){ perl -e 'alarm shift; exec @ARGV' "$1" "$PY" "$W/mtkclient/mtk.py" "${@:2}" --stock --loader "$B/DA_BR.bin" 2>&1 | tr '\r' '\n' | grep -vE '^[[:space:]]*$|Progress' | tail -2; }
state(){ [ "$(adb shell getprop ro.product.device | tr -d '\r')$(adb shell getprop ro.boot.slot_suffix | tr -d '\r')" = P3Pro_b ] || { echo "tablet is not in Android on slot b"; exit 1; }; }
case ${1:-} in
write)
  IMG=$(cd "$OLDPWD" && realpath "$2"); state; rm -f .state misc.new boot_a.after misc.now
  adb reboot bootloader; "$PY" "$P/tools/flash/fbboot.py" "$IMG" "$(shasum -a 256 "$IMG" | cut -d' ' -f1)" | tee fbboot.log
  grep -q "FLASH OK" fbboot.log || { echo "stopped: not written"; exit 1; }
  mt 150 r boot_a,misc boot_a.after,misc.now; cmp boot_a.after "$IMG" || { echo "NOT verified"; exit 1; }; echo "boot_a VERIFIED"
  python3 -I - <<'PYE' || exit 1
import struct,zlib
m=bytearray(open('misc.now','rb').read()); o=bytes(m[0x800:0x820])
assert len(m)==0x80000 and o[:8].hex()=='5f62000042434142' and zlib.crc32(o[:28])==struct.unpack('<I',o[28:])[0] and struct.unpack('<H',o[14:16])[0]>>7&1
b=bytearray(o); struct.pack_into('<HH',b,12,15|1<<4,14|1<<4|1<<7); struct.pack_into('<I',b,28,zlib.crc32(b[:28])); m[0x800:0x820]=b
open('misc.new','wb').write(m)
PYE
  mt 40 reset; perl -e 'alarm 180; exec @ARGV' adb wait-for-device || exit 1
  until [ "$(adb shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" = 1 ]; do sleep 2; done; rm -f .state; echo READY;;
boot)
  state; [ -s misc.new ] || { echo "run write first"; exit 1; }
  adb reboot bootloader; "$PY" "$P/tools/flash/fbmisc.py" misc.new | tee fbmisc.log; grep -q "FLASH OK" fbmisc.log || exit 1
  t=$(date +%s); sleep 5; perl -e 'alarm '"${LIMIT:-480}"'; exec @ARGV' adb wait-for-device; echo "android after $(( $(date +%s)-t ))s"
  adb shell 'getprop ro.boot.slot_suffix; getprop ro.boot.bootreason';;
*) sed -n 2,4p "$0";;
esac
