#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build the qemu-target image and run it in the doogee-qemu container. usage: run-qemu.sh KERNEL REPO OUTDIR [SECONDS] [CPU] [boot args]
# DISK=IMAGE in the environment adds a root disk (then pass rd=md0); TC=IMAGE.tc only a trust cache, for a root disk behind UFS=
set -eu
H=$(cd "$(dirname "$0")" && pwd); K=$(realpath "$1") R=$(realpath "$2"); mkdir -p "$3"; O=$(realpath "$3")
S=${K%.*}.syms; [ -f "$S" ] && S="-v $S:/syms:ro" || S=   # written by collection/link.py
D= RD=; [ -z "${DISK:-}" ] || { D="-v $(realpath "$DISK"):/disk:ro -v $(realpath "$DISK.tc"):/disk.tc:ro"; RD="--ramdisk /disk"; }
[ -z "${TC:-}" ] || { D="-v $(realpath "$TC"):/disk.tc:ro"; RD="--trustcache /disk.tc"; }
U=; [ -z "${UFS:-}" ] || U="-v $(realpath "$UFS"):/ufs:$([ -n "${UFSRW:-}" ] && echo rw || echo ro) -e UFSRW=${UFSRW:-} -e UFS=/ufs -e UFSBAD=${UFSBAD:-} -e UFSSNAP=${UFSSNAP:-} -e TMPDIR=/out"     # UFS=IMAGE: a disk behind QEMU's UFS controller, read-only unless UFSRW=1 (then use a copy)
docker run --rm $S $D $U --network none --user "$(id -u):$(id -g)" --memory 12g -e CPUS="${CPUS:-}" -e KINDS="${KINDS:-}" -e GOP="${GOP:-}" -e FULL="${FULL:-}" -e KEYSTORE_ID="${KEYSTORE_ID:-}" -e PSTORE_SIZE="${PSTORE_SIZE:-}" -e QLOG="${QLOG:-}" -e STALL="${STALL:-}" -e DTB="${DTB:-}" -e SHOW="${SHOW:-}" -e UNTIL="${UNTIL:-}" -e PYTHONDONTWRITEBYTECODE=1 -v "$H:/t30:ro" -v "$K:/kernel:ro" -v "$R:/repo:ro" -v "$O:/out" doogee-qemu sh -ec '
python3 /t30/board/make-adt.py /repo qemu /out/qemu.adt $(echo "$4" | sed -n "s/^--\([a-z]*\).*/\1/p")
python3 /t30/loader/build.py qemu /kernel /out/qemu.adt /out/qemu.img --args "$3" $4
python3 /t30/loader/qemu.py /out/qemu.img /out "$1" "$2"' sh "${4:-20}" "${5:-cortex-a55}" "${6:--v vc-text=1 panic-spin=1 serial=3}" "$RD"
