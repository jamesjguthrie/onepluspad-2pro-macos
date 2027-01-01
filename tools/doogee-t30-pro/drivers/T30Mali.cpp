// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30Mali: the kernel driver of the tablet's Mali-G57 MC2 (Valhall, job manager), after T30Gpu (t30-gpu=6) has powered the GPU,
// reset it and powered on its L2, shader cores and tiler, and registered itself. Modelled on Linux panfrost (panfrost_mmu.c,
// panfrost_job.c, panfrost_gpu.c, io-pgtable-arm.c), whose uAPI the user client follows (T30MaliABI.h).
//   - one work loop; everything (client calls, interrupts, the timeout) runs under its gate
//   - GPU, MMU and JOB lines (INTID 428..430, level): the primary handler reads STAT, clears it, ORs it into a pending word and
//     signals an IOInterruptEventSource; the work loop does the rest
//   - address spaces: AArch64 4K page tables (4 levels, 48-bit input), one per connection; the 8 AS slots are given to address
//     spaces when a chain starts and taken back from idle ones least recently used first (panfrost_mmu_as_get)
//   - BOs: pageable zero-filled write-combined descriptors, wired; GPU addresses from [32 MiB, 4 GiB) (panfrost's drm_mm range),
//     executable BOs below 4 GiB - 16 MiB (panfrost_drm_mm_color_adjust)
//   - jobs: slot 0 (fragment) and slot 1 (everything else), FIFO per slot, fence waits before start; a fault or a 2 s timeout fails
//     the chain and resets the GPU (soft reset, cores on again, all slots unbound). kern.t30_gpu_queue=0: one chain at a time on a slot,
//     the next one starts when the work loop has dealt with the end of the one before; =1: a second one waits in the slot's NEXT
//     registers and the GPU begins it by itself (see "a chain in NEXT" below)
//   - power stays on (no runtime power management yet); heap BOs get their memory in 2 MiB chunks when the GPU first touches them
// t30-gpu=6 also runs a self-test through the same calls the user client makes (GPUTEST lines).
// t30-metal=1 also publishes the Metal accelerator (AGXAccelerator below): the service Metal's discovery looks for, naming the Metal
// plugin bundle (T30MaliMetal.bundle in /Library/GPUBundles) whose device runs Metal on PanVK through this driver's user client.
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <kern/clock.h>
#include <sys/kauth.h>
#include <sys/sysctl.h>
#include "T30MaliABI.h"
#include "T30MaliChains.h"
#include "T30MaliDisplay.h"
#include "T30MaliFaults.h"
#include "T30MaliListLook.h"
#include "T30MaliHold.h"
#include "T30MaliPerf.h"
#include "T30MaliTune.h"
#include "T30MaliTurn.h"
extern "C" int proc_selfpid(void);
extern "C" void proc_selfname(char *buf, int size);
extern "C" vm_offset_t phystokv(uint64_t pa);
extern "C" boolean_t pmap_valid_address(uint64_t physical);
extern "C" void _disable_preemption(void);
extern "C" void _enable_preemption(void);

// The sandbox grant, per caller. Our kernel's native_sandbox_grant (IOUserClient.cpp) reads the opened service's
// NativeSandboxGrantProcess with getProperty(const char *) at each open and lets the process whose name (16 characters) equals it skip
// the sandbox's verdict. It names one process; the processes that draw with Metal on macOS are several, and their profiles name no
// class of ours either. metal9..11 logs: "IOUC AGXDeviceUserClient failed MACF in process WallpaperAerials" (no wallpaper),
// VTDecoderXPCService (video decoding: the aerial wallpaper is a video), MenuBarAgent, iconservicesagent, NotificationCenter, Siri,
// GeneralSettings, avconferenced. So both services (T30Mali, which PanVK opens, and the accelerator, which Metal opens) answer that key
// with the caller's own name when it is one of these Apple processes, and with nothing for any other caller (the sandbox decides as
// before). t30-metal-grant=0: WindowServer alone, as before.
static const char *const kGrantProcesses[] = {"WindowServer", "WallpaperAerials", "VTDecoderXPCServ", "MenuBarAgent", "iconservicesagen",
                                              "NotificationCent", "Siri AI", "GeneralSettings", "avconferenced"};
constexpr unsigned kGrantCount = sizeof(kGrantProcesses) / sizeof(kGrantProcesses[0]);
static OSString *gGrantNames[kGrantCount];
static bool gGrantList;
static void grantSetup(bool list)
{
  gGrantList = list;
  for (unsigned i = 0; i < kGrantCount; i++)
    if (!gGrantNames[i]) gGrantNames[i] = OSString::withCStringNoCopy(kGrantProcesses[i]);      // kept for good
}
static OSObject *grantFor(const char *key)
{
  if (!key || strcmp(key, "NativeSandboxGrantProcess") || !gGrantNames[0]) return nullptr;
  char name[17] = {};
  proc_selfname(name, sizeof(name));
  for (unsigned i = 0; i < (gGrantList ? kGrantCount : 1); i++)
    if (!strncmp(name, kGrantProcesses[i], 16)) return gGrantNames[i];
  return nullptr;
}

extern "C" void proc_selfname(char *buf, int size);

extern "C" __attribute__((weak)) IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context, uint32_t *readback, uint64_t *router);

namespace {
uint32_t number(const char *name, uint32_t other) { uint32_t v; return PE_parse_boot_argn(name, &v, sizeof(v)) ? v : other; }

struct Area {
  IOMemoryMap *map = nullptr;
  bool open(uint64_t at, uint64_t bytes)
  {
    IODeviceMemory *range = IODeviceMemory::withRange(at, bytes);
    map = range ? range->map(kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(range);
    return map;
  }
  uint32_t read(uint32_t offset)
  {
    const uint32_t v = *reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress() + offset);
    __asm__ volatile("dmb oshld" ::: "memory");
    return v;
  }
  void write(uint32_t offset, uint32_t v)
  {
    __asm__ volatile("dmb oshst" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress() + offset) = v;
    __asm__ volatile("dmb osh" ::: "memory");
  }
  bool wait(uint32_t offset, uint32_t mask, uint32_t want, uint32_t us)
  {
    for (uint32_t t = 0; t <= us; t += 10) { if ((read(offset) & mask) == want) return true; IODelay(10); }
    return false;
  }
};

constexpr uint64_t kMali = 0x13000000;
constexpr uint32_t kIntGpu = 428, kIntMmu = 429, kIntJob = 430;
constexpr uint64_t kVaStart = 32ull << 20, kVaEnd = 4ull << 30, kExecEnd = kVaEnd - (16ull << 20);
constexpr uint64_t kMaxBo = 512ull << 20, kBoAlign = 16384, kPaMask = 0xfffffff000ull;      // PA bits 40 (MMU_FEATURES 0x2830)
constexpr unsigned kRing = 256, kSlots = 2, kAs = 8;
constexpr uint64_t kMostKept = 256ull << 20;      // freed buffers of one address space that wait for chains (letGo)
// The longest a chain may run before a hard stop and reset: t30-gpu-timeout-ms (default 2000, panfrost's 500 ms x 4). WindowServer's
// first big jobs (metal5: after a 3840x2160 surface upload) passed 2 s, and the translator treats the reset as a lost device.
static uint64_t kTimeoutNs = 2000000000ull;
static uint32_t slowJobsLogged;
// t30-gpu-stats=1: every 10 s while chains finish, per slot the chains, their summed run time (one chain runs per slot, so this is
// the slot's busy time), the longest, and the summed wait from submit to START (dependencies + the other slot).
static bool gStats;
struct SlotStats { uint64_t chains, busyNs, maxNs, waitNs; };
static SlotStats gSlotStats[2];
static uint64_t gStatsStart;
static T30MaliSlotCounts gCounts[2], gCountsNow[2];      // since the start or the last write of kern.t30_gpu_counts; since the last stats line
static uint64_t gCountsStart;
constexpr uint64_t kChunk = 2ull << 20;      // heap BOs grow by this much per fault, as panfrost's
static uint64_t gHeapBytes, gHeapGrown;      // heap memory in use now, chunks handed out since boot (under the gate)
// GPU registers (panfrost_regs.h)
enum : uint32_t {
  GPU_IRQ_RAWSTAT = 0x20, GPU_IRQ_CLEAR = 0x24, GPU_IRQ_MASK = 0x28, GPU_IRQ_STATUS = 0x2c, GPU_COMMAND = 0x30, GPU_STATUS = 0x34,
  GPU_LATEST_FLUSH_ID = 0x38, GPU_FAULT_STATUS = 0x3c, GPU_FAULT_ADDRESS_LO = 0x40, GPU_TIMESTAMP_OFFSET_LO = 0x88, GPU_CYCLE_COUNT_LO = 0x90, GPU_TIMESTAMP_LO = 0x98,
  JOB_INT_RAWSTAT = 0x1000, JOB_INT_JS_STATE = 0x1010, JOB_INT_CLEAR = 0x1004, JOB_INT_MASK = 0x1008, JOB_INT_STAT = 0x100c,
  MMU_INT_CLEAR = 0x2004, MMU_INT_MASK = 0x2008, MMU_INT_STAT = 0x200c,
};
inline uint32_t js(unsigned n, uint32_t reg) { return 0x1800 + n * 0x80 + reg; }      // HEAD 0, TAIL 8, COMMAND 0x20, STATUS 0x24, *_NEXT: HEAD 0x40,
                                                                                       // AFFINITY 0x50, CONFIG 0x58, COMMAND 0x60, FLUSH_ID 0x70
constexpr uint32_t kJobBits = 0x00030003u;      // done (bit n) and failed (bit n + 16) of slots 0 and 1
inline uint32_t as(unsigned n, uint32_t reg) { return 0x2400 + n * 0x40 + reg; }      // TRANSTAB 0, MEMATTR 8, LOCKADDR 0x10, COMMAND 0x18,
                                                                                       // FAULTSTATUS 0x1c, FAULTADDRESS 0x20, STATUS 0x28, TRANSCFG 0x30
inline uint64_t nowNs() { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns; }
inline unsigned fls64(uint64_t x) { return x ? 64 - __builtin_clzll(x) : 0; }

// io-pgtable-arm's MAIR (NC, WBRWA, DEVICE, INC_OCACHE) through panfrost's mair_to_memattr for a non-coherent GPU
uint64_t memattr()
{
  const uint64_t mair = 0x44ull | (0xffull << 8) | (0x04ull << 16) | (0xf4ull << 24);
  uint64_t out = 0;
  for (unsigned i = 0; i < 8; i++) {
    const uint8_t in = uint8_t(mair >> (8 * i)), outer = in >> 4, inner = in & 0xf;
    uint8_t a;
    if (!(outer & 3) || !(outer & 4) || !(inner & 4)) a = (1 << 6) | (3 << 2);
    else a = uint8_t((2 << 6) | (3 << 2) | ((inner & 1) ? 1 : 0) | ((inner & 2) ? 2 : 0));
    out |= uint64_t(a) << (8 * i);
  }
  return out;
}
constexpr uint64_t kTranscfg = (2ull << 24) | (1ull << 30) | 6 | ((55ull - 48) << 6);      // PTW WB, PTW_RA, AARCH64_4K, INA_BITS

// Clean and invalidate the CPU data cache over [p, p + bytes), to the point of coherency. XNU's kIOMemoryIncoherentIOFlush is
// a DSB alone on every Apple arm64 platform (__ARM_COHERENT_IO__, pexpert apple_arm64_common.h), but this Mali does not snoop the
// CPU caches: the VM zero-fills fresh pages through the kernel's cached physical map, and those dirty zero lines would land in
// memory whenever they are evicted, over what the GPU or a write-combined mapping wrote since (PanVK on the tablet: 64-byte runs
// of zeros in a buffer the CPU had just written, a zeroed job descriptor -> GPU read at address 0). Maintenance by VA acts on the
// physical lines whatever the alias and memory type of the VA used, so any kernel mapping of the pages will do.
void cleanInvalidate(const volatile void *p, size_t bytes)
{
  uint64_t ctr;
  __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
  const uintptr_t line = uintptr_t(4) << ((ctr >> 16) & 0xf);      // DminLine: the smallest data cache line
  uintptr_t a = uintptr_t(p) & ~(line - 1);
  const uintptr_t end = uintptr_t(p) + bytes;
  __asm__ volatile("dsb sy" ::: "memory");
  for (; a < end; a += line) __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
  __asm__ volatile("dsb sy" ::: "memory");
}

// An imported BO's memory: physically contiguous runs, in order
struct Span { uint64_t off, pa, bytes; };
static uint64_t gImports, gImportBytes;      // alive now (under the gate)
static uint64_t gSyncs, gSyncBytes, gSyncNs;      // since the last stats line (atomic)

// The same maintenance over [off, off + bytes) of an import, through the kernel's physical aperture: lines are physically tagged, so
// it reaches what any task's mapping left. In runs of at most 64 pages with preemption off, each closed by a DSB on the core that
// issued it (a DSB completes only its own core's operations), as upstream's NativeAdrenoMaintainPhysicalPages does.
static void maintain(const Span *spans, unsigned count, uint64_t off, uint64_t bytes, bool invalidate)
{
  uint64_t ctr;
  __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
  const uint64_t line = uint64_t(4) << ((ctr >> 16) & 0xf), end = off + bytes;
  unsigned run = 0;
  for (unsigned i = 0; i < count && spans[i].off < end; i++) {
    const Span &s = spans[i];
    if (s.off + s.bytes <= off) continue;
    const uint64_t from = off > s.off ? off - s.off : 0, to = end < s.off + s.bytes ? end - s.off : s.bytes;
    for (uint64_t at = from; at < to;) {
      const uint64_t next = IOMin((at & ~4095ull) + 4096, to), page = (s.pa + at) & ~4095ull;
      if (pmap_valid_address(page)) {
        if (!run) { _disable_preemption(); __asm__ volatile("dsb sy" ::: "memory"); }
        const uintptr_t base = uintptr_t(phystokv(page)), last = base + ((next - 1) & 4095);
        uintptr_t a = (base + (at & 4095)) & ~(line - 1);
        if (invalidate) for (; a <= last; a += line) __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
        else for (; a <= last; a += line) __asm__ volatile("dc cvac, %0" ::"r"(a) : "memory");
        if (++run == 64) { __asm__ volatile("dsb sy" ::: "memory"); _enable_preemption(); run = 0; }
      }
      at = next;
    }
  }
  if (run) { __asm__ volatile("dsb sy" ::: "memory"); _enable_preemption(); }
}

// One 4 KiB page-table page and the software tree beside it
struct Table {
  volatile uint64_t *hw;
  uint64_t pa;
  IOBufferMemoryDescriptor *md;
  Table *child[512];
};
Table *newTable()
{
  Table *t = static_cast<Table *>(IOMallocZero(sizeof(Table)));
  if (!t) return nullptr;
  t->md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous) |
                                                           IOOptionBits(kIOMapWriteCombineCache), 4096, kPaMask);
  if (!t->md || t->md->prepare() != kIOReturnSuccess) { OSSafeReleaseNULL(t->md); IOFree(t, sizeof(Table)); return nullptr; }
  t->hw = static_cast<volatile uint64_t *>(t->md->getBytesNoCopy());
  t->pa = t->md->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
  for (unsigned i = 0; i < 512; i++) t->hw[i] = 0;
  cleanInvalidate(t->hw, 4096);      // the allocator's zero fill may sit dirty in the cache, over entries written later
  return t;
}
void freeTable(Table *t)
{
  if (!t) return;
  for (unsigned i = 0; i < 512; i++) freeTable(t->child[i]);
  t->md->complete(); t->md->release();
  IOFree(t, sizeof(Table));
}
}  // namespace

static T30MaliHold gHold;      // under the gate
// kern.t30_hold: 1 (at the start, t30-hold) WindowServer's commits return before the frame's chains are here, 0 they wait as before; at
// once, for the next frame. kern.t30_hold_counts: since the start or the last write.
static int holdSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  int v = int(gHold.on);
  const int error = sysctl_handle_int(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  if (v < 0 || v > 1) return EINVAL;
  gHold.on = uint32_t(v);
  return 0;
}
static int holdCounts(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  char text[320] = {};
  const T30MaliHold &h = gHold;
  snprintf(text, sizeof(text), "%s; %llu holds taken, %llu ended, %llu abandoned, %llu left behind, %llu refused, %llu commits waited, %u open; the display "
           "waited %llu times, %llu for an open hold (mean %llu us, most %llu us), %llu ran out", h.on ? "on" : "off", h.taken, h.ended, h.abandoned, h.orphaned,
           h.refused, h.synced, h.holds.slotCount, h.waits, h.slept, h.slept ? h.waitNs / h.slept / 1000 : 0, h.maxNs / 1000, h.late);
  const int error = sysctl_handle_string(oidp, text, sizeof(text), req);
  if (error || !req->newptr) return error;
  gHold.anew();
  return 0;
}
// MANUAL: a driver adds them after startup (as in T30Usb). Only root can write them.
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_hold, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, holdSwitch, "I", "display holds: 1 commits return before submission, 0 they wait");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_hold_counts, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, holdCounts, "A", "display holds: counts; a write starts them anew");
// The GPU's counters for each chain (T30MaliPerf.h). MANUAL and root as above.
static int perfSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req);
static int perfRead(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req);
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_perf, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, perfSwitch, "I", "GPU counters: 1 chains run one at a time and each is counted, 0 off");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_perf_log, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, perfRead, "S,T30MaliPerf", "GPU counters: header and newest records");
// The GPU's configuration registers and a read-only look at clocks and memory (T30MaliTune.h). MANUAL and root as above.
static int tuneSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req);
static int peekSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req);
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_gpu_tune, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, tuneSwitch, "A", "GPU configuration registers: start>now; write f0c=HEX, f0c=- or -");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_peek, CTLTYPE_QUAD | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, peekSwitch, "Q", "write an address (clocks, memory controller): reads give the 32 bits there");
// How chains follow each other (below, "a chain in NEXT" and "cache flushes"). MANUAL and root as above; the
// log can be read by root alone, the other values by everybody.
static int queueSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req);
static int flushSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req);
static int queueCounts(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req);
static int chainsSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req);
static int chainsRead(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req);
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_gpu_queue, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, queueSwitch, "I", "GPU chains: 0 one at a time on a slot, 1 a second one waits in the hardware");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_gpu_flush, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, flushSwitch, "I", "GPU cache flushes: 0 all before and after each chain, 1 not before if one came since the submit, 2 trial");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_gpu_counts, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, queueCounts, "A", "GPU chains: pauses and hand-overs; a write starts them anew");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_chains, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, chainsSwitch, "I", "GPU chains: 1 keep a record of the newest ones, 0 off");
// The chains that failed (T30MaliFaults.h): root alone, it names processes and their addresses
static int faultsRead(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req);
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_gpu_faults, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, faultsRead, "A", "GPU chains that failed: the first 8 and the last 8 since the start");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_chains_log, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, chainsRead, "S,T30MaliChains", "GPU chains: header and newest records");
// The plugin opens the accelerator once more for its holds, with this type
constexpr uint32_t kHoldType = 0x4148, kHoldSelector = 17;

class T30Mali;
class AGXAccelerator;

// A GPU address space: page tables, a GPU address allocator, its AS slot while it has one
class T30MaliVm : public OSObject {
  OSDeclareDefaultStructors(T30MaliVm)
public:
  struct Range { uint64_t start, end; };
  T30Mali *dev = nullptr;
  Table *root = nullptr;
  int slot = -1;
  bool faulty = false;
  uint32_t active = 0;      // chains on the GPU
  uint64_t lastFence = 0;      // the newest chain handed in for it
  uint64_t keptBytes = 0;      // of its buffers in T30Mali::limbo
  uint64_t lru = 0, faults = 0;
  class T30MaliBo *heaps = nullptr;      // the heap BOs in this address space
  Range *ranges = nullptr;
  unsigned count = 0, cap = 0;
  uint32_t id = 0;      // its own for good, unlike its address (T30MaliFaults.h)
  char who[17] = {};      // the process, for the same
  static T30MaliVm *create(T30Mali *dev);
  void free() override;
  bool reserve(uint64_t bytes, bool exec, uint64_t *va);
  void unreserve(uint64_t va);
  bool map(uint64_t va, IOMemoryDescriptor *mem, uint64_t bytes, bool exec);
  void unmap(uint64_t va, uint64_t bytes);
  bool word(uint64_t va, uint32_t *w) const;
};
OSDefineMetaClassAndStructors(T30MaliVm, OSObject)

class T30MaliBo : public OSObject {
  OSDeclareDefaultStructors(T30MaliBo)
public:
  T30MaliVm *vm = nullptr;
  IOMemoryDescriptor *mem = nullptr;
  Span *spans = nullptr;      // an imported BO alone (never changed after boImport): its physical runs, for BoSync
  unsigned spanCount = 0;
  uint64_t bytes = 0, va = 0, lastFence = 0;
  uint32_t flags = 0;
  int32_t pid = 0;      // whose
  T30MaliBo *nextLimbo = nullptr;      // T30Mali::limbo
  uint64_t keptFor = 0, freedAt = 0;      // the fence it waits for there; when its owner let go of it
  bool mapped = false;
  uint32_t kind() const { return spans ? T30KindImport : chunks ? T30KindHeap : flags & T30MaliBoNoExec ? T30KindPlain : T30KindCode; }
  // A heap BO (T30MaliBoHeap) has no mem: chunk i backs [i * kChunk, (i + 1) * kChunk) once the GPU has touched it
  IOBufferMemoryDescriptor **chunks = nullptr;
  unsigned chunkCount = 0, stale = 0;
  T30MaliBo *nextHeap = nullptr;
  bool grow(uint64_t at);
  static IOReturn backing(uint64_t bytes, IOBufferMemoryDescriptor **out);
  static IOReturn pages(task_t task, uint64_t address, uint64_t bytes, IOMemoryDescriptor **out, Span **spans, unsigned *count);
  static IOReturn runs(IOMemoryDescriptor *m, uint64_t bytes, Span **spans, unsigned *count);
  static T30MaliBo *make() { T30MaliBo *b = new T30MaliBo; if (b && !b->init()) OSSafeReleaseNULL(b); return b; }
  void free() override;
};
OSDefineMetaClassAndStructors(T30MaliBo, OSObject)

