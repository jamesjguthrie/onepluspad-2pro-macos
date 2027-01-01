// SPDX-License-Identifier: BSD-2-Clause-Patent
// Which chains failed on the GPU, and what lay at the address of an MMU fault (kern.t30_gpu_faults, text, root): the first 8 and the last 8
// failures since the start. The driver's log lines about them are gone from the message buffer within minutes; this stays.
// Without IOKit, so the host test (tests/t30malifaults-host.cpp) runs what the driver runs. Every call under the driver's gate, which the fault
// path, submits and unmaps all hold already: no lock of its own. Memory: the ring of unmaps, made once at the start; nothing is allocated later.
// Work that comes without a failure: one ring entry for each buffer that is freed, a store for each interrupt. Nothing for each chain.
// Who includes it brings vsnprintf.
#pragma once
#include <stdarg.h>
#include <stdint.h>
#include "T30MaliListLook.h"

constexpr unsigned kT30Unmaps = 1024;

enum T30MaliKind : uint32_t { T30KindUnknown, T30KindPlain, T30KindCode, T30KindHeap, T30KindImport };
inline const char *t30KindName(uint32_t k) { return k == T30KindPlain ? "buffer" : k == T30KindCode ? "executable buffer" : k == T30KindHeap ? "heap" : k == T30KindImport ? "import" : "no buffer found for it"; }

// The newest unmaps of all address spaces. GPU addresses start at the same value in every one of them, so an entry counts only for its own
// freed: when its owner let go of it; the unmap waits for the chains handed in before (T30Mali::letGo)
struct T30MaliUnmap { uint64_t start, at, freed; uint32_t bytes; int32_t pid; uint32_t vm, kind; };
struct T30MaliUnmapRing {
  T30MaliUnmap *ring = nullptr;      // kT30Unmaps; none: nothing is kept
  uint64_t total = 0;
  void add(uint64_t start, uint64_t bytes, uint32_t vm, int32_t pid, uint32_t kind, uint64_t now, uint64_t freed = 0)
  { if (ring) ring[total++ % kT30Unmaps] = {start, now, freed ? freed : now, uint32_t(bytes), pid, vm, kind}; }
  uint64_t kept() const { return total < kT30Unmaps ? total : kT30Unmaps; }
  uint64_t oldest() const { return total ? ring[(total - kept()) % kT30Unmaps].at : 0; }
  const T30MaliUnmap *find(uint32_t vm, uint64_t address) const      // the newest one with the address
  {
    for (uint64_t i = total, end = total - kept(); i > end; i--) {
      const T30MaliUnmap &u = ring[(i - 1) % kT30Unmaps];
      if (u.vm == vm && address >= u.start && address - u.start < u.bytes) return &u;
    }
    return nullptr;
  }
};

// An MMU fault as the registers told it, and what the driver knew about the address at that moment
struct T30MaliFaultLook {
  bool valid, bus;
  bool live, unmapped;           // inside a range that is handed out now; inside one unmapped lately (both: the addresses were used again)
  bool pastEnd, noMemory;        // live: behind the buffer's last page; a part of a heap that has no memory
  bool outside;                  // not among the addresses the driver ever hands out
  bool ringKept;
  uint32_t vm, status, liveKind;
  uint32_t count;                // of the faults of this address space since the last reset, this one with them
  uint64_t address, at, liveStart, liveBytes;
  uint64_t liveFreed;            // live: when its owner freed it (it is kept for chains), 0: not freed
  uint64_t chain[4];             // on the GPU in this address space at that moment: one of them met it, and all of them fail of it
  bool about(uint64_t fence) const { for (uint64_t c : chain) if (c == fence) return true; return false; }
  T30MaliUnmap was;
  uint64_t unmaps, since;        // how many unmaps were looked through, the uptime of the oldest
};
struct T30MaliJobLook { bool valid; uint32_t status, head, tail; };      // the job slot's registers (the low halves: chains lie below 4 GiB)

