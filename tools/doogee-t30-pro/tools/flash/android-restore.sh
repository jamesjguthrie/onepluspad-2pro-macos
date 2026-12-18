#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Give userdata back to Android, through the bootloader's fastboot. ASK THE USER BEFORE "go": it ends everything in userdata (macOS or Android's data).
# usage: android-restore.sh files    make the files only (no tablet): zeros for metadata and userdata's start, Android's misc
#        android-restore.sh sim      apply them to models of the three partitions the way lk_b would (no tablet)
#        android-restore.sh go       from Android (adb) or from fastboot: clear metadata (32 MiB) and userdata's first 64 MiB, write Android's misc
#                                    (slot b first, slot a unbootable, as after the tested one-time starts); the bootloader then starts Android,
#                                    which finds no key in metadata, makes a new one and formats userdata itself (as after the unlock)
# Android's system ("super") is not touched here: if it was overwritten, run super-restore.sh android first. Never writes the GPT, preloader, lk, tee.
set -u
P=$(cd "$(dirname "$0")/../.." && pwd); W=$P/work; B=${BACKUP:-~/doogee-t30pro-backup}; D=$W/android-restore; mkdir -p "$D"; M=1048576
files(){
  python3 -I - "$B/lu2-head.bin" "$D" <<'E' || exit 1
import struct, sys, zlib
src, d = sys.argv[1:]; f = open(src, 'rb'); f.seek(0x8000); m = bytearray(f.read(0x80000))   # misc, from the GPT: 0x8000, 0x80000
b = m[0x800:0x820]
assert b[:8].hex() == '5f62000042434142' and zlib.crc32(bytes(b[:28])) == struct.unpack('<I', b[28:])[0], 'backup misc'
struct.pack_into('<H', b, 12, 0)                                   # slot a: priority 0, no tries, not successful
struct.pack_into('<H', b, 14, 15 | 1 << 4 | 1 << 7)                # slot b: priority 15, 1 try, successful (as in the backup)
struct.pack_into('<I', b, 28, zlib.crc32(bytes(b[:28]))); m[0x800:0x820] = b
open(d + '/misc-android.bin', 'wb').write(m)
open(d + '/zero-32m.bin', 'wb').write(bytes(32 << 20)); open(d + '/zero-64m.bin', 'wb').write(bytes(64 << 20))
E
  echo "files made: misc-android.bin $(shasum -a 256 "$D/misc-android.bin" | cut -c1-16)"; }
android(){ for _ in $(seq 150); do [ "$(perl -e 'alarm 5; exec @ARGV' adb shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" = 1 ] && { echo "Android is up, slot $(adb shell getprop ro.boot.slot_suffix | tr -d '\r')"; return 0; }; sleep 4; done
  echo "ANDROID NOT BACK after 10 minutes (USB debugging is off after a reset: then look at the screen)"; return 1; }
case ${1:-} in
files) files;;
sim)
  files; cd "$D" || exit 1; rm -f sim-*.img
  for p in metadata:$((32*M)) userdata:$((0x38fd7f8000)); do n=${p%%:*}; mkfile -n "${p#*:}" sim-$n.img
    for o in 0 1 $((63*M/4096)) $((64*M/4096)) $((${p#*:}/4096-1)); do printf 'MARK%012d' $o | dd of=sim-$n.img bs=4096 seek=$o conv=notrunc 2>/dev/null; done; done
  SIM=sim-metadata.img python3 "$P/tools/flash/fbsparse.py" metadata 0=zero-32m.bin && SIM=sim-userdata.img python3 "$P/tools/flash/fbsparse.py" userdata 0=zero-64m.bin || exit 1
  python3 -I - <<'E'
M = 1 << 20; ok = True
def at(f, o): x = open(f, 'rb'); x.seek(o * 4096); return x.read(16)
for f, gone, kept in (('sim-metadata.img', [0, 1, 4095, 8191], []), ('sim-userdata.img', [0, 1, 16383], [16384, 0x38fd7f8000 // 4096 - 1])):
    for o in gone: ok &= at(f, o) == bytes(16)
    for o in kept: ok &= at(f, o) == b'MARK%012d' % o
print('SIM PASSED' if ok else 'SIM FAILED'); raise SystemExit(0 if ok else 1)
E
  rm -f sim-*.img;;
go)
  [ -s "$D/misc-android.bin" ] || files
  if [ -n "$(adb devices | sed 1d | tr -d '[:space:]')" ]; then adb reboot bootloader; else echo "no Android: the tablet must be in fastboot"; fi
  rm -f "$D/go.log"; for x in metadata:zero-32m.bin userdata:zero-64m.bin; do
    NOREBOOT=1 python3 "$P/tools/flash/fbsparse.py" "${x%%:*}" 0="$D/${x#*:}" 2>&1 | tee -a "$D/go.log" | grep -vE '^[<>] getvar'
    tail -1 "$D/go.log" | grep -q "FLASH OK" || { echo "STOPPED at ${x%%:*}; the tablet is still in fastboot"; exit 1; }; done
  "$W/mtkenv/bin/python" "$P/tools/flash/fbmisc.py" "$D/misc-android.bin" 2>&1 | tee "$D/misc.log"; cat "$D/misc.log" >> "$D/go.log"
  grep -q "FLASH OK" "$D/misc.log" || { echo "misc NOT written; the tablet is probably still in fastboot"; exit 1; }
  echo "written; Android should now start, set itself up anew and show its first-start screens"; android;;
*) sed -n 2,7p "$0"; exit 2;;
esac