// What a connection owns: its address space and its BO handles. Every call runs under the device's gate.
class T30MaliContext : public OSObject {
  OSDeclareDefaultStructors(T30MaliContext)
public:
  struct Entry { T30MaliBo *bo; uint32_t gen; };
  T30Mali *dev = nullptr;
  T30MaliVm *vm = nullptr;
  Entry *table = nullptr;
  unsigned count = 0, cap = 0;
  uint64_t done = 0, failed = 0;
  int32_t pid = 0;      // whose connection (0: the driver's own), for the display holds
  static T30MaliContext *create(T30Mali *dev);
  void free() override;
  void close();
  T30MaliBo *lookup(uint64_t handle);
  IOReturn boCreate(uint64_t bytes, uint32_t flags, T30MaliAbiBoCreateReply *reply, IOBufferMemoryDescriptor *mem = nullptr);
  IOReturn boImport(uint64_t bytes, IOMemoryDescriptor *mem, Span *spans, unsigned count, T30MaliAbiBoCreateReply *reply);
  IOReturn boFree(uint64_t handle);
  IOReturn freeSlot(unsigned *index);
  void publish(unsigned index, T30MaliBo *bo, T30MaliAbiBoCreateReply *reply);
  IOReturn submit(const T30MaliAbiSubmit *s, const uint64_t *handles, uint64_t *fence, bool urgent = false);
  IOReturn waitFence(uint64_t fence, uint64_t timeoutNs, int32_t *result);
  IOReturn waitBo(uint64_t handle, uint64_t timeoutNs, int32_t *result);
};
OSDefineMetaClassAndStructors(T30MaliContext, OSObject)

class T30Mali : public IOService {
  OSDeclareDefaultStructors(T30Mali)
public:
  bool start(IOService *provider) override;
  IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler) override;
  IOReturn callPlatformFunction(const OSSymbol *name, bool waitForFunction, void *p1, void *p2, void *p3, void *p4) override;
  using IOService::getProperty;
  OSObject *getProperty(const char *key) const override
  { if (OSObject *g = grantFor(key)) return g; return strcmp(key, "NativeSandboxGrantProcess") ? IOService::getProperty(key) : nullptr; }
  void note(const char *format, ...) __printflike(2, 3);
  uint64_t retiredFence();      // gated: every fence up to this one is done or failed

  struct Job {
    uint64_t fence, jc, started, submitted;
    uint32_t slot, state, waitCount, boCount;
    T30MaliContext *ctx;      // not retained; cleared when the context closes
    T30MaliVm *vm;
    T30MaliBo **bos;
    uint64_t waits[T30MaliMaxWaitFences];
    bool urgent;      // the display's: before every other queued chain of its slot
    bool counted;      // started alone with the counters cleared (kern.t30_perf)
    uint64_t startCycles;
    uint64_t ready;      // T30MaliChains.h
    uint64_t ended;
    Job *after;      // the next one in `dead`
    int32_t pid;
    uint32_t picture, flushId;
    uint64_t heap;      // the tiler heap among its buffers: address space's id << 32 | its address there. 0: none (the first, should it list several)
    bool tagged;      // flushId (and submitted) can say which flushes came after the CPU's last write for it
    uint8_t marks, readySlot;      // T30Chain*
  };
  enum { Free = 0, Queued, Running, Done, Failed };

  Area regs;
  T30MaliTuneT<Area> tune;
  IOWorkLoop *loop = nullptr;
  IOCommandGate *gate = nullptr;
  IOInterruptEventSource *irq = nullptr;
  IOTimerEventSource *timer = nullptr;
  T30MaliAbiParams params = {};
  volatile uint32_t pendGpu = 0, pendMmu = 0, pendJob = 0;
  T30MaliVm *owner[kAs] = {};
  uint32_t faultyMask = 0;
  Job *ring = nullptr;      // kRing entries; a waiter sleeps on its chain's place, or on retireWaiters for all up to a fence
  uint32_t retireWaiters = 0;      // gated, as the lowest fence they wait for
  uint64_t retireAt = ~0ull;
  uint64_t nextFence = 1, lruClock = 0, resets = 0;
  uint64_t running[kSlots] = {};
  uint64_t next[kSlots] = {};      // in the slot's NEXT registers behind running (its state is Running too)
  uint64_t firstOpen = 1;      // every fence below it is done or failed
  uint64_t lastEnd[kSlots] = {};
  Job *dead = nullptr;      // ended, their BOs and waiters not seen to yet (settle)
  T30MaliBo *limbo = nullptr, **limboEnd = &limbo;      // freed, but mapped until the chains handed in before that have ended (letGo)
  uint64_t limboTotal = 0, limboEarly = 0;      // since the start: how many were kept, how many were not or not to the end
  uint32_t queueOn = 0, queueWant = 0;      // kern.t30_gpu_queue; jobLine reads queueOn without the gate
  volatile uint32_t lineBusy = 0;      // jobLine is at work
  volatile uint64_t lineAt[kSlots] = {}, lineFrom[kSlots] = {};      // when jobLine last saw the slot's bits, and when it went to look
  uint64_t clearedAt[kSlots] = {};      // when collect() last cleared them
  uint32_t flushWay = 0;      // kern.t30_gpu_flush
  uint64_t flushSince = 0;      // the newest fence when it changed
  uint64_t fullAt[kSlots] = {};      // when a chain that begins with a full flush was last handed to the slot
  bool timerSet = false;
  unsigned oddLogged = 0;
  T30MaliChainLog chains;
  bool counting = false;      // GPU_STATUS CYCLE_COUNT_ACTIVE seen after the last CYCLE_COUNT_START

  // interrupts
  static void gpuLine(void *c);
  static void mmuLine(void *c);
  static void jobLine(void *c);
  static void handle(OSObject *owner, IOInterruptEventSource *, int);
  static void timeout(OSObject *owner, IOTimerEventSource *);
  // MMU
  bool waitReady(unsigned n);
  void asOp(unsigned n, uint64_t va, uint64_t size, uint32_t op);
  void bind(T30MaliVm *vm, unsigned n);
  void unbind(unsigned n);
  bool acquire(T30MaliVm *vm);
  void flush(T30MaliVm *vm, uint64_t va, uint64_t size);
  bool growHeap(T30MaliVm *vm, uint64_t fault);
  void vmFreed(T30MaliVm *vm);
  // jobs
  int fenceState(uint64_t fence);
  void schedule() { place(); settle(); }
  void place();
  void settle();
  void letGo(T30MaliBo *bo, bool closing = false);
  bool letGoEarly(T30MaliVm *vm);
  bool reserve(T30MaliVm *vm, uint64_t bytes, bool exec, uint64_t *va) { return vm->reserve(bytes, exec, va) || (letGoEarly(vm) && vm->reserve(bytes, exec, va)); }
  Job *oldest(unsigned slot);
  void standing(const Job &j, uint64_t before, bool *ready, bool *dependencyFailed);
  void hand(Job &j, unsigned slot, bool behind);
  void handNext(unsigned slot);
  bool takeBack(unsigned slot);
  void begins(Job &j, unsigned slot, uint64_t at);
  bool heapInUse(const Job &j, uint64_t at) const;
  const char *collect();
  void lineQuiet();
  void queueFlip();
  uint32_t flushes(Job &j, unsigned slot);
  uint64_t lineTime(unsigned slot, const Job &j, uint64_t now);
  void finish(unsigned slot, bool ok, bool lineKnows = false);
  void reset(const char *why, bool failure = true);      // failure: not one of our own wishes
  // chains that failed (T30MaliFaults.h)
  T30MaliFaultLog faults;
  T30MaliUnmapRing unmaps;
  uint32_t vmIds = 0;
  T30MaliFaultLook mmuSeen[kAs] = {};      // the newest fault that turned the address space off, until a reset
  T30MaliPast past[2][T30MaliListsSeen::kPast] = {};
  unsigned pastAt[2] = {};
  void listsLook(const T30MaliVm *vm, const T30ListLook &l, uint64_t fault);
  T30MaliJobLook jobSeen[kSlots] = {};      // the registers of the slot's chain that failed, while it is dealt with
  uint64_t hung = 0;      // the chain whose time ran out
  const char *resetWhy = nullptr;      // in reset, once what had ended by itself is dealt with
  bool resetBlames = false;
  void mmuFault(unsigned n, uint32_t status, uint64_t address, bool bus);
  void failure(const Job &j, unsigned slot, uint64_t now);
  bool powerOn(bool *fresh = nullptr);
  uint64_t counter(uint32_t lo);      // a 64-bit GPU counter (LO, HI = LO + 4) read high, low, high
  void contextClosed(T30MaliContext *ctx);
  void armTimer();
  // the GPU's counters (T30MaliPerf.h)
  struct Perf {
    bool on, armed;      // armed: the counter registers are set, their address space has its slot
    T30MaliContext *ctx;      // the dump buffer's, kept once made
    T30MaliAbiBoCreateReply dump;
    IOMemoryMap *map;
    T30MaliPerfLog log;
  } perf = {};
  using PerfUnit = T30MaliPerfUnit<Area>;
  volatile uint32_t *perfDump() const { return reinterpret_cast<volatile uint32_t *>(perf.map->getVirtualAddress()); }
  int perfSet(bool on);
  void perfStop(const char *why);
  void perfBefore(Job &j);
  void perfAfter(Job &j, bool ok);
  // the display's turn (T30MaliDisplay.h)
  struct Turner;
  Turner *turner = nullptr;
  IOLock *turnLock = nullptr;
  IOReturn turn(T30MaliTurnRequest *q);
  bool turnReady();
  IOReturn turnImport(IOMemoryDescriptor *mem, uint64_t bytes, T30MaliAbiBoCreateReply *reply);
  // Metal
  AGXAccelerator *accelerator = nullptr;
  void publishAccelerator();
  // self-test
  void selfTest();
  template <typename F> IOReturn gated(F f)
  {
    return gate->runAction([](OSObject *, void *a0, void *, void *, void *) -> IOReturn { return (*static_cast<F *>(a0))(); }, &f);
  }
};
OSDefineMetaClassAndStructors(T30Mali, IOService)
static_assert(sizeof(T30Mali) <= 16384, "the kernel makes no larger objects");

class AGXDeviceUserClient : public IOUserClient {
  OSDeclareDefaultStructors(AGXDeviceUserClient)
public:
  T30Mali *dev = nullptr;
  T30MaliContext *ctx = nullptr;
  task_t owner = nullptr;      // whose pages BoImport takes; the client goes with its task
  bool forHolds = false, askedHold = false, holdsClosed = false;      // opened as kHoldType: no context, only the display holds' call (T30MaliHold.h)
  static IOReturn holdMethod(OSObject *target, void *reference, IOExternalMethodArguments *args);
  // A call's work with the connection's context, under the gate. The kernel's own lock no longer keeps a close away from the calls (see
  // start), and a wait lets go of the gate: so the context is looked up here and kept until the call is through. A closed one has no
  // address space and no BOs left: every call on it fails, a wait still sees its chain finish.
  template <typename F> IOReturn withContext(F f)
  {
    return dev->gated([&]() -> IOReturn {
      T30MaliContext *x = ctx;
      if (!x) return kIOReturnNotOpen;
      x->retain();
      const IOReturn rc = f(x);
      x->release();
      return rc;
    });
  }
  IOReturn sync(const void *in, uint32_t size);
  bool start(IOService *provider) override;
  IOReturn clientClose() override;
  IOReturn clientDied() override;
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override;
  IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override;
  static IOReturn method(OSObject *target, void *reference, IOExternalMethodArguments *args);
};
OSDefineMetaClassAndStructors(AGXDeviceUserClient, IOUserClient)

// The Metal accelerator. Metal's discovery (MTLIOAccelServiceGlobalContext) watches IOServiceMatching("IOAccelerator") and reads
// MetalPluginName and MetalPluginClassName; IOGPU's +[IOGPUMetalDevice registerAcceleratorService:] then loads <MetalPluginName>.bundle
// from /Library/GPUBundles or /System/Library/Extensions and makes the device with MetalPluginClassName (the strings are in our
// 26C5035r shared cache; upstream 0.13.0's macOS path, drivers/soc/gpu/Sm8750Gpu/board/Sm8750Gpu.cpp, works the same way). Apple's
// IOAccelerator lives in IOGraphicsFamily, which is not in our collection: the base here is our own, an IOService with nothing added,
// under the name the discovery matches. The class is named after Apple's accelerator as upstream's is, so sandbox profiles that name
// the class accept opens of it; no Apple device identity is claimed (no AGX properties). Opens of type 0 get an ordinary T30Mali
// connection; other types are refused. Reads of the two plugin keys are logged per process (the first 40), to see who looks.
// The user client class is named AGXDeviceUserClient too (upstream's is): sandboxed clients, WindowServer among them, may open only
// the user client classes their profiles name, and the system's profiles name that one (metal1 on the tablet: WindowServer loaded the
// plugin, PanVK found no GPU there while it found it as the same user outside WindowServer, and no T30Mali connection was made).
class IOAccelerator : public IOService {
  OSDeclareDefaultStructors(IOAccelerator)
};
OSDefineMetaClassAndStructors(IOAccelerator, IOService)

class AGXAccelerator : public IOAccelerator {
  OSDeclareDefaultStructors(AGXAccelerator)
public:
  IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler) override;
  using IOService::copyProperty;
  OSObject *copyProperty(const OSSymbol *key) const override;
  using IOService::getProperty;
  OSObject *getProperty(const char *key) const override
  { if (OSObject *g = grantFor(key)) return g; return strcmp(key, "NativeSandboxGrantProcess") ? IOService::getProperty(key) : nullptr; }
};
OSDefineMetaClassAndStructors(AGXAccelerator, IOAccelerator)

// ---------------------------------------------------------------------------------------------------------------- address spaces

T30MaliVm *T30MaliVm::create(T30Mali *dev)
{
  T30MaliVm *vm = new T30MaliVm;
  if (!vm || !vm->init()) { OSSafeReleaseNULL(vm); return nullptr; }
  vm->dev = dev; vm->id = ++dev->vmIds;
  vm->root = newTable();
  if (!vm->root) { vm->release(); return nullptr; }
  return vm;
}

void T30MaliVm::free()
{
  if (dev) dev->vmFreed(this);
  freeTable(root);
  if (ranges) IOFree(ranges, cap * sizeof(Range));
  OSObject::free();
}

bool T30MaliVm::reserve(uint64_t bytes, bool exec, uint64_t *va)
{
  const uint64_t limit = exec ? kExecEnd : kVaEnd;
  uint64_t at = kVaStart;
  unsigned i = 0;
  for (; i <= count; i++) {
    const uint64_t gapEnd = i < count ? ranges[i].start : limit;
    if (at + bytes <= gapEnd && at + bytes <= limit) break;
    if (i < count) at = ranges[i].end;
    if (at >= limit) return false;
  }
  if (i > count) return false;
  if (count == cap) {
    const unsigned n = cap ? cap * 2 : 64;
    Range *r = static_cast<Range *>(IOMalloc(n * sizeof(Range)));
    if (!r) return false;
    if (ranges) { memcpy(r, ranges, count * sizeof(Range)); IOFree(ranges, cap * sizeof(Range)); }
    ranges = r; cap = n;
  }
  memmove(&ranges[i + 1], &ranges[i], (count - i) * sizeof(Range));
  ranges[i] = {at, at + bytes};
  count++;
  *va = at;
  return true;
}

void T30MaliVm::unreserve(uint64_t va)
{
  for (unsigned i = 0; i < count; i++)
    if (ranges[i].start == va) { memmove(&ranges[i], &ranges[i + 1], (count - i - 1) * sizeof(Range)); count--; return; }
}

// L3 entries as io-pgtable-arm makes them for IOMMU_READ | IOMMU_WRITE | IOMMU_CACHE (| IOMMU_NOEXEC): page, attribute index 1,
// AP unprivileged, inner shareable, access flag, not global (, execute never)
bool T30MaliVm::map(uint64_t va, IOMemoryDescriptor *mem, uint64_t bytes, bool exec)
{
  const uint64_t attrs = 3 | (1ull << 2) | (1ull << 6) | (3ull << 8) | (1ull << 10) | (1ull << 11) | (exec ? 0 : (3ull << 53));
  for (uint64_t off = 0; off < bytes;) {
    IOByteCount len = 0;
    const uint64_t pa = mem->getPhysicalSegment(off, &len, kIOMemoryMapperNone);
    if (!pa || (pa & 0xfff) || !len) return false;
    for (uint64_t p = 0; p < len && off + p < bytes; p += 4096) {
      const uint64_t a = va + off + p;
      Table *t = root;
      for (unsigned level = 0; level < 3; level++) {
        const unsigned idx = (a >> (39 - 9 * level)) & 511;
        if (!t->child[idx]) {
          Table *c = newTable();
          if (!c) return false;
          t->child[idx] = c;
          t->hw[idx] = c->pa | 3;
        }
        t = t->child[idx];
      }
      t->hw[(a >> 12) & 511] = (pa + p) | attrs;
    }
    off += len;
  }
  __asm__ volatile("dsb sy" ::: "memory");
  dev->flush(this, va, bytes);
  return true;
}

void T30MaliVm::unmap(uint64_t va, uint64_t bytes)
{
  for (uint64_t a = va; a < va + bytes; a += 4096) {
    Table *t = root;
    for (unsigned level = 0; t && level < 3; level++) t = t->child[(a >> (39 - 9 * level)) & 511];
    if (t) t->hw[(a >> 12) & 511] = 0;
  }
  __asm__ volatile("dsb sy" ::: "memory");
  dev->flush(this, va, bytes);
}

// The word at a GPU address, from memory; false: nothing is mapped there. For the look after a fault, once the GPU's caches are written back
bool T30MaliVm::word(uint64_t va, uint32_t *w) const
{
  if (va >> 48 || (va & 3)) return false;
  const Table *t = root;
  for (unsigned level = 0; t && level < 3; level++) t = t->child[(va >> (39 - 9 * level)) & 511];
  if (!t) return false;
  const uint64_t entry = t->hw[(va >> 12) & 511], page = entry & kPaMask;
  if ((entry & 3) != 3 || !pmap_valid_address(page)) return false;
  const volatile uint32_t *p = reinterpret_cast<const volatile uint32_t *>(phystokv(page) + (va & 4095));
  cleanInvalidate(p, 4);      // the CPU's own old copy, if it has one (clean: see backing())
  *w = *p;
  return true;
}

void T30MaliBo::free()
{
  if (vm && chunks)
    for (T30MaliBo **b = &vm->heaps; *b; b = &(*b)->nextHeap) if (*b == this) { *b = nextHeap; break; }
  if (vm) {
    if (mapped) { vm->unmap(va, bytes); vm->dev->unmaps.add(va, bytes, vm->id, pid, kind(), nowNs(), freedAt); }
    if (va) vm->unreserve(va);
    vm->release();
  }
  if (mem) { mem->complete(); mem->release(); }
  if (spans) { IOFree(spans, spanCount * sizeof(Span)); gImports--; gImportBytes -= bytes; }
  if (chunks) {
    for (unsigned i = 0; i < chunkCount; i++) if (chunks[i]) { gHeapBytes -= chunks[i]->getLength(); chunks[i]->complete(); chunks[i]->release(); }
    IOFree(chunks, chunkCount * sizeof(chunks[0]));
  }
  OSObject::free();
}

// Zeroed, wired memory for a BO, clean in the CPU caches. Needs no gate, and should not hold it: 128 MiB take over 100 ms, and
// while the gate is held no finished chain is seen and none is started.
// The VM zero-fills fresh pages through the kernel's cached physical map; the GPU and our write-combined mappings bypass the
// cache, so those dirty zero lines would land in memory whenever they are evicted, over what the GPU or the CPU wrote since
// (mali1/mali2 self-test 1: right data at completion, zeros a moment later at each BO's start; PanVK: zeros in buffers and
// descriptors). Clean and invalidate once here, as Linux's dma mapping does for panfrost; by hand, through the buffer's kernel
// address, as performOperation(kIOMemoryIncoherentIOFlush) does nothing on this kernel (see cleanInvalidate). The pageable
// buffer has no kernel address of its own (getBytesNoCopy() is null): kernel mappings for the duration, 2 MiB at a time (one
// of a whole 128 MiB pool was refused).
IOReturn T30MaliBo::backing(uint64_t bytes, IOBufferMemoryDescriptor **out)
{
  *out = nullptr;
  IOBufferMemoryDescriptor *m = IOBufferMemoryDescriptor::inTaskWithOptions(nullptr, IOOptionBits(kIODirectionInOut) |
      IOOptionBits(kIOMemoryPageable) | IOOptionBits(kIOMapWriteCombineCache), bytes, 4096);
  const IOReturn rc = m ? m->prepare() : kIOReturnNoMemory;
  if (rc != kIOReturnSuccess) { OSSafeReleaseNULL(m); return rc; }
  for (uint64_t off = 0; off < bytes; off += 2u << 20) {
    const uint64_t n = bytes - off < (2u << 20) ? bytes - off : (2u << 20);
    IOMemoryMap *km = m->createMappingInTask(kernel_task, 0, kIOMapAnywhere, off, n);
    if (!km) {
      IOLog("T30Mali: no kernel window at %llu of %llu bytes for the cache clean\n", off, bytes);
      m->complete(); m->release(); return kIOReturnNoMemory;
    }
    cleanInvalidate(reinterpret_cast<const void *>(km->getVirtualAddress()), n);
    km->release();
  }
  *out = m;
  return kIOReturnSuccess;
}

// Wire a task's own pages for an import, and list their physical runs. As upstream's importTask: through a memory entry of its own
// (kIOMemoryPersistent), so the pages outlive the task's mapping if it goes first. Pages the task cannot write fail prepare(): the
// translator then keeps its copy of them. Clean and invalidated once here, so no old dirty line lands on what the GPU writes. No gate.
IOReturn T30MaliBo::pages(task_t task, uint64_t address, uint64_t bytes, IOMemoryDescriptor **out, Span **spans, unsigned *count)
{
  *out = nullptr; *spans = nullptr; *count = 0;
  if (!task || !address || (address & 4095) || !bytes || (bytes & 4095) || bytes > kMaxBo || address + bytes < address) return kIOReturnBadArgument;
  const IOOptionBits options = IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryMapperNone);
  IOMemoryDescriptor *m = IOMemoryDescriptor::withAddressRange(address, bytes, options | IOOptionBits(kIOMemoryPersistent), task);
  if (!m) m = IOMemoryDescriptor::withAddressRange(address, bytes, options, task);
  if (!m) return kIOReturnNoMemory;
  IOReturn rc = m->prepare();
  if (rc != kIOReturnSuccess) { m->release(); return rc; }
  rc = m->getLength() == bytes ? runs(m, bytes, spans, count) : kIOReturnUnsupported;
  if (rc != kIOReturnSuccess) { m->complete(); m->release(); return rc; }
  *out = m;
  return kIOReturnSuccess;
}

