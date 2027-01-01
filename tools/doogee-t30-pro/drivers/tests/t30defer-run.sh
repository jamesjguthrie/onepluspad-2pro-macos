#!/bin/bash
# SPDX-License-Identifier: MIT
# t30defer-run.sh [BEFORE]   both host tests of machdep.t30_defer, plain and with sanitizers. BEFORE: a tree with an older drivers/gop/NativeGopDisplay/GopCompose.h
# (and NativeGopDisplay.cpp); then modes 0, 1 and 2 also have to give the same events with both. REST=DIR: where the headers are that are not beside this file.
set -e -o pipefail; here=$(cd "$(dirname "$0")" && pwd); rest=${REST:-$here}; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
cut_glue() { python3 -I - "$1" "$2" <<'P'
import re,sys
s=open(sys.argv[1]).read(); out=''
for n in ('swap_begin_gated','program_hardware_gated','jobDoneAction','completeInFlight','retainJob','releaseJob','queueRefresh','copyLoop','stopCopies'):
    m=re.findall(r'^(?:void|bool|IOReturn) NativeGopDisplay::%s\([^\n]*\)\n\{\n.*?^\}\n'%n,s,re.M|re.S); assert len(m)==1,(n,len(m)); out+=m[0]
out,n=re.subn(r'    // About every 10 s while swaps arrive.*?(?=^    const bool vsyncClients = )','',out,flags=re.M|re.S); assert n==1      # the statistics
open(sys.argv[2],'w').write(out)
P
}
cc() { local out=$1 src=$2; shift 2; clang++ -std=c++20 -g -Wall -Wextra -Wno-unused-function -I "$(dirname "$src")" -I "$rest" "$@" "$src" -o "$T/$out"; }
cc host "$here/t30defer-host.cpp" -O2; "$T/host"
cc host-san "$here/t30defer-host.cpp" -O1 -fsanitize=address,undefined -fno-sanitize-recover=all; echo "== the same with the address and undefined-behaviour sanitizers"; "$T/host-san" 5000 | tail -1
mkdir "$T/new"; cut_glue "$here/../gop/NativeGopDisplay/NativeGopDisplay.cpp" "$T/new/glue.inc"
cc driver "$here/t30defer-driver.cpp" -O2 -I "$T/new"; echo "== the driver's own text, real threads"; "$T/driver" 3 "${RUNS:-60}"
for san in address,undefined thread; do cc driver-san "$here/t30defer-driver.cpp" -O1 -I "$T/new" -fsanitize=$san -fno-sanitize-recover=all; echo "== the same, -fsanitize=$san"; "$T/driver-san" 3 "${RUNS:-60}" > "$T/out" 2>&1 || { grep -v "libc++\|std::__1::__" "$T/out" | head -80; echo "FAILED with -fsanitize=$san"; exit 1; }; tail -13 "$T/out"; done
# four faults put in on purpose have to be found: the waiting frame not asked (a surface handed back that it still reads), a stop that empties one place,
# an undrawn picture that wakes nobody (never drawn once the ticks sleep), a merged job that keeps the newer job's fence though it is the older one
for fault in 's/^  if (slot.ahead && readsReleased.*$//' 's/for (Job job; gopcompose::popJob(left, &job);)/for (Job job = left.job; left.busy; left.busy = false)/' 's/(signal || undrawn) && fJobDone/signal \&\& fJobDone/' 's/ && (!newer.fenced || int32_t(older.fence - newer.fence) > 0)/ \&\& !newer.fenced/'; do
  B="$T/broken"; rm -rf "$B"; mkdir -p "$B/drivers/tests" "$B/drivers/gop/NativeGopDisplay"; cp "$here/t30defer-driver.cpp" "$B/drivers/tests/"
  for f in GopCompose.h NativeGopDisplay.cpp; do sed "$fault" "$here/../gop/NativeGopDisplay/$f" > "$B/drivers/gop/NativeGopDisplay/$f"; done
  if cmp -s "$here/../gop/NativeGopDisplay/GopCompose.h" "$B/drivers/gop/NativeGopDisplay/GopCompose.h" && cmp -s "$here/../gop/NativeGopDisplay/NativeGopDisplay.cpp" "$B/drivers/gop/NativeGopDisplay/NativeGopDisplay.cpp"; then echo "the fault is not in"; exit 1; fi
  cut_glue "$B/drivers/gop/NativeGopDisplay/NativeGopDisplay.cpp" "$B/glue.inc"; cc driver-broken "$B/drivers/tests/t30defer-driver.cpp" -O1 -I "$B" -fsanitize=thread
  if TSAN_OPTIONS=halt_on_error=0 "$T/driver-broken" 3 "${RUNS:-60}" > "$B/out" 2>&1; then echo "FAULT NOT FOUND: $fault"; exit 1; fi 2> /dev/null      # (the thread sanitizer ends with an abort on a Mac)
  echo "== fault put in, found: $(grep -c 'WARNING: ThreadSanitizer: data race' "$B/out" || true) data races; $(grep WRONG "$B/out" | head -1 | cut -c1-260)"
done
if [ -n "$1" ]; then
  mkdir -p "$T/old/drivers/tests" "$T/old/drivers/gop/NativeGopDisplay" "$T/oldglue"; cp "$here"/t30defer-*.cpp "$T/old/drivers/tests/"; cp "$1/drivers/gop/NativeGopDisplay/GopCompose.h" "$T/old/drivers/gop/NativeGopDisplay/"
  cc host-old "$T/old/drivers/tests/t30defer-host.cpp" -O2; "$T/host-old" log "$T/old.log"; "$T/host" log "$T/new.log"
  echo "== modes 0, 1, 2 with the header before and now: $(wc -l < "$T/old.log") and $(wc -l < "$T/new.log") events, sha256 $(shasum -a 256 < "$T/old.log" | cut -c1-16) and $(shasum -a 256 < "$T/new.log" | cut -c1-16)"
  cmp "$T/old.log" "$T/new.log"; echo "SAME EVENTS"
  cut_glue "$1/drivers/gop/NativeGopDisplay/NativeGopDisplay.cpp" "$T/oldglue/glue.inc"; cc driver-old "$T/old/drivers/tests/t30defer-driver.cpp" -O2 -I "$T/oldglue"; echo "== the driver's text before"; "$T/driver-old" 2 "${RUNS:-60}" serial
fi