// A fragment chain that fell over its tile lists: what the memory and the registers held at that moment. All that the three faults of December 2026 left open
struct T30MaliPast { uint64_t fence, jc, started, ended; uint32_t heap; uint8_t marks; };      // a chain that has ended before
struct T30MaliListsSeen {
  static constexpr unsigned kWords = 32, kPast = 4, kTail = 72;      // kTail: levels 4 and 7 of a full screen, whose headers lie last
  bool valid;
  uint64_t fence;
  T30ListLook look;
  uint32_t block[kWords];             // the 128 bytes with the header the fault points to: the GPU tells its address rounded to them
  uint32_t headers, set, firstSet;    // of all headers of the pass: how many are not 0, and the first of them
  uint32_t value;                     // the top 6 bits of (fault - list), 0: none
  uint32_t holders, holder, held[2];  // how many headers have a word with these bits, the first of them and its two words
  uint32_t tailAt, tail[kTail][2];    // the last headers, from number tailAt on
  uint32_t head[2], next[2], status[2], raw, state;      // both job slots' registers, the interrupt bits, JS_STATE
  uint32_t flushNow, flushJob, odd;   // LATEST_FLUSH_ID, the chain's own; interrupts for chains that were counted as ended already (a false end)
  T30MaliPast past[2][kPast];         // the last ones of each slot, any order
};

enum : uint8_t {
  T30FaultOwn = 1,               // it failed by itself or ran out of time; else: on the GPU at a reset for which no chain could be named
  T30FaultFromNext = 2, T30FaultUrgent = 4,
  T30FaultInReset = 8,           // ended by the reset itself, so among the counts of close()
  T30FaultResetFailed = 16
};
struct T30MaliFault {
  uint64_t number, at, fence, jc, ranNs, submitted;
  const char *why;               // a text that stays
  int32_t pid;
  uint32_t heap;                 // the tiler heap it lists, 0: none
  char name[17];
  uint8_t slot /* 255: no chain */, flags;
  uint32_t others, same;         // chains of other processes, and of the same, that the reset took from the GPU with it
  uint64_t reset;                // which reset came of it (as in "resets so far"), 0: none
  const char *resetWhy;
  T30MaliJobLook job;
  T30MaliFaultLook mmu;
};

struct T30MaliFaultLog {
  static constexpr unsigned kKeep = 8, kVictims = 4 /* two slots, each with a chain in NEXT */;
  static constexpr unsigned kText = 1024 + 2 * kKeep * 1300 + 2 * 4200;      // print() fits
  T30MaliFault first[kKeep] = {}, last[kKeep] = {};
  uint64_t total = 0;
  uint64_t seen = 0;             // entries up to this one belong to earlier passes of the work loop
  int32_t victim[kVictims] = {};
  T30MaliListsSeen lists[2] = {};      // of the first chain that fell over its tile lists and of the newest: the driver object has no room for more
  unsigned victims = 0;

  T30MaliFault *entry(uint64_t n)      // from 1; null: overwritten, or none
  {
    if (!n || n > total) return nullptr;
    T30MaliFault *f = n <= kKeep ? &first[n - 1] : &last[(n - kKeep - 1) % kKeep];
    return f->number == n ? f : nullptr;
  }
  T30MaliListsSeen &newLists() { T30MaliListsSeen &l = lists[lists[0].valid ? 1 : 0]; l = {}; l.valid = true; return l; }
  const T30MaliListsSeen *listsOf(const T30MaliFault &f) const
  {
    for (const T30MaliListsSeen &l : lists) if (l.valid && !f.slot && l.fence == f.fence) return &l;
    return nullptr;
  }
  void begin() { seen = total; victims = 0; }      // a pass of the work loop: what fails from here on belongs to the reset it may end with
  bool fresh() const { return total != seen; }
  T30MaliFault *add(uint64_t now)
  {
    const uint64_t n = ++total;
    T30MaliFault *f = n <= kKeep ? &first[n - 1] : &last[(n - kKeep - 1) % kKeep];
    *f = {};
    f->number = n; f->at = now; f->slot = 255; f->why = "";
    return f;
  }
  void taken(int32_t pid) { if (victims < kVictims) victim[victims++] = pid; }      // the reset ends a chain of this process
  void close(uint64_t reset, const char *why, bool ok)      // the reset is over
  {
    for (uint64_t n = seen + 1; n <= total; n++) {
      T30MaliFault *f = entry(n);
      if (!f) continue;
      f->reset = reset; f->resetWhy = why;
      if (!ok) f->flags |= T30FaultResetFailed;
      f->others = f->same = 0;
      for (unsigned i = 0; i < victims; i++) if (victim[i] == f->pid) f->same++; else f->others++;
      if ((f->flags & T30FaultInReset) && f->same) f->same--;      // itself
    }
    begin();
  }