// The physical runs of m (prepared), whose pages are written back from the CPU's caches and dropped there.
IOReturn T30MaliBo::runs(IOMemoryDescriptor *m, uint64_t bytes, Span **spans, unsigned *count)
{
  Span *list = nullptr;
  unsigned n = 0;
  IOReturn rc = kIOReturnSuccess;
  for (unsigned pass = 0; pass < 2 && rc == kIOReturnSuccess; pass++) {      // count the runs, then list them
    unsigned i = 0;
    uint64_t end = 0;
    for (uint64_t off = 0; off < bytes;) {
      IOByteCount len = 0;
      const uint64_t pa = m->getPhysicalSegment(off, &len, kIOMemoryMapperNone);
      if (!pa || (pa & 4095) || !len || (len & 4095)) { rc = kIOReturnUnsupported; break; }
      const uint64_t l = IOMin(uint64_t(len), bytes - off);
      if (off && pa == end) { if (pass) list[i - 1].bytes += l; }
      else { if (pass) list[i] = {off, pa, l}; i++; }
      end = pa + l; off += l;
    }
    if (rc != kIOReturnSuccess || pass) break;
    n = i;
    list = static_cast<Span *>(IOMalloc(n * sizeof(Span)));
    if (!list) rc = kIOReturnNoMemory;
  }
  if (rc != kIOReturnSuccess) { if (list) IOFree(list, n * sizeof(Span)); return rc; }
  maintain(list, n, 0, bytes, true);
  *spans = list; *count = n;
  return kIOReturnSuccess;
}

// Back the chunk of a heap BO that holds byte `at` (panfrost_mmu_map_fault_addr). The flush at the end of map() also lets the
// GPU's waiting access go on. A fault on a chunk that is there already (two units touched it at once, the second report read
// after the first was served) needs that flush alone; a thousand of them in a row mean something else is wrong.
bool T30MaliBo::grow(uint64_t at)
{
  const unsigned i = unsigned(at / kChunk);
  if (i >= chunkCount) return false;
  const uint64_t off = i * kChunk, n = IOMin(kChunk, bytes - off);
  if (chunks[i]) { if (++stale > 1000) return false; vm->dev->flush(vm, va + off, n); return true; }
  IOBufferMemoryDescriptor *m = nullptr;
  if (backing(n, &m) != kIOReturnSuccess) return false;
  chunks[i] = m; stale = 0;
  gHeapBytes += n; gHeapGrown++;
  return vm->map(va + off, m, n, false);
}

// ---------------------------------------------------------------------------------------------------------------- the MMU

bool T30Mali::waitReady(unsigned n)
{
  if (regs.wait(as(n, 0x28), 1, 0, 100000)) return true;
  note("AS%u stays ACTIVE (STATUS %#x)", n, regs.read(as(n, 0x28)));
  return false;
}

// panfrost mmu_hw_do_operation_locked: lock the naturally aligned block around the range, run the command, wait
void T30Mali::asOp(unsigned n, uint64_t va, uint64_t size, uint32_t op)
{
  if (op != 3 && size) {
    const uint64_t end = va + size;
    unsigned width = fls64(va ^ (end - 1));
    if (width < 15) width = 15;
    width -= 1;
    const uint64_t region = (va & ~((1ull << width) - 1)) | width;
    regs.write(as(n, 0x10), uint32_t(region)); regs.write(as(n, 0x14), uint32_t(region >> 32));
    if (waitReady(n)) regs.write(as(n, 0x18), 2);      // LOCK
  }
  if (waitReady(n)) regs.write(as(n, 0x18), op);
  waitReady(n);
}

void T30Mali::bind(T30MaliVm *vm, unsigned n)      // panfrost_mmu_enable
{
  asOp(n, 0, ~0ull, 5);      // FLUSH_MEM
  const uint64_t tt = vm->root->pa, ma = memattr();
  regs.write(as(n, 0x00), uint32_t(tt)); regs.write(as(n, 0x04), uint32_t(tt >> 32));
  regs.write(as(n, 0x08), uint32_t(ma)); regs.write(as(n, 0x0c), uint32_t(ma >> 32));
  regs.write(as(n, 0x30), uint32_t(kTranscfg)); regs.write(as(n, 0x34), uint32_t(kTranscfg >> 32));
  if (waitReady(n)) regs.write(as(n, 0x18), 1);      // UPDATE
  waitReady(n);
  owner[n] = vm; vm->slot = int(n); vm->faulty = false;
  faultyMask &= ~((1u << n) | (1u << (n + 16)));
  regs.write(MMU_INT_MASK, ~faultyMask & 0x00ff00ffu);
}

void T30Mali::unbind(unsigned n)      // panfrost_mmu_disable
{
  asOp(n, 0, ~0ull, 5);
  regs.write(as(n, 0x00), 0); regs.write(as(n, 0x04), 0);
  regs.write(as(n, 0x08), 0); regs.write(as(n, 0x0c), 0);
  regs.write(as(n, 0x30), 1); regs.write(as(n, 0x34), 0);      // UNMAPPED
  if (waitReady(n)) regs.write(as(n, 0x18), 1);
  waitReady(n);
}

bool T30Mali::acquire(T30MaliVm *vm)
{
  if (vm->slot >= 0) {
    if (vm->faulty) bind(vm, unsigned(vm->slot));      // a fault turned it off; its new chain gets it back
    vm->lru = ++lruClock;
    return true;
  }
  int pick = -1;
  for (unsigned n = 0; n < kAs && pick < 0; n++) if (!owner[n]) pick = int(n);
  if (pick < 0) {
    uint64_t oldest = ~0ull;
    for (unsigned n = 0; n < kAs; n++) if (!owner[n]->active && owner[n]->lru < oldest) { oldest = owner[n]->lru; pick = int(n); }
    if (pick < 0) return false;
    owner[pick]->slot = -1;
    owner[pick] = nullptr;
  }
  bind(vm, unsigned(pick));
  vm->lru = ++lruClock;
  return true;
}

void T30Mali::flush(T30MaliVm *vm, uint64_t va, uint64_t size)
{
  if (vm->slot >= 0 && !vm->faulty) asOp(unsigned(vm->slot), va, size, 4);      // FLUSH_PT
}

void T30Mali::vmFreed(T30MaliVm *vm)
{
  if (vm->slot >= 0 && owner[vm->slot] == vm) { unbind(unsigned(vm->slot)); owner[vm->slot] = nullptr; }
  vm->slot = -1;
}

bool T30Mali::growHeap(T30MaliVm *vm, uint64_t fault)
{
  for (T30MaliBo *b = vm->heaps; b; b = b->nextHeap) if (fault >= b->va && fault < b->va + b->bytes) return b->grow(fault - b->va);
  return false;
}

// ---------------------------------------------------------------------------------------------------------------- interrupts

void T30Mali::gpuLine(void *c)
{
  T30Mali *d = static_cast<T30Mali *>(c);
  const uint32_t st = d->regs.read(GPU_IRQ_STATUS);
  d->regs.write(GPU_IRQ_CLEAR, st);
  __atomic_fetch_or(&d->pendGpu, st, __ATOMIC_RELEASE);
  d->irq->interruptOccurred(nullptr, nullptr, 0);
}

void T30Mali::mmuLine(void *c)
{
  T30Mali *d = static_cast<T30Mali *>(c);
  const uint32_t st = d->regs.read(MMU_INT_STAT);
  d->regs.write(MMU_INT_CLEAR, st);
  __atomic_fetch_or(&d->pendMmu, st, __ATOMIC_RELEASE);
  d->irq->interruptOccurred(nullptr, nullptr, 0);
}

void T30Mali::jobLine(void *c)
{
  T30Mali *d = static_cast<T30Mali *>(c);
  __atomic_fetch_add(&d->lineBusy, 1, __ATOMIC_SEQ_CST);
  __asm__ volatile("dsb sy" ::: "memory");      // lineQuiet: seen before our look at the GPU, and our writes there before the end
  const uint64_t from = nowNs();      // before the look: what it shows had not been cleared by then (lineTime)
  const uint32_t st = d->regs.read(JOB_INT_STAT);
  const uint64_t now = nowNs();
  for (unsigned s = 0; s < kSlots; s++) if (st & (0x10001u << s)) { __atomic_store_n(&d->lineFrom[s], from, __ATOMIC_RELAXED); __atomic_store_n(&d->lineAt[s], now, __ATOMIC_RELEASE); }
  if (__atomic_load_n(&d->queueOn, __ATOMIC_SEQ_CST)) d->regs.write(JOB_INT_MASK, 0);      // quiet until the work loop has looked (collect)
  else {
    d->regs.write(JOB_INT_CLEAR, st);
    __atomic_fetch_or(&d->pendJob, st, __ATOMIC_RELEASE);
  }
  __asm__ volatile("dsb sy" ::: "memory");
  __atomic_fetch_sub(&d->lineBusy, 1, __ATOMIC_SEQ_CST);
  d->irq->interruptOccurred(nullptr, nullptr, 0);
}

void T30Mali::handle(OSObject *o, IOInterruptEventSource *, int)
{
  T30Mali *d = static_cast<T30Mali *>(o);
  const uint32_t mmu = __atomic_exchange_n(&d->pendMmu, 0, __ATOMIC_ACQ_REL);
  const uint32_t job = __atomic_exchange_n(&d->pendJob, 0, __ATOMIC_ACQ_REL);
  const uint32_t gpu = __atomic_exchange_n(&d->pendGpu, 0, __ATOMIC_ACQ_REL);
  const char *needReset = nullptr;
  d->faults.begin();
  for (unsigned n = 0; n < kAs; n++) {      // panfrost_mmu_irq_handler_thread: a translation fault in a heap BO gets it memory, any other is terminal
    const uint32_t bits = (1u << n) | (1u << (n + 16));
    if (!(mmu & bits)) continue;
    const uint32_t fs = d->regs.read(as(n, 0x1c));
    const uint64_t fa = uint64_t(d->regs.read(as(n, 0x24))) << 32 | d->regs.read(as(n, 0x20));
    if (!(mmu & (1u << (n + 16))) && (fs & 0xf8) == 0xc0 && d->owner[n] && !d->owner[n]->faulty && d->growHeap(d->owner[n], fa)) continue;
    d->note("MMU fault: AS%u status %#x (exception %#x, access %u, source %#x) at %#llx%s", n, fs, fs & 0xff, fs >> 8 & 3, fs >> 16, fa,
            mmu & (1u << (n + 16)) ? ", bus error" : "");
    d->faultyMask |= bits;
    d->regs.write(MMU_INT_MASK, ~d->faultyMask & 0x00ff00ffu);
    for (unsigned s = 0; s < kSlots; s++) if (d->next[s] && d->ring[d->next[s] % kRing].vm == d->owner[n]) d->takeBack(s);      // it would begin without its memory
    d->unbind(n);      // the chain on it now faults and ends with an error
    if (const T30MaliVm *vm = d->owner[n]; vm && d->running[0] && d->ring[d->running[0] % kRing].vm == vm) {      // a fragment chain: was it the tile lists?
      const bool both = d->running[1] && d->ring[d->running[1] % kRing].vm == vm;
      const T30ListLook l = T30ListLook::look(d->regs.read(js(0, 0x00)), fa, both ? d->regs.read(js(1, 0x00)) : 0, [vm](uint64_t va, uint32_t *w) { return vm->word(va, w); });
      if (l.why != T30ListLook::NotLists) {
        d->listsLook(vm, l, fa);      // before the log lines, which take long
        d->note("tile lists: %s; chain %llu, slot 1 has %llu%s", T30ListLook::text(l.why), d->running[0], both ? d->running[1] : 0, l.shared ? " IN THE SAME HEAP" : "");
        d->note("tile lists: context %#llx %ux%u levels %#x list %#llx, heap %#llx bottom %#llx top %#llx, header %#llx + %#x: %08x %08x %08x %08x %08x %08x %08x %08x", l.context, l.width, l.height,
                l.mask, l.list, l.base, l.bottom, l.top, l.header, l.added, l.words[0], l.words[1], l.words[2], l.words[3], l.words[4], l.words[5], l.words[6], l.words[7]);
      }
    }
    if (T30MaliVm *vm = d->owner[n]) { vm->faulty = true; vm->faults++; }
    d->mmuFault(n, fs, fa, mmu & (1u << (n + 16)));
  }
  if (d->queueOn) {
    needReset = d->collect();
    d->regs.write(JOB_INT_MASK, kJobBits);      // after jobLine's 0: that one's signal brings us here
  } else for (unsigned s = 0; s < kSlots; s++) {
    if (job & (1u << (16 + s))) {
      const uint32_t status = d->regs.read(js(s, 0x24)), head = d->regs.read(js(s, 0x00)), tail = d->regs.read(js(s, 0x08));
      d->note("job slot %u failed: status %#x, head %#x, tail %#x", s, status, head, tail);
      d->jobSeen[s] = {true, status, head, tail};
      d->finish(s, false, true);
      d->jobSeen[s].valid = false;
      if (status >= 0x40) needReset = "job fault";
    } else if (job & (1u << s)) d->finish(s, true, true);
  }
  if (gpu & (1u | (1u << 7))) {
    d->note("GPU fault: status %#x at %#llx", d->regs.read(GPU_FAULT_STATUS),
            uint64_t(d->regs.read(GPU_FAULT_ADDRESS_LO + 4)) << 32 | d->regs.read(GPU_FAULT_ADDRESS_LO));
    needReset = "GPU fault";
  }
  if (needReset) d->reset(needReset);
  d->schedule();
}

void T30Mali::timeout(OSObject *o, IOTimerEventSource *)
{
  T30Mali *d = static_cast<T30Mali *>(o);
  d->timerSet = false;
  d->faults.begin();
  if (d->queueOn) {      // what has ended by now counts first (also the way out should an interrupt ever be lost)
    const char *needReset = d->collect();
    d->regs.write(JOB_INT_MASK, kJobBits);
    if (needReset) d->reset(needReset);
    d->schedule();
  }
  const uint64_t now = nowNs();
  for (unsigned s = 0; s < kSlots; s++) {
    if (!d->running[s]) continue;
    const Job &j = d->ring[d->running[s] % kRing];
    if (now >= j.started && now - j.started >= kTimeoutNs) {
      // It ended this moment and the next one runs: the interrupt tells. But only if its bit stands: a GPU that answers zeros looks the same
      if (d->next[s] && !d->takeBack(s) && (d->regs.read(JOB_INT_RAWSTAT) & (0x10001u << s))) continue;
      d->note("job slot %u: chain %llu still running after %llu ms (status %#x): hard stop and reset", s, j.fence, (now - j.started) / 1000000,
              d->regs.read(js(s, 0x24)));
      d->regs.write(js(s, 0x20), 3);      // HARD_STOP
      IODelay(100);
      d->faults.begin(); d->hung = j.fence;
      d->reset("timeout");
      d->hung = 0;
      d->schedule();
      return;
    }
  }
  d->armTimer();
}

void T30Mali::armTimer()
{
  if (queueOn && timerSet) return;      // it looks every 250 ms anyway
  for (unsigned s = 0; s < kSlots; s++) if (running[s]) { timer->setTimeoutMS(250); timerSet = true; return; }
}

// ---------------------------------------------------------------------------------------------------------------- jobs

static void countsText(char *text, unsigned size, const T30MaliSlotCounts c[2])
{
  int n = 0;
  for (unsigned s = 0; s < 2 && unsigned(n) < size; s++)
    n += snprintf(text + n, size - unsigned(n), "%sslot %u: %llu chains, %llu from NEXT, %llu pauses %llu us, seen %llu us late, %llu two at once, %llu taken back", s ? "; " : "", s,
                  c[s].chains, c[s].fromNext, c[s].gaps, c[s].gapNs / 1000, c[s].lateNs / 1000, c[s].together, c[s].takenBack);
}

int T30Mali::fenceState(uint64_t fence)
{
  if (!fence || fence >= nextFence) return -1;
  const Job &j = ring[fence % kRing];
  if (j.fence != fence) return Done;      // retired long ago
  return int(j.state);
}

// A chain in NEXT (kern.t30_gpu_queue=1). Each job slot has two sets of registers: the chain that runs, and *_NEXT with the one the GPU
// begins by itself when that one has ended. What this rests on, facts about the hardware as the published job-manager drivers use them:
//   - a chain that ends well makes way for the one in NEXT at once, whether its interrupt has been seen or not: two ends can stand behind
//     one interrupt bit;
//   - a chain that fails holds its slot until its interrupt bit is cleared: the one in NEXT has not begun by then and can be taken back;
//   - NEXT is taken back by COMMAND_NEXT = 0. If HEAD_NEXT is still there after that, the chain never began; 0: the slot has it;
//   - JS_STATE is a picture taken when JOB_INT_CLEAR is written: for the slots whose bits were cleared, bit n: a chain runs, bit n + 16:
//     one waits in NEXT.
// So how many chains have ended is what we handed over less what JS_STATE still shows, and that holds only if nothing is handed over between
// the clear and the count. jobLine (any time, on any CPU) therefore clears nothing then: it masks the line, and collect() reads, clears and
// counts under the gate, where chains are handed over too.
// Only a chain of the same address space goes there, once everything it waits for has ended or is the very chain before it in the slot: a
// chain of the other slot may fail, or take long. The counters (kern.t30_perf), new configuration registers and an address space that
// faulted keep NEXT empty. An urgent chain (the display's) goes before all queued ones, but not before one that is in NEXT already: it waits
// for that one more than without the switch.

// PanVK relies on this order: the chains of slot 1 of one address space start in the order of their submission, also when a later one is
// ready first. A draw's vertex chain names no fence for the dispatches, copies and events before it (panvk_vX_gpu_queue.c, PAN_EARLY_VERTEX).
T30Mali::Job *T30Mali::oldest(unsigned s)      // the slot's next chain in its order
{
  Job *pick = nullptr;
  for (uint64_t f = firstOpen; f < nextFence; f++) {
    Job &j = ring[f % kRing];
    if (j.fence != f || j.state != Queued || j.slot != s) continue;
    if (!pick || j.urgent) pick = &j;
    if (j.urgent) break;
  }
  return pick;
}

// before: a chain that need not have ended yet (the one that runs in the same slot)
void T30Mali::standing(const Job &j, uint64_t before, bool *ready, bool *dependencyFailed)
{
  *ready = true; *dependencyFailed = false;
  for (unsigned w = 0; w < j.waitCount; w++) {
    const int st = fenceState(j.waits[w]);
    if ((st == Queued || st == Running) && !(before && j.waits[w] == before)) *ready = false;
    if (st == Failed) *dependencyFailed = true;
  }
}

void T30Mali::place()
{
  if (tune.pending || queueWant != queueOn) {      // new configuration registers, or another way to hand over: nothing starts until the running
    if (running[0] || running[1]) return;      // chains are through, then the GPU starts anew
    if (queueWant != queueOn) queueFlip();
    if (tune.pending) reset("configuration registers", false);
  }
  // Failing a chain whose dependency failed can settle a chain of the other slot, which this pass may have looked at
  // already (a fragment chain waiting for the vertex chain failed here): pass again until nothing changes, or that
  // chain would stay queued with nothing left to call us.
  for (bool again = true; again;) {
    again = false;
    for (unsigned s = 0; s < kSlots; s++) {
      while (!running[s]) {
        if (perf.on && (running[0] || running[1])) break;      // counted: one chain at a time, the next completion schedules again
        Job *pick = oldest(s);
        if (!pick) break;
        bool ready, dependencyFailed;
        standing(*pick, 0, &ready, &dependencyFailed);
        if (dependencyFailed) {      // drm_sched: a job whose dependency failed is not run
          running[s] = pick->fence;
          finish(s, false);
          again = true;
          continue;
        }
        if (!ready) break;
        if (!acquire(pick->vm)) break;      // every slot busy with running chains: the next completion schedules again
        hand(*pick, s, false);
      }
      if (queueOn && running[s] && !next[s] && !perf.on) handNext(s);
    }
  }
}

void T30Mali::hand(Job &j, unsigned s, bool behind)
{
  j.vm->active++;
  // panfrost_job_hw_submit: address space, thread priority 8, cache flushes before and after
  const uint32_t cfg = uint32_t(j.vm->slot) | (8u << 16) | flushes(j, s);
  regs.write(js(s, 0x40), uint32_t(j.jc)); regs.write(js(s, 0x44), uint32_t(j.jc >> 32));
  regs.write(js(s, 0x50), uint32_t(params.shader_present)); regs.write(js(s, 0x54), uint32_t(params.shader_present >> 32));
  regs.write(js(s, 0x58), cfg);
  if (perf.on) perfBefore(j);
  j.state = Running;
  if (behind) { next[s] = j.fence; j.vm->lru = ++lruClock; }
  else { running[s] = j.fence; begins(j, s, nowNs()); }
  regs.write(js(s, 0x60), 1);      // START
  armTimer();
}

void T30Mali::handNext(unsigned s)
{
  Job *pick = oldest(s);
  if (!pick || pick->vm != ring[running[s] % kRing].vm || pick->vm->slot < 0 || pick->vm->faulty) return;
  bool ready, dependencyFailed;
  standing(*pick, running[s], &ready, &dependencyFailed);
  if (!ready || dependencyFailed) return;      // a failed one is dealt with when the slot is free
  if (regs.read(JOB_INT_RAWSTAT) & (0x10001u << s)) return;      // the running one has ended, well or not: the work loop is on its way
  for (unsigned i = 0; regs.read(js(s, 0x60)); i++) if (i == 100) return;      // the slot has not taken the one before out of NEXT yet: at the next look
  hand(*pick, s, true);
}

// The chain in NEXT is queued again, unless the slot has begun it (false)
bool T30Mali::takeBack(unsigned s)
{
  regs.write(js(s, 0x60), 0);      // NOP
  if (!regs.read(js(s, 0x40)) && !regs.read(js(s, 0x44))) return false;
  Job &j = ring[next[s] % kRing];
  next[s] = 0;
  j.state = Queued; j.marks |= T30ChainTakenBack;
  j.vm->active--;
  fullAt[s] = 0;      // a flush it was to begin with has not been
  gCounts[s].takenBack++; gCountsNow[s].takenBack++;
  return true;
}

