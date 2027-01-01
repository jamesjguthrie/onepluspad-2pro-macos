// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30Mali.cpp itself on the host, on a simulated Mali-G57 (t30mali-gpu.h): the driver's own self-test, then thousands of random runs of several
// clients, the display's urgent chains, faults, hangs, heaps that grow, clients that go, and every switch turned while chains run. What must hold:
//   - each chain ends; Done: the GPU ran it once, from beginning to end, and it had ended before anybody heard of it; Failed: it failed itself, was
//     on the GPU at a reset, or a chain it waited for failed, and then it never ran; no chain begins twice
//   - a chain begins after the ends of all it waits for; the chains of a slot begin in order; an urgent one waits for no more than the running one
//     (kern.t30_gpu_queue=1: and the one in NEXT)
//   - each runs in its own address space; nothing else is on the GPU while chains are counted; configuration registers change on an idle GPU
//   - no reset without a fault, and the GPU never stands still for long while something could run
//   - no chain finds an old copy of what the CPU or an earlier chain wrote, and what a finished chain wrote is in memory (the cache model)
//   - who waits for a fence wakes when it is through; counts and the log of chains tell what really happened
//   - no memory is given back while a chain on the GPU can still reach it, also when a soft reset does not complete (then this, and that each
//     chain ends, is all that is asked)
//   - a buffer that its owner frees, or leaves behind when it goes, stays mapped until the chains handed in before have ended, listed or not; then it
//     goes, also after failures and resets; nobody waits for that, and what is kept has a limit
//   - counted in kern.t30_gpu_counts: chains of slot 1 that begin in a tiler heap which an earlier fragment chain of the same process still needs
//   - a GPU whose registers answer all ones, zeros, or that takes no reset and no MMU command: the driver goes on, and works again when it does
// usage: t30mali-host [runs=2000] [first seed=1] [quick: only runs with many chains that fail at once, on a GPU slow to take the one in NEXT; turns: only runs in which the switches are turned often], or t30mali-host drag FILE NEWWAY QUEUE (a log for chains.py)      built by t30mali-run.sh, which makes T30Mali.host.cpp from the driver's text
#include "t30mali-gpu.h"
#include <set>
World *W; long gObjects; static bool gSay; static std::map<std::string, uint32_t> gArgs; static std::map<std::string, sysctl_oid *> gOids;
static OSObject *const gFalse = new OSObject; OSObject *const kOSBooleanFalse = gFalse; task_t kernel_task = reinterpret_cast<task_t>(uintptr_t(1));
static std::vector<std::string> gLog;
void IOLog(const char *f, ...) { char t[600]; va_list a; va_start(a, f); vsnprintf(t, sizeof t, f, a); va_end(a); if (gSay) fputs(t, stdout); gLog.push_back(t); if (gLog.size() > 400) gLog.erase(gLog.begin(), gLog.begin() + 200); }
boolean_t PE_parse_boot_argn(const char *n, void *to, int size) { const auto i = gArgs.find(n); if (i == gArgs.end() || size != 4) return 0; *static_cast<uint32_t *>(to) = i->second; return 1; }
void sysctl_register_oid(sysctl_oid *o) { gOids[o->name] = o; }
// ---- memory: an array from physical 0x80000000 on
#include <sys/mman.h>
#include <unistd.h>
static constexpr uint64_t kArena = 1ull << 30, kPhys = 0x80000000ull; static uint8_t *gArena = static_cast<uint8_t *>(mmap(nullptr, kArena, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_NORESERVE, -1, 0));
static uint64_t gTop, gInUse; static std::map<uint64_t, std::vector<uint8_t *>> gFree; static uint8_t gDevice[0x4000];
void *arenaTake(uint64_t n) { n = (n + 4095) & ~4095ull; auto &f = gFree[n]; uint8_t *p; if (!f.empty()) { p = f.back(); f.pop_back(); memset(p, 0, n); } else { p = gArena + gTop; gTop += n; if (gTop > kArena) { puts("out of memory"); abort(); } } gInUse += n; return p; }
uint64_t physicalOf(const void *p);
void arenaGive(void *p, uint64_t n) { n = (n + 4095) & ~4095ull; if (W) W->given(physicalOf(p), n); gInUse -= n; gFree[n].push_back(static_cast<uint8_t *>(p)); }
uint64_t physicalOf(const void *p) { const uint8_t *b = static_cast<const uint8_t *>(p); if (b < gArena || b >= gArena + kArena) { puts("not physical memory"); abort(); } return kPhys + uint64_t(b - gArena); }
void *hostOf(uint64_t pa) { return pa >= 0x13000000 && pa < 0x13004000 ? gDevice + (pa - 0x13000000) : gArena + (pa - kPhys); }
extern "C" vm_offset_t phystokv(uint64_t pa) { return vm_offset_t(uintptr_t(hostOf(pa))); }
extern "C" boolean_t pmap_valid_address(uint64_t pa) { return pa >= kPhys && pa < kPhys + kArena; }
extern "C" void _disable_preemption(void) {} extern "C" void _enable_preemption(void) {}
static int gPid = 1; extern "C" int proc_selfpid(void) { return gPid; } extern "C" void proc_selfname(char *b, int n) { snprintf(b, size_t(n), "test"); }
uint64_t mach_absolute_time() { W->pass(W->pick(5, 40)); return W->now; }
void IODelay(unsigned us) { W->pass(uint64_t(us) * 1000); }
#include "T30Mali.host.cpp"
extern "C" IOReturn armcpu_spi_attach(uint32_t intid, bool, void (*fn)(void *), void *c, uint32_t *, uint64_t *) { World::Line_ &l = intid == 430 ? W->job : intid == 429 ? W->mmu : W->gpu; l.fn = fn; l.c = c; return 0; }

// ---- the work loop
static T30Mali *D; static IOInterruptEventSource *gIrq; static uint64_t gIrqDue = ~0ull; static int gGate; static unsigned gDepth;
void IOInterruptEventSource::interruptOccurred(void *, IOService *, int) { if (gIrqDue == ~0ull) gIrqDue = W->now + (W->chance(W->irqSlow) ? W->pick(20000, 1000000) : W->pick(1500, 15000)); gIrq = this; }
struct Sleeper { void *event; bool woken; }; static std::vector<Sleeper *> gSleepers;
void IOCommandGate::commandWakeup(void *e, bool) { for (Sleeper *s : gSleepers) if (s->event == e) s->woken = true; }
IOReturn IOCommandGate::runAction(Action a, void *x, void *, void *, void *) { gGate++; const IOReturn r = a(owner, x, nullptr, nullptr, nullptr); gGate--; return r; }