  static void name(char to[17], const char *from)      // a process chooses its own name: one line of plain characters
  {
    unsigned i = 0;
    for (; i < 16 && from[i]; i++) to[i] = from[i] < ' ' || from[i] > '~' || from[i] == '"' ? '?' : from[i];
    to[i] = 0;
  }

  struct Out {
    char *to; unsigned size, used;
    __attribute__((format(printf, 2, 3))) void put(const char *format, ...)
    {
      if (used + 1 >= size) return;
      va_list a; va_start(a, format);
      const int n = vsnprintf(to + used, size - used, format, a);
      va_end(a);
      if (n > 0) used = used + unsigned(n) < size ? used + unsigned(n) : size - 1;
    }
  };
#define T30_SEC(ns) (unsigned long long)((ns) / 1000000000), (unsigned long long)((ns) / 1000000 % 1000)
  static void printSince(Out &o, uint64_t submitted, uint64_t then, const char *what)      // the question a stale address leaves: could the chain still count on it?
  { o.put("%llu us %s %s", (unsigned long long)((submitted < then ? then - submitted : submitted - then) / 1000), submitted < then ? "before" : "after", what); }
  static void printLook(Out &o, const T30MaliFaultLook &m, uint64_t submitted)
  {
    static const char *const access[] = {"atomic", "execute", "read", "write"};
    o.put("\n   MMU %s in its address space at %llu.%03llu s: status %#x (exception %#x, %s, source %#x) at %#llx", m.bus ? "bus error" : "fault", T30_SEC(m.at), m.status,
          m.status & 0xff, access[m.status >> 8 & 3], m.status >> 16, (unsigned long long)m.address);
    if (m.count > 1) o.put(" (number %u there since the last reset; the chain may have met an earlier one)", m.count);
    unsigned there = 0;
    for (uint64_t c : m.chain) there += c != 0;
    if (there > 1) o.put(" (%u chains ran there: any of them may have met it)", there);
    o.put(":");
    if (m.live) o.put(" inside a live mapping, %#llx + %#llx (%s%s)", (unsigned long long)m.liveStart, (unsigned long long)m.liveBytes, t30KindName(m.liveKind),
                      m.pastEnd ? ", behind its last page" : m.noMemory ? ", a part without memory" : "");
    if (m.live && m.liveFreed) o.put(", freed %llu us before and kept for its chains", (unsigned long long)((m.at - m.liveFreed) / 1000));
    if (m.unmapped) {
      o.put("%s inside a range unmapped %llu us before, %#llx + %#x (%s) of pid %d", m.live ? "; also" : "", (unsigned long long)((m.at - m.was.at) / 1000),
            (unsigned long long)m.was.start, m.was.bytes, t30KindName(m.was.kind), m.was.pid);
      if (submitted) {
        o.put("; the chain was submitted "); printSince(o, submitted, m.was.at, "that unmap");
        if (m.was.freed != m.was.at) { o.put(", "); printSince(o, submitted, m.was.freed, "its owner freed it"); }
      }
    }
    if (m.outside) o.put(" neither mapped nor unmapped: the driver never hands out such an address");
    else if (!m.ringKept) o.put("%s unmaps are not kept (no memory)", m.live ? ";" : " not mapped;");
    else if (!m.live && !m.unmapped) {
      o.put(" neither mapped nor in the newest %llu unmaps", (unsigned long long)m.unmaps);
      if (m.unmaps) o.put(" (since %llu.%03llu s)", T30_SEC(m.since));
    }
  }
  static void printLists(Out &o, const T30MaliListsSeen &l)
  {
    const T30ListLook &k = l.look;
    o.put("   tile lists: %s; %ux%u levels %#x context %#llx list %#llx heap %#llx bottom %#llx top %#llx, header %#llx + %#x%s", T30ListLook::text(k.why), k.width, k.height, k.mask,
          (unsigned long long)k.context, (unsigned long long)k.list, (unsigned long long)k.base, (unsigned long long)k.bottom, (unsigned long long)k.top, (unsigned long long)k.header, k.added,
          k.shared ? ", slot 1 IN THE SAME HEAP" : "");
    o.put("\n   %u headers, %u not 0 (the first: %u); at %#llx:", l.headers, l.set, l.firstSet, (unsigned long long)(k.header & ~127ull));
    for (uint32_t w : l.block) o.put(" %x", w);
    if (!l.value) o.put("\n   the fault is less than 64 MiB from the list: no value to look for");
    else if (!l.holders) o.put("\n   no header has a word with the top 6 bits of %#x (fault - list)", l.value);
    else o.put("\n   %u headers have a word with the top 6 bits of %#x (fault - list), the first: number %u, %x %x", l.holders, l.value, l.holder, l.held[0], l.held[1]);
    o.put("\n   not 0 from header %u on:", l.tailAt);
    for (unsigned i = 0; i < T30MaliListsSeen::kTail; i++) if (l.tail[i][0] | l.tail[i][1]) o.put(" %u:%x.%x", l.tailAt + i, l.tail[i][0], l.tail[i][1]);
    for (unsigned s = 0; s < 2; s++) o.put("\n   slot %u then: head %#x, next %#x, status %#x", s, l.head[s], l.next[s], l.status[s]);
    o.put("; interrupts %#x, JS_STATE %#x, flush now %#x, at the submit %#x, false ends %u", l.raw, l.state, l.flushNow, l.flushJob, l.odd);
    for (unsigned s = 0; s < 2; s++) {
      o.put("\n   before on slot %u:", s);
      for (const T30MaliPast &p : l.past[s]) if (p.fence)
        o.put(" %llu (%#llx, %llu to %llu us, marks %#x, heap %#x)", (unsigned long long)p.fence, (unsigned long long)p.jc, (unsigned long long)(p.started / 1000), (unsigned long long)(p.ended / 1000), p.marks, p.heap);
    }
    o.put("\n");
  }
  static void printOne(Out &o, const T30MaliFault &f)
  {
    o.put("#%llu at %llu.%03llu s: ", (unsigned long long)f.number, T30_SEC(f.at));
    if (f.slot == 255) o.put("%s, no chain on the GPU", f.why);
    else {
      o.put("%s%s%s, slot %u, chain %llu (%#llx) of pid %d \"%s\"%s, ran %llu us%s", f.flags & T30FaultOwn ? "" : "on the GPU at a reset (", f.why, f.flags & T30FaultOwn ? "" : ")",
            f.slot, (unsigned long long)f.fence, (unsigned long long)f.jc, f.pid, f.name, f.flags & T30FaultUrgent ? " (the display's)" : "", (unsigned long long)(f.ranNs / 1000),
            f.flags & T30FaultFromNext ? ", from NEXT" : ", not from NEXT");
      if (f.submitted) o.put(", submitted %llu us before this", (unsigned long long)((f.at - f.submitted) / 1000));
      if (f.heap) o.put(", tiler heap %#x", f.heap);
      if (f.job.valid) o.put("\n   job status %#x, head %#x, tail %#x", f.job.status, f.job.head, f.job.tail);
      else o.put("\n   no job status (its end was not seen)");
    }
    if (f.reset) o.put("; reset %llu (%s)%s: took %u chains of other processes with it, %u more of its own", (unsigned long long)f.reset, f.resetWhy, f.flags & T30FaultResetFailed ? " FAILED" : "", f.others, f.same);
    else o.put("; no reset");
    if (f.mmu.valid) printLook(o, f.mmu, f.submitted);
    o.put("\n");
  }
  void printAll(Out &o, const T30MaliFault &f) { printOne(o, f); if (const T30MaliListsSeen *l = listsOf(f)) printLists(o, *l); }
  // For a copy of the log: takes long, needs no gate. The bytes used with the 0 at the end
  unsigned print(char *to, unsigned size, uint64_t now, uint64_t unmaps, uint64_t kept, uint64_t oldest)
  {
    Out o = {to, size, 0};
    if (size) to[0] = 0;
    o.put("%llu failures since the start, now %llu.%03llu s; %llu unmaps, the newest %llu kept", (unsigned long long)total, T30_SEC(now), (unsigned long long)unmaps, (unsigned long long)kept);
    if (kept) o.put(" (since %llu.%03llu s)", T30_SEC(oldest));
    o.put("\n");
    for (uint64_t n = 1; n <= total && n <= kKeep; n++) if (const T30MaliFault *f = entry(n)) printAll(o, *f);
    const uint64_t from = total > 2 * kKeep ? total - kKeep + 1 : kKeep + 1;
    if (from > kKeep + 1) o.put("... %llu not kept\n", (unsigned long long)(from - kKeep - 1));
    for (uint64_t n = from; n <= total; n++) if (const T30MaliFault *f = entry(n)) printAll(o, *f);
    return o.used + 1;
  }
#undef T30_SEC
};