void T30Mali::begins(Job &j, unsigned s, uint64_t at)
{
  j.started = at;
  if (gStats && j.submitted && j.started > j.submitted) gSlotStats[s].waitNs += j.started - j.submitted;
  j.ready = 0; j.readySlot = 255;
  for (unsigned w = 0; w < j.waitCount; w++) {
    const Job &k = ring[j.waits[w] % kRing];
    if (k.fence == j.waits[w] && k.ended > j.ready) { j.ready = k.ended; j.readySlot = uint8_t(k.slot); }
  }
  T30MaliSlotCounts &c = gCounts[s], &n = gCountsNow[s];
  if (s == 1 && j.heap && heapInUse(j, at)) { c.sameHeap++; n.sameHeap++; }
  if (j.marks & T30ChainFromNext) { c.fromNext++; n.fromNext++; return; }
  uint64_t could = j.submitted;
  if (j.ready > could) could = j.ready;
  if (lastEnd[s] > could) could = lastEnd[s];
  if (at > could) { c.gaps++; n.gaps++; c.gapNs += at - could; n.gapNs += at - could; }
}

// A chain of slot 1 begins: does a fragment chain submitted before it, with lists in the same tiler heap, still wait or run? It may lose them. Counted
// only. at: when it began. Seen late (out of NEXT), so a fragment chain that has ended since then counts too, if it is among the last ones
bool T30Mali::heapInUse(const Job &j, uint64_t at) const
{
  for (uint64_t f = firstOpen; f < j.fence; f++) {
    const Job &k = ring[f % kRing];
    if (k.fence == f && !k.slot && k.heap == j.heap && (k.state == Queued || k.state == Running)) return true;
  }
  for (const T30MaliPast &p : past[0]) if (p.fence && p.fence < j.fence && p.ended > at && ring[p.fence % kRing].fence == p.fence && ring[p.fence % kRing].heap == j.heap) return true;
  return false;
}

// The interrupt's time as the end of j. jobLine may still be busy with an end that collect() has already dealt with: a look
// from before the last clear is not about j
uint64_t T30Mali::lineTime(unsigned s, const Job &j, uint64_t now)
{
  const uint64_t at = __atomic_exchange_n(&lineAt[s], 0, __ATOMIC_ACQUIRE), from = __atomic_load_n(&lineFrom[s], __ATOMIC_RELAXED);      // good for one end
  return from >= clearedAt[s] && at >= from && at >= j.started && at <= now ? at : now;
}

// kern.t30_gpu_queue=1: which chains have ended? Under the gate, the line masked or not. A reason for a reset, or none
const char *T30Mali::collect()
{
  const char *needReset = nullptr;
  for (unsigned turn = 0; const uint32_t raw = regs.read(JOB_INT_RAWSTAT) & kJobBits; turn++) {
    if (turn == 8) return "the job interrupts do not clear";      // four chains at most are on the GPU: it does not answer as it should
    uint32_t status[kSlots] = {};
    for (unsigned s = 0; s < kSlots; s++) {
      if (!(raw & (1u << (16 + s)))) continue;
      status[s] = regs.read(js(s, 0x24));      // before the clear lets another chain into the slot
      const uint32_t head = regs.read(js(s, 0x00)), tail = regs.read(js(s, 0x08));
      note("job slot %u failed: status %#x, head %#x, tail %#x", s, status[s], head, tail);
      jobSeen[s] = {true, status[s], head, tail};
      if (next[s]) takeBack(s);      // refused: that is the one that failed, and the one before it ended well
    }
    regs.write(JOB_INT_CLEAR, raw);
    const uint32_t state = regs.read(JOB_INT_JS_STATE);
    const uint64_t cleared = nowNs();
    for (unsigned s = 0; s < kSlots; s++) {
      if (!(raw & (0x10001u << s))) continue;
      const bool failed = raw >> (16 + s) & 1;
      unsigned left = (state >> s & 1) + (state >> (16 + s) & 1);
      // The slot is empty, and we cleared a good end alone: the second chain may have failed since the read of RAWSTAT. Its bit still stands
      // and the next turn deals with it: not ended for this one. (JS_STATE still shows it in NEXT: it is in the count already)
      if (!failed && !(state & (0x10001u << s)) && (regs.read(JOB_INT_RAWSTAT) >> (16 + s) & 1)) left++;
      const unsigned had = (running[s] != 0) + (next[s] != 0);
      if (left >= had) {
        if (oddLogged++ < 20) note("job slot %u: interrupt %#x, but JS_STATE %#x shows all %u chains", s, raw, state, had);
        continue;
      }
      const unsigned ended = had - left;
      if (ended == 2) {
        gCounts[s].together++; gCountsNow[s].together++;
        ring[running[s] % kRing].marks |= T30ChainTogether; ring[next[s] % kRing].marks |= T30ChainTogether;
      }
      for (unsigned i = 0; i < ended; i++) finish(s, !failed || i + 1 < ended, !i);      // one that fails holds its slot: the first of two ended well
      clearedAt[s] = cleared;
      if (failed && status[s] >= 0x40) needReset = "job fault";
    }
    jobSeen[0].valid = jobSeen[1].valid = false;
  }
  return needReset;
}

// The line is masked or nothing runs: until a jobLine that is still at work on another CPU is through (a few register accesses), what it saw
// would be taken for something about the chains to come
void T30Mali::lineQuiet()
{
  __asm__ volatile("dsb sy" ::: "memory");
  while (__atomic_load_n(&lineBusy, __ATOMIC_SEQ_CST)) { }
  for (unsigned s = 0; s < kSlots; s++) __atomic_store_n(&lineAt[s], 0, __ATOMIC_RELAXED);
}

// The other way of handing over, nothing on the GPU. jobLine may still be at work with the old one (an interrupt more than there were ends)
void T30Mali::queueFlip()
{
  __atomic_store_n(&queueOn, queueWant, __ATOMIC_SEQ_CST);
  lineQuiet();
  __atomic_store_n(&pendJob, 0, __ATOMIC_RELEASE);      // nothing runs: nothing in it is about a chain to come
  regs.write(JOB_INT_MASK, kJobBits);
  note("chains: %s", queueOn ? "a second one waits in the hardware" : "one at a time on a slot");
}

// Cache flushes (kern.t30_gpu_flush). This GPU does not snoop the CPU's caches nor they its; between the shader cores and the memory lie the
// cores' own caches (textures, descriptors, code: read only; and a load/store cache) and the L2. The start and the end of a chain can clean
// (write back) or clean and invalidate them all. What has to hold:
//   (a) a fence that is done: everything the chain wrote is in memory, for the CPU and the display, which look there;
//   (b) what the CPU wrote before a submit: no older copy of it is in any GPU cache when the chain begins;
//   (c) what a chain wrote: no older copy in a core's own cache for the chain that waited for it. PanVK counts on it: its barrier is a new
//       chain and nothing else.
// 0: clean and invalidate before and after every chain. The end does (a) and (c), the start (b).
// 1: the same, but the start's flush falls away if there has been a full one since the submit (the GPU compares the number of its newest
//    one, LATEST_FLUSH_ID, with the one we read at the submit after the CPU's writes were in memory). (a) and (c) as before by the end's
//    flush, (b) by whichever full flush came after the submit. This is what Linux' panfrost does on this very GPU.
// 2, a trial: the end only cleans: (a). The start is a full flush, unless one has begun on this slot after the submit (b); then it
//    invalidates the cores' read-only caches, which is (c) for textures. NOT covered: an old copy in a core's load/store cache of what another
//    core wrote in an earlier chain. That can be anything a shader writes and a later chain reads as a buffer: storage buffers and images,
//    copies made by shaders and read as uniforms or vertices, perhaps the vertex shaders' output (whether the cores read that through this
//    cache is not known here). Arm's own driver ends chains with a clean alone on this GPU, but its user space may flush by jobs of its own,
//    which PanVK does not. For measurements with a look at the pictures, so the boot argument does not take it.
uint32_t T30Mali::flushes(Job &j, unsigned s)
{
  constexpr uint32_t kStartFull = 3u << 8, kStartShaderOther = 2u << 8, kEndFull = 3u << 12, kEndClean = 1u << 12, kReduce = 1u << 14;
  if (flushWay == 1 && j.tagged) {
    regs.write(js(s, 0x70), j.flushId);
    return kStartFull | kEndFull | kReduce;
  }
  if (flushWay == 2) {
    if (j.tagged && fullAt[s] > j.submitted) return kStartShaderOther | kEndClean;
    fullAt[s] = nowNs();
    return kStartFull | kEndClean;
  }
  return kStartFull | kEndFull;
}

// The slot's chain has ended; the one behind it, if there is one, runs. lineKnows: this end is the one jobLine saw
void T30Mali::finish(unsigned slot, bool ok, bool lineKnows)
{
  if (!running[slot]) return;
  Job &j = ring[running[slot] % kRing];
  running[slot] = next[slot]; next[slot] = 0;
  if (j.counted) perfAfter(j, ok);
  const uint64_t now = nowNs();
  const bool ran = j.state == Running;
  j.ended = ran && lineKnows ? lineTime(slot, j, now) : now;
  if (ran && slot < 2) past[slot][pastAt[slot]++ % T30MaliListsSeen::kPast] = {j.fence, j.jc, j.started, j.ended, uint32_t(j.heap), j.marks};
  if (ran) {      // chains over 500 ms, the first 100: how long the slow ones take when they are let run
    if (now - j.started > 500000000ull && slowJobsLogged < 100) {
      slowJobsLogged++;
      note("job slot %u: chain %llu took %llu ms (%s)", slot, j.fence, (now - j.started) / 1000000, ok ? "done" : "failed");
    }
    T30MaliSlotCounts &c = gCounts[slot], &n = gCountsNow[slot];
    c.chains++; n.chains++;
    c.lateNs += now - j.ended; n.lateNs += now - j.ended;
    lastEnd[slot] = j.ended;
    if (gStats) {
      SlotStats &st = gSlotStats[slot];
      const uint64_t ns = (running[slot] ? j.ended : now) - j.started;      // up to our look, or to where the next one's time begins
      st.chains++; st.busyNs += ns; if (ns > st.maxNs) st.maxNs = ns;
      if (!gStatsStart) gStatsStart = now;
      if (now - gStatsStart >= 10000000000ull) {
        const uint64_t span = (now - gStatsStart) / 1000000;
        const SlotStats &a = gSlotStats[0], &b = gSlotStats[1];
        note("stats %llu ms: slot 0 %llu chains busy %llu ms (%llu%%) mean %llu us max %llu ms wait %llu ms; slot 1 %llu chains busy %llu ms "
             "(%llu%%) mean %llu us max %llu ms wait %llu ms", span, a.chains, a.busyNs / 1000000, a.busyNs / 10000 / (span ? span : 1),
             a.chains ? a.busyNs / a.chains / 1000 : 0, a.maxNs / 1000000, a.waitNs / 1000000, b.chains, b.busyNs / 1000000,
             b.busyNs / 10000 / (span ? span : 1), b.chains ? b.busyNs / b.chains / 1000 : 0, b.maxNs / 1000000, b.waitNs / 1000000);
        char text[270];
        countsText(text, sizeof(text), gCountsNow);
        note("queue %u flush %u: %s", queueOn, flushWay, text);
        note("heaps %llu MiB in use, %llu chunks since boot", gHeapBytes >> 20, gHeapGrown);
        const uint64_t syncs = __atomic_exchange_n(&gSyncs, 0, __ATOMIC_RELAXED), syncBytes = __atomic_exchange_n(&gSyncBytes, 0, __ATOMIC_RELAXED),
                       syncNs = __atomic_exchange_n(&gSyncNs, 0, __ATOMIC_RELAXED);
        note("imports %llu alive, %llu MiB; %llu cache syncs, %llu MiB, %llu ms", gImports, gImportBytes >> 20, syncs, syncBytes >> 20, syncNs / 1000000);
        gSlotStats[0] = gSlotStats[1] = SlotStats{};
        gCountsNow[0] = gCountsNow[1] = T30MaliSlotCounts{};
        gStatsStart = now;
      }
    }
    if (j.vm->active) j.vm->active--;
    if (!ok) failure(j, slot, now);
  }
  if (chains.on) {
    T30MaliChainRecord r = {j.fence, j.submitted, j.ready, j.started, j.ended, now, j.pid, j.picture, uint8_t(j.slot),
                            uint8_t(j.marks | (ok ? T30ChainOk : 0) | (j.urgent ? T30ChainUrgent : 0) | (ran ? 0 : T30ChainNeverStarted)), j.readySlot, uint8_t(queueOn), flushWay};
    chains.add(r);
  }
  j.state = ok ? Done : Failed;
  while (firstOpen < nextFence && ring[firstOpen % kRing].state != Queued && ring[firstOpen % kRing].state != Running) firstOpen++;
  if (j.ctx) { if (ok) j.ctx->done++; else j.ctx->failed++; }
  if (running[slot]) {
    Job &k = ring[running[slot] % kRing];
    k.marks |= T30ChainFromNext;
    begins(k, slot, j.ended);
  }
  j.after = dead; dead = &j;
  if (!queueOn) settle();      // else after the next chains have started (schedule)
}

// What is left to do for chains that have ended. Letting go of BOs can mean unmapping and freeing them: the GPU need not wait for it
void T30Mali::settle()
{
  if (!dead) return;
  while (Job *j = dead) {
    dead = j->after; j->after = nullptr;
    for (unsigned i = 0; i < j->boCount; i++) j->bos[i]->release();
    if (j->bos) IOFree(j->bos, j->boCount * sizeof(T30MaliBo *));
    j->bos = nullptr; j->boCount = 0;
    j->vm->release(); j->vm = nullptr;
    gate->commandWakeup(j, false);      // only who waits for this chain: a picture is some 30 chains, and each used to wake every waiter
  }
  while (limbo && limbo->keptFor <= retiredFence()) {
    T30MaliBo *bo = limbo;
    limbo = bo->nextLimbo; bo->nextLimbo = nullptr;
    if (!limbo) limboEnd = &limbo;
    bo->vm->keptBytes -= bo->bytes;
    bo->release();
  }
  if (retireWaiters && retiredFence() >= retireAt) { retireAt = ~0ull; gate->commandWakeup(&retireWaiters, false); }      // who is not through asks again
}

// A buffer's owner lets go of it. PanVK lists only some of what a chain reaches, so it stays mapped until every chain that its address space had
// handed in by now has ended (settle), however they end. Nobody waits here. Only an open chain keeps a buffer in limbo, and its end comes by there:
// with nothing left to do nothing is kept. A program that frees more than kMostKept meanwhile gets the rest back at once, as all did before; not at
// a close: that is at most what it had, and nothing comes after it. In the order of time, so one may wait a little for another program's chain.
void T30Mali::letGo(T30MaliBo *bo, bool closing)
{
  T30MaliVm *vm = bo->vm;
  bo->freedAt = nowNs();
  if (vm->lastFence <= retiredFence()) { bo->release(); return; }
  if (!closing && vm->keptBytes + bo->bytes > kMostKept) { limboEarly++; bo->release(); return; }
  bo->keptFor = vm->lastFence;
  *limboEnd = bo; limboEnd = &bo->nextLimbo;
  vm->keptBytes += bo->bytes; limboTotal++;
}

// No GPU addresses left: what is kept for this address space goes now, rather than refuse its owner a buffer it has made room for. false: there was nothing
bool T30Mali::letGoEarly(T30MaliVm *vm)
{
  if (!vm->keptBytes) return false;
  for (T30MaliBo **b = &limbo; *b;) {
    T30MaliBo *bo = *b;
    if (bo->vm != vm) { b = &bo->nextLimbo; continue; }
    *b = bo->nextLimbo; bo->nextLimbo = nullptr;
    vm->keptBytes -= bo->bytes; limboEarly++;
    bo->release();
  }
  limboEnd = &limbo;
  while (*limboEnd) limboEnd = &(*limboEnd)->nextLimbo;
  return true;
}

bool T30Mali::powerOn(bool *fresh)      // panfrost_gpu_soft_reset + panfrost_gpu_power_on. fresh: the soft reset completed, whatever came of the rest
{
  regs.write(GPU_IRQ_MASK, 0); regs.write(GPU_IRQ_CLEAR, 0xffffffff);
  regs.write(GPU_COMMAND, 1);
  if (!regs.wait(GPU_IRQ_RAWSTAT, 1u << 8, 1u << 8, 10000)) { note("soft reset did not complete (RAWSTAT %#x)", regs.read(GPU_IRQ_RAWSTAT)); return false; }
  if (fresh) *fresh = true;
  regs.write(GPU_IRQ_CLEAR, 0xffffffff);
  tune.apply(regs);
  const uint32_t part[][2] = {{0x120, 0x1a0}, {0x100, 0x180}, {0x110, 0x190}};      // L2, shader cores, tiler: PRESENT, PWRON; READY = PRESENT + 0x40
  for (auto &p : part) {
    const uint32_t present = regs.read(p[0]);
    regs.write(p[1], present);
    if (!regs.wait(p[0] + 0x40, present, present, 20000)) { note("power on of %#x did not complete", p[0]); return false; }
  }
  regs.write(GPU_COMMAND, 5);      // CYCLE_COUNT_START: GPU_TIMESTAMP and GPU_CYCLE_COUNT count
  // kbase (kbase_backend_get_gpu_time) waits for CYCLE_COUNT_ACTIVE before it reads TIMESTAMP; GPU_TIMESTAMP itself is the SoC's
  // system counter only once T30Gpu has set MFGCFG+0x130 (t30-gpu-ts)
  const bool was = counting;
  counting = regs.wait(GPU_STATUS, 1u << 6, 1u << 6, 10000);
  if (!counting && (was || !resets)) note("CYCLE_COUNT_START: the counters did not start in 10 ms (GPU_STATUS %#x)", regs.read(GPU_STATUS));
  regs.write(GPU_IRQ_CLEAR, 0xffffffff); regs.write(JOB_INT_CLEAR, 0xffffffff); regs.write(MMU_INT_CLEAR, 0xffffffff);
  regs.write(GPU_IRQ_MASK, 1u | (1u << 7));      // GPU_FAULT, MULTIPLE_GPU_FAULTS
  regs.write(JOB_INT_MASK, kJobBits);
  regs.write(MMU_INT_MASK, 0x00ff00ffu);
  return true;
}

uint64_t T30Mali::counter(uint32_t lo)
{
  uint32_t hi, low;
  do { hi = regs.read(lo + 4); low = regs.read(lo); } while (hi != regs.read(lo + 4));
  return uint64_t(hi) << 32 | low;
}

void T30Mali::reset(const char *why, bool failure)
{
  regs.write(GPU_IRQ_MASK, 0); regs.write(JOB_INT_MASK, 0); regs.write(MMU_INT_MASK, 0);
  perf.armed = false;      // the reset clears the counters' registers; no dump of a chain that hangs
  lineQuiet();
  if (queueOn) {      // a chain in NEXT that has not begun runs after the reset; what has ended by now has ended well or not by itself
    for (unsigned s = 0; s < kSlots; s++) if (next[s]) takeBack(s);
    collect();
  }
  // What ends here was on the GPU. If no chain is known as the cause, each of them gets an entry in the table of failures
  resetWhy = why; resetBlames = !faults.fresh() && !(hung && (running[0] == hung || running[1] == hung));
  for (unsigned s = 0; s < kSlots; s++) while (running[s]) finish(s, false);
  resetWhy = nullptr;
  if (failure && !faults.fresh()) faults.add(nowNs())->why = why;
  for (T30MaliFaultLook &m : mmuSeen) m.valid = false;
  fullAt[0] = fullAt[1] = 0;
  bool fresh = false;      // the soft reset took place
  const bool ok = powerOn(&fresh);
  // If it did not, a chain may still run. Its memory is let go of after this (settle, or when its client goes), and no address space has a
  // slot by then, so nobody would unmap it for the GPU: they are taken from the GPU now, and that chain faults
  for (unsigned n = 0; n < kAs; n++) if (owner[n]) { if (!fresh) unbind(n); owner[n]->slot = -1; owner[n]->faulty = false; owner[n] = nullptr; }
  faultyMask = 0;
  __atomic_store_n(&pendGpu, 0, __ATOMIC_RELEASE); __atomic_store_n(&pendMmu, 0, __ATOMIC_RELEASE); __atomic_store_n(&pendJob, 0, __ATOMIC_RELEASE);
  resets++;
  if (failure) faults.close(resets, why, ok);
  note("GPU reset (%s) %s; resets so far %llu", why, ok ? "done" : "FAILED", resets);
}

// ---------------------------------------------------------------------------------------------------------------- failures

// The address space n is off already: nothing here delays that. The buffers are searched only when the address is handed out
void T30Mali::mmuFault(unsigned n, uint32_t status, uint64_t address, bool bus)
{
  T30MaliFaultLook &m = mmuSeen[n];
  const uint32_t before = m.valid && owner[n] && m.vm == owner[n]->id ? m.count : 0;
  m = {};
  m.valid = true; m.count = before + 1; m.bus = bus; m.status = status; m.address = address; m.at = nowNs();
  m.outside = address < kVaStart || address >= kVaEnd;
  m.ringKept = unmaps.ring; m.unmaps = unmaps.kept(); m.since = unmaps.oldest();
  T30MaliVm *vm = owner[n];
  if (!vm) return;
  m.vm = vm->id;
  const uint64_t on[4] = {running[0], next[0], running[1], next[1]};      // a chain still in NEXT has begun: the others were taken back
  for (unsigned i = 0; i < 4; i++) if (on[i] && ring[on[i] % kRing].vm == vm) m.chain[i] = on[i];
  if (const T30MaliUnmap *u = unmaps.find(vm->id, address)) { m.unmapped = true; m.was = *u; }
  for (unsigned i = 0; i < vm->count && !m.live; i++)
    if (address >= vm->ranges[i].start && address < vm->ranges[i].end) { m.live = true; m.liveStart = vm->ranges[i].start; m.liveBytes = vm->ranges[i].end - m.liveStart; }
  if (!m.live) return;
  // Its buffer: in the table of a connection with chains here, or, freed by its handle, only kept for chains
  const T30MaliBo *bo = nullptr;
  for (const T30MaliBo *b = limbo; b && !bo; b = b->nextLimbo) if (b->vm == vm && b->va == m.liveStart) bo = b;
  for (T30MaliBo *b = vm->heaps; b && !bo; b = b->nextHeap) if (b->va == m.liveStart) bo = b;
  const T30MaliContext *looked = nullptr;
  for (uint64_t f = firstOpen; f < nextFence && !bo; f++) {
    const Job &j = ring[f % kRing];
    if (j.fence != f || j.vm != vm) continue;
    if (j.ctx && j.ctx != looked) {
      looked = j.ctx;
      for (unsigned i = 0; i < looked->count && !bo; i++) if (looked->table[i].bo && looked->table[i].bo->va == m.liveStart) bo = looked->table[i].bo;
    }
    for (unsigned i = 0; i < j.boCount && !bo; i++) if (j.bos[i]->va == m.liveStart) bo = j.bos[i];
  }
  if (!bo) return;
  const uint64_t off = address - bo->va;
  m.liveBytes = bo->bytes; m.liveFreed = bo->freedAt; m.liveKind = bo->kind(); m.pastEnd = off >= bo->bytes;
  m.noMemory = bo->chunks && !m.pastEnd && !bo->chunks[off / kChunk];
}

