#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build the qemu-target image and run it in the doogee-qemu container. usage: run-qemu.sh KERNEL REPO OUTDIR [SECONDS] [CPU] [boot args]
set -eu
H=$(cd "$(dirname "$0")" && pwd); K=$(realpath "$1") R=$(realpath "$2"); mkdir -p "$3"; O=$(realpath "$3")
docker run --rm --network none --user "$(id -u):$(id -g)" --memory 12g -e DTB="${DTB:-}" -e PYTHONDONTWRITEBYTECODE=1 -v "$H:/t30:ro" -v "$K:/kernel:ro" -v "$R:/repo:ro" -v "$O:/out" doogee-qemu sh -ec '
python3 /t30/board/make-adt.py /repo qemu /out/qemu.adt
python3 /t30/loader/build.py qemu /kernel /out/qemu.adt /out/qemu.img --args "$3"
python3 /t30/loader/qemu.py /out/qemu.img /out "$1" "$2"' sh "${4:-20}" "${5:-cortex-a55}" "${6:--v vc-text=1 panic-spin=1 serial=3}"
