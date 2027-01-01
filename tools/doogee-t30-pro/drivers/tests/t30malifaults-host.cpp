// SPDX-License-Identifier: BSD-2-Clause-Patent
// kern.t30_gpu_faults: T30MaliFaults.h by itself, and T30Mali.cpp's use of it on the simulated GPU of t30mali-host.cpp (included here, with its clients
// and random runs). Build, run, then once more with each fault of the list below put into the driver or the header; each has to be found:
//     bash <(sed -n 's|^//\$ ||p' drivers/tests/t30malifaults-host.cpp) drivers/tests/t30malifaults-host.cpp [runs=400]
//$ set -e -o pipefail; me=$1; N=${2:-400}; here=$(cd "$(dirname "$me")" && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
//$ eval "$(sed -n '/^host() {/,/^}/p' "$here/t30mali-run.sh")"      # the driver's text with its registers led to the simulated GPU
//$ build() { clang++ -std=c++20 -g -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-unused-function -Wno-pointer-bool-conversion -I "$1" -I "$here/iokit" -I "$here" -I "$here/.." "${@:2}" "$here/$(basename "$me")" -o "$1/t"; }
//$ mkdir "$T/a"; host "$here/../T30Mali.cpp" "$T/a/T30Mali.host.cpp" ""; build "$T/a" -O1 -fsanitize=address,undefined; ASAN_OPTIONS=detect_leaks=0 "$T/a/t" "$N"
//$ n=0; missed=0; while IFS= read -r line; do f=${line%%|*}; e=${line#*|}; n=$((n + 1)); d=$T/$n; mkdir "$d"; cp "$here/../T30Mali.cpp" "$here/../T30MaliFaults.h" "$here/../T30MaliListLook.h" "$d/"
//$   python3 -I -c 'import sys; a,b=sys.argv[2].replace("\\n","\n").split("=>"); s=open(sys.argv[1]).read(); assert s.count(a)==1,(s.count(a),a); open(sys.argv[1],"w").write(s.replace(a,b))' "$d/$f" "$e"
//$   host "$d/T30Mali.cpp" "$d/T30Mali.host.cpp" ""; build "$d" -O1 -w; if "$d/t" "$N" > "$d/out" 2>&1; then echo "MISSED: $e"; missed=1; else echo "found: $e:   $(grep -m1 WRONG "$d/out" | cut -c1-110)"; fi; rm -rf "$d"
//$ done < <(sed -n 's|^//! ||p' "$me"); [ $n -gt 0 ]; [ $missed = 0 ] && echo "all $n faults found"
//! T30MaliFaults.h|if (u.vm == vm && address=>if (address
//! T30MaliFaults.h|for (uint64_t i = total, end = total - kept(); i > end; i--) {=>for (uint64_t i = total - kept() + 1; i <= total; i++) {
//! T30MaliFaults.h|address - u.start < u.bytes=>address - u.start <= u.bytes
//! T30MaliFaults.h|constexpr unsigned kT30Unmaps = 1024;=>constexpr unsigned kT30Unmaps = 256;
//! T30MaliFaults.h|return f->number == n ? f : nullptr;=>return f;
//! T30MaliFaults.h|if (victim[i] == f->pid) f->same++; else f->others++;=>f->others++;
//! T30MaliFaults.h|if ((f->flags & T30FaultInReset) && f->same) f->same--;=>
//! T30MaliFaults.h|from[i] < ' ' || from[i] > '~' || from[i] == '"' ? '?' : from[i]=>from[i]
//! T30MaliFaults.h|used = used + unsigned(n) < size ? used + unsigned(n) : size - 1;=>used += unsigned(n);
//! T30Mali.cpp|if (kauth_cred_getuid(kauth_cred_get()) != 0) return EPERM;=>
//! T30Mali.cpp|vm->dev->unmaps.add(va, bytes, vm->id, pid, kind(), nowNs(), freedAt);=>
//! T30Mali.cpp|vm->id = ++dev->vmIds;=>vm->id = 1;
//! T30Mali.cpp|m.outside = address < kVaStart || address >= kVaEnd;=>
//! T30Mali.cpp|m.pastEnd = off >= bo->bytes;=>
//! T30Mali.cpp|m.noMemory = bo->chunks && !m.pastEnd && !bo->chunks[off / kChunk];=>
//! T30Mali.cpp|for (unsigned i = 0; i < j.boCount && !bo; i++) if (j.bos[i]->va == m.liveStart) bo = j.bos[i];=>
//! T30Mali.cpp|m.valid && m.vm == j.vm->id && m.about(j.fence)=>m.valid && m.vm == j.vm->id
//! T30Mali.cpp|m.valid && m.vm == j.vm->id && m.about=>m.valid && m.about
//! T30Mali.cpp|m.valid && m.vm == j.vm->id && m.about(j.fence)=>m.valid && m.vm == j.vm->id && j.started <= m.at
//! T30Mali.cpp|vm->slot = int(n); vm->faulty = false;=>vm->slot = int(n); vm->faulty = false; mmuSeen[n].valid = false;
//! T30Mali.cpp|for (T30MaliFaultLook &m : mmuSeen) m.valid = false;=>
//! T30Mali.cpp|if (inReset) faults.taken(j.pid);=>
//! T30Mali.cpp|if (!own && !resetBlames) return;=>
//! T30Mali.cpp|resetBlames = !faults.fresh() &&=>resetBlames = false &&
//! T30Mali.cpp|if (failure && !faults.fresh()) faults.add(nowNs())->why = why;=>if (!faults.fresh()) faults.add(nowNs())->why = why;
//! T30Mali.cpp|if (failure && !faults.fresh()) faults.add(nowNs())->why = why;=>
//! T30Mali.cpp|if (failure) faults.close(resets, why, ok);=>
//! T30Mali.cpp|d->faults.begin(); d->hung = j.fence;=>d->faults.begin();
//! T30Mali.cpp|      jobSeen[s] = {true, status[s], head, tail};=>
//! T30Mali.cpp|      d->jobSeen[s] = {true, status, head, tail};=>
//! T30Mali.cpp|j.marks & T30ChainFromNext ? T30FaultFromNext : 0=>0
//! T30Mali.cpp|j.ended > j.started ? j.ended - j.started : 0=>now - j.submitted
//! T30Mali.cpp|    if (!ok) failure(j, slot, now);=>    failure(j, slot, now);
//! T30Mali.cpp|memcpy(ctx->vm->who, name, 16);=>
//! T30MaliFaults.h|if (l.valid && !f.slot && l.fence == f.fence) return &l;=>if (l.valid) return &l;
//! T30MaliFaults.h|lists[lists[0].valid ? 1 : 0]=>lists[0]
//! T30Mali.cpp|if ((a | b) && !t.set++)=>if (a && b && !t.set++)
//! T30MaliFaults.h|(submitted < then ? then - submitted : submitted - then) / 1000), submitted < then ? "before" : "after"=>(submitted < then ? then - submitted : submitted - then) / 1000), "before"
//! T30MaliFaults.h|freed ? freed : now, uint32_t(bytes)=>now, uint32_t(bytes)
//! T30MaliFaults.h|if (m.live && m.liveFreed)=>if (false)
//! T30MaliFaults.h|if (l.tail[i][0] | l.tail[i][1])=>if (l.tail[i][0])
//! T30MaliListLook.h|uint32_t(fault - list) & 0xfc000000=>uint32_t(fault) & 0xfc000000
//! T30Mali.cpp|f.submitted = j.submitted;=>
//! T30Mali.cpp|f.submitted = j.submitted;=>f.submitted = j.started;
//! T30Mali.cpp|f.heap = uint32_t(j.heap);=>
//! T30Mali.cpp|kind(), nowNs(), freedAt); }=>kind(), nowNs()); }
//! T30Mali.cpp|m.liveFreed = bo->freedAt;=>
//! T30Mali.cpp|if (b->vm == vm && b->va == m.liveStart) bo = b;=>if (b->va == m.liveStart) bo = b;
//! T30Mali.cpp|for (const T30MaliBo *b = limbo; b && !bo; b = b->nextLimbo)=>for (const T30MaliBo *b = nullptr; b && !bo; b = b->nextLimbo)
//! T30Mali.cpp|if (t.value && ((a & 0xfc000000) == t.value || (b & 0xfc000000) == t.value) && !t.holders++)=>if (t.value && (a & 0xfc000000) == t.value && !t.holders++)
//! T30Mali.cpp|if (t.value && ((a & 0xfc000000)=>if (((a & 0xfc000000)
//! T30Mali.cpp|&& !t.holders++) {=>&& ++t.holders) {
//! T30Mali.cpp|t.tailAt = all > T30MaliListsSeen::kTail ? all - T30MaliListsSeen::kTail : 0;=>t.tailAt = 0;
//! T30Mali.cpp|if (t.headers >= t.tailAt) {=>if (t.headers > t.tailAt) {
//! T30Mali.cpp|j.started, j.ended, uint32_t(j.heap), j.marks};=>j.started, j.ended, 0, j.marks};
//! T30Mali.cpp|if (ran && slot < 2) past[slot][pastAt[slot]++=>if (ran && slot < 1) past[slot][pastAt[slot]++
#define main t30maliHostMain
#include "t30mali-host.cpp"
#undef main
static int gBad;
#define CHECK(c) do { if (!(c)) { printf("  WRONG: %s (line %d)\n", #c, __LINE__); gBad++; } } while (0)