// The chain on slot 0 has met a fault in its tile lists, its address space is off. Some 2,000 words are read, once for each such fault
void T30Mali::listsLook(const T30MaliVm *vm, const T30ListLook &l, uint64_t fault)
{
  T30MaliListsSeen &t = faults.newLists();
  t.fence = running[0]; t.look = l;
  for (unsigned s = 0; s < 2; s++) { t.head[s] = regs.read(js(s, 0x00)); t.next[s] = regs.read(js(s, 0x40)); t.status[s] = regs.read(js(s, 0x24)); }
  t.raw = regs.read(JOB_INT_RAWSTAT); t.state = regs.read(JOB_INT_JS_STATE);
  t.flushNow = regs.read(GPU_LATEST_FLUSH_ID); t.flushJob = ring[running[0] % kRing].flushId; t.odd = oddLogged;
  for (unsigned s = 0; s < 2; s++) for (unsigned i = 0; i < T30MaliListsSeen::kPast; i++) t.past[s][i] = past[s][i];
  for (unsigned i = 0; i < T30MaliListsSeen::kWords; i++) if (!vm->word((l.header & ~127ull) + i * 4, &t.block[i])) t.block[i] = 0;
  const unsigned all = IOMin(l.headerBytes / 8, 4096u);
  t.value = T30ListLook::valueOf(fault, l.list);
  t.tailAt = all > T30MaliListsSeen::kTail ? all - T30MaliListsSeen::kTail : 0;
  for (; t.headers < all; t.headers++) {
    uint32_t a = 0, b = 0;
    if (!vm->word(l.list + t.headers * 8, &a) || !vm->word(l.list + t.headers * 8 + 4, &b)) break;
    if ((a | b) && !t.set++) t.firstSet = t.headers;
    if (t.value && ((a & 0xfc000000) == t.value || (b & 0xfc000000) == t.value) && !t.holders++) { t.holder = t.headers; t.held[0] = a; t.held[1] = b; }
    if (t.headers >= t.tailAt) { t.tail[t.headers - t.tailAt][0] = a; t.tail[t.headers - t.tailAt][1] = b; }
  }
}

// From finish(): j was on the GPU and has not ended well
void T30Mali::failure(const Job &j, unsigned slot, uint64_t now)
{
  const bool inReset = resetWhy, own = !inReset || j.fence == hung;
  if (inReset) faults.taken(j.pid);
  if (!own && !resetBlames) return;      // counted with the one that brought the reset
  T30MaliFault &f = *faults.add(now);
  f.why = j.fence == hung ? "timeout" : inReset ? resetWhy : jobSeen[slot].valid && jobSeen[slot].status < 0x40 ? "job stopped" : "job fault";
  f.flags = uint8_t((own ? T30FaultOwn : 0) | (inReset ? T30FaultInReset : 0) | (j.marks & T30ChainFromNext ? T30FaultFromNext : 0) | (j.urgent ? T30FaultUrgent : 0));
  f.fence = j.fence; f.jc = j.jc; f.submitted = j.submitted; f.heap = uint32_t(j.heap); f.slot = uint8_t(slot); f.pid = j.pid;
  f.ranNs = j.ended > j.started ? j.ended - j.started : 0;
  T30MaliFaultLog::name(f.name, j.vm->who[0] ? j.vm->who : j.pid ? "?" : "T30Mali");
  f.job = jobSeen[slot];
  // Its address space may be on again by now for a chain of the other slot (acquire), and that one has nothing to do with the fault. j.started
  // cannot tell them apart: that of a chain from NEXT is set when the end of the one before it is seen, perhaps after the fault
  if (j.vm->slot >= 0)
    if (const T30MaliFaultLook &m = mmuSeen[j.vm->slot]; m.valid && m.vm == j.vm->id && m.about(j.fence)) f.mmu = m;
}

// ---------------------------------------------------------------------------------------------------------------- counters

static T30Mali *gPerfDevice;      // set in start, before the switches are there

int T30Mali::perfSet(bool on)      // under the gate
{
  if (on == perf.on) return 0;
  if (!on) { perfStop(nullptr); schedule(); return 0; }
  if (!perf.log.ring) perf.log.ring = static_cast<T30MaliPerfRecord *>(IOMallocZero(kT30PerfRecords * sizeof(T30MaliPerfRecord)));
  if (!perf.log.ring) return ENOMEM;
  if (!perf.log.layout(params.mem_features, params.shader_present)) { note("counters: %u blocks, more than a record holds", perf.log.head.blocks); return ENOTSUP; }
  if (!perf.map) {
    if (!perf.ctx) perf.ctx = T30MaliContext::create(this);
    if (!perf.ctx) return ENOMEM;
    if (!perf.dump.handle && perf.ctx->boCreate(4096, T30MaliBoNoExec, &perf.dump) != kIOReturnSuccess) { perf.dump = {}; return ENOMEM; }
    perf.map = perf.ctx->lookup(perf.dump.handle)->mem->createMappingInTask(kernel_task, 0, kIOMapAnywhere);
    if (!perf.map) return ENOMEM;
  }
  perf.armed = false;
  perf.on = true;
  perf.ctx->vm->active++;      // its address space keeps its slot while the counters are on
  note("counters on: chains run one at a time; %u blocks (%u L2, %u cores with holes)", perf.log.head.blocks, perf.log.head.l2Blocks, perf.log.head.coreBlocks);
  return 0;
}

void T30Mali::perfStop(const char *why)
{
  if (!perf.on) return;
  PerfUnit::off(regs);
  perf.on = perf.armed = false;
  perf.ctx->vm->active--;
  note("counters off after %llu chains, %llu failures%s%s", perf.log.head.total, perf.log.head.failures, why ? ": " : "", why ? why : "");
}

void T30Mali::perfBefore(Job &j)      // the GPU idle, j about to start
{
  T30MaliVm *vm = perf.ctx->vm;
  if (vm->faults) return perfStop("MMU fault in the counters' address space");
  if (!perf.armed || vm->slot < 0) {
    if (!acquire(vm)) return perfStop("no address space");
    PerfUnit::arm(regs, perf.dump.gpu_va, unsigned(vm->slot));
    perf.armed = true;
  }
  PerfUnit::clear(regs);
  j.counted = true;
  j.startCycles = counter(GPU_CYCLE_COUNT_LO);
}

void T30Mali::perfAfter(Job &j, bool ok)      // j done, nothing else on the GPU
{
  j.counted = false;
  if (!perf.on || !perf.armed || j.state != Running) return;
  const uint64_t cycles = counter(GPU_CYCLE_COUNT_LO);
  uint64_t now; absolutetime_to_nanoseconds(mach_absolute_time(), &now);
  perf.log.mark(perfDump());
  __asm__ volatile("dsb sy" ::: "memory");
  if (!PerfUnit::sample(regs, perf.dump.gpu_va)) {
    perf.log.head.failures++;
    return perfStop("a dump did not complete");
  }
  __asm__ volatile("dsb sy" ::: "memory");
  T30MaliPerfRecord *r = perf.log.next();
  r->fence = j.fence; r->jc = j.jc; r->startNs = j.started; r->endNs = now; r->startCycles = j.startCycles; r->endCycles = cycles;
  r->pid = j.ctx ? j.ctx->pid : -1; r->slot = j.slot; r->ok = ok;
  perf.log.take(r, perfDump());
}

static int perfSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  T30Mali *d = gPerfDevice;
  int v = d && d->perf.on;
  int error = sysctl_handle_int(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  if (v < 0 || v > 1) return EINVAL;
  if (!d) return ENXIO;
  d->gated([&]() -> IOReturn { error = d->perfSet(v != 0); return kIOReturnSuccess; });
  return error;
}
// Without the gate: the ring is never freed, and copying out may wait for the caller's pages. While the counters run, the records
// being written at that moment can come out torn.
static int perfRead(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
  T30Mali *d = gPerfDevice;
  if (!d || !d->perf.log.ring) return ENOENT;
  return d->perf.log.read([&](const void *p, size_t n) -> int { return SYSCTL_OUT(req, p, n); });
}

static int tuneSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  T30Mali *d = gPerfDevice;
  if (!d) return ENXIO;
  char text[160];
  d->gated([&]() -> IOReturn { d->tune.print(text); return kIOReturnSuccess; });
  int error = sysctl_handle_string(oidp, text, sizeof(text), req);
  if (error || !req->newptr) return error;
  bool good = false;
  d->gated([&]() -> IOReturn { good = d->tune.parse(text); if (good) d->schedule(); return kIOReturnSuccess; });
  return good ? 0 : EINVAL;
}

// 0 or 1. The other way begins once the chains on the GPU are through (place)
static int queueSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  T30Mali *d = gPerfDevice;
  int v = d ? int(d->queueWant) : 0;
  const int error = sysctl_handle_int(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  if (v < 0 || v > 1) return EINVAL;
  if (!d) return ENXIO;
  d->gated([&]() -> IOReturn { d->queueWant = uint32_t(v); d->schedule(); return kIOReturnSuccess; });
  return 0;
}
// 0, 1 or 2, for the chains handed over from now on; those submitted before the switch begin with a full flush
static int flushSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  T30Mali *d = gPerfDevice;
  int v = d ? int(d->flushWay) : 0;
  const int error = sysctl_handle_int(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  if (v < 0 || v > 2) return EINVAL;
  if (!d) return ENXIO;
  d->gated([&]() -> IOReturn {
    if (d->flushWay == uint32_t(v)) return kIOReturnSuccess;
    for (unsigned i = 0; i < kRing; i++) d->ring[i].tagged = false;
    d->flushWay = uint32_t(v); d->flushSince = d->nextFence - 1;
    d->fullAt[0] = d->fullAt[1] = 0;
    d->note("cache flushes: way %d%s", v, v == 2 ? " (a trial: chains may find old data)" : "");
    return kIOReturnSuccess;
  });
  return 0;
}
static int queueCounts(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  T30Mali *d = gPerfDevice;
  if (!d) return ENXIO;
  char text[640];
  d->gated([&]() -> IOReturn {
    int n = snprintf(text, sizeof(text), "queue %u flush %u, %llu ms: ", d->queueOn, d->flushWay, (nowNs() - gCountsStart) / 1000000);
    countsText(text + n, sizeof(text) - unsigned(n), gCounts);
    n = int(strlen(text));
    uint64_t kept = 0, bytes = 0;
    for (const T30MaliBo *b = d->limbo; b; b = b->nextLimbo) { kept++; bytes += b->bytes; }
    snprintf(text + n, sizeof(text) - unsigned(n), "; %llu of slot 1 began in a tiler heap that an earlier fragment chain still needed; freed buffers kept for chains: "
             "%llu now (%llu KiB), %llu since the start, %llu let go early", gCounts[1].sameHeap, kept, bytes >> 10, d->limboTotal, d->limboEarly);
    return kIOReturnSuccess;
  });
  const int error = sysctl_handle_string(oidp, text, sizeof(text), req);
  if (error || !req->newptr) return error;
  d->gated([&]() -> IOReturn { gCounts[0] = gCounts[1] = T30MaliSlotCounts{}; gCountsStart = nowNs(); return kIOReturnSuccess; });
  return 0;
}
static int chainsSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  T30Mali *d = gPerfDevice;
  int v = d && d->chains.on;
  int error = sysctl_handle_int(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  if (v < 0 || v > 1) return EINVAL;
  if (!d) return ENXIO;
  d->gated([&]() -> IOReturn {
    T30MaliChainLog &l = d->chains;
    if (v && !l.ring) l.ring = static_cast<T30MaliChainRecord *>(IOMallocZero(kT30ChainRecords * sizeof(T30MaliChainRecord)));
    if (v && !l.ring) { error = ENOMEM; return kIOReturnSuccess; }
    if (v && !l.on) l.total = 0;
    l.on = v != 0;
    return kIOReturnSuccess;
  });
  return error;
}
static int chainsRead(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
  T30Mali *d = gPerfDevice;
  if (kauth_cred_getuid(kauth_cred_get())) return EPERM;      // what every process sends, and 128 KB copied under the gate
  if (!d || !d->chains.ring) return ENOENT;
  void *copy = IOMalloc(T30MaliChainLog::kBytes);      // copying out may wait for the caller's pages: not under the gate
  if (!copy) return ENOMEM;
  uint64_t bytes = 0;
  d->gated([&]() -> IOReturn { bytes = d->chains.copy(copy, d->queueOn, d->flushWay, nowNs()); return kIOReturnSuccess; });
  const int error = SYSCTL_OUT(req, copy, bytes);
  IOFree(copy, T30MaliChainLog::kBytes);
  return error;
}

static int faultsRead(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
  T30Mali *d = gPerfDevice;
  if (kauth_cred_getuid(kauth_cred_get()) != 0) return EPERM;
  if (!d) return ENXIO;
  // copied under the gate (4 KB), made into text and copied out without it
  T30MaliFaultLog *copy = static_cast<T30MaliFaultLog *>(IOMallocZero(sizeof(T30MaliFaultLog)));
  char *text = static_cast<char *>(IOMallocZero(T30MaliFaultLog::kText));
  int error = ENOMEM;
  if (copy && text) {
    uint64_t total = 0, kept = 0, oldest = 0;
    d->gated([&]() -> IOReturn { *copy = d->faults; total = d->unmaps.total; kept = d->unmaps.kept(); oldest = d->unmaps.oldest(); return kIOReturnSuccess; });
    const unsigned bytes = copy->print(text, T30MaliFaultLog::kText, nowNs(), total, kept, oldest);
    error = SYSCTL_OUT(req, text, bytes);
  }
  if (copy) IOFree(copy, sizeof(T30MaliFaultLog));
  if (text) IOFree(text, T30MaliFaultLog::kText);
  return error;
}

static IOLock *gPeekLock;
static int peekSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  static Area page; static uint64_t at;      // two callers at once: the lock keeps address and page together
  if (!gPerfDevice || !gPeekLock) return ENXIO;
  IOLockLock(gPeekLock);
  uint64_t v = at && page.map ? page.read(uint32_t(at & 0xfff)) : 0;
  int error = sysctl_handle_quad(oidp, &v, 0, req);
  if (!error && req->newptr) {
    if (!T30Peek::allowed(v)) error = EPERM;
    else {
      if (!page.map || (at & ~0xfffull) != (v & ~0xfffull)) { at = 0; OSSafeReleaseNULL(page.map); page.open(v & ~0xfffull, 0x1000); }
      if (page.map) at = v; else error = ENOMEM;
    }
  }
  IOLockUnlock(gPeekLock);
  return error;
}

void T30Mali::contextClosed(T30MaliContext *ctx)
{
  for (unsigned i = 0; i < kRing; i++) if (ring[i].ctx == ctx) ring[i].ctx = nullptr;
}

// ---------------------------------------------------------------------------------------------------------------- contexts

T30MaliContext *T30MaliContext::create(T30Mali *dev)
{
  T30MaliContext *c = new T30MaliContext;
  if (!c || !c->init()) { OSSafeReleaseNULL(c); return nullptr; }
  c->dev = dev;
  c->vm = T30MaliVm::create(dev);
  if (!c->vm) { c->release(); return nullptr; }
  return c;
}

void T30MaliContext::close()
{
  for (unsigned i = 0; i < count; i++) if (T30MaliBo *bo = table[i].bo) { table[i].bo = nullptr; dev->letGo(bo, true); }      // its chains still run
  if (dev) dev->contextClosed(this);
  OSSafeReleaseNULL(vm);
}

void T30MaliContext::free()
{
  close();
  if (table) IOFree(table, cap * sizeof(Entry));
  OSObject::free();
}

T30MaliBo *T30MaliContext::lookup(uint64_t handle)
{
  const uint64_t index = (handle & 0xfffff) - 1;
  if (!(handle & 0xfffff) || handle >> 32 || index >= count) return nullptr;
  const Entry &e = table[index];
  return e.bo && e.gen == (handle >> 20 & 0xfff) ? e.bo : nullptr;
}

IOReturn T30MaliContext::freeSlot(unsigned *out)
{
  unsigned index = 0;
  while (index < count && table[index].bo) index++;
  if (index >= 0xfffff) return kIOReturnNoResources;
  if (index == cap) {
    const unsigned n = cap ? cap * 2 : 256;
    Entry *t = static_cast<Entry *>(IOMallocZero(n * sizeof(Entry)));
    if (!t) return kIOReturnNoMemory;
    if (table) { memcpy(t, table, cap * sizeof(Entry)); IOFree(table, cap * sizeof(Entry)); }
    table = t; cap = n;
  }
  *out = index;
  return kIOReturnSuccess;
}

void T30MaliContext::publish(unsigned index, T30MaliBo *bo, T30MaliAbiBoCreateReply *reply)
{
  if (index == count) count++;
  table[index].bo = bo;
  table[index].gen = (table[index].gen + 1) & 0xfff;
  if (!table[index].gen) table[index].gen = 1;
  reply->handle = uint64_t(table[index].gen) << 20 | (index + 1);
  reply->gpu_va = bo->va;
  reply->bytes = bo->bytes;
}

// mem is prepared; on success the BO owns it and the spans, on failure the caller still does
IOReturn T30MaliContext::boImport(uint64_t bytes, IOMemoryDescriptor *mem, Span *spans, unsigned spanCount, T30MaliAbiBoCreateReply *reply)
{
  if (!vm) return kIOReturnBadArgument;
  unsigned index = 0;
  const IOReturn rc = freeSlot(&index);
  if (rc != kIOReturnSuccess) return rc;
  T30MaliBo *bo = T30MaliBo::make();
  if (!bo) return kIOReturnNoMemory;
  bo->vm = vm; vm->retain(); bo->pid = pid;
  bo->bytes = bytes; bo->flags = T30MaliBoNoExec;
  // whole 16 KiB of GPU addresses, as every BO; only the pages themselves are mapped
  if (!dev->reserve(vm, (bytes + kBoAlign - 1) & ~(kBoAlign - 1), false, &bo->va)) { bo->va = 0; bo->release(); return kIOReturnNoSpace; }
  bo->mapped = true;
  if (!vm->map(bo->va, mem, bytes, false)) { bo->release(); return kIOReturnNoMemory; }
  bo->mem = mem; bo->spans = spans; bo->spanCount = spanCount;
  gImports++; gImportBytes += bytes;
  publish(index, bo, reply);
  return kIOReturnSuccess;
}

IOReturn T30MaliContext::boCreate(uint64_t bytes, uint32_t flags, T30MaliAbiBoCreateReply *reply, IOBufferMemoryDescriptor *mem)
{
  if (!bytes || bytes > kMaxBo || (flags & ~uint32_t(T30MaliBoNoExec | T30MaliBoHeap)) || !vm) return kIOReturnBadArgument;
  bytes = (bytes + kBoAlign - 1) & ~(kBoAlign - 1);
  const bool heap = (flags & T30MaliBoHeap) && (flags & T30MaliBoNoExec);      // panfrost refuses executable heaps; here: backed in full
  unsigned index = 0;
  const IOReturn slot = freeSlot(&index);
  if (slot != kIOReturnSuccess) return slot;
  T30MaliBo *bo = T30MaliBo::make();
  if (!bo) return kIOReturnNoMemory;
  bo->vm = vm; vm->retain(); bo->pid = pid;
  bo->bytes = bytes; bo->flags = flags;
  if (heap) {
    bo->chunkCount = unsigned((bytes + kChunk - 1) / kChunk);
    bo->chunks = static_cast<IOBufferMemoryDescriptor **>(IOMallocZero(bo->chunkCount * sizeof(bo->chunks[0])));
    if (!bo->chunks) { bo->chunkCount = 0; bo->release(); return kIOReturnNoMemory; }
    bo->nextHeap = vm->heaps; vm->heaps = bo;
  } else if (mem) {
    if (mem->getLength() != bytes) { bo->release(); return kIOReturnBadArgument; }
    mem->retain(); bo->mem = mem;
    const IOReturn rc = mem->prepare();      // the BO's own; the caller completes its one
    if (rc != kIOReturnSuccess) { OSSafeReleaseNULL(bo->mem); bo->release(); return rc; }
  } else {
    IOBufferMemoryDescriptor *made = nullptr;
    const IOReturn rc = T30MaliBo::backing(bytes, &made);
    if (rc != kIOReturnSuccess) { bo->release(); return rc; }
    bo->mem = made;
  }
  const bool exec = !(flags & T30MaliBoNoExec);
  if (!dev->reserve(vm, bytes, exec, &bo->va)) { bo->va = 0; bo->release(); return kIOReturnNoSpace; }
  bo->mapped = true;
  if (!heap && !vm->map(bo->va, bo->mem, bytes, exec)) { bo->release(); return kIOReturnNoMemory; }
  publish(index, bo, reply);
  return kIOReturnSuccess;
}

IOReturn T30MaliContext::boFree(uint64_t handle)
{
  T30MaliBo *bo = lookup(handle);
  if (!bo) return kIOReturnBadArgument;
  table[(handle & 0xfffff) - 1].bo = nullptr;
  dev->letGo(bo);
  return kIOReturnSuccess;
}

