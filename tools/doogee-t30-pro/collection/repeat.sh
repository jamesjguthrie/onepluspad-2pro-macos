#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Start an image built by run.sh several times and print how each run ended.  usage (build host): repeat.sh NAME SECONDS COUNT CPU
set -u
cd ~/doogee-macos; N=$1
one() {
  O=build/rep-$N/$3-$1; mkdir -p "$O"
  docker run --rm --network none --user "$(id -u):$(id -g)" --memory 12g -e DTB=/real/t.dtb -v "$PWD/t30:/t30:ro" -v "$PWD/build/q-real:/real:ro" \
    -v "$PWD/build/kc/$N.kc:/kernel:ro" -v "$PWD/build/kc/$N.syms:/syms:ro" -v "$PWD/build/img-$N:/img:ro" -v "$PWD/$O:/out" doogee-qemu \
    python3 /t30/loader/qemu.py /img/tablet.img /out "$2" "$3" > "$O/log" 2>&1
  echo "$3 $1: $(grep -a _debugger_panic_str "$O/log" | cut -c1-200 || true) | $(grep -a '^PC' "$O/log")"
}
for i in $(seq "$3"); do one "$i" "$2" "$4" & (( i % 4 )) || wait; done; wait