static void pure()
{
  {      // the ring: the newest with the address, only of the same address space, the borders, what falls out
    T30MaliUnmapRing r; r.add(0x2000000, 4096, 1, 5, T30KindPlain, 1); CHECK(!r.find(1, 0x2000000) && !r.kept() && !r.oldest());      // without memory
    static T30MaliUnmap at[kT30Unmaps]; r = {}; r.ring = at;
    CHECK(kT30Unmaps >= 512 && !r.find(1, 0x2000000));
    r.add(0x2000000, 0x4000, 1, 5, T30KindPlain, 100); r.add(0x2000000, 0x8000, 2, 6, T30KindHeap, 200); r.add(0x2000000, 0x4000, 1, 5, T30KindImport, 300);
    const T30MaliUnmap *u = r.find(1, 0x2003fff); CHECK(u && u->at == 300 && u->kind == T30KindImport && u->pid == 5);
    CHECK(!r.find(1, 0x2004000) && !r.find(1, 0x1ffffff) && !r.find(3, 0x2000000)); CHECK(u && u->freed == 300); u = r.find(2, 0x2004000); CHECK(u && u->at == 200 && u->pid == 6);
    for (unsigned i = 0; i < kT30Unmaps - 1; i++) r.add(0x9000000, 0x4000, 9, 9, T30KindPlain, 1000 + i);
    CHECK(r.find(1, 0x2000000) && !r.find(2, 0x2000000) && r.kept() == kT30Unmaps && r.oldest() == 300); r.add(0x9000000, 0x4000, 9, 9, T30KindPlain, 5000); CHECK(!r.find(1, 0x2000000));
    r = {}; r.ring = at; for (unsigned i = 0; i < 512; i++) r.add(0x2000000 + i * 0x4000, 0x4000, 1, 5, T30KindPlain, i + 1); CHECK(r.find(1, 0x2000000));      // the size asked for
  }
  {      // which entries are kept, and the longest text there can be fits; a buffer too small holds
    auto *l = new T30MaliFaultLog; CHECK(!l->entry(0) && !l->entry(1) && !l->fresh()); static char t[T30MaliFaultLog::kText + 8]; memset(t, 7, sizeof t);
    for (unsigned n = 1; n <= 30; n++) {
      T30MaliFault &f = *l->add(~0ull); CHECK(l->fresh() && f.number == n && f.slot == 255); f.why = "the job interrupts do not clear"; f.slot = 1; f.flags = uint8_t(~T30FaultOwn); f.fence = f.jc = f.ranNs = f.reset = ~0ull; f.submitted = f.mmu.liveFreed = 1; f.mmu.was.freed = 2; f.heap = ~0u; f.resetWhy = f.why; f.pid = f.mmu.was.pid = INT32_MIN;
      memcpy(f.name, "WWWWWWWWWWWWWWWW", 17); f.others = f.same = f.job.status = f.job.head = f.job.tail = f.mmu.status = f.mmu.was.bytes = f.mmu.count = ~0u; f.job.valid = f.mmu.valid = f.mmu.live = f.mmu.unmapped = f.mmu.pastEnd = true; f.mmu.bus = f.mmu.ringKept = true;
      f.mmu.address = f.mmu.at = f.mmu.chain[0] = f.mmu.chain[1] = f.mmu.liveStart = f.mmu.liveBytes = f.mmu.was.start = ~0ull;
      if (n > 28) { T30MaliListsSeen &t = l->newLists(); f.slot = 0; f.fence = t.fence = ~0ull - n;
      t.look.shared = true; t.look.why = T30ListLook::MemoryRight; t.look.context = t.look.list = t.look.base = t.look.bottom = t.look.top = t.look.header = ~0ull;
      memset(t.block, 255, sizeof t.block); memset(t.past, 255, sizeof t.past); memset(t.head, 255, sizeof t.head); memset(t.next, 255, sizeof t.next); memset(t.status, 255, sizeof t.status); memset(t.tail, 255, sizeof t.tail); memset(t.held, 255, sizeof t.held); t.value = t.holders = t.holder = ~0u; t.tailAt = 4096;
      t.look.width = t.look.height = t.look.mask = t.look.added = t.headers = t.set = t.firstSet = t.raw = t.state = t.flushNow = t.flushJob = t.odd = ~0u; }
      if (n == 9) { CHECK(l->entry(8) && l->entry(9)); }
    }
    for (unsigned n = 1; n <= 30; n++) CHECK((l->entry(n) != nullptr) == (n <= 8 || n > 22));
    const unsigned full = l->print(t, T30MaliFaultLog::kText, ~0ull, ~0ull, ~0ull, ~0ull); CHECK(full == strlen(t) + 1 && full < T30MaliFaultLog::kText && t[T30MaliFaultLog::kText] == 7); CHECK(strstr(t, "\n#8 at ") && strstr(t, "... 14 not kept") && strstr(t, "\n#23 at ") && !strstr(t, "#22 at ") && !strstr(t, "#9 at ") && strstr(t, "\n#30 at ") && t[full - 2] == '\n');
    printf("the longest text: %u of %u bytes\n", full, T30MaliFaultLog::kText);
    for (unsigned size : {1u, 2u, 100u, 700u}) { memset(t, 7, sizeof t); const unsigned n = l->print(t, size, 1, 1, 1, 1); CHECK(n <= size && strlen(t) + 1 == n && t[size] == 7); } delete l;
  }
  CHECK(T30ListLook::valueOf(0xffffee1fde80, 0xa1fde80) == 0xe4000000 && !T30ListLook::valueOf(0xa1fdf00, 0xa1fde80));      // the fault of 30 Dec 2026, 13:32
  { char n[17]; T30MaliFaultLog::name(n, "a\n\"b\x7f\xc3 c"); CHECK(!strcmp(n, "a??b?? c")); T30MaliFaultLog::name(n, "12345678901234567890"); CHECK(!strcmp(n, "1234567890123456")); }
}

