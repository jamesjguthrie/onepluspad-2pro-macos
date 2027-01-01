// SPDX-License-Identifier: BSD-2-Clause-Patent
// A Mali-G57's job manager as T30Mali.cpp sees it, for t30mali-host.cpp: job slots with their NEXT registers, JOB_INT_RAWSTAT / MASK / JS_STATE,
// address spaces with faults, soft reset, cache flushes with their numbers, the counters' commands. Facts about the hardware as in the driver's
// "a chain in NEXT". Time is simulated; at each register access some of it passes, the GPU goes on, and the interrupt handlers may run: jobLine on
// a thread of its own that changes over with the main one at any of its register accesses (two CPUs), the others in one go.
#pragma once
#include "iokit/kernel.h"
#include <algorithm>
#include <map>
#include <mutex>
#include <random>
#include <semaphore>
#include <thread>
#include <unistd.h>
#include <vector>

struct Plan {      // what a chain does, by its address
  enum Kind { Ok, JobFault, MmuFault, BusFault, Heap, Hang, Late } kind = Ok;
  uint64_t ns = 1000, heapVa = 0, touch = 0;      // touch: an address in a buffer of its own that it reaches as long as it runs
  std::vector<int> reads, writes; std::vector<uint32_t> expect, version;      // the cache model: resources and what must be found in them
};
struct Exec { uint64_t jc = 0, start = 0, end = 0; uint32_t cfg = 0, flushId = 0, slot = 0; enum How { Running, Fine, Fault, Killed, Stopped } how = Running; bool unmapped = false; uint64_t table = 0, touchPa = 0; };

struct World {
  // ---- options
  unsigned stray = 3;      // of 100 interrupts whose reason has gone, how many call jobLine all the same
  bool blocksAfterFailure = true;      // the NEXT chain stays out until the failed bit is cleared (what the hardware does)
  bool compareEqual = true;      // flush reduction: skip when the numbers differ; else when the newest is greater
  unsigned irqSlow = 0;      // of 100 interrupts, how many reach the work loop late (up to 1 ms)
  unsigned resumes = 50;      // of 100 accesses of the other CPU, how many let jobLine go on
  unsigned yields = 50;      // of 100 accesses of jobLine, how many let the other CPU go on
  unsigned takeMax = 150;      // ns until the slot takes the chain in NEXT when it is free
  unsigned resetFails = 0;      // of 100 soft resets, how many do nothing
  bool lax = false;      // a reset has failed or may: the GPU runs chains the driver has given up. Only must() counts then
  enum Dead { Answers, Ones, Zeros, Stuck } dead = Answers;      // Ones, Zeros: every register reads so, writes do nothing. Stuck: no reset, no MMU command completes
  // ---- time
  std::mt19937_64 rng{1}; uint64_t now = 1000000000; uint64_t accesses = 0;
  uint64_t pick(uint64_t a, uint64_t b) { return a + rng() % (b - a + 1); }
  bool chance(unsigned percent) { return rng() % 100 < percent; }
  std::vector<std::string> wrong; void bad(const char *f, ...) __printflike(2, 3) { char t[400]; va_list a; va_start(a, f); vsnprintf(t, sizeof t, f, a); va_end(a); if (lax) { covered["(not looked at: a soft reset failed)"]++; return; } if (wrong.size() < 20) wrong.push_back(t); }
  void must(const char *f, ...) __printflike(2, 3) { char t[400]; va_list a; va_start(a, f); vsnprintf(t, sizeof t, f, a); va_end(a); if (wrong.size() < 20) wrong.push_back(t); }
  std::map<std::string, uint64_t> covered; void cover(const char *n) { covered[n]++; }
  // ---- GPU
  static constexpr uint64_t kNever = ~0ull;
  struct Slot { bool active = false, stalled = false; Exec x; Plan plan; uint64_t endAt = kNever; uint32_t headLo = 0, headHi = 0, affLo = 0, config = 0, command = 0, flush = 0; uint64_t takeAt = kNever; uint32_t status = 0; uint64_t head = 0, tail = 0; unsigned job = 0; bool stop = false; } slot[3];
  uint32_t jobRaw = 0, jobMask = 0, jsState = 0, gpuRaw = 0, gpuMask = 0, mmuRaw = 0, mmuMask = 0, reg[0x1000] = {}, latestFlush = 7; bool cycles = false;
  struct As { uint32_t r[16] = {}; uint64_t table = 0; bool mapped = false; uint32_t fault = 0; uint64_t faultAt = 0; } as[8];
  std::map<uint64_t, Plan> plans; std::vector<Exec> log; std::vector<uint64_t> resetAt, dropped /* chains that a free slot had not taken yet at a reset */; unsigned resets = 0, killed = 0; bool perfAllowed = true;
  // caches: per resource the version in memory, in the L2 (dirty or not), in the cores' read-only cache (0: not there)
  struct Line { uint32_t mem = 0, l2 = 0, l1 = 0; bool dirty = false; }; std::vector<Line> lines; uint64_t stale = 0, fullFlushes = 0, skipped = 0, otherFlushes = 0, cleans = 0;
  void cachesClean() { for (Line &l : lines) if (l.dirty) { l.mem = l.l2; l.dirty = false; } }
  void cachesFull() { cachesClean(); for (Line &l : lines) l.l2 = l.l1 = 0; latestFlush++; fullFlushes++; }
  void cachesDrop() { for (Line &l : lines) { l.l2 = l.l1 = 0; l.dirty = false; } }
  void lookAt(const Plan &p, uint64_t jc, const char *when) { for (size_t i = 0; i < p.reads.size(); i++) { Line &l = lines[size_t(p.reads[i])]; if (!l.l1) { if (!l.l2) l.l2 = l.mem; l.l1 = l.l2; } if (l.l1 != p.expect[i]) { stale++; bad("chain %llx %s: resource %d is version %u, must be %u (L2 %u, memory %u)", jc, when, p.reads[i], l.l1, p.expect[i], l.l2, l.mem); } } }
  void neighbours() { if (lines.empty()) return; bool runs = false; for (const Slot &s : slot) runs |= s.active; if (!runs) return; for (unsigned k = 0; k < 4; k++) { Line &l = lines[rng() % 80]; if (!l.l2) l.l2 = l.mem; if (chance(50) && !l.l1) l.l1 = l.l2; } }
  void evictSome() { neighbours(); for (Line &l : lines) if (chance(3)) { if (l.dirty) { l.mem = l.l2; l.dirty = false; } else if (chance(50)) l.l2 = 0; else l.l1 = 0; } }