IOReturn T30MaliContext::submit(const T30MaliAbiSubmit *s, const uint64_t *handles, uint64_t *fence, bool urgent)
{
  if (!vm || s->reserved || (s->requirements & ~uint32_t(T30MaliSubmitFragment | T30MaliSubmitPassFailed)) || s->bo_count > T30MaliMaxSubmitBos ||
      s->wait_count > T30MaliMaxWaitFences || !s->jc || (s->jc & 63))
    return kIOReturnBadArgument;
  for (unsigned w = 0; w < s->wait_count; w++) if (dev->fenceState(s->wait_fences[w]) < 0) return kIOReturnBadArgument;
  const uint64_t f = dev->nextFence;
  T30Mali::Job &j = dev->ring[f % kRing];
  if (j.fence && (j.state == T30Mali::Queued || j.state == T30Mali::Running)) return kIOReturnBusy;      // 256 chains in flight
  T30MaliBo **bos = nullptr;
  if (s->bo_count) {
    bos = static_cast<T30MaliBo **>(IOMalloc(s->bo_count * sizeof(T30MaliBo *)));
    if (!bos) return kIOReturnNoMemory;
    for (unsigned i = 0; i < s->bo_count; i++) {
      bos[i] = lookup(handles[i]);
      if (!bos[i]) { IOFree(bos, s->bo_count * sizeof(T30MaliBo *)); return kIOReturnBadArgument; }
    }
    for (unsigned i = 0; i < s->bo_count; i++) { bos[i]->retain(); bos[i]->lastFence = f; }
  }
  j = {};
  for (unsigned i = 0; i < s->bo_count && !j.heap; i++) if (bos[i]->chunks) j.heap = uint64_t(vm->id) << 32 | bos[i]->va;
  if (dev->flushWay) {
    __asm__ volatile("dsb sy" ::: "memory");      // the CPU's writes are in memory before a flush can count as one that came after them
    j.tagged = dev->retiredFence() >= dev->flushSince;      // the chains before the switch flushed otherwise at their ends
    if (dev->flushWay == 1) j.flushId = dev->regs.read(GPU_LATEST_FLUSH_ID);
  }
  j.fence = f; j.jc = s->jc; j.slot = (s->requirements & T30MaliSubmitFragment) ? 0 : 1; j.state = T30Mali::Queued;
  absolutetime_to_nanoseconds(mach_absolute_time(), &j.submitted);
  j.ctx = this; j.vm = vm; vm->retain(); vm->lastFence = f; j.bos = bos; j.boCount = s->bo_count; j.urgent = urgent;
  j.pid = pid; j.picture = uint32_t(gHold.ended); j.readySlot = 255;
  for (unsigned w = 0; w < s->wait_count; w++)
    if (!(s->requirements & T30MaliSubmitPassFailed) || dev->fenceState(s->wait_fences[w]) != T30Mali::Failed) j.waits[j.waitCount++] = s->wait_fences[w];
  dev->nextFence++;
  *fence = f;
  gHold.submitted(pid, f);
  dev->schedule();
  return kIOReturnSuccess;
}

uint64_t T30Mali::retiredFence() { return firstOpen - 1; }

// The display's GPU fence protocol (NativeGopDisplay: gpuFence, gpuRetired, waitGpuFence; the names are upstream's Sm8750Gpu's):
// WindowServer swaps a frame when its command buffer is scheduled, not when the GPU finished it, so the display asks for the newest
// fence handed out at the swap and copies the frame only once that fence retired. Without this the panel showed frames the GPU was
// still drawing (metal11: the password box in pieces, flashing). Fences are the low 32 bits of ours (compared with wrap-around).
//   native-adreno-fences   p1 uint32_t *newest handed out, p2 uint32_t *newest with all before it retired
//   sm8750-gpu-fence-wait  p1 fence, p2 deadline (mach absolute, 0: none), p3 int32_t *status: kIOReturnSuccess when it and all
//                          before it are done, kIOReturnNotResponding if it failed, kIOReturnTimeout at the deadline (and after
//                          30 s with none: the job timeout is shorter, so a fence never waits that long), kIOReturnNotReady if unknown.
//   native-adreno-display-hold  p1 null: p2 DisplayHoldSnapshot * of the holds open now; p1 1: wait until every hold up to the watermark
//                          p2 has ended, at most p3 ms, p4 DisplayHoldWaitResult * (T30MaliHold.h)
// The display's deadline call is not offered.
IOReturn T30Mali::callPlatformFunction(const OSSymbol *name, bool waitForFunction, void *p1, void *p2, void *p3, void *p4)
{
  if (name && name->isEqualTo("native-adreno-fences") && gate && ring) {
    uint32_t *newest = static_cast<uint32_t *>(p1), *retired = static_cast<uint32_t *>(p2);
    return gated([&]() -> IOReturn {
      if (newest) *newest = uint32_t(nextFence - 1);
      if (retired) *retired = uint32_t(retiredFence());
      return kIOReturnSuccess;
    });
  }
  if (name && name->isEqualTo("sm8750-gpu-fence-wait") && gate && ring) {
    const uint32_t want = uint32_t(uintptr_t(p1));
    const uint64_t deadline = uint64_t(uintptr_t(p2));
    int32_t *status = static_cast<int32_t *>(p3);
    uint64_t cap = 0;
    nanoseconds_to_deadline(30000000000ull, &cap);
    const uint64_t until = deadline ? IOMin(deadline, cap) : cap;
    const IOReturn st = gated([&]() -> IOReturn {
      // the 64-bit fence nearest below the newest handed out with these low 32 bits
      const uint64_t newest = nextFence - 1;
      const uint64_t fence = newest - uint32_t(uint32_t(newest) - want);
      if (!fence || fence > newest) return kIOReturnNotReady;
      for (;;) {
        if (retiredFence() >= fence) return fenceState(fence) == Failed ? kIOReturnNotResponding : kIOReturnSuccess;
        uint64_t now = mach_absolute_time();
        if (now >= until) return kIOReturnTimeout;
        uint64_t step = 0;
        nanoseconds_to_absolutetime(50000000ull, &step);      // also look again every 50 ms
        AbsoluteTime at; at = IOMin(until, now + step);
        retireWaiters++;      // for this fence and all before it
        if (fence < retireAt) retireAt = fence;
        const int slept = gate->commandSleep(&retireWaiters, at, THREAD_UNINT);
        retireWaiters--;
        if (slept == THREAD_INTERRUPTED) return kIOReturnAborted;
      }
    });
    if (status) *status = st;
    return kIOReturnSuccess;
  }
  if (name && name->isEqualTo("native-adreno-display-hold") && gate && ring) {
    if (!p1) {
      if (!p2) return kIOReturnBadArgument;
      return gated([&]() -> IOReturn { *static_cast<DisplayHoldSnapshot *>(p2) = gHold.holds.snapshot(); return kIOReturnSuccess; });
    }
    const uint64_t watermark = uint64_t(uintptr_t(p2));
    if (!p4 || !watermark) return kIOReturnBadArgument;
    uint64_t until = 0;
    nanoseconds_to_deadline(uint64_t(uint32_t(uintptr_t(p3))) * 1000000ull, &until);
    return gated([&]() -> IOReturn {
      const bool ok = gHold.wait(watermark, [&] {
        AbsoluteTime at; at = until;
        return gate->commandSleep(&gHold, at, THREAD_UNINT) != THREAD_TIMED_OUT;
      }, [] { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns; }, static_cast<DisplayHoldWaitResult *>(p4));
      return ok ? kIOReturnSuccess : kIOReturnTimeout;
    });
  }
  if (name && name->isEqualTo(kT30MaliTurnFunction) && gate && ring) return turn(static_cast<T30MaliTurnRequest *>(p1));
  return IOService::callPlatformFunction(name, waitForFunction, p1, p2, p3, p4);
}

// ------------------------------------------------------------------------------------------------------- the display's turn
// The CPU needs 19 ms to turn a frame by 90 degrees onto the panel's memory, the GPU 5. One compute job (T30MaliTurn.h) from a context
// of the driver's own: the shader, a ring of job records, the frames' memory as imports and the panel's.
struct T30Mali::Turner {
  static constexpr unsigned kSources = 6, kPanels = 3 /* two and the self-test's */, kRecords = 8, kMaxFailures = 3;
  T30MaliContext *ctx;
  T30MaliAbiBoCreateReply code, jobs;
  IOMemoryMap *jobMap;
  struct Source { IOMemoryDescriptor *memory; uint64_t handle, va, used; } source[kSources];      // memory: compared only, the BO holds it
  struct Panel { uint64_t pa, bytes, handle, va; } panel[kPanels];
  uint64_t clock;
  unsigned next, failures;
  bool dead, ready;
};

bool T30Mali::turnReady()      // under turnLock
{
  if (!turner) turner = static_cast<Turner *>(IOMallocZero(sizeof(Turner)));
  if (!turner || turner->dead) return false;
  if (turner->ready) return true;
  Turner &t = *turner;
  t.dead = true;      // one attempt
  IOMemoryMap *codeMap = nullptr;
  const IOReturn rc = gated([&]() -> IOReturn {
    t.ctx = T30MaliContext::create(this);
    if (!t.ctx) return kIOReturnNoMemory;
    IOReturn r = t.ctx->boCreate(4096, 0, &t.code);
    if (r == kIOReturnSuccess) r = t.ctx->boCreate(4096, T30MaliBoNoExec, &t.jobs);
    if (r != kIOReturnSuccess) return r;
    codeMap = t.ctx->lookup(t.code.handle)->mem->createMappingInTask(kernel_task, 0, kIOMapAnywhere);
    t.jobMap = t.ctx->lookup(t.jobs.handle)->mem->createMappingInTask(kernel_task, 0, kIOMapAnywhere);
    return codeMap && t.jobMap ? kIOReturnSuccess : kIOReturnNoMemory;
  });
  if (rc == kIOReturnSuccess) {
    volatile uint32_t *w = reinterpret_cast<volatile uint32_t *>(codeMap->getVirtualAddress());
    for (unsigned i = 0; i < sizeof(t30turn::kShader) / 4; i++) w[i] = t30turn::kShader[i];
    __asm__ volatile("dsb sy" ::: "memory");
    t.dead = false; t.ready = true;
  }
  OSSafeReleaseNULL(codeMap);
  note("turn: %s (rc %#x)", t.ready ? "ready, the GPU can turn the display's frames" : "NOT available", rc);
  return t.ready;
}

// mem as a BO of the turn's context, which holds a reference and a prepare() of its own
IOReturn T30Mali::turnImport(IOMemoryDescriptor *mem, uint64_t bytes, T30MaliAbiBoCreateReply *reply)
{
  mem->retain();
  IOReturn rc = mem->prepare();
  if (rc != kIOReturnSuccess) { mem->release(); return rc; }
  Span *spans = nullptr;
  unsigned n = 0;
  rc = T30MaliBo::runs(mem, bytes, &spans, &n);
  if (rc == kIOReturnSuccess) rc = gated([&]() -> IOReturn { return turner->ctx->boImport(bytes, mem, spans, n, reply); });
  if (rc != kIOReturnSuccess) { if (spans) IOFree(spans, n * sizeof(Span)); mem->complete(); mem->release(); }
  else note("turn: %llu bytes in %u physical runs from %#llx imported at %#llx", bytes, n, uint64_t(mem->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone)), reply->gpu_va);
  return rc;
}

IOReturn T30Mali::turn(T30MaliTurnRequest *q)
{
  if (!q || q->size != sizeof(*q) || !q->memory || !turnLock) return kIOReturnBadArgument;
  const uint64_t length = q->memory->getLength(), panelBytes = uint64_t(q->panelRowBytes) * q->width;
  if (!length || (length & 4095) || length > kMaxBo || q->offset >= length || uint64_t(q->rowBytes) * q->height > length - q->offset ||
      !panelBytes || (panelBytes & 4095) || (q->panel & 4095) || panelBytes > kMaxBo)
    return kIOReturnUnsupported;
  IOLockLock(turnLock);
  if (!turnReady()) { IOLockUnlock(turnLock); return kIOReturnNotReady; }
  Turner &t = *turner;
  IOReturn rc = kIOReturnSuccess;
  Turner::Source *src = nullptr, *oldest = &t.source[0];
  for (Turner::Source &s : t.source) {
    if (s.handle && s.memory == q->memory) { src = &s; break; }
    if (s.used < oldest->used) oldest = &s;
  }
  if (!src) {
    src = oldest;
    if (src->handle) gated([&]() -> IOReturn { return t.ctx->boFree(src->handle); });
    *src = {};
    T30MaliAbiBoCreateReply r = {};
    rc = turnImport(q->memory, length, &r);
    if (rc == kIOReturnSuccess) *src = {q->memory, r.handle, r.gpu_va, 0};
  }
  Turner::Panel *panel = nullptr;
  for (Turner::Panel &p : t.panel) if (p.handle && p.pa == q->panel && p.bytes == panelBytes) panel = &p;
  for (Turner::Panel &p : t.panel) {
    if (panel || rc != kIOReturnSuccess || p.handle) continue;
    IODeviceMemory *m = IODeviceMemory::withRange(q->panel, panelBytes);
    T30MaliAbiBoCreateReply r = {};
    rc = m ? turnImport(m, panelBytes, &r) : kIOReturnNoMemory;
    OSSafeReleaseNULL(m);
    if (rc == kIOReturnSuccess) { p = {q->panel, panelBytes, r.handle, r.gpu_va}; panel = &p; }
  }
  if (rc == kIOReturnSuccess && !panel) rc = kIOReturnNoSpace;
  if (rc == kIOReturnSuccess) {
    src->used = ++t.clock;
    const t30turn::Params p = {src->va + q->offset, panel->va, q->rowBytes, q->panelRowBytes, q->width, q->height};
    if (!t30turn::fits(p)) { IOLockUnlock(turnLock); return kIOReturnUnsupported; }
    const uint64_t at = uint64_t(t.next++ % Turner::kRecords) * t30turn::kRecordBytes;
    volatile uint32_t *record = reinterpret_cast<volatile uint32_t *>(t.jobMap->getVirtualAddress() + at);
    t30turn::build(record, t.jobs.gpu_va + at, t.code.gpu_va, p);
    __asm__ volatile("dsb sy" ::: "memory");
    const uint64_t handles[4] = {t.code.handle, t.jobs.handle, src->handle, panel->handle};
    T30MaliAbiSubmit s = {};
    s.jc = t.jobs.gpu_va + at; s.bo_count = 4;
    uint64_t fence = 0;
    int32_t result = 2;
    const uint64_t began = mach_absolute_time();
    // Busy: all kRing places hold chains that are not done (a heavy frame); one is free within a few ms
    for (unsigned ms = 0;; ms++) {
      rc = gated([&]() -> IOReturn { return t.ctx->submit(&s, handles, &fence, true); });
      if (rc != kIOReturnBusy || ms >= 200) break;
      IOSleep(1);
    }
    // no short limit: a job given up here would still write the panel later. The chain before it in its slot may take kTimeoutNs.
    if (rc == kIOReturnSuccess) rc = gated([&]() -> IOReturn { return t.ctx->waitFence(fence, 2 * kTimeoutNs + 5000000000ull, &result); });
    if (rc == kIOReturnSuccess && result) {
      note("turn: chain %llu failed (%d), job status %#x, fault address %#x%08x", fence, result, record[0], record[3], record[2]);
      rc = kIOReturnError;
    }
    absolutetime_to_nanoseconds(mach_absolute_time() - began, &q->ns);
  }
  if (rc == kIOReturnSuccess) t.failures = 0;
  else if (rc == kIOReturnBusy) note("turn: no free place for 200 ms, this frame is left to the CPU");      // the GPU is busy, not broken
  else if (++t.failures >= Turner::kMaxFailures) { t.dead = true; note("turn: %u failures in a row (last %#x), given up for this boot", t.failures, rc); }
  else note("turn: failed, rc %#x", rc);
  IOLockUnlock(turnLock);
  return rc;
}

IOReturn T30MaliContext::waitFence(uint64_t fence, uint64_t timeoutNs, int32_t *result)
{
  uint64_t deadline = 0;
  if (timeoutNs) nanoseconds_to_deadline(timeoutNs, &deadline);
  for (;;) {
    const int st = dev->fenceState(fence);
    if (st < 0) return kIOReturnBadArgument;
    if (st == T30Mali::Done) { *result = 0; return kIOReturnSuccess; }
    if (st == T30Mali::Failed) { *result = -1; return kIOReturnSuccess; }
    if (!timeoutNs) { *result = 1; return kIOReturnSuccess; }
    AbsoluteTime at; at = deadline;
    const IOReturn w = dev->gate->commandSleep(&dev->ring[fence % kRing], at, THREAD_ABORTSAFE);      // finish() is the only way out of Queued and Running
    if (w == THREAD_TIMED_OUT) {
      const int again = dev->fenceState(fence);
      *result = again == T30Mali::Done ? 0 : again == T30Mali::Failed ? -1 : 1;
      return kIOReturnSuccess;
    }
    if (w == THREAD_INTERRUPTED) return kIOReturnAborted;
  }
}

IOReturn T30MaliContext::waitBo(uint64_t handle, uint64_t timeoutNs, int32_t *result)
{
  T30MaliBo *bo = lookup(handle);
  if (!bo) return kIOReturnBadArgument;
  if (!bo->lastFence) { *result = 0; return kIOReturnSuccess; }
  const IOReturn rc = waitFence(bo->lastFence, timeoutNs, result);
  if (*result == -1) *result = 0;      // WAIT_BO says idle, not whether the chain worked
  return rc;
}

// ---------------------------------------------------------------------------------------------------------------- the service

void T30Mali::note(const char *format, ...)
{
  char line[300];
  va_list a; va_start(a, format); vsnprintf(line, sizeof(line), format, a); va_end(a);
  IOLog("T30Mali: %s\n", line);
}

bool T30Mali::start(IOService *provider)
{
  if (!IOService::start(provider)) return false;
  if (!armcpu_spi_attach) { note("the kernel has no armcpu_spi_attach: not started"); return false; }
  ring = static_cast<Job *>(IOMallocZero(kRing * sizeof(Job)));
  turnLock = IOLockAlloc();
  unmaps.ring = static_cast<T30MaliUnmap *>(IOMallocZero(kT30Unmaps * sizeof(T30MaliUnmap)));      // kept for good; the driver does without
  if (!ring) return false;
  if (!regs.open(kMali, 0x4000)) { note("cannot map the GPU: not started"); return false; }
  T30MaliAbiParams &p = params;
  p.abi_version = T30MaliAbiVersion;
  p.gpu_id = regs.read(0x0);
  p.l2_features = regs.read(0x4); p.core_features = regs.read(0x8); p.tiler_features = regs.read(0xc); p.mem_features = regs.read(0x10);
  p.mmu_features = regs.read(0x14); p.as_present = regs.read(0x18); p.js_present = regs.read(0x1c);
  p.max_threads = regs.read(0xa0); p.thread_max_workgroup_size = regs.read(0xa4); p.thread_max_barrier_size = regs.read(0xa8);
  p.thread_features = regs.read(0xac); p.afbc_features = regs.read(0x4c); p.coherency_features = regs.read(0x300); p.thread_tls_alloc = regs.read(0x310);
  for (unsigned i = 0; i < 4; i++) p.texture_features[i] = regs.read(0xb0 + 4 * i);
  for (unsigned i = 0; i < 16; i++) p.js_features[i] = regs.read(0xc0 + 4 * i);
  p.shader_present = uint64_t(regs.read(0x104)) << 32 | regs.read(0x100);
  p.tiler_present = uint64_t(regs.read(0x114)) << 32 | regs.read(0x110);
  p.l2_present = uint64_t(regs.read(0x124)) << 32 | regs.read(0x120);
  p.stack_present = uint64_t(regs.read(0xe04)) << 32 | regs.read(0xe00);
  p.nr_core_groups = 1;
  p.features = T30MaliFeatureImport | T30MaliFeaturePassFailed;
  p.va_start = kVaStart; p.va_end = kVaEnd; p.max_bo_bytes = kMaxBo;
  uint64_t freq; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq)); p.timestamp_frequency = freq;
  if ((p.gpu_id >> 16) != 0x9093 || (p.mmu_features & 0xff) < 48 || (p.as_present & 0xff) != 0xff) {
    note("unexpected GPU (GPU_ID %#x, MMU_FEATURES %#x, AS_PRESENT %#x): not started", p.gpu_id, p.mmu_features, p.as_present);
    return false;
  }
  loop = IOWorkLoop::workLoop();
  gate = loop ? IOCommandGate::commandGate(this) : nullptr;
  irq = loop ? IOInterruptEventSource::interruptEventSource(this, handle, nullptr, 0) : nullptr;
  timer = loop ? IOTimerEventSource::timerEventSource(this, timeout) : nullptr;
  if (!gate || !irq || !timer || loop->addEventSource(gate) || loop->addEventSource(irq) || loop->addEventSource(timer)) {
    note("no work loop: not started");
    return false;
  }
  regs.write(GPU_IRQ_MASK, 0); regs.write(JOB_INT_MASK, 0); regs.write(MMU_INT_MASK, 0);
  regs.write(GPU_IRQ_CLEAR, 0xffffffff); regs.write(JOB_INT_CLEAR, 0xffffffff); regs.write(MMU_INT_CLEAR, 0xffffffff);
  const struct { uint32_t intid; void (*fn)(void *); } line[] = {{kIntGpu, gpuLine}, {kIntMmu, mmuLine}, {kIntJob, jobLine}};
  for (auto &l : line) {
    uint32_t readback = 0; uint64_t router = 0;
    const IOReturn rc = armcpu_spi_attach(l.intid, false, l.fn, this, &readback, &router);
    if (rc != kIOReturnSuccess) { note("interrupt %u not attached (%#x): not started", l.intid, rc); return false; }
  }
  bool up = false;
  gated([&]() -> IOReturn { up = powerOn(); return kIOReturnSuccess; });
  if (!up) { note("GPU did not come up: not started"); return false; }
  note("started: GPU_ID %#x, shader cores %#llx, MMU_FEATURES %#x, JS_FEATURES %#x %#x %#x, timestamp %llu Hz", p.gpu_id, p.shader_present,
       p.mmu_features, p.js_features[0], p.js_features[1], p.js_features[2], p.timestamp_frequency);
  setProperty("IOUserClientClass", "AGXDeviceUserClient");
  // Our kernel carries upstream's native_sandbox_grant (IOUserClient.cpp, is_io_service_open_extended): the one process named by the
  // opened service's NativeSandboxGrantProcess gets its user client without the sandbox's verdict. WindowServer's profile names no
  // class of ours (metal1/metal2 on the tablet: "IOUC T30MaliClient / AGXDeviceUserClient failed MACF" on every open), so PanVK there
  // found no GPU. PanVK (t30drm) opens this service; the accelerator carries the same grant (upstream's place for it).
  if (number("t30-metal", 0)) {
    grantSetup(number("t30-metal-grant", 1) != 0);
    setProperty("NativeSandboxGrantProcess", "WindowServer");      // what ioreg shows; the grant itself is grantFor (per caller)
    note("sandbox grant: %s", gGrantList ? "WindowServer, WallpaperAerials, VTDecoderXPCService, MenuBarAgent, iconservicesagent, "
                                           "NotificationCenter, Siri AI, GeneralSettings, avconferenced" : "WindowServer");
  }
  if (const uint32_t ms = number("t30-gpu-timeout-ms", 0); ms >= 100 && ms <= 120000) {
    kTimeoutNs = uint64_t(ms) * 1000000ull;
    note("job timeout %u ms", ms);
  }
  gStats = number("t30-gpu-stats", 0) != 0;
  if (gStats) note("GPU stats every 10 s (t30-gpu-stats=1)");
  gHold.on = number("t30-hold", 1) != 0;
  sysctl_register_oid(&sysctl__kern_t30_hold);
  sysctl_register_oid(&sysctl__kern_t30_hold_counts);
  gPerfDevice = this;
  sysctl_register_oid(&sysctl__kern_t30_perf);
  sysctl_register_oid(&sysctl__kern_t30_perf_log);
  sysctl_register_oid(&sysctl__kern_t30_gpu_tune);
  const uint32_t flushAt = number("t30-gpu-flush", 0), queueAt = number("t30-gpu-queue", 0);
  gated([&]() -> IOReturn {
    if (flushAt <= 1) flushWay = flushAt;      // the trial way only by hand
    if (queueAt <= 1) queueWant = queueAt;
    gCountsStart = nowNs();
    schedule();
    return kIOReturnSuccess;
  });
  if (queueOn || flushWay) note("queue %u, flush %u", queueOn, flushWay);
  sysctl_register_oid(&sysctl__kern_t30_gpu_queue);
  sysctl_register_oid(&sysctl__kern_t30_gpu_flush);
  sysctl_register_oid(&sysctl__kern_t30_gpu_counts);
  sysctl_register_oid(&sysctl__kern_t30_chains);
  sysctl_register_oid(&sysctl__kern_t30_chains_log);
  sysctl_register_oid(&sysctl__kern_t30_gpu_faults);
  gPeekLock = IOLockAlloc();
  sysctl_register_oid(&sysctl__kern_t30_peek);
  registerService();
  if (number("t30-metal", 0)) publishAccelerator();
  if (number("t30-gpu", 0) >= 6 && number("t30-mali-test", 1)) selfTest();
  return true;
}