// ---- the driver on the simulated GPU
static T30MaliFault last(uint64_t back = 0) { const T30MaliFault *f = D->faults.entry(D->faults.total - back); if (!f) { CHECK(!"an entry"); return {}; } return *f; }
static std::string text() { std::string s = sysctlDo("t30_gpu_faults"); if (s.empty() || s.back()) { CHECK(!"the text ends with a 0"); return s; } s.pop_back(); return s; }
#define TEXT(what) do { const std::string t_ = text(); if (t_.find(what) == std::string::npos) { printf("  WRONG: no \"%s\" (line %d) in\n%s", what, __LINE__, t_.c_str()); gBad++; } } while (0)
static void settleAll() { runTo(W->now + 20000000); W->finishLine(); CHECK(gOpen.empty()); }
static void name(Client &c, const char *n) { snprintf(c.ctx->vm->who, 17, "%s", n); }
static Plan at(uint64_t va) { Plan p; p.kind = Plan::Heap; p.heapVa = va; p.ns = 3000; return p; }      // the simulated GPU's access there: a fault if it is not mapped
static Plan runs(uint64_t ns) { Plan p; p.ns = ns; return p; }
// The simulated GPU looks at the page tables; here it stumbles over a page that is there (bus error)
static bool stumble(unsigned slot, uint64_t va) { while (!W->slot[slot].active) if (!step(W->now + 1000000)) return false; W->fault(W->slot[slot], va, true); W->pass(1); return true; }
static T30MaliAbiBoCreateReply make(Client &c, uint64_t bytes, uint32_t flags) { T30MaliAbiBoCreateReply r = {}; D->gated([&]() -> IOReturn { return c.ctx->boCreate(bytes, flags, &r); }); CHECK(r.handle); return r; }
static void drop(Client &c, uint64_t handle) { D->gated([&]() -> IOReturn { return c.ctx->boFree(handle); }); }

