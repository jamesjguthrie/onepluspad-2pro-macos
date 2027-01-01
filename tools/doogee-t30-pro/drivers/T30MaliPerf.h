// SPDX-License-Identifier: BSD-2-Clause-Patent
// The GPU's own counters (what the shader cores, the texture units and the memory side spent their cycles on), one set for each chain.
// kern.t30_perf=1 (root): chains run one at a time, the counters are cleared before each and written out after it; 0: off, as if this
// were not here. kern.t30_perf_log: a header and the newest records, oldest first (sysctl -b); read it after switching off.
// One chain at a time costs speed (vertex and fragment work no longer overlap), so nothing here is for everyday use.
// Without IOKit, so the host test (tests/t30perf-host.cpp) runs what the driver runs. Every call under the driver's gate.
#pragma once
#include <stdint.h>

constexpr uint32_t kT30PerfMagic = 0x50303354, kT30PerfVersion = 1;      // "T30P"
constexpr unsigned kT30PerfWords = 64, kT30PerfMaxBlocks = 8, kT30PerfRecords = 1024;
constexpr uint32_t kT30PerfMark = 0x7430706d;      // put into each block's enable word before a dump: still there = the GPU did not write that block

struct T30MaliPerfHeader {
  uint32_t magic, version, headerBytes, recordBytes;
  uint32_t count, blocks, l2Blocks, coreBlocks;      // blocks in the GPU's order: job manager, tiler, L2 slices, shader cores (holes included)
  uint64_t shaderPresent, total, failures;      // total: chains counted since the switch; failures: dumps that did not complete
};
struct T30MaliPerfRecord {
  uint64_t fence, jc, startNs, endNs, startCycles, endCycles;
  int32_t pid;
  uint32_t slot, ok, written;      // written: bit n = the GPU wrote block n
  uint32_t words[kT30PerfMaxBlocks][kT30PerfWords];
};

// Regs: read(offset), write(offset, value), wait(offset, mask, want, microseconds)
template <class Regs> struct T30MaliPerfUnit {
  enum : uint32_t { RawStat = 0x20, IrqClear = 0x24, Command = 0x30, BaseLo = 0x60, BaseHi = 0x64, Config = 0x68, JmEn = 0x6c, ShaderEn = 0x70, TilerEn = 0x74, L2En = 0x7c };
  enum : uint32_t { CmdClear = 3, CmdSample = 4, CmdCleanCaches = 7, SampleDone = 1u << 16, CleanDone = 1u << 17, Manual = 1 };
  static constexpr uint32_t kWaitUs = 20000;

  static void off(Regs &r)
  {
    r.write(Config, 0);
    r.write(JmEn, 0); r.write(ShaderEn, 0); r.write(L2En, 0); r.write(TilerEn, 0);
  }
  static void arm(Regs &r, uint64_t va, unsigned as)
  {
    const uint32_t config = uint32_t(as) << 4;
    r.write(Config, config);
    r.write(BaseLo, uint32_t(va)); r.write(BaseHi, uint32_t(va >> 32));
    r.write(JmEn, ~0u); r.write(ShaderEn, ~0u); r.write(L2En, ~0u); r.write(TilerEn, ~0u);
    r.write(Config, config | Manual);
  }
  static void clear(Regs &r) { r.write(Command, CmdClear); }
  // The GPU idle: write the counters to the buffer, then its caches to memory. The two completion bits stay out of the interrupt mask.
  static bool sample(Regs &r, uint64_t va)
  {
    r.write(BaseLo, uint32_t(va)); r.write(BaseHi, uint32_t(va >> 32));
    r.write(IrqClear, SampleDone | CleanDone);
    r.write(Command, CmdSample);
    if (!r.wait(RawStat, SampleDone, SampleDone, kWaitUs)) return false;
    r.write(Command, CmdCleanCaches);
    const bool clean = r.wait(RawStat, CleanDone, CleanDone, kWaitUs);
    r.write(IrqClear, SampleDone | CleanDone);
    return clean;
  }
};

struct T30MaliPerfLog {
  T30MaliPerfRecord *ring = nullptr;      // kT30PerfRecords; the driver allocates it once and keeps it
  T30MaliPerfHeader head = {};

  // false: the GPU has more blocks than a record holds
  bool layout(uint32_t memFeatures, uint64_t shaderPresent)
  {
    head = {};
    head.magic = kT30PerfMagic; head.version = kT30PerfVersion;
    head.headerBytes = uint32_t(sizeof(T30MaliPerfHeader)); head.recordBytes = uint32_t(sizeof(T30MaliPerfRecord));
    head.l2Blocks = (memFeatures >> 8 & 15) + 1;
    head.coreBlocks = shaderPresent ? unsigned(64 - __builtin_clzll(shaderPresent)) : 0;
    head.blocks = 2 + head.l2Blocks + head.coreBlocks;
    head.shaderPresent = shaderPresent;
    return head.blocks <= kT30PerfMaxBlocks;
  }
  void mark(volatile uint32_t *dump) const { for (unsigned b = 0; b < head.blocks; b++) dump[b * kT30PerfWords + 2] = kT30PerfMark; }
  T30MaliPerfRecord *next() { return &ring[head.total++ % kT30PerfRecords]; }
  void take(T30MaliPerfRecord *to, const volatile uint32_t *dump) const
  {
    to->written = 0;
    for (unsigned b = 0; b < kT30PerfMaxBlocks; b++) {
      for (unsigned w = 0; w < kT30PerfWords; w++) to->words[b][w] = b < head.blocks ? dump[b * kT30PerfWords + w] : 0;
      if (b < head.blocks && to->words[b][2] != kT30PerfMark) to->written |= 1u << b;
    }
  }
  // out(pointer, bytes) -> error; the header, then the records from the oldest one
  template <typename F> int read(F out) const
  {
    T30MaliPerfHeader h = head;
    h.count = uint32_t(h.total < kT30PerfRecords ? h.total : kT30PerfRecords);
    int error = out(&h, sizeof(h));
    for (uint64_t i = h.total - h.count; !error && i < h.total; i++) error = out(&ring[i % kT30PerfRecords], sizeof(T30MaliPerfRecord));
    return error;
  }
};
