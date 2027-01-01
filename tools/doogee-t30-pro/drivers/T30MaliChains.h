// SPDX-License-Identifier: BSD-2-Clause-Patent
// Where the GPU's time between chains goes: sums for each job slot (always kept, a few additions a chain) and, while kern.t30_chains is 1,
// a record of each of the newest chains (kern.t30_chains_log, binary, root: a header, then the records from the oldest one).
// Without IOKit, so the host test runs what the driver runs. Every call under the driver's gate. Times are nanoseconds of the system clock.
#pragma once
#include <stdint.h>

constexpr uint32_t kT30ChainsMagic = 0x43303354, kT30ChainsVersion = 1;      // "T30C"
constexpr unsigned kT30ChainRecords = 2048;
enum : uint8_t {
  T30ChainFromNext = 1,          // it waited in the hardware behind the one before it and began when that one ended
  T30ChainOk = 2,
  T30ChainTogether = 4,          // its end was seen in one look together with that of the chain before or after it in its slot
  T30ChainUrgent = 8,            // the display's
  T30ChainTakenBack = 16,        // it was taken out of the hardware once before it began, and handed over again
  T30ChainNeverStarted = 32      // failed because of a chain it waited for
};

struct T30MaliChainRecord {
  uint64_t fence, submitted;
  uint64_t ready;                // when the last chain it waited for had ended (0: it waited for none, or that is long ago)
  uint64_t started, ended;       // ended: when the interrupt was taken. started of a chain FromNext: the end of the one before it
  uint64_t seen;                 // when the work loop dealt with the end
  int32_t pid;
  uint32_t picture;              // WindowServer's display holds ended before it was submitted: goes up by one with each picture
  uint8_t slot, flags, readySlot /* of the chain `ready` tells of; 255: none */, queue /* kern.t30_gpu_queue then */;
  uint32_t flush;                // kern.t30_gpu_flush then
};
static_assert(sizeof(T30MaliChainRecord) == 64, "read by chains.py");

struct T30MaliSlotCounts {
  uint64_t chains, fromNext, together, takenBack;      // together: looks that found two ends
  uint64_t gaps, gapNs;          // a chain began though it could have begun earlier: its slot free, everything it waited for ended
  uint64_t lateNs;               // from the interrupts to the work loop
  uint64_t sameHeap;             // slot 1: a chain began while a fragment chain submitted before it, with the same tiler heap, had not ended
};

struct T30MaliChainsHeader {
  uint32_t magic, version, headerBytes, recordBytes;
  uint32_t count, queue, flush, reserved;
  uint64_t total, now;           // total: chains recorded since the switch
};

struct T30MaliChainLog {
  T30MaliChainRecord *ring = nullptr;      // kT30ChainRecords; allocated at the first use and kept
  uint64_t total = 0;
  bool on = false;
  static constexpr uint64_t kBytes = sizeof(T30MaliChainsHeader) + uint64_t(kT30ChainRecords) * sizeof(T30MaliChainRecord);
  void add(const T30MaliChainRecord &r) { ring[total++ % kT30ChainRecords] = r; }
  // Header and records into `to` (kBytes); the bytes used
  uint64_t copy(void *to, uint32_t queue, uint32_t flush, uint64_t now) const
  {
    T30MaliChainsHeader h = {kT30ChainsMagic, kT30ChainsVersion, uint32_t(sizeof(T30MaliChainsHeader)), uint32_t(sizeof(T30MaliChainRecord)),
                             uint32_t(total < kT30ChainRecords ? total : kT30ChainRecords), queue, flush, 0, total, now};
    *static_cast<T30MaliChainsHeader *>(to) = h;
    T30MaliChainRecord *r = reinterpret_cast<T30MaliChainRecord *>(static_cast<T30MaliChainsHeader *>(to) + 1);
    for (uint64_t i = total - h.count; i < total; i++) *r++ = ring[i % kT30ChainRecords];
    return sizeof(h) + uint64_t(h.count) * sizeof(T30MaliChainRecord);
  }
};