static void scenes(uint32_t queue)
{
  bootForRuns(); sysctlDo("t30_gpu_queue", queue ? "1" : "0"); runTo(W->now + 1000000); W->rng.seed(7 + queue); W->irqSlow = 0; CHECK(!D->faults.total); TEXT("0 failures since the start");
  Run r = {}; Client a = open(r, 100, 0), b = open(r, 200, 0); name(a, "WindowServer"); name(b, "Safari"); const auto own = a.bo; a.bo = b.bo = {};      // they stay where they are: send() would free them and make others
  uint64_t f, g;

  // The freeze of 29 Dec 2026: an address the driver never hands out, a chain of another process on the other slot
  f = send(a, true, {}, at(0xffffee1fde80)); g = send(b, false, {}, runs(5000000)); settleAll();
  { const T30MaliFault e = last(); CHECK(D->faults.total == 1 && e.fence == f && e.jc == gSent[gByFence[f]].jc && e.slot == 0 && e.pid == 100 && e.others == 1 && e.same == 0 && e.reset == D->resets && (e.flags == T30FaultOwn) && !strcmp(e.why, "job fault"));
    CHECK(e.job.valid && e.job.status == 0x58 && e.job.head == uint32_t(e.jc) && e.job.tail == uint32_t(e.jc)); CHECK(e.mmu.valid && e.mmu.address == 0xffffee1fde80 && e.mmu.outside && !e.mmu.live && !e.mmu.unmapped && !e.mmu.bus && e.mmu.count == 1); CHECK(!gSent[gByFence[g]].ok);
    TEXT("job fault, slot 0"); TEXT("of pid 100 \"WindowServer\""); TEXT("took 1 chains of other processes"); TEXT("(exception 0xc3, read, source 0) at 0xffffee1fde80: neither mapped nor unmapped: the driver never hands out such an address"); TEXT("job status 0x58"); }

  // The fault of 30 Dec 2026, 14:46: a full-screen pass whose first list header is 0 in memory while the GPU followed 0xe4000000
  { Client z = open(r, 100, 0); name(z, "WindowServer"); auto x = make(z, 65536, T30MaliBoNoExec), h = make(z, 65536, T30MaliBoNoExec); auto *w = reinterpret_cast<uint32_t *>(z.ctx->lookup(x.handle)->mem->at); auto *lists = reinterpret_cast<uint32_t *>(z.ctx->lookup(h.handle)->mem->at);
    const uint64_t v = x.gpu_va, list = h.gpu_va + 0x80; auto put = [&](unsigned at, uint64_t value) { memcpy(reinterpret_cast<char *>(w) + at, &value, 8); };
    w[4] = 9 << 1; put(40, v + 0x100); put(0x100 + 56, v + 0x200); put(0x200, list); w[0x208 / 4] = 0x94; w[0x20c / 4] = 1599u << 16 | 2559; put(0x218, v + 0x300); put(0x308, h.gpu_va); put(0x310, h.gpu_va + 0x5c00); put(0x318, list - 0x500);
    lists[(0x80 + 40) / 4] = 0x1234; g = send(z, false, {}, runs(5000)); settleAll();
    T30MaliAbiSubmit q = {}; q.jc = v; q.requirements = T30MaliSubmitFragment; q.bo_count = 1; W->plans[q.jc] = at(0xffff00000000ull | uint32_t(list + 0xe4000000)); D->gated([&]() -> IOReturn { return z.ctx->submit(&q, &x.handle, &f); }); settleAll();
    const T30MaliFault e = last(); CHECK(e.fence == f && D->faults.listsOf(e)); const T30MaliListsSeen k = D->faults.lists[0]; CHECK(k.fence == f && k.look.why == T30ListLook::MemoryRight && k.look.header == list && k.look.base == h.gpu_va && k.look.width == 2560 && k.look.height == 1600);
    CHECK(k.headers == k.look.headerBytes / 8 && k.headers >= 1072 && k.set == 1 && k.firstSet == 5 && k.block[10] == 0x1234 && !k.block[0] && k.head[0] == uint32_t(v));
    bool there = false; for (const T30MaliPast &p : k.past[1]) there |= p.fence == g && p.ended >= p.started; CHECK(there); TEXT("2560x1600 levels 0x94"); TEXT("not 0 (the first: 5)"); TEXT("before on slot 1:");
    f = send(z, true, {}, at(0xffffee1fde80)); settleAll(); CHECK(last().fence == f && !D->faults.listsOf(last()));      // not about lists
    for (unsigned i = 0; i < 2; i++) { W->plans[q.jc] = at(0xffff00000000ull | uint32_t(list + 0xe4000000)); D->gated([&]() -> IOReturn { return z.ctx->submit(&q, &x.handle, &f); }); settleAll();
      if (!i) { CHECK(D->faults.lists[1].value == 0xe4000000 && !D->faults.lists[1].holders); TEXT("no header has a word with the top 6 bits of 0xe4000000 (fault - list)"); auto header = [&](unsigned n) { return lists + (0x80 + n * 8) / 4; }; header(1069)[1] = 0xe4012345; header(1071)[0] = 0xe7000000; header(999)[0] = 7; header(1000)[0] = 0xabc; } }
    CHECK(D->faults.listsOf(last()) == &D->faults.lists[1] && D->faults.lists[1].fence == f && D->faults.listsOf(e) == &D->faults.lists[0]);
    // the value was in other headers than the first: the last one of level 4, in its second word, and one of level 7
    { const T30MaliListsSeen &n = D->faults.lists[1]; CHECK(n.holders == 2 && n.holder == 1069 && !n.held[0] && n.held[1] == 0xe4012345 && n.headers == 1072 && n.tailAt == 1000 && n.set == 5 && n.tail[0][0] == 0xabc && n.tail[69][1] == 0xe4012345 && n.tail[71][0] == 0xe7000000);
      TEXT("2 headers have a word with the top 6 bits of 0xe4000000 (fault - list), the first: number 1069, 0 e4012345"); TEXT("not 0 from header 1000 on: 1000:abc.0 1069:0.e4012345 1071:e7000000.0\n"); }
    // a fault at the list's start: nothing to look for. Its chain lists a tiler heap, and so does one before it on slot 1
    { auto t = make(z, 4u << 20, T30MaliBoNoExec | T30MaliBoHeap); const uint64_t two[2] = {x.handle, t.handle}; T30MaliAbiSubmit s = {}; s.jc = gJc += 64; s.bo_count = 2; W->plans[s.jc] = runs(5000); uint64_t v1 = 0; D->gated([&]() -> IOReturn { return z.ctx->submit(&s, two, &v1); }); settleAll();
      q.bo_count = 2; W->plans[q.jc] = runs(100000); D->gated([&]() -> IOReturn { return z.ctx->submit(&q, two, &f); }); CHECK(stumble(0, list)); settleAll(); CHECK(last().fence == f && last().heap == t.gpu_va && !D->faults.lists[1].holders); TEXT("no value to look for"); char w1[60]; snprintf(w1, sizeof w1, ", tiler heap %#llx", t.gpu_va); TEXT(w1);
      bool with = false; for (const T30MaliPast &p : D->faults.lists[1].past[1]) with |= p.fence == v1 && p.heap == t.gpu_va; CHECK(with); drop(z, t.handle); }
    drop(z, x.handle); drop(z, h.handle); }      // the first and the newest stay

  // A buffer that was freed while its address is still in use. b has a buffer at the same address, which is there; b's own unmaps do not count for a
  { auto x = make(a, 32768, T30MaliBoNoExec), y = make(b, 32768, T30MaliBoNoExec); CHECK(x.gpu_va == y.gpu_va); runTo(W->now + 1000000); const uint64_t then = W->now; drop(a, x.handle); runTo(W->now + 5000000);
    f = send(a, true, {}, at(x.gpu_va + 0x5000)); settleAll(); T30MaliFault e = last(); CHECK(e.fence == f && e.mmu.unmapped && !e.mmu.live && !e.mmu.outside && e.mmu.was.start == x.gpu_va && e.mmu.was.bytes == 32768 && e.mmu.was.pid == 100 && e.mmu.was.kind == T30KindPlain && e.mmu.was.at >= then && e.mmu.was.at < then + 1000000); CHECK(!e.others && !e.same && e.mmu.count == 1); TEXT("inside a range unmapped 5"); CHECK(e.submitted > e.mmu.was.at && e.submitted <= e.mmu.at && e.mmu.was.freed <= e.mmu.was.at); TEXT("; the chain was submitted 5"); TEXT(" us after that unmap");
    // freed while a chain runs: kept, and a fault there says so. A chain handed in after that, but before the unmap, has no right to it
    { auto k = make(a, 16384, T30MaliBoNoExec); g = send(a, true, {}, runs(9000000)); drop(a, k.handle); runTo(W->now + 3000000); const uint64_t sent = W->now; f = send(a, false, {g}, at(k.gpu_va)); settleAll(); e = last(); CHECK(e.fence == f && gSent[gByFence[g]].ok && e.mmu.unmapped && e.mmu.was.start == k.gpu_va && e.submitted >= sent && e.submitted < sent + 100000 && e.submitted > e.mmu.was.freed && e.submitted < e.mmu.was.at);
      TEXT(" us before that unmap, 3"); TEXT(" us after its owner freed it");
      Client c = open(r, 300, 0), d = open(r, 400, 0); c.bo = d.bo = {}; auto m1 = make(c, 16384, T30MaliBoNoExec), m2 = make(d, 16384, T30MaliBoNoExec | T30MaliBoHeap); CHECK(m1.gpu_va == m2.gpu_va);      // another process' buffer at the same address, freed before
      g = send(d, false, {}, runs(9000000)); drop(d, m2.handle); f = send(c, true, {}, runs(3000000)); drop(c, m1.handle); runTo(W->now + 1000000); CHECK(stumble(0, m1.gpu_va + 8)); settleAll();
      for (uint64_t n = D->faults.total; n; n--) if (const T30MaliFault *w = D->faults.entry(n); w && w->fence == f) { e = *w; break; } CHECK(e.fence == f && e.mmu.live && e.mmu.liveKind == T30KindPlain && e.mmu.liveFreed && e.mmu.liveBytes == 16384 && e.mmu.at - e.mmu.liveFreed > 900000 && e.mmu.at - e.mmu.liveFreed < 1200000); TEXT(", freed 1"); TEXT(" us before and kept for its chains"); shut(c); shut(d); }
    auto z = make(a, 16384, T30MaliBoNoExec); CHECK(z.gpu_va == x.gpu_va); drop(b, y.handle); drop(a, z.handle); Client c = open(r, 300, 0); c.bo = {}; auto w = make(c, 16384, T30MaliBoNoExec); CHECK(w.gpu_va == x.gpu_va); 
    f = send(c, true, {}, at(x.gpu_va + 0x4000)); settleAll(); e = last(); CHECK(e.fence == f && e.pid == 300 && e.mmu.valid && !e.mmu.unmapped && !e.mmu.live && !e.mmu.outside && e.mmu.unmaps); TEXT("neither mapped nor in the newest"); TEXT("of pid 300 \"?\"");
    // used again: both are told
    drop(c, w.handle); w = make(c, 16384, T30MaliBoNoExec); f = send(c, false, {}, runs(200000)); CHECK(stumble(1, w.gpu_va + 64)); settleAll(); e = last(); CHECK(e.fence == f && e.slot == 1 && e.mmu.bus && e.mmu.live && e.mmu.unmapped && e.mmu.liveStart == w.gpu_va && e.mmu.liveBytes == 16384 && e.mmu.liveKind == T30KindPlain && !e.mmu.pastEnd); TEXT("(buffer); also inside a range unmapped"); shut(c); }

  // Live mappings: code, a heap's part with and without memory, an import and what lies behind it, one that only a chain still holds
  { auto x = make(a, 16384, 0); f = send(a, true, {}, runs(200000)); CHECK(stumble(0, x.gpu_va)); settleAll(); T30MaliFault e = last(); CHECK(e.fence == f && e.mmu.live && e.mmu.liveKind == T30KindCode); drop(a, x.handle);
    auto h = make(a, 16u << 20, T30MaliBoNoExec | T30MaliBoHeap); f = send(a, true, {}, at(h.gpu_va + 100)); settleAll(); CHECK(gSent[gByFence[f]].ok && last().fence != f);      // it grows: no failure
    f = send(a, true, {}, runs(200000)); CHECK(stumble(0, h.gpu_va + 100)); settleAll(); e = last(); CHECK(e.fence == f && e.mmu.live && e.mmu.liveKind == T30KindHeap && !e.mmu.noMemory && e.mmu.liveBytes == 16u << 20);
    f = send(a, true, {}, runs(200000)); CHECK(stumble(0, h.gpu_va + (3u << 20))); settleAll(); e = last(); CHECK(e.fence == f && e.mmu.noMemory); TEXT("(heap, a part without memory)"); drop(a, h.handle);
    IOBufferMemoryDescriptor *m = IOBufferMemoryDescriptor::inTaskWithOptions(nullptr, 0, 4096, 4096); m->prepare(); Span *s = nullptr; unsigned n = 0; T30MaliAbiBoCreateReply i = {}; CHECK(!T30MaliBo::runs(m, 4096, &s, &n)); D->gated([&]() -> IOReturn { return a.ctx->boImport(4096, m, s, n, &i); }); CHECK(i.handle);
    f = send(a, true, {}, at(i.gpu_va + 8192)); settleAll(); e = last(); CHECK(e.fence == f && e.mmu.live && e.mmu.liveKind == T30KindImport && e.mmu.pastEnd && e.mmu.liveBytes == 4096); TEXT("(import, behind its last page)"); drop(a, i.handle);
    auto k = make(a, 16384, T30MaliBoNoExec); T30MaliAbiSubmit q = {}; q.jc = gJc += 64; q.requirements = T30MaliSubmitFragment; q.bo_count = 1; W->plans[q.jc] = runs(200000);
    D->gated([&]() -> IOReturn { const IOReturn rc = a.ctx->submit(&q, &k.handle, &f); a.ctx->boFree(k.handle); return rc; }); CHECK(stumble(0, k.gpu_va + 8)); runTo(W->now + 20000000); e = last(); CHECK(e.fence == f && e.mmu.live && e.mmu.liveKind == T30KindPlain && e.mmu.liveStart == k.gpu_va);
    k = make(a, 16384, T30MaliBoNoExec); const auto big = make(a, 256u << 20, T30MaliBoNoExec | T30MaliBoHeap); q.jc = gJc += 64; W->plans[q.jc] = runs(200000);      // all that the driver keeps by itself is there already: the chain that lists it holds it alone
    D->gated([&]() -> IOReturn { const IOReturn rc = a.ctx->submit(&q, &k.handle, &f); a.ctx->boFree(big.handle); a.ctx->boFree(k.handle); return rc; }); CHECK(D->limbo && !D->limbo->nextLimbo && stumble(0, k.gpu_va + 8)); runTo(W->now + 20000000); e = last(); CHECK(e.fence == f && e.mmu.live && e.mmu.liveKind == T30KindPlain && e.mmu.liveStart == k.gpu_va && e.mmu.liveFreed); }      // (the address had other buffers before)

  // The other slot gets a chain of the same address space between the fault and its end: the fault still goes to the one that met it, not to the later one
  { const uint64_t before = D->faults.total; f = send(a, true, {}, at(0x7f000000)); while (!W->slot[0].stalled) step(W->now + 1000000); g = send(a, false, {f}, runs(1000), false, true); const uint64_t h = send(a, false, {}, runs(3000000)); (void)g; settleAll();
    bool found = false; for (uint64_t n = before + 1; n <= D->faults.total; n++) { const T30MaliFault *e = D->faults.entry(n); CHECK(e); if (e && e->fence == f) { found = true; CHECK(e->mmu.valid && e->mmu.address == 0x7f000000); } else if (e) CHECK(e->fence == h); } CHECK(found); }
  { a.bo = own; Plan p; p.kind = Plan::MmuFault; bool rebound = false, again = false;      // again: the address space came back for a chain of the other slot while the first one was still there, and it met its fault once more
     for (unsigned k = 0; k < 60 || (k < 600 && !again); k++) { f = send(a, true, {}, p); for (unsigned i = 0; i < 4; i++) send(a, false, {}, runs(2000)); settleAll(); const T30MaliFault *e = nullptr; for (uint64_t n = D->faults.total; n && n + 8 > D->faults.total && !e; n--) if (D->faults.entry(n) && D->faults.entry(n)->fence == f) e = D->faults.entry(n); CHECK(e && e->mmu.valid && e->mmu.address == 0x7f000000 && e->mmu.count >= 1 && e->mmu.count <= 3); again |= e && e->mmu.count > 1; rebound = true; if (gBad > 5) return; } CHECK(rebound && again); a.bo = {}; }
  // A job that is wrong by itself: no MMU fault is told, also none of an earlier chain
  { Plan p; p.kind = Plan::JobFault; p.ns = 40000; f = send(a, true, {}, p); settleAll(); const T30MaliFault e = last(); CHECK(e.fence == f && e.job.valid && !e.mmu.valid && e.ranNs > 30000 && e.ranNs < 200000); }
  {      // the same when the fault before it has brought no reset; and a fault told for another address space of the same slot number
    D->mmuSeen[a.ctx->vm->slot < 0 ? 0 : a.ctx->vm->slot].valid = false; Plan p; p.kind = Plan::JobFault; p.ns = 40000; f = send(a, true, {}, p); while (a.ctx->vm->slot < 0) step(W->now + 1000000); T30MaliFaultLook &m = D->mmuSeen[a.ctx->vm->slot]; m = {}; m.valid = true; m.vm = a.ctx->vm->id; m.at = ~0ull; settleAll(); CHECK(last().fence == f && !last().mmu.valid);
    f = send(a, true, {}, p); while (a.ctx->vm->slot < 0) step(W->now + 1000000); T30MaliFaultLook &o = D->mmuSeen[a.ctx->vm->slot]; o = {}; o.valid = true; o.vm = b.ctx->vm->id; o.at = ~0ull; o.chain[0] = f; settleAll(); CHECK(last().fence == f && !last().mmu.valid); }

  // Out of time, with a bystander of the same process on the other slot
  { Plan p; p.kind = Plan::Hang; const uint64_t n = D->faults.total; f = send(b, true, {}, p); runTo(W->now + 1950000000); send(b, false, {}, runs(900000000)); send(a, false, {}, runs(1000)); runTo(W->now + 2000000000); settleAll(); const T30MaliFault e = last();
    CHECK(D->faults.total == n + 1 && e.fence == f && !strcmp(e.why, "timeout") && (e.flags & T30FaultOwn) && e.ranNs > 1990000000 && e.ranNs < 2600000000 && e.same == 1 && e.others == 0 && !e.mmu.valid); TEXT("timeout, slot 0"); TEXT("0 chains of other processes with it, 1 more of its own"); }
  // A chain that began out of NEXT and failed
  if (queue) { Plan p; p.kind = Plan::JobFault; p.ns = 50000; const uint64_t v = send(a, true, {}, runs(400000)); f = send(a, true, {v}, p); settleAll(); const T30MaliFault e = last(); CHECK(e.fence == f && (e.flags & T30FaultFromNext) && e.ranNs > 40000 && e.ranNs < 200000 && gSent[gByFence[v]].ok); TEXT(", from NEXT"); }
  // Two of one address space at once
  { f = send(a, true, {}, at(0x7f000000)); g = send(a, false, {}, runs(5000000)); settleAll(); const T30MaliFault *e = nullptr; for (uint64_t n = D->faults.total; n && !e; n--) { e = D->faults.entry(n); if (e && e->fence != f) e = nullptr; if (n + 4 < D->faults.total) break; } CHECK(e && e->mmu.valid && e->mmu.about(f) && e->mmu.about(g)); TEXT("(2 chains ran there: any of them may have met it)"); }
  // The GPU itself tells of a fault: each chain on it, or none
  { const uint64_t n = D->faults.total; f = send(a, true, {}, runs(3000000)); g = send(b, false, {}, runs(3000000)); runTo(W->now + 300000); W->gpuRaw |= 1; W->pass(1); settleAll(); CHECK(D->faults.total == n + 2); const T30MaliFault e = last(1), h = last(); CHECK(e.fence == f && h.fence == g && e.others == 1 && h.others == 1 && !e.same && !h.same && !(e.flags & T30FaultOwn) && !strcmp(e.why, "GPU fault") && !e.job.valid); TEXT("on the GPU at a reset (GPU fault), slot 0");
    W->gpuRaw |= 1; W->pass(1); settleAll(); CHECK(D->faults.total == n + 3 && last().slot == 255 && last().reset == D->resets); TEXT("GPU fault, no chain on the GPU"); }
  // A reset we want is no failure, and does not give its number to an entry
  { const uint64_t n = D->faults.total, was = last().reset, resets = D->resets; sysctlDo("t30_gpu_tune", "f0c=-"); settleAll(); CHECK(D->resets == resets + 1 && D->faults.total == n && last().reset == was); }
  { gUid = 501; sysctl_req q; const auto &o = gOids["t30_gpu_faults"]; CHECK(o->handler(o, nullptr, 0, &q) == EPERM && q.out.empty()); gUid = 88; }
  // Behind chains whose first one failed: those never ran, and are no entries
  { Plan p; p.kind = Plan::JobFault; const uint64_t n = D->faults.total; f = send(a, true, {}, p); send(a, true, {f}, runs(1000)); send(a, false, {f}, runs(1000)); settleAll(); CHECK(D->faults.total == n + 1); }
  shut(a); shut(b); CHECK(W->wrong.empty()); for (const auto &x : W->wrong) printf("  %s\n", x.c_str()); W->wrong.clear();
}