IOReturn T30Mali::newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler)
{
  if (type != 0 && type != kHoldType) return kIOReturnBadArgument;
  AGXDeviceUserClient *c = new AGXDeviceUserClient;
  if (!c || !c->initWithTask(owningTask, securityID, type)) { OSSafeReleaseNULL(c); return kIOReturnNoMemory; }
  c->forHolds = type == kHoldType;
  if (!c->attach(this)) { c->release(); return kIOReturnError; }
  if (!c->start(this)) { c->detach(this); c->release(); return kIOReturnError; }
  c->owner = owningTask;
  *handler = c;
  return kIOReturnSuccess;
}

// ---------------------------------------------------------------------------------------------------------------- Metal accelerator

void T30Mali::publishAccelerator()
{
  AGXAccelerator *a = new AGXAccelerator;
  if (!a || !a->init()) { OSSafeReleaseNULL(a); note("Metal accelerator: no memory: not published"); return; }
  a->setProperty("MetalPluginName", "T30MaliMetal");
  a->setProperty("MetalPluginClassName", "T30MaliMetalDevice");
  a->setProperty("IOUserClientClass", "AGXDeviceUserClient");
  a->setProperty("NativeSandboxGrantProcess", "WindowServer");
  if (!a->attach(this)) { a->release(); note("Metal accelerator: attach failed: not published"); return; }
  if (!a->start(this)) { a->detach(this); a->release(); note("Metal accelerator: start failed: not published"); return; }
  a->registerService();
  accelerator = a;      // the reference from new stays with the driver
  note("Metal accelerator published: AGXAccelerator (IOAccelerator), MetalPluginName T30MaliMetal, MetalPluginClassName T30MaliMetalDevice");
}

IOReturn AGXAccelerator::newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler)
{
  T30Mali *dev = OSDynamicCast(T30Mali, getProvider());
  static unsigned refused;
  // A hold keeps the panel's next picture back, so only WindowServer (its name and its account, _windowserver) may take them
  char name[17] = {};
  proc_selfname(name, sizeof(name));
  const bool holds = type == kHoldType && !strcmp(name, "WindowServer") && kauth_cred_getuid(kauth_cred_get()) == 88;
  if (!dev || (type != 0 && !holds)) {
    if (__atomic_fetch_add(&refused, 1u, __ATOMIC_RELAXED) < 20) {
      char who[32] = {};
      proc_selfname(who, sizeof(who));
      IOLog("T30Mali: Metal accelerator: open of type %#x by %s refused\n", unsigned(type), who);
    }
    return kIOReturnUnsupported;
  }
  return dev->newUserClient(owningTask, securityID, type, handler);
}

OSObject *AGXAccelerator::copyProperty(const OSSymbol *key) const
{
  OSObject *value = IOService::copyProperty(key);
  static unsigned logged;
  if (key && (key->isEqualTo("MetalPluginName") || key->isEqualTo("MetalPluginClassName")) &&
      __atomic_fetch_add(&logged, 1u, __ATOMIC_RELAXED) < 40) {
    char who[32] = {};
    proc_selfname(who, sizeof(who));
    IOLog("T30Mali: Metal accelerator: %s read %s\n", who, key->getCStringNoCopy());
  }
  return value;
}

// ---------------------------------------------------------------------------------------------------------------- the user client

bool AGXDeviceUserClient::start(IOService *provider)
{
  if (!IOUserClient::start(provider)) return false;
  dev = OSDynamicCast(T30Mali, provider);
  if (!dev) return false;
  if (forHolds) return true;
  // The kernel's default is one lock for the connection: every call holds it for reading, every mapping and unmapping of memory needs it
  // for writing. The plugin's thread that waits for the GPU sits in WaitFence nearly all the time, so each new buffer's mapping waited
  // until the GPU was done, and with the mapping queued every other call did too (metal49, WindowServer: 8.3 ms for a mapping, up to
  // 24 ms, ten a second). All state here is under the gate already, and the calls keep their context themselves (withContext): no lock.
  if (!number("t30-mali-lock", 0)) {
    // kIOUserClientDefaultLockingKey, ...SetPropertiesKey, ...SingleThreadExternalMethodKey (the SDK's IOKitKeys.h does not have them)
    setProperty("IOUserClientDefaultLocking", kOSBooleanFalse);
    setProperty("IOUserClientDefaultLockingSetProperties", kOSBooleanFalse);
    setProperty("IOUserClientDefaultLockingSingleThreadExternalMethod", kOSBooleanFalse);
  }
  const int32_t pid = proc_selfpid();
  char name[17] = {};
  proc_selfname(name, sizeof(name));      // now: at a fault it would need the kernel's list of processes
  dev->gated([&]() -> IOReturn { ctx = T30MaliContext::create(dev); if (ctx) { ctx->pid = pid; memcpy(ctx->vm->who, name, 16); } return kIOReturnSuccess; });
  return ctx;
}

IOReturn AGXDeviceUserClient::clientClose()
{
  if (dev && forHolds) dev->gated([&]() -> IOReturn { holdsClosed = true; if (gHold.close(this)) dev->gate->commandWakeup(&gHold); return kIOReturnSuccess; });
  if (dev) dev->gated([&]() -> IOReturn { if (ctx) ctx->close(); OSSafeReleaseNULL(ctx); return kIOReturnSuccess; });
  if (!isInactive()) terminate();
  return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::clientDied() { return clientClose(); }

IOReturn AGXDeviceUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory)
{
  IOReturn rc = kIOReturnBadArgument;
  dev->gated([&]() -> IOReturn {
    T30MaliBo *bo = ctx ? ctx->lookup(type) : nullptr;
    if (bo && bo->mem && !bo->spans) { bo->mem->retain(); *memory = bo->mem; *options = 0; rc = kIOReturnSuccess; }
    return kIOReturnSuccess;
  });
  return rc;
}

IOReturn AGXDeviceUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *)
{
  static const IOExternalMethodDispatch table[T30MaliMethodCount] = {
    {&method, 0, 0, 0, sizeof(T30MaliAbiParams)},
    {&method, 0, sizeof(T30MaliAbiBoCreate), 0, sizeof(T30MaliAbiBoCreateReply)},
    {&method, 0, sizeof(T30MaliAbiBo), 0, 0},
    {&method, 0, sizeof(T30MaliAbiBo), 0, sizeof(T30MaliAbiBoCpuMapReply)},
    {&method, 0, kIOUCVariableStructureSize, 0, sizeof(T30MaliAbiSubmitReply)},
    {&method, 0, sizeof(T30MaliAbiWait), 0, sizeof(T30MaliAbiWaitReply)},
    {&method, 0, sizeof(T30MaliAbiWait), 0, sizeof(T30MaliAbiWaitReply)},
    {&method, 0, 0, 0, sizeof(T30MaliAbiStatus)},
    {&method, 0, 0, 0, sizeof(T30MaliAbiTimestamp)},
    {&method, 0, sizeof(T30MaliAbiBoImport), 0, sizeof(T30MaliAbiBoCreateReply)},
    {&method, 0, kIOUCVariableStructureSize, 0, 0}};
  static const IOExternalMethodDispatch hold = {&holdMethod, 0, sizeof(NativeAdrenoAbiDisplayHold), 0, sizeof(NativeAdrenoAbiDisplayHoldReply)};
  if (forHolds)
    return selector == kHoldSelector ? IOUserClient::externalMethod(selector, args, const_cast<IOExternalMethodDispatch *>(&hold), this, nullptr) : kIOReturnUnsupported;
  if (selector >= T30MaliMethodCount) return kIOReturnUnsupported;
  return IOUserClient::externalMethod(selector, args, const_cast<IOExternalMethodDispatch *>(&table[selector]), this, nullptr);
}

IOReturn AGXDeviceUserClient::holdMethod(OSObject *target, void *, IOExternalMethodArguments *args)
{
  AGXDeviceUserClient *c = static_cast<AGXDeviceUserClient *>(target);
  const NativeAdrenoAbiDisplayHold *in = static_cast<const NativeAdrenoAbiDisplayHold *>(args->structureInput);
  NativeAdrenoAbiDisplayHoldReply *out = static_cast<NativeAdrenoAbiDisplayHoldReply *>(args->structureOutput);
  if (!in || !out) return kIOReturnBadArgument;
  const int32_t pid = proc_selfpid();
  return c->dev->gated([&]() -> IOReturn {
    if (c->holdsClosed) return kIOReturnNotOpen;      // nobody would give back what it takes now
    bool wake = false;
    out->ticket = gHold.call(c, pid, &c->askedHold, in->ticket, in->op, &wake);
    if (wake) c->dev->gate->commandWakeup(&gHold);
    return kIOReturnSuccess;
  });
}

// BoSync: the BOs are looked up and held under the gate, the caches worked on outside it (a surface takes milliseconds), and the BOs
// let go under it again (the last reference unmaps)
IOReturn AGXDeviceUserClient::sync(const void *in, uint32_t size)
{
  const T30MaliAbiSync *s = static_cast<const T30MaliAbiSync *>(in);
  if (!s || size < sizeof(*s) || (s->op != T30MaliSyncClean && s->op != T30MaliSyncCleanInvalidate) || !s->count ||
      s->count > T30MaliMaxSyncRanges || size != sizeof(*s) + s->count * sizeof(T30MaliAbiSyncRange))
    return kIOReturnBadArgument;
  const T30MaliAbiSyncRange *r = reinterpret_cast<const T30MaliAbiSyncRange *>(s + 1);
  T30MaliBo **bos = static_cast<T30MaliBo **>(IOMallocZero(s->count * sizeof(T30MaliBo *)));
  if (!bos) return kIOReturnNoMemory;
  IOReturn rc = dev->gated([&]() -> IOReturn {
    if (!ctx) return kIOReturnNotOpen;
    for (uint32_t i = 0; i < s->count; i++) {
      T30MaliBo *bo = ctx->lookup(r[i].handle);
      if (!bo || !bo->spans || r[i].offset > bo->bytes || r[i].bytes > bo->bytes - r[i].offset) return kIOReturnBadArgument;
      bo->retain(); bos[i] = bo;
    }
    return kIOReturnSuccess;
  });
  if (rc == kIOReturnSuccess) {
    const uint64_t began = mach_absolute_time();
    uint64_t total = 0, ns = 0;
    for (uint32_t i = 0; i < s->count; i++) {
      if (r[i].bytes) maintain(bos[i]->spans, bos[i]->spanCount, r[i].offset, r[i].bytes, s->op == T30MaliSyncCleanInvalidate);
      total += r[i].bytes;
    }
    absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
    __atomic_fetch_add(&gSyncs, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&gSyncBytes, total, __ATOMIC_RELAXED);
    __atomic_fetch_add(&gSyncNs, ns, __ATOMIC_RELAXED);
  }
  dev->gated([&]() -> IOReturn { for (uint32_t i = 0; i < s->count; i++) if (bos[i]) bos[i]->release(); return kIOReturnSuccess; });
  IOFree(bos, s->count * sizeof(T30MaliBo *));
  return rc;
}

IOReturn AGXDeviceUserClient::method(OSObject *target, void *, IOExternalMethodArguments *args)
{
  AGXDeviceUserClient *c = static_cast<AGXDeviceUserClient *>(target);
  T30Mali *d = c->dev;
  const void *in = args->structureInput;
  void *out = args->structureOutput;
  if (!c->ctx) return kIOReturnNotOpen;
  switch (args->selector) {
  case T30MaliMethodGetParams: memcpy(out, &d->params, sizeof(d->params)); return kIOReturnSuccess;
  case T30MaliMethodBoCreate: {
    const T30MaliAbiBoCreate *r = static_cast<const T30MaliAbiBoCreate *>(in);
    if (r->reserved) return kIOReturnBadArgument;
    // the memory is made, zeroed and cleaned before the gate is taken (see backing)
    IOBufferMemoryDescriptor *mem = nullptr;
    if (r->bytes && r->bytes <= kMaxBo && !(r->flags & T30MaliBoHeap)) {
      const IOReturn made = T30MaliBo::backing((r->bytes + kBoAlign - 1) & ~(kBoAlign - 1), &mem);
      if (made != kIOReturnSuccess) return made;
    }
    const IOReturn rc = c->withContext([&](T30MaliContext *x) -> IOReturn { return x->boCreate(r->bytes, r->flags, static_cast<T30MaliAbiBoCreateReply *>(out), mem); });
    if (mem) { mem->complete(); mem->release(); }
    return rc;
  }
  case T30MaliMethodBoImport: {
    const T30MaliAbiBoImport *r = static_cast<const T30MaliAbiBoImport *>(in);
    IOMemoryDescriptor *mem = nullptr;
    Span *spans = nullptr;
    unsigned count = 0;
    IOReturn rc = T30MaliBo::pages(c->owner, r->address, r->bytes, &mem, &spans, &count);      // wired before the gate is taken
    if (rc != kIOReturnSuccess) return rc;
    rc = c->withContext([&](T30MaliContext *x) -> IOReturn { return x->boImport(r->bytes, mem, spans, count, static_cast<T30MaliAbiBoCreateReply *>(out)); });
    if (rc != kIOReturnSuccess) { IOFree(spans, count * sizeof(Span)); mem->complete(); mem->release(); }
    return rc;
  }
  case T30MaliMethodBoSync: return c->sync(in, args->structureInputDescriptor ? 0 : args->structureInputSize);
  case T30MaliMethodBoFree:
    return c->withContext([&](T30MaliContext *x) -> IOReturn { return x->boFree(static_cast<const T30MaliAbiBo *>(in)->handle); });
  case T30MaliMethodBoCpuMap:
    return c->withContext([&](T30MaliContext *x) -> IOReturn {
      T30MaliBo *bo = x->lookup(static_cast<const T30MaliAbiBo *>(in)->handle);
      if (!bo || !bo->mem || bo->spans) return kIOReturnBadArgument;      // no CPU view of a heap; an import has its owner's
      T30MaliAbiBoCpuMapReply *r = static_cast<T30MaliAbiBoCpuMapReply *>(out);
      r->token = uint32_t(static_cast<const T30MaliAbiBo *>(in)->handle); r->reserved = 0; r->bytes = bo->bytes;
      return kIOReturnSuccess;
    });
  case T30MaliMethodSubmit: {
    // the header and the handles, inline (up to 4 KiB) or out of line
    uint64_t size = args->structureInputDescriptor ? args->structureInputDescriptor->getLength() : args->structureInputSize;
    if (size < sizeof(T30MaliAbiSubmit) || size > sizeof(T30MaliAbiSubmit) + 8ull * T30MaliMaxSubmitBos) return kIOReturnBadArgument;
    uint8_t *buf = static_cast<uint8_t *>(IOMalloc(size));
    if (!buf) return kIOReturnNoMemory;
    IOReturn rc = kIOReturnSuccess;
    if (args->structureInputDescriptor) {
      rc = args->structureInputDescriptor->prepare();
      if (rc == kIOReturnSuccess) {
        if (args->structureInputDescriptor->readBytes(0, buf, size) != size) rc = kIOReturnBadArgument;
        args->structureInputDescriptor->complete();
      }
    } else memcpy(buf, in, size);
    const T30MaliAbiSubmit *s = reinterpret_cast<const T30MaliAbiSubmit *>(buf);
    if (rc == kIOReturnSuccess && size != sizeof(T30MaliAbiSubmit) + 8ull * s->bo_count) rc = kIOReturnBadArgument;
    if (rc == kIOReturnSuccess)
      rc = c->withContext([&](T30MaliContext *x) -> IOReturn {
        return x->submit(s, reinterpret_cast<const uint64_t *>(buf + sizeof(T30MaliAbiSubmit)), &static_cast<T30MaliAbiSubmitReply *>(out)->fence);
      });
    IOFree(buf, size);
    return rc;
  }
  case T30MaliMethodWaitFence:
  case T30MaliMethodWaitBo: {
    const T30MaliAbiWait *w = static_cast<const T30MaliAbiWait *>(in);
    T30MaliAbiWaitReply *r = static_cast<T30MaliAbiWaitReply *>(out);
    r->reserved = 0;
    return c->withContext([&](T30MaliContext *x) -> IOReturn {
      return args->selector == T30MaliMethodWaitFence ? x->waitFence(w->what, w->timeout_ns, &r->result)
                                                      : x->waitBo(w->what, w->timeout_ns, &r->result);
    });
  }
  case T30MaliMethodGetStatus:
    return c->withContext([&](T30MaliContext *x) -> IOReturn {
      T30MaliAbiStatus *st = static_cast<T30MaliAbiStatus *>(out);
      st->faults = x->vm ? x->vm->faults : 0; st->resets = d->resets; st->jobs_done = x->done; st->jobs_failed = x->failed;
      return kIOReturnSuccess;
    });
  case T30MaliMethodGetTimestamp: {
    T30MaliAbiTimestamp *t = static_cast<T30MaliAbiTimestamp *>(out);
    return d->gated([&]() -> IOReturn {
      t->gpu = d->counter(GPU_TIMESTAMP_LO); t->cpu = mach_absolute_time();
      return kIOReturnSuccess;
    });
  }
  }
  return kIOReturnUnsupported;
}

// ---------------------------------------------------------------------------------------------------------------- self-test