  // Memory is given back: can a chain on the GPU still reach it, through page tables that stand or through a TLB that has not been emptied?
  uint64_t touched = 0; bool asFlushed[8] = {}, keeps = false;      // keeps: no fault, no reset in this run, so what a chain reaches stays until it has ended
  void given(uint64_t pa, uint64_t n)
  {
    for (const Slot &s : slot) {
      if (!s.active) continue;
      const unsigned i = s.x.cfg & 15; if (!as[i].mapped) continue;
      if (as[i].table >= pa && as[i].table < pa + n) must("the page table of chain %llx is freed while it runs and its address space is on", s.x.jc);
      if (s.x.touchPa < pa || s.x.touchPa >= pa + n) continue;
      if (walk(i, s.plan.touch)) must("a buffer of chain %llx is freed while it runs, still mapped", s.x.jc); else if (!asFlushed[i]) must("a buffer of chain %llx is freed while it runs, unmapped but not flushed", s.x.jc); else if (keeps) bad("a buffer that chain %llx uses is unmapped and freed while it runs", s.x.jc); else cover("a buffer freed under a chain, unmapped and flushed (given up at a reset)");
    }
  }
  uint64_t walk(unsigned n, uint64_t va)      // 0: not mapped
  {
    if (!as[n].mapped) return 0;
    uint64_t t = as[n].table;
    for (int level = 0; level < 4; level++) { const uint64_t e = static_cast<volatile uint64_t *>(hostOf(t))[va >> (39 - 9 * level) & 511]; if (!(e & 1)) return 0; t = e & 0xfffffff000ull; }
    return t | (va & 4095);
  }
  uint32_t *word(unsigned n, uint64_t va) { const uint64_t pa = walk(n, va); return pa ? static_cast<uint32_t *>(hostOf(pa)) : nullptr; }
  static uint64_t cntvct() { uint64_t v; __asm__ volatile("isb\n mrs %0, cntvct_el0" : "=r"(v)::"memory"); return v; }

