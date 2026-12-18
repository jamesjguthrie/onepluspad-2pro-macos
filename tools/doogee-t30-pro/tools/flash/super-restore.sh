#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Restoring Android's part of "super" through the bootloader's fastboot (tools/flash/fbsparse.py), and its tests. ASK THE USER BEFORE test AND android.
# usage: super-restore.sh read NAME   read all of super with mtkclient (no write), check Android's part against the backup, keep our 3 GiB as NAME.bin
#        super-restore.sh test        fastboot writes two test patterns into our area (window 2048 to 2272 MiB), nothing else
#        super-restore.sh check BEFORE   read again: Android's part as in the backup, our area as BEFORE.bin except the test patterns
#        super-restore.sh android     fastboot writes Android's 6 GiB from the backup (the real restore; our area stays); works from Android or from fastboot
# Every wait has a limit. The tablet must be in Android on slot b at the start of each command.
set -u
P=$(cd "$(dirname "$0")/../.." && pwd); W=$P/work; B=${BACKUP:-~/doogee-t30pro-backup}; D=$W/super-current; mkdir -p "$D"
M=1048576 SUPER=$((358400*4096)); A=${1:-}; PY=$W/mtkenv/bin/python
mt(){ perl -e 'alarm shift; exec @ARGV' "$1" "$PY" "$W/mtkclient/mtk.py" "${@:2}" --stock --loader "$B/DA_BR.bin" 2>&1 | tr '\r' '\n' | grep -vE '^[[:space:]]*$|Progress|Done' | tail -1 | cut -c1-200; }
android(){ for _ in $(seq 75); do [ "$(perl -e 'alarm 5; exec @ARGV' adb shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" = 1 ] && { echo "Android is up, slot $(adb shell getprop ro.boot.slot_suffix | tr -d '\r')"; return 0; }; sleep 4; done; echo "ANDROID NOT BACK after 5 minutes"; return 1; }
state(){ [ "$(adb shell getprop ro.product.device | tr -d '\r')$(adb shell getprop ro.boot.slot_suffix | tr -d '\r')" = P3Pro_b ] || { echo "tablet is not in Android on slot b"; exit 1; }; }
for i in 0 1 2 3; do [ "$(zstd -dcq "$B/super-$i.bin.zst" | shasum -a 256 | cut -d' ' -f1)" = "$(awk -v f=super-$i.bin '$2==f{print $1}' "$B/super.sha256")" ] || { echo "backup super-$i is damaged"; exit 1; }; done
patterns(){ python3 -I - "$D" <<'E'
import random, sys
d = sys.argv[1]; M = 1 << 20; r = random.Random(30)
a = bytearray(r.randbytes(160 * M))                        # test 1: 160 MiB from 2048 MiB of our window, zero holes of all sizes
for o, n in [(0, 4096), (3 * M, 5 * M), (64 * M - 4096, 12288), (99 * M, 4096)]: a[o:o + n] = bytes(n)
b = bytearray(r.randbytes(160 * M - 1000))                 # test 2: from 2112 MiB, over half of test 1 (its zeros must replace data)
b[10 * M:30 * M] = bytes(20 * M)
open(d + '/test1.bin', 'wb').write(a); open(d + '/test2.bin', 'wb').write(b)
E
}
readall(){   # $1: name to keep our area as. Prints whether Android's part matches the backup
  adb reboot; rm -f "$D/all.bin" "$D/.state"; (cd "$D" && mt 2400 ro $SUPER $((9216*M)) all.bin); mt 40 reset
  [ "$(stat -f %z "$D/all.bin" 2>/dev/null)" = $((9216*M)) ] || { echo "NOT EVERYTHING WAS READ"; android; exit 1; }
  ok=1; for i in 0 1 2 3; do
    [ "$(dd if="$D/all.bin" bs=$M skip=$((i*1536)) count=1536 2>/dev/null | shasum -a 256 | cut -d' ' -f1)" = "$(awk -v f=super-$i.bin '$2==f{print $1}' "$B/super.sha256")" ] || { echo "Android's part $i DIFFERS from the backup"; ok=0; }; done
  [ $ok = 1 ] && echo "Android's 6 GiB are as in the backup"
  dd if="$D/all.bin" of="$D/$1.bin" bs=$M skip=6144 2>/dev/null; rm -f "$D/all.bin"
  # after reading 9 GiB the reset finds no answer (2026-12-18, twice): the user holds the power button until the logo comes
  android || echo "HOLD THE POWER BUTTON until the logo comes"; [ $ok = 1 ]; }
case $A in
read) [ $# = 2 ] || exit 2; state; readall "$2";;
test)
  state; patterns || exit 1; adb reboot bootloader
  python3 "$P/tools/flash/fbsparse.py" super $((6144+2048))="$D/test1.bin" $((6144+2112))="$D/test2.bin" 2>&1 | tee "$D/test.log" | grep -vE '^[<>] (getvar|reboot)'
  grep -q "FLASH OK" "$D/test.log" || { echo "STOPPED"; exit 1; }; android;;
check)
  [ $# = 2 ] && [ -s "$D/$2.bin" ] && [ -s "$D/test1.bin" ] || exit 2; state; readall after || ok=0
  python3 -I - "$D" "$2" <<'E' || exit 1
import sys
d, before = sys.argv[1:]; M = 1 << 20
want = bytearray(open(f'{d}/test1.bin', 'rb').read()); x = open(f'{d}/test2.bin', 'rb').read(); x += bytes(-len(x) % 4096)
want[64 * M:64 * M + len(x)] = x                                  # the test patterns from 2048 MiB on, test 2 over the second half of test 1
w, g = open(f'{d}/{before}.bin', 'rb'), open(f'{d}/after.bin', 'rb'); bad = []
for i in range(3072):
    e, h = w.read(M), g.read(M)
    if 2048 <= i < 2048 + len(want) // M: e = bytes(want[(i - 2048) * M:(i - 2047) * M])
    if e != h: bad.append(i)
# the saved log (the last 8 MiB) may have changed, the rest may not
print('our area: ' + ('as expected' if not bad else f'{len(bad)} MiB differ: {bad[:8]}'), '(including the test patterns)')
sys.exit(1 if [i for i in bad if i < 3064] else 0)
E
  [ "${ok:-1}" = 1 ] && echo "TEST PASSED";;
android)      # from Android (slot b), or from the bootloader's fastboot when Android is gone
  if [ -n "$(adb devices | sed 1d | tr -d '[:space:]')" ]; then state; adb reboot bootloader; else echo "no Android: the tablet must be in fastboot"; fi
  python3 "$P/tools/flash/fbsparse.py" super 0="$B/super-0.bin.zst" 1536="$B/super-1.bin.zst" 3072="$B/super-2.bin.zst" 4608="$B/super-3.bin.zst" 2>&1 | tee "$D/android.log" | grep -vE '^[<>] (getvar|reboot)'
  grep -q "FLASH OK" "$D/android.log" || { echo "STOPPED"; exit 1; }; android;;
*) sed -n 3,7p "$0"; exit 2;;
esac