struct Sent { uint64_t fence, jc, at, settled = 0, table; unsigned slot; std::vector<uint64_t> waits; bool urgent, ok = false; uint32_t queue; uint64_t readyAt, heap; };
static std::vector<Sent> gSent; static std::vector<size_t> gOpen; static std::map<uint64_t, size_t> gByFence;
static uint32_t gWasOn;
static void look()      // after each piece of gated work: what has been settled
{
  if (!D || !D->ring) return;
  for (size_t i = 0; i < gOpen.size();) {
    Sent &s = gSent[gOpen[i]]; const T30Mali::Job &j = D->ring[s.fence % kRing];
    if (j.fence != s.fence) { W->bad("fence %llu lost its place", s.fence); s.settled = W->now; }
    else if (j.state == T30Mali::Done || j.state == T30Mali::Failed) { s.settled = W->now; s.ok = j.state == T30Mali::Done; }
    if (s.settled) { s.queue |= D->queueOn && gWasOn ? 0u : 2u; gOpen[i] = gOpen.back(); gOpen.pop_back(); } else i++;
  }
  gWasOn = D->queueOn;      // a reset may have settled a chain and the switch turned within one call
  uint64_t retired = D->nextFence - 1;      // as the driver found it before it kept firstOpen
  for (uint64_t f = D->nextFence > kRing ? D->nextFence - kRing : 1; f < D->nextFence; f++) { const T30Mali::Job &j = D->ring[f % kRing]; if (j.fence == f && (j.state == T30Mali::Queued || j.state == T30Mali::Running)) { retired = f - 1; break; } }
  if (D->retiredFence() != retired) W->bad("retiredFence %llu, must be %llu", D->retiredFence(), retired);
  if (D->dead) W->bad("ended chains not settled");
}
static bool step(uint64_t limit)      // one thing the work loop does, or time that passes; false: the limit
{
  if (gDepth > 6) { puts("too deep"); abort(); }
  uint64_t timer = D && D->timer && D->timer->due ? D->timer->due : ~0ull;
  if (gIrqDue <= W->now && gIrq && !(timer <= W->now && W->chance(50))) { gIrqDue = ~0ull; gGate++; gIrq->action(gIrq->owner, gIrq, 1); gGate--; look(); return true; }
  if (timer <= W->now) { D->timer->due = 0; gGate++; D->timer->action(D->timer->owner, D->timer); gGate--; look(); return true; }
  if (W->now >= limit) return false;
  if (W->busy) { W->pass(50); return true; }
  uint64_t t = std::min({limit, gIrqDue, timer, W->nextEvent(), W->job.due, W->mmu.due, W->gpu.due});
  W->pass(t > W->now ? t - W->now : 0); if (t == ~0ull) return false;
  return true;
}
static void runTo(uint64_t t) { while (step(t)) { } }
void IOSleep(unsigned ms) { runTo(W->now + uint64_t(ms) * 1000000); }
IOReturn IOCommandGate::commandSleep(void *e, AbsoluteTime until, UInt32)
{
  if (!gGate) W->bad("commandSleep without the gate");
  Sleeper s = {e, false}; gSleepers.push_back(&s); gDepth++; const int held = gGate; gGate = 0;
  while (!s.woken && step(until)) { }
  gGate = held; gDepth--; gSleepers.erase(std::find(gSleepers.begin(), gSleepers.end(), &s));
  return s.woken ? THREAD_AWAKENED : THREAD_TIMED_OUT;
}
static std::string sysctlDo(const char *name, const char *value = nullptr)
{
  const auto o = gOids.find(name); if (o == gOids.end()) { printf("no sysctl %s\n", name); abort(); }
  sysctl_req r; if (value) { r.newptr = value; r.in = value; }
  gUid = 0; const int e = o->second->handler(o->second, nullptr, 0, &r); gUid = 88; look(); if (e) return "error " + std::to_string(e); return r.out;
}
static T30Mali *boot(std::map<std::string, uint32_t> args)
{ gArgs = std::move(args); W->softReset(); W->resets = 0; gIrqDue = ~0ull; D = nullptr; T30Mali *d = new T30Mali; IOService *p = new IOService; D = d; const bool ok = d->start(p); if (!ok) { puts("the driver did not start"); abort(); }
  return d;
}
static void bootForRuns() { gSent.clear(); gOpen.clear(); gByFence.clear(); boot({{"t30-gpu-stats", 1}}); sysctlDo("t30_perf", "1"); sysctlDo("t30_perf", "0"); }      // what the counters keep once made