  // A chain made of real jobs in memory (the driver's own tests): Write Value and the display's turn. false: a fault at *va
  bool work(Slot &s, uint64_t *va)
  {
    const unsigned n = s.x.cfg & 15;
    uint64_t at = s.x.jc;
    for (unsigned k = 0; at; k++) {
      uint32_t *j = word(n, at); if (!j) { *va = at; return false; }
      const uint64_t next = j[6] | uint64_t(j[7]) << 32; const unsigned type = j[4] >> 1 & 127;
      if (k >= s.job) {
        if (type == 2) {
          const uint64_t to = j[8] | uint64_t(j[9]) << 32; uint32_t *w = word(n, to); if (!w) { *va = to; return false; }
          if (j[10] == 6) w[0] = j[12]; else if (j[10] == 2) { const uint64_t t = cntvct(); w[0] = uint32_t(t); w[1] = uint32_t(t >> 32); }
        } else if (type == 4) {
          const uint32_t *c = j + 64; const uint64_t src = c[4] | uint64_t(c[5]) << 32, dst = c[6] | uint64_t(c[7]) << 32; const uint32_t sr = c[8] * 16, dr = c[9] * 16, h = c[10], w = j[10] / 16 * 64;
          for (uint32_t py = 0; py < w; py++) for (uint32_t px = 0; px < h; px++) { const uint32_t *f = word(n, src + uint64_t(h - 1 - px) * sr + py * 4); uint32_t *t = word(n, dst + uint64_t(py) * dr + px * 4); if (!f || !t) { *va = f ? dst : src; return false; } *t = *f | 0xff000000u; }
        } else { *va = at; return false; }
        j[0] = 1; s.job = k + 1;
      }
      at = next;
    }
    return true;
  }
  void fault(Slot &s, uint64_t va, bool bus) { const unsigned n = s.x.cfg & 15; s.stalled = true; s.endAt = kNever; as[n].fault = 0xc3 | 2 << 8; as[n].faultAt = va; mmuRaw |= 1u << (bus ? n + 16 : n); }
  void go(Slot &s)      // begin, or go on after a fault
  {
    s.stalled = false;
    uint64_t va = 0;
    if (s.plan.ns == 0) { if (!work(s, &va)) return fault(s, va, false); s.endAt = now + pick(500, 5000); return; }
    switch (s.plan.kind) {
    case Plan::MmuFault: return fault(s, 0x7f000000, false);
    case Plan::BusFault: return fault(s, 0x7f000000, true);
    case Plan::Heap: if (!walk(s.x.cfg & 15, s.plan.heapVa)) return fault(s, s.plan.heapVa, false); break;
    case Plan::Hang: case Plan::Late: s.endAt = kNever; return;      // Late: ends just when the driver has lost patience and touches the slot
    default: break;
    }
    s.endAt = now + s.plan.ns;
  }
  void take(unsigned i)
  {
    Slot &s = slot[i];
    s.active = true; s.stop = false; s.job = 0; s.x = Exec{}; s.x.jc = uint64_t(s.headHi) << 32 | s.headLo; s.x.cfg = s.config; s.x.flushId = s.flush; s.x.slot = i; s.x.start = now;
    s.command = 0; s.headLo = s.headHi = 0; s.takeAt = kNever; s.status = 8; s.head = s.x.jc;
    const auto p = plans.find(s.x.jc); if (p != plans.end()) s.plan = p->second; else { s.plan = Plan{}; s.plan.ns = 0; }
    const As &a = as[s.x.cfg & 15]; s.x.table = a.mapped ? a.table : 0; s.x.unmapped = !a.mapped;
    const uint32_t first = s.x.cfg >> 8 & 3; const bool newer = compareEqual ? latestFlush != s.x.flushId : int32_t(latestFlush - s.x.flushId) > 0;
    if ((s.x.cfg & 1u << 14) && newer) skipped++; else if (first == 3) cachesFull(); else if (first == 2) { otherFlushes++; for (Line &l : lines) l.l1 = 0; } else if (first == 1) cachesClean();
    lookAt(s.plan, s.x.jc, "at its start");
    if (s.plan.touch && !s.x.unmapped) { s.x.touchPa = walk(s.x.cfg & 15, s.plan.touch); touched++; if (!s.x.touchPa) bad("chain %llx begins and its buffer is not mapped any more", s.x.jc); }
    if (s.x.unmapped) { s.plan.kind = Plan::JobFault; s.plan.ns = pick(200, 2000); s.endAt = now + s.plan.ns; return; }
    go(s);
  }
  void end(unsigned i, Exec::How how, uint32_t status)
  {
    Slot &s = slot[i];
    if (how == Exec::Fine) {
      lookAt(s.plan, s.x.jc, "at its end");
      for (size_t k = 0; k < s.plan.writes.size(); k++) { Line &l = lines[size_t(s.plan.writes[k])]; l.l2 = s.plan.version[k]; l.dirty = true; }
      const uint32_t last = s.x.cfg >> 12 & 3; if (last == 3) cachesFull(); else if (last & 1) { cleans++; cachesClean(); }
    }
    s.active = s.stalled = false; s.endAt = kNever; s.x.end = now; s.x.how = how; s.status = status; s.tail = s.x.jc; log.push_back(s.x);
    jobRaw |= 1u << (how == Exec::Fine ? i : i + 16);
    if (s.command == 1) s.takeAt = now + pick(0, takeMax);
  }
  bool canTake(unsigned i) const { const Slot &s = slot[i]; return s.command == 1 && !s.active && !(blocksAfterFailure && (jobRaw >> (16 + i) & 1)); }
  uint64_t nextEvent() { uint64_t t = kNever; for (unsigned i = 0; i < 3; i++) { if (slot[i].active) t = std::min(t, slot[i].endAt); if (canTake(i)) t = std::min(t, slot[i].takeAt); } return t; }
  void advance(uint64_t to)
  {
    for (;;) {
      const uint64_t t = nextEvent(); if (t == kNever || t > to) break;
      now = std::max(now, t); evictSome();
      for (unsigned i = 0; i < 3; i++) {
        if (slot[i].active && slot[i].endAt <= now) { const bool fine = slot[i].plan.kind != Plan::JobFault && slot[i].plan.kind != Plan::MmuFault && slot[i].plan.kind != Plan::BusFault && !slot[i].stop; end(i, fine ? Exec::Fine : slot[i].stop ? Exec::Stopped : Exec::Fault, fine ? 1 : slot[i].stop ? 4 : 0x58); break; }
        if (canTake(i) && slot[i].takeAt <= now) { take(i); break; }
      }
    }
    now = std::max(now, to);
  }
  void asCommand(unsigned n, uint32_t v)
  {
    As &a = as[n]; if (dead == Stuck) return;
    asFlushed[n] = v == 4 || v == 5;
    if (v == 1) {      // UPDATE
      const uint64_t t = a.r[0] | uint64_t(a.r[1]) << 32; const bool m = (a.r[12] & 15) == 6;
      for (Slot &s : slot) if (s.active && (s.x.cfg & 15) == n) { if (!m) { s.plan.kind = Plan::JobFault; s.stalled = false; s.endAt = now + pick(100, 3000); } else if (a.mapped && a.table != t) bad("AS%u gets another table while chain %llx runs on it", n, s.x.jc); }
      for (Slot &s : slot) if (s.command == 1 && (s.config & 15) == n && a.mapped && (!m || a.table != t)) bad("AS%u is changed under chain %x that waits in NEXT", n, s.headLo);
      a.table = m ? t : 0; a.mapped = m;
    }
    if (v == 4) for (Slot &s : slot) if (s.active && s.stalled && (s.x.cfg & 15) == n) go(s);
  }
  void softReset()
  {
    resets++; resetAt.push_back(now);
    for (unsigned i = 0; i < 3; i++) { Slot &s = slot[i]; if (s.active) { s.x.end = now; s.x.how = Exec::Killed; log.push_back(s.x); killed++; } else if (s.command == 1) dropped.push_back(uint64_t(s.headHi) << 32 | s.headLo); s = Slot{}; }
    jobRaw = jobMask = jsState = mmuRaw = mmuMask = gpuMask = 0; gpuRaw = 1u << 8; for (As &a : as) a = As{}; cachesDrop(); latestFlush = 0; cycles = false; for (uint32_t o : {0x180, 0x190, 0x1a0}) reg[o] = 0;
  }
  bool idle() const { for (const Slot &s : slot) if (s.active || s.command) return false; return true; }

