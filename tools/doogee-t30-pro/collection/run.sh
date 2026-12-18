#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build the tablet image from a linked collection and run that image in QEMU with the tablet's device tree.
# usage (on the build host): run.sh NAME SECONDS [CPU] [extra boot arguments]   reads build/kc/NAME.kc, writes build/q-NAME
set -eu
cd ~/doogee-macos; N=$1; O=build/q-$N; T=build/img-$N; mkdir -p "$O" "$T"
A="-v panic-spin=1 debug=0xa -enable_kprintf_spam vm_compression_limit=1572864 pstore-console=0x4811f000 pstore-console-size=0x40000 ${4:-}"
bash t30/build-tablet.sh build/kc/$N.kc onepluspad-2pro-macos build/q-real/boot_b.img $T "$A"
docker run --rm --network none --user "$(id -u):$(id -g)" --memory 12g -e DTB=/real/t.dtb -v "$PWD/t30:/t30:ro" -v "$PWD/build/q-real:/real:ro" \
  -v "$PWD/build/kc/$N.kc:/kernel:ro" -v "$PWD/build/kc/$N.syms:/syms:ro" -v "$PWD/$T:/img:ro" -v "$PWD/$O:/out" doogee-qemu \
  python3 /t30/loader/qemu.py /img/tablet.img /out "$2" "${3:-cortex-a55}" 2>&1 | cut -c1-600