// ---- clients
struct Client {
  T30MaliContext *ctx = nullptr; T30MaliAbiBoCreateReply bo = {}, heap = {}; bool newWay = false, compute = false; uint64_t lastV = 0, lastF = 0, due = 0; unsigned passes = 0;
  int base = 0; unsigned d = 0, t = 0, picture = 0, x = 0; uint64_t usedD[8] = {}, usedT[3] = {}, shown[3] = {}; int final = 0; uint64_t finalFence = 0; uint32_t finalVersion = 0;
};
struct Run { uint64_t seed; uint32_t queue, flush; unsigned faults, hangs, clients, chains; bool model, turns, flushTurns, perf, tune, urgent, closes, waits, longOnes, slowIrq, heaps, slowTake, quickFaults; unsigned resetFails; };
static uint64_t gJc; static uint32_t gVersion; static std::vector<uint32_t> gCur;
static uint64_t send(Client &c, bool fragment, std::vector<uint64_t> waits, Plan p, bool urgent = false, bool passFailed = false)
{
  if (!c.ctx->vm) return 0;
  const uint64_t jc = gJc += 64; T30MaliAbiSubmit s = {}; s.jc = jc; s.requirements = (fragment ? T30MaliSubmitFragment : 0u) | (passFailed ? T30MaliSubmitPassFailed : 0u);
  std::vector<uint64_t> real; waits.erase(std::remove(waits.begin(), waits.end(), 0ull), waits.end()); if (waits.size() > 8) waits.resize(8);
  uint64_t fence = 0, readyAt = 0; IOReturn rc = 0; uint32_t queue = 0; uint64_t handles[2], heap = 0;
  const bool listed = c.bo.handle && W->chance(50); if (listed) handles[s.bo_count++] = c.bo.handle; if (c.bo.handle && (listed || W->chance(50))) p.touch = c.bo.gpu_va + W->pick(0, 3) * 4096;      // not listed: PanVK does not tell of most of what a chain reaches
  if (c.heap.handle && W->chance(60)) { handles[s.bo_count++] = c.heap.handle; heap = uint64_t(c.ctx->vm->id) << 32 | c.heap.gpu_va; }
  s.wait_count = uint32_t(waits.size()); for (size_t i = 0; i < waits.size(); i++) s.wait_fences[i] = waits[i];
  W->plans[jc] = p;
  D->gated([&]() -> IOReturn { for (uint64_t w : waits) if (!passFailed || D->fenceState(w) != T30Mali::Failed) real.push_back(w); queue = D->queueOn; rc = c.ctx->submit(&s, handles, &fence, urgent); if (!rc) { gByFence[fence] = gSent.size(); gOpen.push_back(gSent.size()); gSent.push_back({fence, jc, W->now, 0, c.ctx->vm->root->pa, fragment ? 0u : 1u, real, urgent, false, queue, readyAt, heap}); } return 0; });
  look();
  if (!rc && c.bo.handle && p.touch && W->chance(25)) D->gated([&]() -> IOReturn { c.ctx->boFree(c.bo.handle); c.bo = {}; c.ctx->boCreate(16384, T30MaliBoNoExec, &c.bo); return 0; });      // the chain has it still
  if (rc) { W->plans.erase(jc); if (rc != kIOReturnBusy) W->bad("submit refused: %#x", rc); return 0; }
  return fence;
}
static bool through(uint64_t f) { if (!f) return true; const auto i = gByFence.find(f); return i == gByFence.end() || gSent[i->second].settled; }
static uint64_t length(const Run &r) { if (r.longOnes && W->chance(10)) return W->pick(900000000, 1700000000); return W->chance(40) ? W->pick(300, 4000) : W->chance(70) ? W->pick(4000, 90000) : W->pick(90000, 900000); }
static Plan plan(const Run &r, Client &c)
{
  Plan p; p.ns = length(r);
  if (r.faults && W->chance(r.faults)) { p.kind = Plan::Kind(W->pick(1, 3)); if (p.kind == Plan::JobFault) p.ns = r.quickFaults && W->chance(70) ? W->pick(1, 60) : W->pick(200, 100000); }
  else if (r.hangs && W->rng() % 1000 < r.hangs) p.kind = W->chance(50) ? Plan::Hang : Plan::Late;
  else if (r.heaps && c.heap.handle && W->chance(4)) { p.kind = Plan::Heap; p.heapVa = c.heap.gpu_va + W->rng() % (16u << 20); }
  return p;
}
static uint32_t cpuWrites(int r) { gCur[size_t(r)] = ++gVersion; W->lines[size_t(r)].mem = gVersion; return gVersion; }
static void reads(Plan &p, int r) { p.reads.push_back(r); p.expect.push_back(gCur[size_t(r)]); }
static void writes(Plan &p, int r) { gCur[size_t(r)] = ++gVersion; p.writes.push_back(r); p.version.push_back(gVersion); }
// A client's next pass: a vertex chain and a fragment chain, as PanVK sends them (the old way: each waits for all before; the new way: the vertex
// chain does not wait for the fragment chain before it, and that one's successor counts on the slot's order)
static void pass(const Run &r, Client &c, Client *display)
{
  if (!c.passes) {
    if (c.finalFence) {      // the picture is through: the CPU looks at it in memory, the display turns it
      if (!through(c.finalFence)) { c.due = W->now + W->pick(5000, 300000); return; }
      if (r.model) { const auto &l = W->lines[size_t(c.final)]; if (l.mem != c.finalVersion) W->bad("a finished picture is not in memory: resource %d version %u, must be %u", c.final, l.mem, c.finalVersion); }
      if (r.urgent && display) { Plan p; p.ns = W->pick(20000, 400000); if (r.model) reads(p, c.final); c.shown[c.picture % 3] = send(*display, false, {}, p, true); }
      c.finalFence = 0; c.picture++;
    }
    if (!through(c.shown[c.picture % 3])) { c.due = W->now + W->pick(5000, 100000); return; }
    c.passes = unsigned(W->pick(1, 7));
  }
  Plan v = plan(r, c), f = plan(r, c); std::vector<uint64_t> vw, fw; const bool last = c.passes == 1;
  if (v.ns > 100000 && !r.longOnes) v.ns /= 8;
  const unsigned t = c.t++ % 3; int dst = 0;
  if (r.model) {
    const unsigned d = c.d++ % 8; const int dr = c.base + int(d), tr = c.base + 8 + int(t);
    if (through(c.usedD[d])) cpuWrites(dr);
    reads(v, dr); writes(v, tr); reads(f, dr); reads(f, tr); reads(f, c.base + 11 + int(c.x)); if (!last) c.x ^= 1; dst = last ? c.base + 13 + int(c.picture % 3) : c.base + 11 + int(c.x); writes(f, dst);
    c.usedD[d] = D->nextFence + 1;      // below: the fragment chain
  }
  if (c.newWay) { vw = {c.usedT[t]}; if (W->chance(20)) vw.push_back(c.lastV); } else vw = {c.lastV, c.lastF};
  if (!r.model && W->chance(5) && !gSent.empty()) for (unsigned k = 0; k < 3; k++) vw.push_back(gSent[gSent.size() - 1 - W->rng() % std::min<size_t>(gSent.size(), 40)].fence);
  const bool pf = W->chance(30);
  if ((c.compute || W->chance(3)) && !r.model) { c.lastV = send(c, false, vw, v, false, pf); c.passes--; c.due = W->now + W->pick(100, 20000); return; }      // a dispatch alone
  // both or neither: the ring has room for two
  if (D->nextFence > kRing - 3 && D->retiredFence() + kRing - 3 < D->nextFence) { c.due = W->now + 100000; if (r.model) { W->bad("ring full in a model run"); } return; }
  const uint64_t fv = send(c, false, vw, v, false, pf);
  fw = {fv}; if (!c.newWay) fw.push_back(c.lastF);
  if (W->chance(20)) W->pass(W->pick(1000, 60000));      // another call under the gate in between
  const uint64_t ff = send(c, true, fw, f, false, pf);
  c.lastV = fv; c.lastF = ff; c.usedT[t] = ff; if (r.model) { if (c.usedD[(c.d - 1) % 8] != ff) c.usedD[(c.d - 1) % 8] = ff; }
  if (last) { c.final = dst; c.finalFence = ff; c.finalVersion = r.model ? f.version[0] : 0; }
  c.passes--; c.due = W->now + (W->chance(60) ? W->pick(100, 15000) : W->pick(15000, 700000));
}
static constexpr uint64_t kResetLook = 1500;      // the driver looks, then writes the reset: an end in between counts as failed, as all that is on the GPU then
static void check(const Run &r, uint64_t from, uint64_t quiet)
{
  std::map<uint64_t, std::vector<const Exec *>> ran; for (const Exec &e : W->log) ran[e.jc].push_back(&e);
  uint64_t lastStart[2] = {}, lastEnd[2] = {}; std::map<uint64_t, const Exec *> starts[2];
  for (const Exec &e : W->log) if (e.start >= from && e.slot < 2) starts[e.slot][e.start] = &e;
  for (const Sent &s : gSent) {
    const auto x = ran.find(s.jc); const Exec *e = x == ran.end() ? nullptr : x->second[0];
    if (!s.settled) { W->must("fence %llu never ended", s.fence); continue; }
    if (e && x->second.size() > 1) W->bad("fence %llu began %zu times", s.fence, x->second.size());
    bool lost = false; uint64_t could = s.at;
    for (uint64_t w : s.waits) {
      const auto i = gByFence.find(w); if (i == gByFence.end()) continue; const Sent &d = gSent[i->second];
      const auto over = gByFence.find(w + kRing); const bool forgotten = over != gByFence.end() && gSent[over->second].at <= (e ? e->start : s.settled);      // as ever: 256 chains later its place is another's, and it counts as done
      if (!d.ok) lost = true; if (forgotten) { could = std::max(could, d.settled); if (!d.ok) W->cover("a failure forgotten after 256 chains (as before)"); continue; }
      could = std::max(could, d.settled); const auto y = ran.find(d.jc);
      if (e && (!d.ok || y == ran.end() || y->second[0]->how != Exec::Fine || y->second[0]->end > e->start)) W->bad("fence %llu began before fence %llu, which it waits for, had ended well", s.fence, w);
    }
    if (s.ok && (!e || e->how != Exec::Fine || e->end > s.settled)) W->bad("fence %llu is done, but the GPU %s", s.fence, !e ? "never ran it" : e->how != Exec::Fine ? "did not finish it" : "finished it later");
    // the first in its slot, but the slot had not taken it yet when a fault of the other slot reset the GPU: it counts as on the GPU, as ever
    const bool droppedThen = !s.ok && !e && std::find(W->dropped.begin(), W->dropped.end(), s.jc) != W->dropped.end();
    if (droppedThen) W->cover("not yet taken by its slot at a reset (fails as before)");
    if (!s.ok && !e && !lost && !droppedThen) W->bad("fence %llu failed though it never began and all it waited for was well", s.fence);
    if (!s.ok && e && e->how == Exec::Fine && s.queue == 1) {
      const auto t = std::lower_bound(W->resetAt.begin(), W->resetAt.end(), e->end); const uint64_t before = t == W->resetAt.end() ? ~0ull : *t - e->end;
      if (before > kResetLook) W->bad("fence %llu failed though the GPU had finished it (a reset %llu ns later)", s.fence, before); else W->cover("ended between the last look and a reset");
    }
    if (!s.ok && !r.faults && !r.hangs && !(r.closes && r.heaps)) W->bad("fence %llu failed in a run without faults", s.fence);
    if (e && e->how == Exec::Stopped && e->end - e->start < 1900000000) W->bad("fence %llu was stopped after %llu us", s.fence, (e->end - e->start) / 1000);
    if (!e) { lastEnd[s.slot] = std::max(lastEnd[s.slot], s.settled); continue; }
    if (e->table != s.table && !(e->unmapped && r.faults)) W->bad("fence %llu ran in another address space", s.fence);
    if (e->unmapped && s.queue == 1 && !r.turns) { const auto p = starts[s.slot].find(e->start); (void)p; W->cover("began without its memory"); }
    if (s.urgent) {
      unsigned before = 0; for (auto i = starts[s.slot].upper_bound(s.at + 600); i != starts[s.slot].end() && i->first < e->start; ++i) { const auto q = std::find_if(gSent.begin(), gSent.end(), [&](const Sent &o) { return o.jc == i->second->jc; }); before += q != gSent.end() && !q->urgent; }
      if (before > (s.queue & 1)) W->bad("urgent fence %llu: %u chains began before it", s.fence, before); if (before) W->cover("an urgent chain waited for the one in NEXT");
    } else {
      if (e->start < lastStart[s.slot]) W->bad("fence %llu began before an older one of its slot", s.fence);
      lastStart[s.slot] = e->start;
      could = std::max(could, lastEnd[s.slot]);
      if (quiet && !r.urgent && e->start > could && e->start - could > quiet) W->bad("fence %llu began %llu us after it could have", s.fence, (e->start - could) / 1000);
    }
    lastEnd[s.slot] = std::max(lastEnd[s.slot], s.settled);
  }
}
static Client open(const Run &r, int pid, int base) { Client c; D->gated([&]() -> IOReturn { c.ctx = T30MaliContext::create(D); c.ctx->pid = pid; c.ctx->boCreate(16384, T30MaliBoNoExec, &c.bo); if (r.heaps) c.ctx->boCreate(16u << 20, T30MaliBoNoExec | T30MaliBoHeap, &c.heap); return 0; }); c.newWay = W->chance(70); c.compute = r.hangs && W->chance(40); c.base = base; return c; }
static void shut(Client &c) { D->gated([&]() -> IOReturn { c.ctx->close(); c.ctx->release(); c.ctx = nullptr; return 0; }); look(); }

