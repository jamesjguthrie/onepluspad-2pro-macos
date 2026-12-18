#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Copy a system disk into the unused end of the tablet's "super" partition (6144 to 9216 MiB). ASK THE USER BEFORE put AND clear.
# usage: system-on-super.sh put IMAGE | clear IMAGE (zeros again where IMAGE was) | verify IMAGE | verify-clear IMAGE
# USED=1 with verify: the rest of the area was used before (write test, saved logs), so it need not be empty.
# put and clear write with ONE mtkclient command: after a write the tablet's download agent takes no further command (2026-12-17), so the user
# must then hold the power button until the logo comes. After that verify reads the whole 3 GiB back, with Android's data next to it. Every wait has a limit.
set -u
P=$(cd "$(dirname "$0")/../.." && pwd); W=$P/work; B=${BACKUP:-~/doogee-t30pro-backup}; D=$W/super-current; mkdir -p "$D"
M=1048576 SUPER=$((358400*4096)); AT=$((SUPER+6144*M)); ROOM=$((3072*M)); A=${1:-}
[ $# = 2 ] && case $A in put|clear|verify|verify-clear) ;; *) false;; esac || { sed -n 2,6p "$0"; exit 2; }
IMG=$(realpath "$2") || exit 1; cd "$D" || exit 1; rm -f ./*.bin .state
mt(){ perl -e 'alarm shift; exec @ARGV' "$1" "$W/mtkenv/bin/python" "$W/mtkclient/mtk.py" "${@:2}" --stock --loader "$B/DA_BR.bin" 2>&1 | tr '\r' '\n' | grep -vE '^[[:space:]]*$|Progress|Done' | tail -1 | cut -c1-200; }
android(){ for _ in $(seq 60); do [ "$(perl -e 'alarm 5; exec @ARGV' adb shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" = 1 ] && { echo "Android is up, slot $(adb shell getprop ro.boot.slot_suffix)"; return 0; }; sleep 4; done; echo "ANDROID NOT BACK after 5 minutes"; return 1; }
size=$(stat -f %z "$IMG"); n=$(( (size+M-1)/M*M )); [ "$n" -gt "$M" ] && [ "$n" -le "$ROOM" ] || { echo "size does not fit"; exit 1; }
case $A in put|verify) cp "$IMG" new.bin;; *) : > new.bin;; esac; truncate -s "$n" new.bin
for i in 0 3; do [ "$(zstd -dcq "$B/super-$i.bin.zst" | shasum -a 256 | cut -d' ' -f1)" = "$(awk -v f=super-$i.bin '$2==f{print $1}' "$B/super.sha256")" ] || { echo "backup super-$i is damaged"; exit 1; }; done
zstd -dcq "$B/super-0.bin.zst" 2>/dev/null | head -c $M > tables.want.bin; zstd -dcq "$B/super-3.bin.zst" | tail -c $((512*M)) > before.want.bin
[ -z "${PREPARE:-}" ] || { ls -l ./*.bin; shasum -a 256 new.bin | cut -c1-16; exit 0; }      # PREPARE=1: only the part on the Mac
[ "$(adb shell getprop ro.product.device | tr -d '\r')$(adb shell getprop ro.boot.slot_suffix | tr -d '\r')" = P3Pro_b ] || { echo "tablet is not in Android on slot b"; exit 1; }
adb reboot
mt 150 ro $SUPER $M tables.bin; mt 120 ro $((AT-512*M)) $((512*M)) before.bin
near=0; cmp tables.bin tables.want.bin && cmp before.bin before.want.bin && near=1
case $A in
put|clear)
  [ $near = 1 ] || { echo "STOPPED, nothing written: super is not as in the backup"; mt 40 reset; android; exit 1; }
  echo "Android's part is as in the backup; writing $((n/M)) MiB"; r=$(mt 1500 wo $AT "$n" new.bin); echo "$r"; rm -f ./*.bin
  case $r in Wrote*) echo "WRITTEN, NOT VERIFIED: hold the power button until the logo comes, then: $0 verify${A#put} IMAGE" | sed 's/verifyclear/verify-clear/';; *) echo "WRITE FAILED"; exit 1;; esac;;
*)
  mt 500 ro $AT $ROOM all.bin; mt 40 reset; ok=$near
  head -c "$n" all.bin | cmp - new.bin || ok=0      # not cmp -n: macOS's reports "EOF" and fails for equal files
  [ "$(stat -f %z all.bin)" = $ROOM ] || { echo "not everything was read"; ok=0; }
  [ -n "${USED:-}" ] || [ "$(tail -c +$((n+1)) all.bin | LC_ALL=C tr -d '\0' | head -c 1 | wc -c | tr -d ' ')" = 0 ] || { echo "not empty behind the image"; ok=0; }
  [ $ok = 1 ] && echo "VERIFIED: $((n/M)) MiB, SHA-256 $(head -c "$n" all.bin | shasum -a 256 | cut -c1-16), Android's part unchanged" || echo "NOT VERIFIED"
  rm -f ./*.bin .state; android; [ $ok = 1 ];;
esac