// The same calls the user client makes, from a context of the kernel's own: BOs, a chain of two Write Value jobs (Mesa genxml v9:
// header 32 bytes, word 4 = is-64-bit | type << 1 | index << 16, word 5 = dependency 1, words 6-7 next; payload at +32: address,
// type 6 = Immediate 32, value), a chain that waits on another's fence, 200 chains for the round trip, a write to an unmapped
// address (must fail and reset), and one more chain after the reset; then a faulting chain whose dependants wait on both slots
// (all must end failed, none left queued), and a chain after that; last GPU_TIMESTAMP against the CPU's counter across an idle
// pause, and a System Timestamp job after it.
void T30Mali::selfTest()
{
  T30MaliContext *ctx = nullptr;
  gated([&]() -> IOReturn { ctx = T30MaliContext::create(this); return kIOReturnSuccess; });
  if (!ctx) { note("GPUTEST: DRIVER FAILED, no context"); return; }
  T30MaliAbiBoCreateReply jobBo = {}, dataBo = {};
  IOReturn rc = gated([&]() -> IOReturn {
    IOReturn r = ctx->boCreate(4096, T30MaliBoNoExec, &jobBo);
    return r ? r : ctx->boCreate(4096, T30MaliBoNoExec, &dataBo);
  });
  IOMemoryMap *jm = nullptr, *dm = nullptr;
  if (rc == kIOReturnSuccess) {
    gated([&]() -> IOReturn {
      jm = ctx->lookup(jobBo.handle)->mem->createMappingInTask(kernel_task, 0, kIOMapAnywhere);
      dm = ctx->lookup(dataBo.handle)->mem->createMappingInTask(kernel_task, 0, kIOMapAnywhere);
      return kIOReturnSuccess;
    });
  }
  bool ok = rc == kIOReturnSuccess && jm && dm;
  note("selftest: BOs %s (rc %#x): job at GPU %#llx, data at GPU %#llx, %llu bytes each", ok ? "made" : "NOT made", rc, jobBo.gpu_va, dataBo.gpu_va, jobBo.bytes);
  volatile uint32_t *job = ok ? reinterpret_cast<volatile uint32_t *>(jm->getVirtualAddress()) : nullptr;
  volatile uint32_t *data = ok ? reinterpret_cast<volatile uint32_t *>(dm->getVirtualAddress()) : nullptr;
  auto writeJob = [&](unsigned slot, uint16_t index, uint16_t dep, uint64_t next, uint64_t target, uint32_t value) {
    volatile uint32_t *j = job + slot * 32;      // 128 bytes each
    for (unsigned i = 0; i < 32; i++) j[i] = 0;
    j[4] = 1u | (2u << 1) | (uint32_t(index) << 16);
    j[5] = dep;
    j[6] = uint32_t(next); j[7] = uint32_t(next >> 32);
    j[8] = uint32_t(target); j[9] = uint32_t(target >> 32);
    j[10] = 6;
    j[12] = value;
    __asm__ volatile("dsb sy" ::: "memory");
  };
  auto run = [&](uint64_t jc, uint32_t waitCount, uint64_t waitFor, uint64_t *fence) -> IOReturn {
    uint64_t handles[2] = {jobBo.handle, dataBo.handle};
    T30MaliAbiSubmit s = {};
    s.jc = jc; s.bo_count = 2; s.wait_count = waitCount; s.wait_fences[0] = waitFor;
    return gated([&]() -> IOReturn { return ctx->submit(&s, handles, fence); });
  };
  auto wait = [&](uint64_t fence) -> int32_t {
    int32_t result = 2;
    gated([&]() -> IOReturn { return ctx->waitFence(fence, 3000000000ull, &result); });
    return result;
  };
  unsigned passed = 0, tests = 0;
  if (ok) {
    // 1. a chain of two jobs
    tests++;
    for (unsigned i = 0; i < 16; i++) data[i] = 0x11111111;
    writeJob(0, 1, 0, jobBo.gpu_va + 128, dataBo.gpu_va + 0, 0xA0A0A030);
    writeJob(1, 2, 1, 0, dataBo.gpu_va + 4, 0xB0B0B030);
    uint64_t f1 = 0;
    rc = run(jobBo.gpu_va, 0, 0, &f1);
    const int32_t r1 = rc ? 2 : wait(f1);
    const bool t1 = r1 == 0 && data[0] == 0xA0A0A030 && data[1] == 0xB0B0B030 && job[0] == 1 && job[32] == 1;
    passed += t1;
    note("selftest 1 (chain of two): %s; submit %#x fence %llu result %d, data %#x %#x, job status %#x %#x", t1 ? "PASSED" : "FAILED", rc, f1, r1,
         data[0], data[1], job[0], job[32]);
    auto dumpChain = [&](const char *what, unsigned a, unsigned b, unsigned d) {
      note("selftest %s: job A %#x %#x %#x %#x %#x %#x %#x %#x | %#x %#x %#x %#x %#x", what, job[a * 32 + 0], job[a * 32 + 1], job[a * 32 + 2],
           job[a * 32 + 3], job[a * 32 + 4], job[a * 32 + 5], job[a * 32 + 6], job[a * 32 + 7], job[a * 32 + 8], job[a * 32 + 9],
           job[a * 32 + 10], job[a * 32 + 11], job[a * 32 + 12]);
      note("selftest %s: job B %#x %#x %#x %#x %#x %#x %#x %#x | %#x %#x %#x %#x %#x", what, job[b * 32 + 0], job[b * 32 + 1], job[b * 32 + 2],
           job[b * 32 + 3], job[b * 32 + 4], job[b * 32 + 5], job[b * 32 + 6], job[b * 32 + 7], job[b * 32 + 8], job[b * 32 + 9],
           job[b * 32 + 10], job[b * 32 + 11], job[b * 32 + 12]);
      note("selftest %s: data %#x %#x %#x %#x %#x %#x", what, data[d], data[d + 1], data[d + 2], data[d + 3], data[d + 4], data[d + 5]);
    };
    if (!t1) dumpChain("1", 0, 1, 0);
    // 2. a chain that waits for another's fence (submitted together, run in order)
    tests++;
    writeJob(2, 1, 0, 0, dataBo.gpu_va + 8, 0xC0C0C030);
    writeJob(3, 1, 0, 0, dataBo.gpu_va + 12, 0xD0D0D030);
    uint64_t f2 = 0, f3 = 0;
    rc = run(jobBo.gpu_va + 256, 0, 0, &f2);
    if (!rc) rc = run(jobBo.gpu_va + 384, 1, f2, &f3);
    const int32_t r3 = rc ? 2 : wait(f3), r2 = rc ? 2 : wait(f2);
    const bool t2 = r2 == 0 && r3 == 0 && data[2] == 0xC0C0C030 && data[3] == 0xD0D0D030;
    passed += t2;
    note("selftest 2 (fence wait): %s; fences %llu %llu results %d %d, data %#x %#x", t2 ? "PASSED" : "FAILED", f2, f3, r2, r3, data[2], data[3]);
    // 3. round trip: 200 chains one after another
    tests++;
    uint64_t t0 = mach_absolute_time();
    unsigned good = 0;
    for (unsigned i = 0; i < 200; i++) {
      writeJob(4, 1, 0, 0, dataBo.gpu_va + 16, 0x5000 + i);
      uint64_t f = 0;
      if (!run(jobBo.gpu_va + 512, 0, 0, &f) && wait(f) == 0 && data[4] == 0x5000 + i) good++;
      else break;
    }
    uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
    passed += good == 200;
    note("selftest 3 (200 chains): %s; %u right, %llu us per submit and wait", good == 200 ? "PASSED" : "FAILED", good, ns / 200000);
    // 4. a write to an address nobody mapped: the chain fails, the GPU is reset
    tests++;
    const uint64_t resetsBefore = resets;
    writeJob(5, 1, 0, 0, 0x7f000000, 0xDEADBEEF);
    uint64_t f4 = 0;
    rc = run(jobBo.gpu_va + 640, 0, 0, &f4);
    const int32_t r4 = rc ? 2 : wait(f4);
    const bool t4 = r4 == -1 && resets == resetsBefore + 1 && ctx->vm->faults == 1;
    passed += t4;
    note("selftest 4 (fault): %s; result %d, faults %llu, resets %llu", t4 ? "PASSED" : "FAILED", r4, ctx->vm->faults, resets - resetsBefore);
    // 5. the GPU works after the reset
    tests++;
    writeJob(6, 1, 0, 0, dataBo.gpu_va + 20, 0xE0E0E030);
    uint64_t f5 = 0;
    rc = run(jobBo.gpu_va + 768, 0, 0, &f5);
    const int32_t r5 = rc ? 2 : wait(f5);
    const bool t5 = r5 == 0 && data[5] == 0xE0E0E030;
    passed += t5;
    note("selftest 5 (after the reset): %s; result %d, data %#x", t5 ? "PASSED" : "FAILED", r5, data[5]);
    // 5b. a 5 MiB heap BO: no memory until the GPU writes to it, then the touched chunks alone (the second and the short last one)
    tests++;
    {
      T30MaliAbiBoCreateReply heap = {};
      const uint64_t before = gHeapBytes, resetsAt = resets, faultsAt = ctx->vm->faults;
      const uint64_t inSecond = kChunk + 0x12340, inLast = 2 * kChunk + 0x80;
      uint64_t f = 0, t = 0, grown = 0;
      int32_t r = 2;
      uint32_t a = 0, b = 0, zero = 1;
      rc = gated([&]() -> IOReturn { return ctx->boCreate(5ull << 20, T30MaliBoNoExec | T30MaliBoHeap, &heap); });
      const bool empty = !rc && gHeapBytes == before;
      if (!rc) {
        writeJob(6, 1, 0, jobBo.gpu_va + 896, heap.gpu_va + inSecond, 0xF0F0F030);
        writeJob(7, 2, 1, 0, heap.gpu_va + inLast, 0xF1F1F130);
        const uint64_t at = mach_absolute_time();
        rc = run(jobBo.gpu_va + 768, 0, 0, &f);
        r = rc ? 2 : wait(f);
        absolutetime_to_nanoseconds(mach_absolute_time() - at, &t);
        gated([&]() -> IOReturn {
          T30MaliBo *h = ctx->lookup(heap.handle);
          grown = gHeapBytes - before;
          if (h && h->chunkCount == 3 && !h->chunks[0] && h->chunks[1] && h->chunks[2]) {
            h->chunks[1]->readBytes(0x12340, &a, 4); h->chunks[1]->readBytes(0x12344, &zero, 4); h->chunks[2]->readBytes(0x80, &b, 4);
          }
          return ctx->boFree(heap.handle);
        });
      }
      const bool good5 = empty && r == 0 && a == 0xF0F0F030 && b == 0xF1F1F130 && !zero && grown == (3ull << 20) && gHeapBytes == before &&
                         resets == resetsAt && ctx->vm->faults == faultsAt;
      passed += good5;
      note("selftest 5b (heap grows on fault): %s; rc %#x result %d, data %#x %#x %#x, %llu KiB grown, %llu KiB left, %llu us", good5 ? "PASSED" : "FAILED",
           rc, r, a, b, zero, grown >> 10, (gHeapBytes - before) >> 10, t / 1000);
    }
    // 6. test 1 again, warm (diagnostic: first-use effect or the chain itself?)
    tests++;
    for (unsigned i = 6; i < 12; i++) data[i] = 0x22222222;
    writeJob(7, 1, 0, jobBo.gpu_va + 8 * 128, dataBo.gpu_va + 24, 0xA1A1A031);
    writeJob(8, 2, 1, 0, dataBo.gpu_va + 28, 0xB1B1B031);
    uint64_t f6 = 0;
    rc = run(jobBo.gpu_va + 7 * 128, 0, 0, &f6);
    const int32_t r6 = rc ? 2 : wait(f6);
    const bool t6 = r6 == 0 && data[6] == 0xA1A1A031 && data[7] == 0xB1B1B031 && job[7 * 32] == 1 && job[8 * 32] == 1;
    passed += t6;
    note("selftest 6 (chain of two, warm): %s; result %d, data %#x %#x, job status %#x %#x", t6 ? "PASSED" : "FAILED", r6, data[6], data[7],
         job[7 * 32], job[8 * 32]);
    if (!t6) dumpChain("6", 7, 8, 6);
    // 7. a chain of two without the dependency
    tests++;
    for (unsigned i = 12; i < 18; i++) data[i] = 0x33333333;
    writeJob(9, 1, 0, jobBo.gpu_va + 10 * 128, dataBo.gpu_va + 48, 0xA2A2A032);
    writeJob(10, 2, 0, 0, dataBo.gpu_va + 52, 0xB2B2B032);
    uint64_t f7 = 0;
    rc = run(jobBo.gpu_va + 9 * 128, 0, 0, &f7);
    const int32_t r7 = rc ? 2 : wait(f7);
    const bool t7 = r7 == 0 && data[12] == 0xA2A2A032 && data[13] == 0xB2B2B032 && job[9 * 32] == 1 && job[10 * 32] == 1;
    passed += t7;
    note("selftest 7 (chain of two, no dependency): %s; result %d, data %#x %#x, job status %#x %#x", t7 ? "PASSED" : "FAILED", r7, data[12],
         data[13], job[9 * 32], job[10 * 32]);
    if (!t7) dumpChain("7", 9, 10, 12);
    // 8. the dependants of a failed chain, on both slots: A faults (slot 1), B waits for A (slot 1), C waits for B (slot 0),
    //    all submitted before the fault is handled (one gated call), as a client's chains of a frame are. B and C must end
    //    failed without running; C was left queued for good when slot 0 was looked at before slot 1 failed B.
    tests++;
    const uint64_t resets8 = resets, faults8 = ctx->vm->faults;
    data[14] = 0x44444444; data[15] = 0x44444444;
    writeJob(11, 1, 0, 0, 0x7f000000, 0xDEADBEEF);
    writeJob(12, 1, 0, 0, dataBo.gpu_va + 56, 0xA3A3A033);
    writeJob(13, 1, 0, 0, dataBo.gpu_va + 60, 0xB3B3B033);
    uint64_t fa = 0, fb = 0, fc = 0;
    rc = gated([&]() -> IOReturn {
      uint64_t handles[2] = {jobBo.handle, dataBo.handle};
      T30MaliAbiSubmit s = {};
      s.bo_count = 2;
      s.jc = jobBo.gpu_va + 11 * 128;
      IOReturn r = ctx->submit(&s, handles, &fa);
      s.wait_count = 1;
      s.jc = jobBo.gpu_va + 12 * 128; s.wait_fences[0] = fa;
      if (!r) r = ctx->submit(&s, handles, &fb);
      s.jc = jobBo.gpu_va + 13 * 128; s.wait_fences[0] = fb; s.requirements = T30MaliSubmitFragment;
      if (!r) r = ctx->submit(&s, handles, &fc);
      return r;
    });
    const int32_t rc8 = rc ? 2 : wait(fc), rb8 = rc ? 2 : wait(fb), ra8 = rc ? 2 : wait(fa);
    const bool t8 = ra8 == -1 && rb8 == -1 && rc8 == -1 && data[14] == 0x44444444 && data[15] == 0x44444444 &&
                    resets == resets8 + 1 && ctx->vm->faults == faults8 + 1;
    passed += t8;
    note("selftest 8 (dependants of a failed chain, both slots): %s; submit %#x, results %d %d %d, data %#x %#x, faults %llu, resets %llu",
         t8 ? "PASSED" : "FAILED", rc, ra8, rb8, rc8, data[14], data[15], ctx->vm->faults - faults8, resets - resets8);
    // 9. the GPU works after that
    tests++;
    writeJob(14, 1, 0, 0, dataBo.gpu_va + 64, 0xE1E1E031);
    uint64_t f9 = 0;
    rc = run(jobBo.gpu_va + 14 * 128, 0, 0, &f9);
    const int32_t r9 = rc ? 2 : wait(f9);
    const bool t9 = r9 == 0 && data[16] == 0xE1E1E031;
    passed += t9;
    note("selftest 9 (after that): %s; result %d, data %#x", t9 ? "PASSED" : "FAILED", r9, data[16]);
    // 10. GPU_TIMESTAMP against the CPU's system counter (CNTVCT_EL0) across 200 ms with the GPU idle: it must be nonzero and move
    //     as far as CNTVCT did (bracketed by the CPU reads around each GPU read, +-10 us). Then a System Timestamp Write Value job
    //     (type 2, what PanVK's vkCmdWriteTimestamp emits) after that idle time: its value must lie between CNTVCT before the
    //     submit and after the wait, moved by the GPU-CPU offset just measured. The cycle counter's step gives the GPU clock.
    tests++;
    struct Sample { uint64_t c0, g, c1, cyc, mach, off; uint32_t status; };
    auto cntvct = []() -> uint64_t { uint64_t v; __asm__ volatile("isb\n mrs %0, cntvct_el0" : "=r"(v)::"memory"); return v; };
    auto sample = [&](Sample &x) {
      gated([&]() -> IOReturn {
        x.mach = mach_absolute_time();
        x.c0 = cntvct(); x.g = counter(GPU_TIMESTAMP_LO); x.c1 = cntvct();
        x.cyc = counter(GPU_CYCLE_COUNT_LO); x.off = counter(GPU_TIMESTAMP_OFFSET_LO); x.status = regs.read(GPU_STATUS);
        return kIOReturnSuccess;
      });
    };
    constexpr uint64_t slack = 130;      // 10 us of the 13 MHz counter (in case the GPU gets the count in coarser steps)
    Sample s0 = {}, s1 = {};
    sample(s0);
    IOSleep(200);
    sample(s1);
    const uint64_t dg = s1.g - s0.g, dcLow = s1.c0 - s0.c1, dcHigh = s1.c1 - s0.c0, dcyc = s1.cyc - s0.cyc;
    const bool moves = s0.g && dg + slack >= dcLow && dg <= dcHigh + slack;
    uint64_t freq; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
    note("selftest 10: GPU_STATUS %#x, counting %d, TIMESTAMP_OFFSET %#llx; GPU_TIMESTAMP %#llx -> %#llx (+%llu), CNTVCT +%llu..%llu in "
         "the 200 ms sleep; GPU - CPU %lld ticks; mach_absolute_time - CNTVCT %lld; cycle counter +%llu (%llu MHz)", s1.status, counting,
         s1.off, s0.g, s1.g, dg, dcLow, dcHigh, int64_t(s1.g - s1.c1), int64_t(s1.mach - s1.c0), dcyc,
         dcLow ? dcyc * freq / dcLow / 1000000 : 0);
    data[20] = 0x5a5a5a5a; data[21] = 0x5a5a5a5a;
    writeJob(15, 1, 0, 0, dataBo.gpu_va + 80, 0);
    job[15 * 32 + 10] = 2;      // System Timestamp
    __asm__ volatile("dsb sy" ::: "memory");
    uint64_t f10 = 0;
    const uint64_t c4 = cntvct();
    rc = run(jobBo.gpu_va + 15 * 128, 0, 0, &f10);
    const int32_t r10 = rc ? 2 : wait(f10);
    const uint64_t c5 = cntvct(), v10 = uint64_t(data[21]) << 32 | data[20];
    const uint64_t low = c4 + (s1.g - s1.c1) - slack, high = c5 + (s1.g - s1.c0) + slack;      // GPU - CPU lies in [g - c1, g - c0]
    const bool inside = r10 == 0 && v10 >= low && v10 <= high;
    const bool t10 = moves && inside;
    passed += t10;
    note("selftest 10 (timestamp): %s; counter %s, write job result %d value %#llx, allowed %#llx..%#llx (submit to wait %llu ticks)",
         t10 ? "PASSED" : "FAILED", moves ? "moves with CNTVCT" : "does NOT move with CNTVCT", r10, v10, low, high, c5 - c4);
    // 11. an import: cacheable pages of a task (here the kernel's), full of dirty lines, handed to the GPU, which writes one word in each
    //     page; after the second maintenance the CPU must read the GPU's words, and its own beside them. (What the GPU reads of the
    //     CPU's writes needs a job that reads: the Vulkan import test does that.)
    tests++;
    {
      constexpr uint32_t kWords = 3 * 1024;      // three pages, not a multiple of 16 KiB
      const uint64_t liveBefore = gImports;
      IOBufferMemoryDescriptor *own = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, IOOptionBits(kIODirectionInOut), kWords * 4, 4096);
      volatile uint32_t *w = own ? static_cast<volatile uint32_t *>(own->getBytesNoCopy()) : nullptr;
      IOMemoryDescriptor *mem = nullptr;
      Span *spans = nullptr;
      unsigned n = 0, wrong = 0;
      T30MaliAbiBoCreateReply r = {};
      uint64_t f = 0;
      int32_t result = 2;
      rc = w ? T30MaliBo::pages(kernel_task, uint64_t(uintptr_t(w)), kWords * 4, &mem, &spans, &n) : kIOReturnNoMemory;
      if (!rc) {
        rc = gated([&]() -> IOReturn { return ctx->boImport(kWords * 4, mem, spans, n, &r); });
        if (rc) { IOFree(spans, n * sizeof(Span)); mem->complete(); mem->release(); }
      }
      const bool imported = !rc;
      if (imported) {
        for (uint32_t i = 0; i < kWords; i++) w[i] = 0x66000000 + i;
        maintain(spans, n, 0, kWords * 4, true);
        writeJob(6, 1, 0, jobBo.gpu_va + 896, r.gpu_va + 64, 0xC4C4C034);
        writeJob(7, 2, 1, 0, r.gpu_va + 8192 + 2048, 0xC5C5C035);
        rc = run(jobBo.gpu_va + 768, 0, 0, &f);
        result = rc ? 2 : wait(f);
        maintain(spans, n, 0, kWords * 4, true);
        for (uint32_t i = 0; i < kWords; i++) wrong += w[i] != (i == 16 ? 0xC4C4C034 : i == 2560 ? 0xC5C5C035 : 0x66000000 + i);
        gated([&]() -> IOReturn { return ctx->boFree(r.handle); });
      }
      const bool t11 = imported && result == 0 && !wrong && gImports == liveBefore;
      passed += t11;
      note("selftest 11 (imported pages): %s; rc %#x result %d, %u of %u words wrong, %u physical runs, %llu imports left", t11 ? "PASSED" : "FAILED",
           rc, result, wrong, kWords, n, gImports - liveBefore);
      OSSafeReleaseNULL(own);
    }
    // 12. the display's turn on a picture of 128 x 64: every pixel of the panel must be the right one of the picture, twice in a row
    //     (the second time everything is imported already)
    tests++;
    {
      constexpr uint32_t W = 128, H = 64, kBytes = W * H * 4;
      // the picture as an IOSurface's memory is: cacheable, in pages from anywhere; the panel's: one piece, not cached
      IOBufferMemoryDescriptor *from = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, IOOptionBits(kIODirectionInOut), kBytes, 4096);
      IOBufferMemoryDescriptor *to = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, IOOptionBits(kIODirectionInOut) |
          IOOptionBits(kIOMemoryPhysicallyContiguous) | IOOptionBits(kIOMapWriteCombineCache), kBytes, kPaMask);
      if (from && from->prepare() != kIOReturnSuccess) OSSafeReleaseNULL(from);
      if (to && to->prepare() != kIOReturnSuccess) OSSafeReleaseNULL(to);
      if (to) cleanInvalidate(to->getBytesNoCopy(), kBytes);
      unsigned wrong = 0;
      uint64_t ns = 0;
      rc = from && to ? kIOReturnSuccess : kIOReturnNoMemory;
      for (uint32_t round = 0; round < 2 && rc == kIOReturnSuccess; round++) {
        volatile uint32_t *a = static_cast<volatile uint32_t *>(from->getBytesNoCopy()), *b = static_cast<volatile uint32_t *>(to->getBytesNoCopy());
        for (uint32_t i = 0; i < W * H; i++) { a[i] = (round + 1) << 16 | i; b[i] = 0; }
        cleanInvalidate(from->getBytesNoCopy(), kBytes);
        __asm__ volatile("dsb sy" ::: "memory");
        T30MaliTurnRequest q = {};
        q.size = sizeof(q); q.rowBytes = W * 4; q.memory = from; q.width = W; q.height = H;
        q.panel = to->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone); q.panelRowBytes = H * 4;
        rc = turn(&q);
        ns = q.ns;
        for (uint32_t y = 0; y < W; y++) for (uint32_t x = 0; x < H; x++) wrong += b[y * H + x] != (0xff000000u | (round + 1) << 16 | ((H - 1 - x) * W + y));
      }
      const bool t12 = rc == kIOReturnSuccess && !wrong;
      passed += t12;
      if (!t12) { IOLockLock(turnLock); if (turner) turner->dead = true; IOLockUnlock(turnLock); }      // the display's frames stay with the CPU
      note("selftest 12 (the display's turn): %s; rc %#x, %u pixels wrong, %llu us", t12 ? "PASSED" : "FAILED", rc, wrong, ns / 1000);
      if (from) from->complete();
      if (to) to->complete();
      OSSafeReleaseNULL(from); OSSafeReleaseNULL(to);      // the turn's imports keep them
    }
  }
  OSSafeReleaseNULL(jm); OSSafeReleaseNULL(dm);
  gated([&]() -> IOReturn {
    if (jobBo.handle) ctx->boFree(jobBo.handle);
    if (dataBo.handle) ctx->boFree(dataBo.handle);
    ctx->close();
    ctx->release();
    return kIOReturnSuccess;
  });
  note("GPUTEST: DRIVER %s, %u of %u self-tests passed", ok && passed == tests ? "PASSED" : "FAILED", passed, tests);
}