static uint64_t gChains;
static bool gQuick, gTurns;
static bool run(const Run &r)
{
  W->rng.seed(r.seed * 0x9e3779b97f4a7c15ull + 1); W->log.clear(); W->resetAt.clear(); W->dropped.clear(); W->plans.clear(); W->lines.clear(); gSent.clear(); gOpen.clear(); gByFence.clear();
  W->irqSlow = r.slowIrq ? 25 : 2; W->yields = unsigned(W->pick(10, 90)); W->resumes = unsigned(W->pick(3, 70)); W->stray = W->chance(30) ? 30 : 3; W->compareEqual = W->chance(50); W->takeMax = r.slowTake ? 1500 : 150;
  char t[8]; snprintf(t, sizeof t, "%u", r.queue); sysctlDo("t30_gpu_queue", t); snprintf(t, sizeof t, "%u", r.flush); sysctlDo("t30_gpu_flush", t); sysctlDo("t30_gpu_counts", "0"); sysctlDo("t30_chains", "0"); sysctlDo("t30_chains", "1"); runTo(W->now + 1000);
  const long objects = gObjects; const uint64_t inUse = gInUse; const unsigned resets = W->resets; unsigned tunes = 0; const uint64_t from = W->now;
  gCur.assign(400, 0); if (r.model) W->lines.resize(400);
  std::vector<Client> cs; for (unsigned i = 0; i < r.clients; i++) cs.push_back(open(r, 100 + int(i), int(i) * 20)); Client display = open(r, 0, 380);
  bool perfOn = false; W->resetFails = r.resetFails; W->lax = r.resetFails != 0; W->keeps = !r.faults && !r.hangs && !(r.closes && r.heaps);
  while (gSent.size() < r.chains) {
    Client *c = &cs[0]; for (Client &k : cs) if (k.due < c->due) c = &k;
    if (!step(std::max(c->due, W->now)) || c->due <= W->now) {
      const uint64_t dice = W->rng() % 1000;
      if (gTurns && dice >= 500) sysctlDo("t30_gpu_queue", D->queueWant ? "0" : "1");
      else if (gTurns && dice >= 350 && dice < 450) { snprintf(t, sizeof t, "%u", D->flushWay == 1 ? 2u : 1u); sysctlDo("t30_gpu_flush", t); }
      if (r.turns && dice < 15) { sysctlDo("t30_gpu_queue", W->chance(50) ? "1" : "0"); }
      if (r.flushTurns && dice >= 20 && dice < 30 + (r.model ? 40 : 0)) { snprintf(t, sizeof t, "%u", W->chance(70) ? (D->flushWay == 1 ? 2u : 1u) : unsigned(W->pick(0, 2))); sysctlDo("t30_gpu_flush", t); }
      if (r.perf && dice >= 230 && dice < 245) { perfOn = !perfOn; sysctlDo("t30_perf", perfOn ? "1" : "0"); }
      if (r.tune && dice >= 250 && dice < 256) { tunes++; sysctlDo("t30_gpu_tune", W->chance(50) ? "f0c=0" : "f0c=-"); }
      if (r.closes && dice >= 260 && dice < 270) { const size_t i = W->rng() % cs.size(); const int base = cs[i].base; shut(cs[i]); cs[i] = open(r, 200 + int(dice), base); c = &cs[i]; }
      if (r.waits && dice >= 280 && dice < 330 && !gSent.empty()) {
        const Sent s = gSent[gSent.size() - 1 - W->rng() % std::min<size_t>(gSent.size(), 60)]; int32_t result = 2; const uint64_t began = W->now;
        if (dice < 310) { D->gated([&]() -> IOReturn { return display.ctx->waitFence(s.fence, 20000000000ull, &result); }); const Sent &n = gSent[gByFence[s.fence]]; if (!n.settled || result != (n.ok || D->ring[s.fence % kRing].fence != s.fence ? 0 : -1)) W->bad("waitFence %llu says %d", s.fence, result); else if (W->now - std::max(n.settled, began) > 300000) W->bad("waitFence %llu woke %llu us late", s.fence, (W->now - std::max(n.settled, began)) / 1000); }
        else { const OSSymbol name("sm8750-gpu-fence-wait"); D->callPlatformFunction(&name, false, reinterpret_cast<void *>(uintptr_t(uint32_t(s.fence))), nullptr, &result, nullptr); uint64_t last = began; for (const Sent &o : gSent) if (o.fence <= s.fence) { if (!o.settled) W->bad("the display goes on before fence %llu", o.fence); last = std::max(last, o.settled); } if (W->now - last > 300000) W->bad("the display woke %llu us late", (W->now - last) / 1000); }
      }
      if (r.urgent && !r.model && dice >= 400 && dice < 440) { Plan p; p.ns = W->pick(5000, 300000); send(display, false, {}, p, true); }
      if (c->due <= W->now) pass(r, *c, &display);
    }
    if (W->wrong.size()) break;
  }
  const uint64_t end = W->now + 60000000000ull; while (!gOpen.empty() && step(end) && !W->wrong.size()) { }
  if (perfOn) sysctlDo("t30_perf", "0");
  runTo(W->now + 3000000); W->finishLine();
  if (D->queueWant != D->queueOn) W->bad("the switch never took effect");
  if (!W->idle() || D->running[0] || D->running[1] || D->next[0] || D->next[1]) W->bad("something is left on the GPU");
  if (!(W->jobMask == kJobBits)) W->bad("the job line is left masked");
  // sleeping waiters, timers and slow interrupts aside, a chain begins soon
  gChains += gSent.size(); check(r, from, r.perf || r.longOnes ? 0 : r.clients > 6 ? 0 : (r.turns || r.tune || r.faults || r.hangs || (r.closes && r.heaps) ? 9000000ull + (r.hangs ? 2600000000ull : 0) : 2600000ull));
  if (!r.faults && !r.hangs && !(r.closes && r.heaps) && W->resets - resets > tunes) W->bad("%u resets, %u wanted", W->resets - resets, tunes);
  // the log and the counts against what the GPU did
  { const std::string b = sysctlDo("t30_chains_log"); const auto *h = reinterpret_cast<const T30MaliChainsHeader *>(b.data()); const auto *c = reinterpret_cast<const T30MaliChainRecord *>(h + 1); std::map<uint64_t, const Exec *> by; for (const Exec &e : W->log) by[e.jc] = &e; const std::set<uint64_t> drop(W->dropped.begin(), W->dropped.end()); size_t neverTaken = 0; for (uint64_t jc : drop) if (!by.count(jc) && !gSent.empty()) for (const Sent &s : gSent) neverTaken += s.jc == jc && !s.ok;
    if (h->total != gSent.size()) W->bad("%llu chains in the log, %zu sent", h->total, gSent.size());
    uint64_t busy[2] = {}, real[2] = {}, lastEnd[2] = {}, n = 0; for (uint32_t i = 0; i < h->count; i++) { const auto &k = c[i]; const Sent &s = gSent[gByFence[k.fence]]; const auto e = by.find(s.jc); if (k.slot != s.slot || bool(k.flags & T30ChainOk) != s.ok || (bool(k.flags & T30ChainNeverStarted) != (e == by.end()) && !drop.count(s.jc))) W->bad("the log is wrong about fence %llu (flags %#x)", k.fence, k.flags); if (e == by.end()) continue;
      if (k.started < lastEnd[k.slot] || k.ended < k.started || k.seen < k.ended) W->bad("times of fence %llu in the log: %llu %llu %llu, the one before ended %llu", k.fence, k.started, k.ended, k.seen, lastEnd[k.slot]);
      if (s.ok && (k.ended + 1000 < e->second->end || k.started > e->second->start + 2000 + (k.flags & T30ChainFromNext ? 1100000 : 0))) W->bad("fence %llu ran %llu..%llu, the log says %llu..%llu", k.fence, e->second->start, e->second->end, k.started, k.ended);
      lastEnd[k.slot] = k.ended; busy[k.slot] += k.ended - k.started; real[k.slot] += e->second->end - e->second->start; n++; }
    for (unsigned s = 0; s < 2 && !r.slowIrq && !r.faults && !r.hangs && n; s++) if (busy[s] + 1000 * n < real[s] || busy[s] > real[s] + 45000 * n) W->bad("slot %u: the log has %llu us of work, the GPU did %llu us in %llu chains", s, busy[s] / 1000, real[s] / 1000, n);
    uint64_t chains = 0; for (const auto &k : gCounts) chains += k.chains; if (chains < by.size() || chains > by.size() + neverTaken) W->bad("%llu chains counted, %zu ran", chains, by.size());
    if (!r.queue && !r.turns && gCounts[0].fromNext + gCounts[1].fromNext + gCounts[0].takenBack + gCounts[1].takenBack) W->bad("NEXT was used with the switch off");
    if (r.heaps) {      // at least the chains whose fragment chain was still open when they had ended; at most those that began before the driver knew of its end
      uint64_t least = 0, most = 0; for (size_t i = 0; i < gSent.size(); i++) { const Sent &s = gSent[i]; const auto e = by.find(s.jc); if (!s.slot || !s.heap || e == by.end()) continue; bool sure = false, may = false;
        for (size_t k = i > kRing ? i - kRing : 0; k < i; k++) { const Sent &o = gSent[k]; if (o.slot || o.heap != s.heap) continue; sure |= o.settled > s.settled; may |= o.settled + 10000 > e->second->start; } least += sure; most += may; }
      if (gCounts[1].sameHeap < least || gCounts[1].sameHeap > most + neverTaken) W->bad("%llu chains began in a heap in use, must be %llu to %llu", gCounts[1].sameHeap, least, most); if (least) W->cover("began in a heap in use"); } }
  for (Client &c : cs) shut(c); shut(display); runTo(W->now + 1000); W->keeps = false; if (D->limbo) W->must("freed buffers are kept with nothing left to do");
  if (r.resetFails) { W->resetFails = 0; sysctlDo("t30_gpu_tune", "f0c=-"); runTo(W->now + 3000000); W->finishLine(); W->lax = false; if (W->jobMask != kJobBits || !W->idle()) W->bad("no way back after resets that failed"); }
  if (gObjects != objects || gInUse != inUse) W->must("%ld objects and %lld bytes left over", gObjects - objects, (long long)(gInUse - inUse));
  if (W->wrong.empty()) return true;
  printf("WRONG in seed %llu (queue %u flush %u faults %u hangs %u clients %u model %d turns %d perf %d tune %d urgent %d closes %d waits %d long %d slow %d heaps %d slowTake %d quickFaults %d resetFails %u):\n", r.seed, r.queue, r.flush, r.faults, r.hangs, r.clients, r.model, r.turns, r.perf, r.tune, r.urgent, r.closes, r.waits, r.longOnes, r.slowIrq, r.heaps, r.slowTake, r.quickFaults, r.resetFails);
  for (size_t i = 0; i < W->wrong.size() && i < 6; i++) printf("   %s\n", W->wrong[i].c_str());
  for (size_t i = gLog.size() > 6 ? gLog.size() - 6 : 0; i < gLog.size(); i++) printf("   | %s", gLog[i].c_str());
  return false;
}
static Run make(uint64_t seed)
{
  std::mt19937_64 g(seed * 77 + 5); auto one = [&](unsigned in) { return g() % in == 0; };
  Run r = {}; r.seed = seed; r.queue = one(4) ? 0 : 1; r.flush = uint32_t(g() % 3); r.clients = one(10) ? 11 : 1 + unsigned(g() % 3); r.chains = 60 + unsigned(g() % 400);
  r.model = one(3); if (!r.model) { r.faults = one(2) ? 1 + unsigned(g() % 4) : 0; r.hangs = one(6) ? 5 : 0; r.closes = one(4); r.longOnes = one(12); r.heaps = one(3); }
  r.turns = one(3); r.flushTurns = one(3); r.perf = one(6); r.tune = one(6); r.urgent = one(3); r.waits = one(3); r.slowIrq = one(3);
  r.slowTake = one(4); r.quickFaults = r.faults && one(3); r.resetFails = r.faults && one(6) ? 20 : 0;
  if (gQuick) { r.model = r.longOnes = r.turns = r.perf = false; r.faults = 6; r.queue = 1; r.slowTake = r.quickFaults = true; r.resetFails = 0; }
  if (gTurns) { r.model = r.turns = r.flushTurns = true; r.faults = r.hangs = r.resetFails = 0; r.closes = r.longOnes = r.heaps = r.quickFaults = false; }
  if (r.model && r.clients > 6) r.clients = 6; if (r.longOnes) r.chains = 80;
  return r;
}
// The GPU stops answering while chains run, then answers again
static bool silent(World::Dead how, uint32_t queue)
{
  bootForRuns(); sysctlDo("t30_gpu_queue", queue ? "1" : "0"); runTo(W->now + 1000000);
  W->log.clear(); gSent.clear(); gOpen.clear(); gByFence.clear(); Run r = {}; Client c = open(r, 88, 0);
  for (unsigned k = 0; k < 6; k++) { Plan p; p.ns = 300000; if (how == World::Stuck) p.kind = Plan::Hang; send(c, k & 1, {}, p); }
  runTo(W->now + 299000); W->lax = true; W->dead = how; uint64_t longest = 0; const uint64_t from = W->now, end = from + 60000000000ull;
  for (;;) { W->atOnce = 0; const uint64_t was = W->now; const bool irq = gIrqDue <= was || (D->timer->due && D->timer->due <= was); if (gOpen.empty() || !step(end)) break; if (irq) longest = std::max(longest, W->now - was); }
  const uint64_t took = W->now - from; const size_t open_ = gOpen.size(); W->dead = World::Answers; W->finishLine();
  sysctlDo("t30_gpu_tune", "f0c=-"); runTo(W->now + 3000000000ull); W->lax = false; Plan p; p.ns = 5000; const uint64_t f = send(c, true, {}, p); runTo(W->now + 10000000); const bool again = through(f) && gSent[gByFence[f]].ok; shut(c); W->finishLine();
  const bool ok = !open_ && again && W->wrong.empty();
  printf("a GPU that %s, queue %u: %s; 6 chains given up after %llu ms, the longest piece of work under the gate %llu ms\n", how == World::Ones ? "answers all ones" : how == World::Zeros ? "answers zeros" : "takes no reset and no MMU command", queue, ok ? "the driver goes on, and works when it is back" : open_ ? "WRONG: chains stay open" : "WRONG: it does not work again", took / 1000000, longest / 1000000);
  for (const auto &x : W->wrong) printf("   %s\n", x.c_str()); W->wrong.clear(); return ok;
}
// Freed buffers that chains may still reach, step by step; then the count of chains that begin in a tiler heap in use
static bool kept(uint32_t queue)
{
  bootForRuns(); sysctlDo("t30_gpu_queue", queue ? "1" : "0"); runTo(W->now + 1000000); W->rng.seed(5 + queue); W->irqSlow = 0; W->log.clear(); gSent.clear(); gOpen.clear(); gByFence.clear();
  bool good = true; auto is = [&](bool ok, const char *what) { if (!ok) { printf("WRONG: freed buffers, queue %u: %s\n", queue, what); good = false; } };
  Run r = {}; const long objects = gObjects; const uint64_t inUse = gInUse;
  auto make = [&](Client &c, uint64_t bytes, uint32_t flags = T30MaliBoNoExec) { T30MaliAbiBoCreateReply b = {}; D->gated([&]() -> IOReturn { return c.ctx->boCreate(bytes, flags, &b); }); return b; };
  auto drop = [&](Client &c, uint64_t handle) { D->gated([&]() -> IOReturn { return c.ctx->boFree(handle); }); };
  auto client = [&](int pid) { Client c = open(r, pid, 0); drop(c, c.bo.handle); c.bo = {}; return c; };
  auto runs = [](uint64_t ns, uint64_t touch = 0) { Plan p; p.ns = ns; p.touch = touch; return p; };
  auto mapped = [](const Client &c, uint64_t va) { uint32_t w; return c.ctx->vm->word(va, &w); };
  auto until = [&](uint64_t f) { while (!through(f)) step(~0ull); return gSent[gByFence[f]].ok; };
  Client a = client(100), b = client(200); drop(a, make(a, 16384).handle);
  {      // freed with one chain on the GPU and one behind it that reads the buffer; neither lists it
    const uint64_t before = gInUse; const auto x = make(a, 16384); const uint64_t f = send(a, true, {}, runs(400000)), g = send(a, false, {f}, runs(300000, x.gpu_va)), was = W->now; drop(a, x.handle);
    is(W->now - was < 100000, "the call waited"); is(mapped(a, x.gpu_va), "unmapped at once"); is(until(f) && mapped(a, x.gpu_va), "unmapped after the first chain"); is(until(g), "the chain that reads it failed"); is(!mapped(a, x.gpu_va) && gInUse == before, "not given back after the last chain"); }
  { const uint64_t f = send(b, true, {}, runs(400000)); const auto x = make(a, 16384); drop(a, x.handle); is(!mapped(a, x.gpu_va), "kept though its process has nothing to do"); until(f); }
  { Plan p = runs(200000); p.kind = Plan::JobFault; const auto x = make(a, 16384); const uint64_t f = send(a, true, {}, p); drop(a, x.handle); is(mapped(a, x.gpu_va), "unmapped before the chain failed"); is(!until(f), "that chain should fail"); is(!mapped(a, x.gpu_va), "kept after a failure and its reset"); }
  {      // the owner goes with chains queued; also one with more than may be kept
    Client c = client(300); const auto x = make(c, 16384); make(c, 512ull << 20, T30MaliBoNoExec | T30MaliBoHeap); const uint64_t early = D->limboEarly, f = send(c, true, {}, runs(300000)), g = send(c, false, {f}, runs(300000, x.gpu_va)); shut(c);
    is(until(g), "a chain failed whose process had gone"); is(!D->limbo && D->limboEarly == early, "a close kept too long or too short"); }
  {      // no more than kMostKept
    const uint64_t before = gInUse, early = D->limboEarly, f = send(a, true, {}, runs(1000000000)); for (unsigned i = 0; i < 12; i++) drop(a, make(a, 32u << 20).handle);
    is(gInUse - before > kMostKept - 1 && gInUse - before < kMostKept + (1u << 20), "not the memory that may be kept"); is(D->limboEarly == early + 4, "not the number that goes at once"); until(f); is(gInUse - before < 1u << 20 && !D->limbo && !a.ctx->vm->keptBytes, "the memory did not come back"); }
  {      // no address left: what is kept makes room. The other process' buffers stay, and so does the order
    std::vector<uint64_t> all; const uint32_t heap = T30MaliBoNoExec | T30MaliBoHeap; for (unsigned i = 0; i < 7; i++) all.push_back(make(a, 512ull << 20, heap).handle); const auto x = make(a, 256ull << 20, heap), y = make(b, 16384), z = make(b, 16384);
    const uint64_t f = send(a, true, {}, runs(500000)), g = send(b, false, {}, runs(700000, y.gpu_va)); drop(b, y.handle); drop(a, x.handle); is(a.ctx->vm->keptBytes == 256ull << 20, "not kept");
    const auto n = make(a, 256ull << 20, heap); is(n.handle, "no buffer though there was room to make"); is(mapped(b, y.gpu_va), "another process' buffer went with it"); drop(b, z.handle); until(f); is(until(g), "the other process' chain failed"); is(!mapped(b, y.gpu_va) && !mapped(b, z.gpu_va) && !D->limbo, "something is left");
    drop(a, n.handle); for (uint64_t h : all) drop(a, h); }
  {      // the heaps
    const auto ha = make(a, 4u << 20, T30MaliBoNoExec | T30MaliBoHeap), hb = make(b, 4u << 20, T30MaliBoNoExec | T30MaliBoHeap), other = make(a, 4u << 20, T30MaliBoNoExec | T30MaliBoHeap); is(ha.gpu_va == hb.gpu_va, "the test wants the same address in both"); sysctlDo("t30_gpu_counts", "0");
    auto with = [&](Client &c, bool fragment, uint64_t handle, uint64_t ns, uint64_t wait = 0) { T30MaliAbiSubmit s = {}; uint64_t f = 0; s.jc = gJc += 64; s.requirements = fragment ? T30MaliSubmitFragment : 0; s.bo_count = handle != 0; s.wait_count = wait != 0; s.wait_fences[0] = wait; W->plans[s.jc] = runs(ns); D->gated([&]() -> IOReturn { return c.ctx->submit(&s, &handle, &f); }); look(); return f; };
    auto all = [&] { runTo(W->now + 5000000); }; auto count = [&] { return gCounts[1].sameHeap; };
    const uint64_t f = with(a, true, ha.handle, 300000); with(a, false, ha.handle, 1000, f); all(); is(!count(), "a chain that waited for the fragment chain counts");
    with(a, true, ha.handle, 300000); with(a, false, other.handle, 1000); with(a, false, 0, 1000); with(b, false, hb.handle, 1000); all(); is(!count(), "another heap counts");
    with(a, false, ha.handle, 300000); with(a, true, ha.handle, 300000); all(); is(!count(), "a fragment chain submitted later counts");
    with(a, true, ha.handle, 300000); with(a, false, ha.handle, 1000); all(); is(count() == 1, "a chain in the heap of a running fragment chain does not count"); with(a, true, 0, 300000); with(a, true, ha.handle, 1000); with(a, false, ha.handle, 1000); all(); is(count() == 2, "nor in that of one that waits");
    W->irqSlow = 100; for (unsigned i = 0; i < 20; i++) { with(a, true, ha.handle, 130000); with(a, false, 0, 100000); with(a, false, ha.handle, 400000); all(); } W->irqSlow = 0; is(queue ? count() == 22 : count() <= 22, "seen late: not every one counts");
    is(sysctlDo("t30_gpu_counts").find(std::to_string(count()) + " of slot 1 began in a tiler heap that an earlier fragment chain still needed; freed buffers kept for chains: 0 now (0 KiB), ") != std::string::npos, "the text"); drop(a, ha.handle); drop(b, hb.handle); drop(a, other.handle); }
  shut(a); shut(b); runTo(W->now + 1000); is(gObjects == objects && gInUse == inUse, "something is left over at the end"); for (const auto &x : W->wrong) is(false, x.c_str()); W->wrong.clear(); W->finishLine();
  if (good) printf("freed buffers and heaps in use, queue %u: all right (%llu kept, %llu let go early)\n", queue, D->limboTotal, D->limboEarly); return good;
}
// A drag as counted on the tablet: 25 passes a picture, a vertex chain of some 91 us and a fragment chain of some 693 us each, sent as fast as the
// GPU gets through, two pictures ahead. Prints what comes of it and writes kern.t30_chains_log with the truth beside it, for chains.py
static void drag(const char *file, bool newWay, uint32_t queue)
{
  W->rng.seed(99); W->log.clear(); W->plans.clear(); W->lines.clear(); gSent.clear(); gOpen.clear(); gByFence.clear(); W->irqSlow = 0; W->yields = 20; W->resumes = 60; W->stray = 3;
  sysctlDo("t30_gpu_queue", queue ? "1" : "0"); sysctlDo("t30_gpu_flush", "0"); sysctlDo("t30_chains", "0"); sysctlDo("t30_chains", "1"); sysctlDo("t30_gpu_counts", "0"); runTo(W->now + 1000);
  Run r = {}; Client c = open(r, 88, 0); std::vector<uint64_t> last; const uint64_t from = W->now; uint64_t v = 0, f = 0, done = from; const unsigned pictures = 40;
  for (unsigned n = 0; n < pictures; n++) {
    while (last.size() >= 2 && !through(last[last.size() - 2])) step(~0ull);
    gHold.ended++;
    for (unsigned k = 0; k < 25; k++) {
      Plan pv, pf; pv.ns = W->pick(20000, 162000); pf.ns = k % 5 == 4 ? W->pick(1800000, 2600000) : W->pick(120000, 460000);
      v = send(c, false, newWay ? std::vector<uint64_t>{} : std::vector<uint64_t>{v, f}, pv); f = send(c, true, newWay ? std::vector<uint64_t>{v} : std::vector<uint64_t>{v, f}, pf);
      runTo(W->now + W->pick(20000, 120000));
    }
    last.push_back(f);
  }
  while (!gOpen.empty()) step(~0ull);
  for (const Exec &e : W->log) done = std::max(done, e.end);
  uint64_t busy[2] = {}, both = 0; std::vector<std::pair<uint64_t, int>> t; for (const Exec &e : W->log) { busy[e.slot] += e.end - e.start; t.push_back({e.start, e.slot ? 2 : 1}); t.push_back({e.end, e.slot ? -2 : -1}); }
  std::sort(t.begin(), t.end()); int on = 0; uint64_t was = from, idle = 0; for (auto &x : t) { if (on == 3) both += x.first - was; if (!on) idle += x.first - was; on += x.second; was = x.first; }
  const double ms = double(done - from) / 1e6;
  printf("drag, PanVK's %s way, queue %u: %.2f ms a picture; slot 0 busy %.1f %%, slot 1 %.1f %%, both %.1f %%, neither %.1f %%\n   %s\n", newWay ? "new" : "old", queue, ms / pictures, busy[0] / ms / 1e4, busy[1] / ms / 1e4, both / ms / 1e4, idle / ms / 1e4, sysctlDo("t30_gpu_counts").c_str());
  const std::string b = sysctlDo("t30_chains_log"); if (FILE *o = file ? fopen(file, "wb") : nullptr) { fwrite(b.data(), 1, b.size(), o); fclose(o); }
  shut(c);
}
int main(int argc, char **argv)
{
  if (argc > 1 && !strcmp(argv[1], "drag")) {      // drag FILE 0|1 0|1: PanVK's way, kern.t30_gpu_queue
    W = new World; boot({}); drag(argc > 2 ? argv[2] : nullptr, argc > 3 && atoi(argv[3]), argc > 4 && atoi(argv[4])); for (const auto &x : W->wrong) printf("   WRONG %s\n", x.c_str()); fflush(stdout); _exit(!W->wrong.empty());
  }
  setvbuf(stdout, nullptr, _IOLBF, 0); const uint64_t runs = argc > 1 ? strtoull(argv[1], nullptr, 0) : 2000, first = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1; unsigned bad = 0; gQuick = argc > 3 && !strcmp(argv[3], "quick"); gTurns = argc > 3 && !strcmp(argv[3], "turns");
  W = new World;
  for (uint32_t q = 0; q < 2; q++) for (uint32_t f = 0; f < 3; f++) {      // the driver's own self-test, as at a start of the tablet
    W->rng.seed(q * 3 + f + 1); boot({{"t30-gpu", 6}, {"t30-mali-test", 1}, {"t30-gpu-queue", q}, {"t30-gpu-flush", f}, {"t30-gpu-stats", 1}}); W->finishLine();
    if (f == 2) { if (D->flushWay) { puts("WRONG: the boot argument takes the trial way"); bad++; } sysctlDo("t30_gpu_flush", "2"); D->selfTest(); W->finishLine(); }
    const std::string &l = gLog.back(); const bool ok = l.find("DRIVER PASSED") != std::string::npos && W->wrong.empty() && D->queueOn == q && D->flushWay == f;
    printf("self-test, queue %u flush %u: %s", q, f, l.c_str()); if (!ok) { bad++; for (const auto &x : W->wrong) printf("   %s\n", x.c_str()); for (const auto &x : gLog) printf("   | %s", x.c_str()); } W->wrong.clear();
  }
  bootForRuns(); if (D->queueOn || D->flushWay || D->queueWant) { puts("WRONG: the switches are not off by themselves"); bad++; }
  for (const char *n : {"t30_gpu_queue", "t30_gpu_flush", "t30_chains"}) for (const char *v : {"3", "-1", "99"}) if (sysctlDo(n, v) != "error 22") { printf("WRONG: %s takes %s\n", n, v); bad++; }
  if (D) { sysctlDo("t30_chains", "1"); gUid = 501; sysctl_req q; const auto &o = gOids["t30_chains_log"]; if (o->handler(o, nullptr, 0, &q) != EPERM || !q.out.empty()) { puts("WRONG: anybody reads kern.t30_chains_log"); bad++; } gUid = 88; }
  for (const World::Dead how : {World::Ones, World::Zeros, World::Stuck}) for (uint32_t q = 0; q < 2; q++) if (!silent(how, q)) bad++;
  for (uint32_t q = 0; q < 2; q++) if (!kept(q)) bad++;
  bootForRuns();
  if (!bad) for (uint64_t s = first; s < first + runs && bad < 3 && !W->covered.count("odd"); s++) if (!run(make(s))) { bad++; W->wrong.clear(); bootForRuns(); }
  printf("%llu runs, %llu chains; on the way:", runs, gChains); for (const auto &c : W->covered) printf(" %s %llu,", c.first.c_str(), c.second);
  printf(" jobLine %llu times (%llu for nothing), %llu full flushes, %llu left out, %llu cleans, %llu of the read-only caches\n", W->lineRuns, W->spurious, W->fullFlushes, W->skipped, W->cleans, W->otherFlushes);
  if (W->covered.count("odd")) { puts("WRONG: JS_STATE did not fit the count"); bad++; }
  printf("%s\n", bad ? "FAILED" : "all right");
  fflush(stdout); _exit(bad != 0);
}
