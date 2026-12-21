#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# usage: link.sh OUT_NAME BUNDLE_ID...   NATIVE="NAME ..." adds our own drivers (drivers/build.sh);
#   KMACHO=FILE links another kernel of build/kernel-t30/builder/out/k27 (default kernel-t30-collection-trace.macho)
cd ~/doogee-macos; O=$1; shift; V=; for n in ${NATIVE:-}; do V="$V /k/drivers/$n.json"; done
docker run --rm ${EOR3_NATIVE:+-e EOR3_NATIVE=1} --network none --user $(id -u):$(id -g) -v $PWD/t30:/t30:ro -v $PWD/onepluspad-2pro-macos:/repo:ro -v $PWD/inputs/apple/26C5035r:/in:ro -v $PWD/build/kernel-t30/builder/out/k27:/k:ro -v $PWD/build/kc:/out doogee-qemu python3 -B /t30/collection/link.py /repo /in/kc273.bin /k/${KMACHO:-kernel-t30-collection-trace.macho} /out/$O --keep "$@" ${V:+--native $V}
