#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build the boot image for the tablet. usage: build-tablet.sh KERNEL REPO STOCK_BOOT.img OUTDIR [boot args]
# DISK=IMAGE in the environment adds a root disk (then pass rd=md0). TC=IMAGE.tc only a trust cache. CPUS=8 KINDS=EEEEEEPP: all CPUs (then pass sheng-smp=1)
set -eu
H=$(cd "$(dirname "$0")" && pwd); K=$(realpath "$1") R=$(realpath "$2") B=$(realpath "$3"); mkdir -p "$4"; O=$(realpath "$4")
A=${5:--v panic-spin=1 vm_compression_limit=1572864 pstore-console=0x4811f000 pstore-console-size=0x40000}
D= RD=; [ -z "${DISK:-}" ] || { D="-v $(realpath "$DISK"):/disk:ro -v $(realpath "$DISK.tc"):/disk.tc:ro"; RD="--ramdisk /disk"; }
[ -z "${TC:-}" ] || { D="-v $(realpath "$TC"):/disk.tc:ro"; RD="--trustcache /disk.tc"; }
docker run --rm $D -e CPUS="${CPUS:-}" -e KINDS="${KINDS:-}" -e GOP="${GOP:-}" -e FULL="${FULL:-}" -e KEYSTORE_ID="${KEYSTORE_ID:-}" --network none --user "$(id -u):$(id -g)" -e PYTHONDONTWRITEBYTECODE=1 -v "$H:/t30:ro" -v "$K:/kernel:ro" -v "$R:/repo:ro" -v "$B:/stock:ro" -v "$O:/out" doogee-qemu sh -ec '
python3 /t30/board/make-adt.py /repo tablet /out/tablet.adt $(echo "$2" | sed -n "s/^--\([a-z]*\).*/\1/p")
python3 /t30/loader/build.py tablet /kernel /out/tablet.adt /out/tablet.img --args "$1" $2 --stock-boot /stock --out-boot /out/boot-xnu.img' sh "$A" "$RD"
sha256sum "$O/boot-xnu.img"