  uint32_t get(uint32_t o)
  {
    if (o == 0) return 0x90930010; if (o == 0x4) return 0x8120206; if (o == 0x10) return 0; if (o == 0x14) return 0x2830; if (o == 0x18) return 0xff; if (o == 0x1c) return 7;
    if (o == 0x20) return gpuRaw; if (o == 0x2c) return gpuRaw & gpuMask; if (o == 0x34) return 0x100 | (cycles ? 1u << 6 : 0); if (o == 0x38) return latestFlush;
    if (o == 0x90) return uint32_t(now); if (o == 0x94) return uint32_t(now >> 32); if (o == 0x98) return uint32_t(cntvct()); if (o == 0x9c) return uint32_t(cntvct() >> 32);
    if (o == 0x100) return 5; if (o == 0x110 || o == 0x120) return 1; if (o == 0x140) return reg[0x180]; if (o == 0x150) return reg[0x190]; if (o == 0x160) return reg[0x1a0];
    if (o == 0x1000) return jobRaw; if (o == 0x100c) return jobRaw & jobMask; if (o == 0x1010) return jsState; if (o == 0x2000) return mmuRaw; if (o == 0x200c) return mmuRaw & mmuMask;
    if (o >= 0x1800 && o < 0x1980) { const Slot &s = slot[(o - 0x1800) / 0x80]; switch (o & 0x7f) { case 0: return uint32_t(s.head); case 4: return uint32_t(s.head >> 32); case 8: return uint32_t(s.tail); case 0x24: return s.status; case 0x40: return s.headLo; case 0x44: return s.headHi; case 0x60: return s.command; } return 0; }
    if (o >= 0x2400 && o < 0x2600) { const unsigned n = (o - 0x2400) / 0x40; const uint32_t r = o & 0x3f; if (r == 0x1c) return as[n].fault; if (r == 0x20) return uint32_t(as[n].faultAt); if (r == 0x24) return uint32_t(as[n].faultAt >> 32); if (r == 0x28) return dead == Stuck || chance(5); return as[n].r[r / 4]; }
    return o < 0x1000 ? reg[o] : 0;
  }
  void set(uint32_t o, uint32_t v)
  {
    if (o == 0x24) { gpuRaw &= ~v; return; } if (o == 0x28) { gpuMask = v; return; }
    if (o == 0x30) {
      if (v == 1) { if (dead == Stuck || (resetFails && chance(resetFails))) { cover("a soft reset that did not complete"); lax = true; } else softReset(); } if (v == 5) cycles = true;
      if (v == 3 || v == 4) { if (!idle()) bad("the counters are cleared or written while a chain is on the GPU"); }
      if (v == 4) { const uint64_t va = reg[0x60] | uint64_t(reg[0x64]) << 32; for (unsigned b = 0; b < 6; b++) if (uint32_t *w = word(reg[0x68] >> 4 & 15, va + b * 256)) for (unsigned i = 0; i < 64; i++) w[i] = b * 100 + i; gpuRaw |= 1u << 16; }
      if (v == 7) gpuRaw |= 1u << 17;
      return;
    }
    if (o >= 0xf00 && o <= 0xf0c) { if (!idle()) bad("a configuration register is written while a chain is on the GPU"); }
    if (o == 0x1004) {
      for (unsigned i = 0; i < 3; i++) if (v & (0x10001u << i)) jsState = (jsState & ~(0x10001u << i)) | (slot[i].active ? 1u << i : 0) | (slot[i].command ? 0x10000u << i : 0);
      for (unsigned i = 0; i < 3; i++) if ((v & jobRaw) >> (16 + i) & 1 && slot[i].command == 1) slot[i].takeAt = now + pick(0, takeMax);
      jobRaw &= ~v; return;
    }
    if (o == 0x1008) { jobMask = v; return; } if (o == 0x2004) { mmuRaw &= ~v; return; } if (o == 0x2008) { mmuMask = v; return; }
    if (o >= 0x1800 && o < 0x1980) {
      const unsigned i = (o - 0x1800) / 0x80; Slot &s = slot[i]; const uint32_t r = o & 0x7f;
      if (r >= 0x40 && s.command && !(r == 0x60 && !v)) bad("slot %u: NEXT register %#x written while a chain waits there", i, r);
      switch (r) {
      case 0x20: if ((v == 2 || v == 3) && s.active) { s.stop = true; s.endAt = now + pick(100, 20000); } break;
      case 0x40: s.headLo = v; break; case 0x44: s.headHi = v; break; case 0x50: s.affLo = v; break; case 0x58: s.config = v; break; case 0x70: s.flush = v; break;
      case 0x60: s.command = v; if (v == 1) { if (s.active && ((s.config ^ s.x.cfg) & 15)) bad("slot %u: a chain of another address space goes behind the running one", i); s.takeAt = now + pick(0, 400); if (s.affLo != 5) bad("no shader cores chosen"); } break;
      }
      return;
    }
    if (o >= 0x2400 && o < 0x2600) { const unsigned n = (o - 0x2400) / 0x40; const uint32_t q = o & 0x3f; if (q == 0x18) asCommand(n, v); else as[n].r[q / 4] = v; return; }
    if (o < 0x1000) reg[o] = v;
  }

