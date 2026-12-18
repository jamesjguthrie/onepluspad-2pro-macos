#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Grow a disk made by make-disk.sh (VOLUMES=1) so that its main APFS container fills a disk of BLOCKS blocks of 4096 bytes (macOS only, no sudo).
# usage: grow-disk.sh IN.img OUT.img BLOCKS   OUT.img is sparse; its trust cache is IN's (the programs do not change), copied to OUT.img.tc
# For the tablet's userdata window W MiB: BLOCKS = W * 256 - 2048, so that the driver's saved logs (the window's last 8 MiB) stay outside.
set -eu
H=$(cd "$(dirname "$0")" && pwd); I=$1 O=$2 N=$3; T=$(mktemp -d)
D=; trap '[ -z "$D" ] || hdiutil detach -quiet "$D" 2>/dev/null || true; rm -rf "$T"' EXIT
python3 "$H/grow-disk.py" split "$I" "$T/isc.img" "$T/main.img" "$N"
hdiutil attach -nobrowse -nomount -imagekey diskimage-class=CRawDiskImage "$T/main.img" > "$T/att" 2> /dev/null
D=$(awk 'NR==1{print $1}' "$T/att"); C=$(awk '/EF57347C-0000-11AA/{print $1}' "$T/att" | head -1)
diskutil info "$D" | grep -q 'Media Name: *Disk Image' || { echo "not our disk image: $D"; exit 1; }
cat "$T/att"
diskutil apfs resizeContainer "$D" 0
fsck_apfs -n "$D"
diskutil apfs list "$C" | grep -E 'Size \(Capacity|Capacity In Use|Name:' || true
hdiutil detach -quiet "$D"; D=
python3 "$H/grow-disk.py" join "$T/isc.img" "$T/main.img" "$O" "$N"
[ ! -s "$I.tc" ] || cp "$I.tc" "$O.tc"
ls -ls "$O"