// The user client's way: the process' name is there at a fault
static void client()
{
  IOUserClient *c = nullptr; gPid = 4711; CHECK(!D->newUserClient(nullptr, nullptr, 0, &c)); auto *u = static_cast<AGXDeviceUserClient *>(c); Client k; k.ctx = u->ctx; Plan p; p.kind = Plan::JobFault; const uint64_t f = send(k, true, {}, p); settleAll();
  CHECK(last().fence == f && last().pid == 4711 && !strcmp(last().name, "test")); u->clientClose(); look(); gPid = 1;
}

// Random runs: every entry against what the simulated GPU did
static uint64_t gEntries, gWithMmu, gMissing, gLate, gAlone;
static void compare(uint64_t before)
{
  std::map<uint64_t, const Exec *> ran; for (const Exec &e : W->log) ran[e.jc] = &e;
  std::set<uint64_t> told; unsigned kept = 0;
  for (uint64_t n = before + 1; n <= D->faults.total; n++) {
    const T30MaliFault *e = D->faults.entry(n); if (!e) continue; kept++; if (e->slot == 255) { gLate++; CHECK(!strcmp(e->why, "timeout")); continue; }      // it ended well just before the reset for its time took place
    const auto i = gByFence.find(e->fence); if (i == gByFence.end()) { CHECK(!"a chain of this run"); continue; } const Sent &s = gSent[i->second]; const auto x = ran.find(s.jc); told.insert(e->fence); gEntries++;
    CHECK(!s.ok && s.jc == e->jc && s.slot == e->slot); if (x == ran.end()) continue; const Exec &g = *x->second;
    CHECK(g.how != Exec::Fine || e->flags & T30FaultInReset); if (e->job.valid) CHECK(g.how == Exec::Fault || g.how == Exec::Stopped);
    const Plan &p = W->plans[s.jc]; if (g.how == Exec::Fault && (p.kind == Plan::MmuFault || p.kind == Plan::BusFault)) { gWithMmu++; CHECK(e->mmu.valid);
      unsigned there = 0; for (uint64_t c : e->mmu.chain) there += c != 0; if (there == 1) { gAlone++; CHECK(e->mmu.address == 0x7f000000 && e->mmu.bus == (p.kind == Plan::BusFault)); } }      // two that fault in one address space: the GPU has one register for both
    if (g.how == Exec::Fault || g.how == Exec::Stopped) CHECK(e->ranNs + 2000000 > g.end - g.start && e->ranNs < g.end - g.start + 2000000);
  }
  // a chain that failed by itself and is not in the table: a reset came before the driver saw its end (then it is counted there). Only when all entries are kept
  if (kept == D->faults.total - before) for (const Sent &s : gSent) { const auto x = ran.find(s.jc); if (s.settled && !s.ok && x != ran.end() && x->second->how == Exec::Fault && !told.count(s.fence)) { gMissing++; const auto t = std::lower_bound(W->resetAt.begin(), W->resetAt.end(), x->second->end); CHECK(t != W->resetAt.end() && *t - x->second->end < 1500000); } }
}
int main(int argc, char **argv)
{
  const uint64_t many = argc > 1 ? strtoull(argv[1], nullptr, 0) : 400; setvbuf(stdout, nullptr, _IOLBF, 0); pure(); W = new World;
  boot({{"t30-gpu", 6}, {"t30-mali-test", 1}, {"t30-gpu-queue", 1}}); W->finishLine(); CHECK(gLog.back().find("DRIVER PASSED") != std::string::npos); CHECK(D->faults.total); { const std::string t = text(); CHECK(t.find("of pid 0 \"T30Mali\"") != std::string::npos); printf("after the self-tests of the start:\n%s", t.c_str()); } W->wrong.clear();
  for (uint32_t q = 0; q < 2 && !gBad; q++) { scenes(q); if (!gBad) client(); }
  if (!gBad) printf("after the scenes:\n%s", text().c_str());
  bootForRuns(); unsigned n = 0;
  for (uint64_t s = 1; n < many && !gBad; s++) { Run r = make(s); if (!r.faults && !r.hangs) continue; r.resetFails = 0; r.closes = false; n++; const uint64_t before = D->faults.total; if (!run(r)) { gBad++; break; } compare(before); if (gBad) printf("  in the random run %llu\n", s); }
  printf("%u random runs, %llu entries looked at, %llu with an MMU fault, %llu failed chains only counted at a reset, %llu resets that no chain fell to\n%s\n", n, gEntries, gWithMmu, gMissing, gLate, gBad ? "FAILED" : "all right"); if (!gBad) CHECK(gWithMmu > many / 4 && gAlone > many / 8);
  fflush(stdout); _exit(gBad != 0);
}
