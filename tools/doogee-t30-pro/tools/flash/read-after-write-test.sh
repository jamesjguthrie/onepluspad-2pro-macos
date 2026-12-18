#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# After a tablet start with t30-ufs-write=1: read our 3 GiB at the end of "super" and Android's data next to it. READS ONLY (the tablet restarts).
# usage: read-after-write-test.sh OUTDIR     Checks: Android's part as in the backup, our disk with fsck_apfs, and takes out the saved logs (tools/ufs-log.py).
set -u
P=$(cd "$(dirname "$0")/../.." && pwd); W=$P/work; B=${BACKUP:-~/doogee-t30pro-backup}; [ $# = 1 ] || { sed -n 2,4p "$0"; exit 2; }
mkdir -p "$1"; cd "$1" || exit 1; rm -f ./*.bin .state logs/start-*.txt fsck.txt; M=1048576 SUPER=$((358400*4096)); AT=$((SUPER+6144*M)); ok=1
mt(){ perl -e 'alarm shift; exec @ARGV' "$1" "$W/mtkenv/bin/python" "$W/mtkclient/mtk.py" "${@:2}" --stock --loader "$B/DA_BR.bin" 2>&1 | tr '\r' '\n' | grep -vE '^[[:space:]]*$|Progress|Done' | tail -1 | cut -c1-200; }
for i in 0 3; do [ "$(zstd -dcq "$B/super-$i.bin.zst" | shasum -a 256 | cut -d' ' -f1)" = "$(awk -v f=super-$i.bin '$2==f{print $1}' "$B/super.sha256")" ] || { echo "backup super-$i is damaged"; exit 1; }; done
zstd -dcq "$B/super-0.bin.zst" 2>/dev/null | head -c $M > tables.want.bin; zstd -dcq "$B/super-3.bin.zst" | tail -c $((512*M)) > before.want.bin
[ -z "${PREPARE:-}" ] || { ls -l ./*.bin; rm -f ./*.bin; exit 0; }
[ "$(adb shell getprop ro.product.device | tr -d '\r')$(adb shell getprop ro.boot.slot_suffix | tr -d '\r')" = P3Pro_b ] || { echo "tablet is not in Android on slot b"; exit 1; }
adb reboot
mt 150 ro $SUPER $M tables.bin; mt 120 ro $((AT-512*M)) $((512*M)) before.bin; mt 500 ro $AT $((3072*M)) window.bin; mt 40 reset
cmp tables.bin tables.want.bin && cmp before.bin before.want.bin && echo "Android's tables and the 512 MiB before our area: UNCHANGED" || { echo "ANDROID'S PART IS DIFFERENT (files kept)"; ok=0; }
[ "$(stat -f %z window.bin)" = $((3072*M)) ] || { echo "our area was not read completely"; ok=0; }
tail -c $((8*M)) window.bin > logs.bin; python3 "$P/tools/ufs-log.py" logs.bin logs
read -r a n < <(python3 -I -c 'import struct; f=open("window.bin","rb"); f.seek(2*4096+160); a,b=struct.unpack("<QQ",f.read(16)); print(a,b+1-a)')
dd if=window.bin of=main.img bs=4096 skip="$a" count="$n" 2>/dev/null
d=$(hdiutil attach -nobrowse -nomount -readonly -imagekey diskimage-class=CRawDiskImage main.img | grep -oE '^/dev/disk[0-9]+' | head -1)
[ -n "$d" ] && fsck_apfs -n "$d" > fsck.txt 2>&1 && grep 'appears to be OK' fsck.txt | tail -1 || { echo "fsck: NOT OK, see fsck.txt"; ok=0; }; [ -z "$d" ] || hdiutil detach -force "$d" > /dev/null
[ $ok = 1 ] && rm -f tables*.bin before*.bin; [ $ok = 1 ] && echo "AFTER-TEST: PASSED" || echo "AFTER-TEST: FAILED"
perl -e 'alarm 300; exec @ARGV' adb wait-for-device && echo "tablet back: slot $(adb shell getprop ro.boot.slot_suffix)"; [ $ok = 1 ]