  // ---- the CPUs
  struct Line_ { void (*fn)(void *) = nullptr; void *c = nullptr; uint64_t due = kNever; } job, mmu, gpu;
  std::binary_semaphore goOn{0}, back{0}; std::thread other; bool busy = false, quit = false, nested = false, freeze = false; uint64_t lineRuns = 0, spurious = 0;
  static bool &onLine() { static thread_local bool v = false; return v; }
  World() { other = std::thread([this] { onLine() = true; for (;;) { goOn.acquire(); if (quit) return; job.fn(job.c); busy = false; back.release(); } }); }
  ~World() { quit = true; goOn.release(); other.join(); }
  void resume() { goOn.release(); back.acquire(); }      // main: the other CPU goes on until it lets us
  void finishLine() { while (busy) resume(); }
  bool jobUp() const { return jobRaw & jobMask; }
  void linesUp()
  {
    if (dead == Ones || dead == Zeros) return;      // what was on its way still comes
    if (jobUp()) { if (job.due == kNever) job.due = now + pick(100, 1500) + (chance(5) ? pick(0, 30000) : 0); } else if (job.due != kNever && !chance(stray)) job.due = kNever; else if (job.due != kNever) spurious++;
    if (mmuRaw & mmuMask) { if (mmu.due == kNever) mmu.due = now + pick(100, 3000); } else mmu.due = kNever;
    if (gpuRaw & gpuMask) { if (gpu.due == kNever) gpu.due = now + pick(100, 3000); } else gpu.due = kNever;
  }
  void lines_()
  {
    if (freeze || nested || onLine()) return;
    linesUp();
    if (mmu.due <= now && mmu.fn) { mmu.due = kNever; nested = true; mmu.fn(mmu.c); nested = false; }
    if (gpu.due <= now && gpu.fn) { gpu.due = kNever; nested = true; gpu.fn(gpu.c); nested = false; }
    if (busy) { if (chance(resumes)) resume(); }
    else if (job.due <= now && job.fn) { job.due = kNever; busy = true; lineRuns++; resume(); }
  }
  void pass(uint64_t ns)
  {
    advance(now + ns);
    if (onLine()) { if (chance(yields)) { back.release(); goOn.acquire(); } } else lines_();
  }
  void touch(uint32_t o) { if (o >= 0x1800 && o < 0x1900) { Slot &s = slot[(o - 0x1800) / 0x80]; if (s.active && s.plan.kind == Plan::Late && s.endAt == kNever && !s.stop && now - s.x.start > 1950000000 && chance(60)) s.endAt = now + pick(0, 700); } }
  uint32_t read(uint32_t o) { accesses++; touch(o); pass(pick(40, 250));
    if (dead != Answers && ++atOnce > 20000000) { puts("WRONG: 20 million register reads in one piece of work under the gate: it does not come back"); fflush(stdout); _exit(1); }
    return dead == Ones ? 0xffffffffu : dead == Zeros ? 0 : get(o); }
  uint64_t atOnce = 0;
  void write(uint32_t o, uint32_t v) { accesses++; touch(o); pass(pick(20, 120)); if (dead != Ones && dead != Zeros) set(o, v); if (!onLine()) lines_(); }
};
extern World *W;
