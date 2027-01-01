#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# t30mali-run.sh [RUNS=3000]   T30Mali.cpp's host test: plain, with sanitizers, then with faults put into the driver that it has to find (some 5 minutes).
# DRIVER=FILE: another T30Mali.cpp. QUICK=1: no sanitizers. PLAIN=FILE: only build the plain test, as FILE. FAULTS=N: runs for each fault (30000)
set -e -o pipefail; here=$(cd "$(dirname "$0")" && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; N=${1:-3000}; D=${DRIVER:-$here/../T30Mali.cpp}
# the driver's text with its registers led to the simulated GPU, and marks at places that a run has to come by
host() { python3 -I - "$1" "$2" "$3" <<'P'
import sys
s=open(sys.argv[1]).read()
def edit(a,b,n=1):
    global s
    assert s.count(a)==n,(s.count(a),a); s=s.replace(a,b)
edit('''    const uint32_t v = *reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress() + offset);
''','''    const uint32_t v = W->read(offset);
''')
edit('''    *reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress() + offset) = v;
''','''    W->write(offset, v);
''')
edit('__asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));','ctr = 0x84448004;',2)      # traps in a program of macOS
edit('while (__atomic_load_n(&lineBusy, __ATOMIC_SEQ_CST)) { }','while (__atomic_load_n(&lineBusy, __ATOMIC_SEQ_CST)) { W->cover("switched while jobLine ran"); W->pass(20); }')
if sys.argv[3]:      # a fault: OLD=>NEW
    a,b=sys.argv[3].split('=>'); edit(a,b)
if 'left++;' in s: s=s.replace('left++;','{ left++; W->cover("the second failed behind the first one\'s end"); }')
s=s.replace('if (ended == 2) {','if (ended == 2) { W->cover(failed ? "two at once, the second failed" : "two at once");')
s=s.replace('if (oddLogged++ < 20)','if (!W->lax) W->cover("odd"); if (oddLogged++ < 20)')
s=s.replace('regs.read(js(s, 0x44))) return false;','regs.read(js(s, 0x44))) { W->cover("taken back too late"); return false; }')
s=s.replace('  next[s] = 0;\n  j.state = Queued;','  next[s] = 0; W->cover("taken back");\n  j.state = Queued;')
s=s.replace('(0x10001u << s)) return;      // the running one','(0x10001u << s)) { W->cover("ended before NEXT was filled"); return; }      // the running one')
open(sys.argv[2],'w').write(s)
P
}
build() { local out=$1; shift; clang++ -std=c++20 -g -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-unused-function -Wno-pointer-bool-conversion -I "$T/$out.d" -I "$here/iokit" -I "$here" -I "$here/.." "$@" "$here/t30mali-host.cpp" -o "$T/$out"; }
mk() { mkdir -p "$T/$1.d"; host "$D" "$T/$1.d/T30Mali.host.cpp" "$2"; }
mk plain ""; build plain -O2; if [ -n "$PLAIN" ]; then cp "$T/plain" "$PLAIN"; exit; fi; "$T/plain" "$N"; echo "aimed at chains that fail at once:"; "$T/plain" "$N" 1 quick | tail -2; echo "the switches turned often:"; "$T/plain" "$N" 1 turns | tail -2
if [ -z "$QUICK" ]; then
  build san -O1 -fsanitize=address,undefined -I "$T/plain.d"; echo "with address and undefined-behaviour sanitizers:"; ASAN_OPTIONS=detect_leaks=0 "$T/san" "$((N / 10))" | tail -2
fi
# Faults put into the driver: OLD=>NEW in its text. Each has to be found
M=0; missed=0; F=${FAULTS:-30000}
fault() {
  local name=$1 n=m$M runs=${3:-$F} how=$4
  { mk "$n" "$2" && build "$n" -O2 -w && if "$T/$n" "$runs" 1 $how > "$T/$n.out" 2>&1; then echo "MISSED: $name" > "$T/$n.res"; else echo "found: $name: $( (grep -A1 '^WRONG' "$T/$n.out" | grep '^   ' || grep -B1 '|' "$T/$n.out" | grep -v '|' || tail -1 "$T/$n.out") | head -1 | cut -c1-150)" > "$T/$n.res"; fi; } 2> "$T/$n.err" || echo "MISSED (not built): $name $(tail -1 "$T/$n.err")" > "$T/$n.res"
  rm -rf "$T/$n" "$T/$n.d" "$T/$n.dSYM"
}
jobs_() { while [ "$(jobs -r | wc -l)" -ge "${JOBS:-6}" ]; do sleep 0.1; done; }
f() { jobs_; M=$((M + 1)); fault "$@" & }
f "a chain that failed behind a good end is taken for done" 'if (!failed && !(state & (0x10001u << s)) && (regs.read(JOB_INT_RAWSTAT) >> (16 + s) & 1)) left++;=>'
f "JS_STATE not asked: one end for each interrupt" 'unsigned left = (state >> s & 1) + (state >> (16 + s) & 1);=>unsigned left = (running[s] != 0) + (next[s] != 0) - 1;'
f "NEXT not taken back when the running chain fails" '      if (next[s]) takeBack(s);      // refused:=>      // refused:'
f "a chain goes to NEXT though it waits for the other slot" "&& !(before && j.waits[w] == before)) *ready = false;=>&& !before) *ready = false;"
f "a chain of another address space goes to NEXT" 'pick->vm != ring[running[s] % kRing].vm || pick->vm->slot < 0 ||=>pick->vm->slot < 0 ||'
f "taken back without a look whether it began" 'if (!regs.read(js(s, 0x40)) && !regs.read(js(s, 0x44))) return false;=>'
f "NEXT filled while a chain waits there" '  for (unsigned i = 0; regs.read(js(s, 0x60)); i++) if (i == 100) return;=>  '
f "NEXT used while chains are counted" 'if (queueOn && running[s] && !next[s] && !perf.on) handNext(s);=>if (queueOn && running[s] && !next[s]) handNext(s);'
f "jobLine clears with the switch on" 'd->regs.write(JOB_INT_MASK, 0);      // quiet=>d->regs.write(JOB_INT_CLEAR, st);      // quiet'
f "switched while chains run" 'if (running[0] || running[1]) return;      // chains are through=>if (!tune.pending) queueFlip(); if (running[0] || running[1]) return;      // chains are through'
f "switched without waiting for jobLine" 'while (__atomic_load_n(&lineBusy, __ATOMIC_SEQ_CST)) { W->cover("switched while jobLine ran"); W->pass(20); }=>' "" turns
f "NEXT kept when its memory goes (MMU fault)" 'if (d->next[s] && d->ring[d->next[s] % kRing].vm == d->owner[n]) d->takeBack(s);=>if (false) d->takeBack(s);'
f "the job line stays masked" '    d->regs.write(JOB_INT_MASK, kJobBits);      // after jobLine=>    // after jobLine'
f "a reset does not take NEXT back" 'if (next[s]) takeBack(s);
    collect();=>
    collect();'
f "a reset does not look what has ended" 'if (next[s]) takeBack(s);
    collect();=>if (next[s]) takeBack(s);'
f "the time limit counts from the hand-over" "    begins(k, slot, j.ended);=>    begins(k, slot, k.submitted);"
f "the time limit takes no notice of NEXT" 'if (d->next[s] && !d->takeBack(s) && (d->regs.read(JOB_INT_RAWSTAT) & (0x10001u << s))) continue;=>'
f "waiters are not woken" '    gate->commandWakeup(j, false);=>    '
f "the display's waiters are not woken" 'gate->commandWakeup(&retireWaiters, false); }=>}'
f "ended chains are not settled" 'void schedule() { place(); settle(); }=>void schedule() { place(); }'
f "the oldest open fence stands still too long" 'while (firstOpen < nextFence && ring[firstOpen=>if (firstOpen < nextFence && ring[firstOpen'
f "the oldest open fence runs ahead" '&& ring[firstOpen % kRing].state != Running) firstOpen++;=>) firstOpen++;'
f "urgent chains queue like others" 'if (!pick || j.urgent) pick = &j;=>if (!pick) pick = &j;'
f "two ends at once: the second takes the first one's failure" 'finish(s, !failed || i + 1 < ended, !i);=>finish(s, !failed, !i);' "" quick
f "an old look of jobLine gives the time" 'return from >= clearedAt[s] && at >= from=>return at >= from'
f "flush 1: the number read when the chain starts" 'regs.write(js(s, 0x70), j.flushId);=>regs.write(js(s, 0x70), regs.read(GPU_LATEST_FLUSH_ID) - 1);'
f "flush 1: the end only cleans" 'return kStartFull | kEndFull | kReduce;=>return kStartFull | kEndClean | kReduce;'
f "flush 1: chains from before the switch" 'j.tagged = dev->retiredFence() >= dev->flushSince;=>j.tagged = true;' "" turns
f "flush 2: a full flush from before the submit counts" 'fullAt[s] > j.submitted=>fullAt[s]'
f "flush 2: the read-only caches are not emptied" 'return kStartShaderOther | kEndClean;=>return kEndClean;'
f "flush 2: the end does not clean" 'return kStartFull | kEndClean;=>return kStartFull;'
f "a chain that JS_STATE shows in NEXT is counted twice when it fails at once" '!(state & (0x10001u << s))=>!(state >> s & 1)' $((F * 4)) quick
f "the look for ended chains has no end" 'if (turn == 8) return "the job interrupts do not clear";=>'
f "address spaces stay on after a reset that did not complete" 'if (!fresh) unbind(n);=>' $((F * 4))
f "the time limit waits for ever for a GPU that answers zeros" ' && (d->regs.read(JOB_INT_RAWSTAT) & (0x10001u << s))) continue;=>) continue;'
f "everybody reads the log" 'if (kauth_cred_getuid(kauth_cred_get())) return EPERM;=>'
f "the boot argument takes the trial way" 'if (flushAt <= 1) flushWay = flushAt;=>flushWay = flushAt;'
f "a freed buffer goes at once" 'if (vm->lastFence <= retiredFence()) { bo->release(); return; }=>{ bo->release(); return; }'
f "a freed buffer is kept until the next chain has ended, not the last" 'bo->keptFor = vm->lastFence;=>bo->keptFor = retiredFence() + 1;'
f "a freed buffer is kept for a chain that nobody has handed in" 'bo->keptFor = vm->lastFence;=>bo->keptFor = vm->lastFence + 1;'
f "a freed buffer is kept though its process has no chains" 'if (vm->lastFence <= retiredFence()) { bo->release(); return; }=>if (nextFence - 1 <= retiredFence()) { bo->release(); return; } vm->lastFence = nextFence - 1;'
f "the buffers of a process that goes are freed under its chains" 'dev->letGo(bo, true); }=>bo->release(); }'
f "kept without a limit" 'if (!closing && vm->keptBytes + bo->bytes > kMostKept)=>if (false)'
f "the limit holds for a process that goes" 'if (!closing && vm->keptBytes=>if (vm->keptBytes'
f "what is kept is never let go" 'while (limbo && limbo->keptFor <= retiredFence()) {=>while (false) {'
f "the end of the list is lost when it is empty" 'if (!limbo) limboEnd = &limbo;=>'
f "the end of the list is lost after an early letting go" 'while (*limboEnd) limboEnd = &(*limboEnd)->nextLimbo;=>'
f "the bytes kept are not taken off" 'bo->vm->keptBytes -= bo->bytes;=>'
f "no room is made when the addresses run out" ' || (letGoEarly(vm) && vm->reserve(bytes, exec, va))=>'
f "room is made at the cost of others" 'if (bo->vm != vm) { b = &bo->nextLimbo; continue; }=>'
f "a heap in use: every heap is taken for the same" 'k.heap == j.heap && (k.state=>k.heap && (k.state'
f "a heap in use: other processes count" 'j.heap = uint64_t(vm->id) << 32 | bos[i]->va;=>j.heap = bos[i]->va;'
f "a heap in use: only running fragment chains count" '(k.state == Queued || k.state == Running)) return true;=>k.state == Running) return true;'
f "a heap in use: not seen when the look comes late" 'p.ended > at &&=>false &&'
f "a heap in use: every earlier fragment chain counts" 'p.ended > at &&=>'
wait
cat $(ls "$T"/m*.res | sort -t m -k 99 -V) ; if grep -l MISSED "$T"/m*.res > /dev/null; then echo "FAILED: a fault was not found"; exit 1; fi
echo "all $(ls "$T"/m*.res | wc -l | tr -d ' ') faults found"
