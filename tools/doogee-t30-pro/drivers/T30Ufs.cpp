// SPDX-License-Identifier: BSD-2-Clause-Patent
// The T30 Pro's storage (UFS, controller "mediatek,mt8183-ufshci" of the MT6789) as an IOKit disk. Read only, unless
// t30-ufs-write=1 is given: then WRITE(10) and SYNCHRONIZE CACHE, and writes only inside the window (mayWrite, scsi). No other command that changes
// stored data (no UNMAP, FORMAT, MODE SELECT, no descriptor or attribute write); the one flag it sets, fDeviceInit, is the standard's
// "finish your start" and is not stored.
// Written from the standards (JESD223 UFSHCI, JESD220 UFS), the tablet's own ufs-mediatek-mod.ko (secure calls, vendor registers) and the
// experience of HelioDarwin's driver for the same chip (github.com/squeeeezy/HelioDarwin, xnu/patches/0141, 0151, 0186).
//
// Boot arguments (nothing happens without the first):
//   t30-ufs=1           start the controller
//   t30-ufs-base=ADDR   registers, default 0x11270000
//   t30-ufs-mtk=0       leave out everything that is MediaTek's, and the speed change (QEMU's controller)
//   t30-ufs-rst=1       use the chip's reset lines from the first attempt on, as the vendor driver does
//   t30-ufs-fail=N      pretend that the first N attempts to start failed (test of the repeat)
//   t30-ufs-check=LIST  read NAME[:OFFSET_MIB:LENGTH_MIB]/SHA256_START,... and compare (names from the partition table)
//   t30-ufs-again=N     show the driver's messages again every N seconds
//   t30-ufs-disk=1      publish the disk (after the check, and only if that was right)
//   t30-ufs-window=NAME:OFFSET_MIB:LENGTH_MIB   publish only this part of a partition, as a disk of its own; nothing else can be reached through it
//   t30-ufs-cow=MIB     accept writes to the window and keep them in memory, at most so much, until the restart; the flash chip never sees them
//   t30-ufs-write=1     write to the window, if it holds a disk of ours and, in "super", Android's tables do not use it
//   t30-ufs-log=1       with t30-ufs-write: save the kernel's console text (pstore-console=) in the last 8 MiB of the window, one of 8 places per start
//                       (tools/ufs-log.py reads it). Not there: what comes before the storage runs, if the memory of it was overwritten.
//                       A panic's text: the last 16 blocks of the place are kept for it (the console's last 60 KiB, written through at the panic)
//   t30-ufs-wtest=OFFSET_MIB:LENGTH_MIB   write test in this part of the window (OVERWRITES it; it must lie behind our disk), before publishing
//   t30-ufs-stop=0      with t30-ufs-write: do not power the chip down at shutdown (only flush)
//   t30-ufs-fault=N     test of the repair: every Nth command after the disk is published is treated as unanswered while it still runs, at most
//                       t30-ufs-faults=K times (default 3); t30-ufs-fault-op=OPCODE counts only SCSI commands with that opcode (42 WRITE(10),
//                       53 SYNCHRONIZE CACHE)
//   t30-ufs-irq=N       GIC interrupt number of the controller (INTID; default 169 = SPI 137, the tablet's; QEMU's PCI controller in slot 1: 36).
//                       0: no interrupt, only polling as before
//   t30-ufs-stack=N     every N seconds, if it changed: the least kernel stack (16 KiB a thread) left when a command started, with that thread's
//                       callers (kernel addresses, as in the collection's .syms)
//   t30-ufs-gicd=ADDR   (diagnosis) the GIC distributor's address: its control register and the line's pending and enable bits are shown
//                       with the start test's interrupt line (tablet 0xc000000, QEMU virt 0x8000000)
//   t30-ufs-spin=US     how long a command is watched by spinning before its thread sleeps (default 30 with the interrupt, 150 without)
//
// Waiting for a command: a short spin, then the thread sleeps until the controller's interrupt (transfer done or a fatal error) wakes it, with
// a slow poll as a backstop (every 2 ms; every 100 us without the interrupt). If the interrupt never came during the start test, the driver
// goes back to polling. The handler (ArmCpu's armcpu_spi_attach, primary interrupt context, before the EOI) only clears the done bit,
// masks fatal errors (left in IS for the waiting thread, which repairs) and wakes the threads whose commands have finished.
//
// After the start, a command that fails fatally (controller error or no answer within 5 s) is repaired as Linux's ufshcd does: the controller
// is stopped first (so it writes to no memory any more), every other running command fails and is repeated by its caller, and new ones wait
// while the whole start (chip reset, link, speed) is done again. At most kMaxRepairs times per start; after that the controller stays off.
//
// At an orderly shutdown or restart (systemWillShutdown, after the file systems are done) the saved log gets its last text, the chip's cache
// is flushed, and then the chip is powered down (START STOP UNIT to the device's well-known unit, as Linux's ufshcd does at every shutdown,
// Android's on this tablet included): from then on every command is refused and counted. If the power-down fails, later writes are written
// through. A restart without the kernel's shutdown (watchdog, panic) gets none of that, except one thing: at a panic (IOPlatformPanicAction)
// the chip's cache is flushed, through a list entry kept for that alone, polling only (no lock may be taken and nothing may wait there).
// t30-ufs-panic-flush=0 leaves that out.
#include <IOKit/IOLib.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <IOKit/storage/IOStorageProtocolCharacteristics.h>
#include <libkern/crypto/sha2.h>
#include <libkern/libkern.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <libkern/OSDebug.h>
#include <sys/proc.h>
#include <stdarg.h>
#include "RootVolume.h"
#include "LogCursor.h"      // from the OnePlus project

extern "C" void flush_dcache64(addr64_t address, unsigned count, int physical);
// GIC SPIs, from the kernel's ArmCpu (the OnePlus project): weak, so that a kernel without it leaves the driver polling
extern "C" __attribute__((weak)) IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context, uint32_t *readback, uint64_t *router);
extern "C" __attribute__((weak)) uint64_t armcpu_spi_count(uint32_t intid);
extern "C" __attribute__((weak)) volatile uint64_t armcpu_spi_unhandled;      // ArmCpu: SPIs that came without a handler, and the last one's INTID
extern "C" __attribute__((weak)) volatile uint32_t armcpu_spi_unhandled_id;
// the bytes left on the current kernel stack (the kernel's Unsupported KPI); weak like the above, for t30-ufs-stack
extern "C" __attribute__((weak)) vm_offset_t ml_stack_remaining(void);

namespace {
constexpr uint32_t kBlock = 4096, kMaxTransfer = 1 << 20, kMaxSegment = 256 << 10, kLine = 64;
constexpr uint32_t kLogSlots = 8, kLogSlot = 256, kLogBlocks = kLogSlots * kLogSlot;      // the saved logs, 1 MiB each, at the end of the window
constexpr uint32_t kPanicBlocks = 16;           // the end of each log's place: { "T30PANIC", start, bytes, us, saves }, then the console's last text
constexpr uint32_t kPerChunk = 256;              // blocks in each 1 MiB of changes
constexpr unsigned kSlots = 16, kStride = 2;    // see Slot::request
constexpr unsigned kPanicSlot = kSlots - 1;     // only for the flush at a panic; the others share the rest
constexpr uint32_t kResponseAt = 512, kSegmentsAt = 1024, kMaxSegments = (4096 - kSegmentsAt) / 16;
constexpr unsigned kSegmentLists = kPanicSlot;  // moveBlocks' segment lists (3 KiB each), one for each slot it can use: see takeList
constexpr uint8_t kDeviceUnit = 0xd0;
constexpr uint32_t kMaxRepairs = 8;            // the UFS device well-known unit (SCSI 0xc150) as a UPIU unit number

enum : uint32_t {      // registers
  CAP = 0x00, VER = 0x08, IS = 0x20, IE = 0x24, HCS = 0x30, HCE = 0x34, UECPA = 0x38, UECDL = 0x3c, UTRLBA = 0x50, UTRLBAU = 0x54, UTRLDBR = 0x58,
  UTRLCLR = 0x5c, UTRLRSR = 0x60, UTMRLBA = 0x70, UTMRLBAU = 0x74, UTMRLRSR = 0x80, UICCMD = 0x90, ARG1 = 0x94, ARG2 = 0x98, ARG3 = 0x9c,
  MTK_XOUFS = 0x140, MTK_REFCLK = 0x144,
  IS_UTRCS = 1, IS_UPMS = 1 << 4, IS_UCCS = 1 << 10, IS_FATAL = 0x71800,      // device, UTP, controller, bus and crypto errors
  HCS_DEVICE = 1, HCS_LISTS = 6, HCS_UIC = 8,
};
enum : uint32_t { DME_GET = 1, DME_SET = 2, DME_PEER_GET = 3, DME_LINKSTARTUP = 0x16 };

struct Request { uint32_t control, r1, status, r3, commandLow, commandHigh, response, segments; };
struct Segment { uint64_t address; uint32_t reserved, lengthMinus1; };
static_assert(sizeof(Request) == 32 && sizeof(Segment) == 16, "layout");

inline void barrier() { __asm__ volatile("dsb sy" ::: "memory"); }

// The secure firmware's UFS service
uint64_t secure(uint64_t command, uint64_t value)
{
  register uint64_t x0 __asm__("x0") = 0xc2000276, x1 __asm__("x1") = command, x2 __asm__("x2") = value, x3 __asm__("x3") = 0;
  register uint64_t x4 __asm__("x4") = 0, x5 __asm__("x5") = 0, x6 __asm__("x6") = 0, x7 __asm__("x7") = 0;
  __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7) ::
                   "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
  return x0;
}

uint64_t after(uint64_t us) { uint64_t t; clock_interval_to_deadline(static_cast<uint32_t>(us), NSEC_PER_USEC, &t); return t; }
uint32_t number(const char *name, uint32_t other) { uint32_t v; return PE_parse_boot_argn(name, &v, sizeof(v)) ? v : other; }
uint64_t big(const uint8_t *p, int n) { uint64_t v = 0; while (n--) v = v << 8 | *p++; return v; }
// Also kept, and shown again every t30-ufs-again seconds: on the tablet other lines push the first ones off the screen
char kept[3000];
volatile SInt32 keptBytes;
__attribute__((format(printf, 1, 2))) void note(const char *format, ...)
{
  char line[256]; va_list list;
  va_start(list, format); const int n = vsnprintf(line, sizeof(line), format, list); va_end(list);
  IOLog("%s", line);
  if (n <= 0 || n >= static_cast<int>(sizeof(line))) return;
  const SInt32 at = OSAddAtomic(n, &keptBytes);
  if (at >= 0 && at + n < static_cast<SInt32>(sizeof(kept))) memcpy(kept + at, line, static_cast<size_t>(n));
}
void again(void *seconds, wait_result_t)
{
  for (;;) {
    IOSleep(static_cast<unsigned>(reinterpret_cast<uintptr_t>(seconds)) * 1000);
    IOLog("\n==== T30Ufs, summary ====\n");
    for (const char *p = kept; *p;) { const char *e = p; while (*e && *e != '\n') e++; IOLog("%.*s\n", static_cast<int>(e - p), p); p = *e ? e + 1 : e; }
    IOLog("==== end ====\n");
  }
}
void setBig(uint8_t *p, uint64_t v, int n) { while (n--) { p[n] = static_cast<uint8_t>(v); v >>= 8; } }
}

class T30Ufs : public IOBlockStorageDevice {
  OSDeclareDefaultStructors(T30Ufs)
  IOMemoryMap *map;
  volatile uint8_t *regs;
  IOBufferMemoryDescriptor *lists, *bounce;
  uint8_t *memory;
  uint64_t memoryAt;
  IOLock *slotLock, *bounceLock;
  uint32_t busy;
  bool mtk, dead;
  uint8_t lun;
  uint64_t blocks;
  // counters for the test: a retry that works must not hide a problem
  volatile uint32_t commands, retries, errors, linkErrors, inFlight, mostInFlight;
  // writes the chip may still hold in its cache only: cached - covered. Both only grow, so flushes at the same time cannot miscount
  volatile uint32_t cached, covered;        // WRITE(10) without FUA done; of those, how many a finished flush is known to cover
  uint32_t unflushed() const { return cached - covered; }
  volatile bool closing, logRunning;
  bool stopped;                             // the chip is (being) powered down: no command but that one; under slotLock
  // repair: while `repairing` (under slotLock) only `repairer` may start commands. `generation` grows at each controller stop, so that a
  // command started before it knows it was lost. `ready`: the start is done (before it, a failure ends the attempt as always)
  IOLock *repairLock;
  bool repairing, ready;
  thread_t repairer;
  volatile uint32_t generation, repairs, faultEvery, faultsLeft, faultOp, faultSeen;
  volatile bool faultArmed;      // from the publication on
  void repair(uint32_t lost);
  bool unitReady();
  volatile uint32_t refused;                // commands refused after that
  void close(const char *why);
  void powerDown();
  volatile bool panicked;
  void panicFlush();
  // the panic's text: set up by saveLog (panicPlace last); written by polling, as the flush
  const volatile uint32_t *panicRing;
  uint32_t panicRingCap, panicSaves;
  uint64_t panicNumber, panicBufferAt;
  uint8_t *panicBytes;
  volatile uint64_t panicPlace;
  bool panicCommand(const uint8_t cdb[16], uint32_t bytes, unsigned &us);
  void panicSave(const char *when);
  // the interrupt: irqOn while IE is set and the handler attached; armed = list entries with a command whose thread may sleep
  uint32_t irq, spinUs;
  volatile bool irqOn;
  volatile uint32_t armed, irqCalls, irqWakes, backstopFinds, sleeps;
  static void interrupt(void *self) { static_cast<T30Ufs *>(self)->onInterrupt(); }
  void onInterrupt();
  void interruptsOn() { if (irqOn) write(IE, IS_UTRCS | IS_FATAL); }
  void attachInterrupt();

  uint32_t read(uint32_t at) { uint32_t v = *reinterpret_cast<volatile uint32_t *>(regs + at); __asm__ volatile("dmb oshld" ::: "memory"); return v; }
  void write(uint32_t at, uint32_t v) { barrier(); *reinterpret_cast<volatile uint32_t *>(regs + at) = v; }
  bool wait(uint32_t at, uint32_t mask, uint32_t want, uint32_t us);
  bool uic(uint32_t command, uint16_t attribute = 0, uint32_t *value = nullptr);
  bool set(uint16_t attribute, uint32_t value) { return uic(DME_SET, attribute, &value); }
  void state(const char *why);
  bool bringUp(bool resetLines, bool fast);
  bool fastLink();
  IOReturn command(const uint8_t request[32], unsigned data, const Segment *segments, unsigned count, uint8_t *response, uint32_t responseBytes);
  IOReturn query(uint8_t opcode, uint8_t what, uint8_t index, uint32_t *value, uint8_t *data, uint32_t bytes);
  IOReturn scsi(const uint8_t cdb[16], uint32_t bytes, const Segment *segments, unsigned count, uint8_t *sense = nullptr, int unit = -1);
  bool findDisk();
  IOReturn moveBlocks(IOMemoryDescriptor *buffer, uint64_t block, uint64_t count, uint64_t offset, bool out, bool through);
  IOReturn moveBlocks(Segment *s, IOMemoryDescriptor *buffer, uint64_t block, uint64_t count, uint64_t offset, bool out, bool through);
  // A segment list is 3 KiB: too much for the caller's 16 KiB kernel stack, which under a page fault and APFS is mostly used already
  // (QEMU vkm8-q1: a stack overflow during exec, 2026-12-21). So the lists are kept here, and a caller waits for one only when all are taken.
  Segment *segmentLists;
  uint32_t listsBusy;                       // under listLock
  IOLock *listLock;
  Segment *takeList();
  void giveList(Segment *list);
  // t30-ufs-stack: the least kernel stack left at the start of a command and who called (written by noteStack, shown by stackThread)
  static constexpr unsigned kStackCallers = 16;
  volatile uint32_t leastStack, stackShown;
  volatile bool stackBusy;
  uint32_t stackEvery, stackDepth;
  uint8_t stackOp;
  int stackPid;
  char stackName[17];
  void *stackCallers[kStackCallers];
  void noteStack(const uint8_t request[32]);
  void showStack();
  static void stackThread(void *self, wait_result_t) { T30Ufs *u = static_cast<T30Ufs *>(self); for (;;) { IOSleep(u->stackEvery * 1000); u->showStack(); } }
  IOReturn readBlocks(IOMemoryDescriptor *buffer, uint64_t block, uint64_t count, uint64_t offset = 0) { return moveBlocks(buffer, block, count, offset, false, false); }
  bool partition(const char *name, uint64_t *first, uint64_t *end);
  // what is published, in blocks, and the changes to it: changed[block] is 0 or 1 + the number of the 4 KiB piece that has the new contents
  uint64_t windowAt, windowBlocks;
  IOLock *changeLock;
  uint32_t *changed, changedCount, changedLimit;
  uint8_t **pieces;
  uint8_t *piece(uint32_t n) { return pieces[n / kPerChunk] + static_cast<uint64_t>(n % kPerChunk) * kBlock; }
  IOReturn readChanged(IOMemoryDescriptor *buffer, uint64_t block, uint64_t count);
  IOReturn keepChange(IOMemoryDescriptor *buffer, uint64_t block, uint64_t count);
  bool window();
  bool writable;
  bool mayWrite(const char *name, uint64_t first);
  bool writeTest();
  uint64_t diskEnd;      // of our disk, in blocks of the window
  static void logThread(void *self, wait_result_t) { T30Ufs *u = static_cast<T30Ufs *>(self); u->saveLog(); __atomic_store_n(&u->logRunning, false, __ATOMIC_RELEASE); }
  void saveLog();
  struct Writer;
  static void writerThread(void *, wait_result_t);
  IOReturn flush();
  bool check();
  void publish();
  static void checkThread(void *self, wait_result_t) { T30Ufs *u = static_cast<T30Ufs *>(self); if (u->check()) u->publish(); }
  struct Reader;
  static void readerThread(void *, wait_result_t);
public:
  bool start(IOService *provider) override;
  void systemWillShutdown(IOOptionBits specifier) override { close(specifier == kIOMessageSystemWillRestart ? "restart" : "power off"); IOBlockStorageDevice::systemWillShutdown(specifier); }
  IOReturn setPowerState(unsigned long, IOService *) override { return kIOPMAckImplied; }
  IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4) override
  {
    if (name && name->isEqualTo("IOPlatformPanicAction")) {
      const uintptr_t m = reinterpret_cast<uintptr_t>(p2);      // p1 is the priority, p2 the message
      if (m == kPEPanicBegin || m == kPEPanicDiagnosticsDone || m == kPEPanicSync || m == kPEPanicRestartCPU || m == kPEPanicEnd) panicFlush();
      if (m == kPEPanicSync) panicSave("sync"); else if (m == kPEPanicDiagnosticsDone) panicSave("diagnostics done");      // the text is there by now
      else if (m == kPEPanicEnd) panicSave("end"); else if (m == kPEPanicRestartCPU) panicSave("restart");
      return kIOReturnSuccess;
    }
    return IOBlockStorageDevice::callPlatformFunction(name, wait, p1, p2, p3, p4);
  }
  IOReturn doEjectMedia() override { return kIOReturnUnsupported; }
  IOReturn doFormatMedia(UInt64) override { return kIOReturnUnsupported; }
  UInt32 doGetFormatCapacities(UInt64 *, UInt32) const override { return 0; }
  char *getVendorString() override { return const_cast<char *>("T30"); }
  char *getProductString() override { return const_cast<char *>("UFS"); }
  char *getRevisionString() override { return const_cast<char *>("1.0"); }
  char *getAdditionalDeviceInfoString() override { return const_cast<char *>(""); }
  IOReturn reportBlockSize(UInt64 *value) override { *value = kBlock; return kIOReturnSuccess; }
  IOReturn reportEjectability(bool *value) override { *value = false; return kIOReturnSuccess; }
  IOReturn reportMaxValidBlock(UInt64 *value) override { *value = windowBlocks - 1; return kIOReturnSuccess; }
  IOReturn reportMediaState(bool *present, bool *changed) override { *present = true; if (changed) *changed = false; return kIOReturnSuccess; }
  IOReturn reportRemovability(bool *value) override { *value = false; return kIOReturnSuccess; }
  IOReturn reportWriteProtection(bool *value) override { *value = !changed && !writable; return kIOReturnSuccess; }
  IOReturn doSynchronizeCache() override { return flush(); }
  IOReturn doSynchronize(UInt64, UInt64, IOOptionBits) override { return flush(); }
  IOReturn getWriteCacheState(bool *value) override { *value = writable; return kIOReturnSuccess; }
  IOReturn setWriteCacheState(bool) override { return kIOReturnUnsupported; }
  IOReturn doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 count, IOStorageAttributes *, IOStorageCompletion *done) override;
};
OSDefineMetaClassAndStructors(T30Ufs, IOBlockStorageDevice)

// ---- controller ----

bool T30Ufs::wait(uint32_t at, uint32_t mask, uint32_t want, uint32_t us)
{
  for (uint64_t end = after(us); (read(at) & mask) != want; IODelay(10)) if (mach_absolute_time() > end) return false;
  return true;
}

void T30Ufs::state(const char *why)
{
  note("T30Ufs: %s: HCE %#x HCS %#x IS %#x doorbell %#x, link errors %#x %#x\n", why, read(HCE), read(HCS), read(IS), read(UTRLDBR), read(UECPA), read(UECDL));
  if (mtk) note("T30Ufs: clock register %#x, %#x\n", read(MTK_REFCLK), read(MTK_XOUFS));
}

bool T30Ufs::uic(uint32_t cmd, uint16_t attribute, uint32_t *value)
{
  if (!wait(HCS, HCS_UIC, HCS_UIC, 500000)) { note("T30Ufs: link command %#x: not ready\n", cmd); return false; }
  write(IS, IS_UCCS);
  write(ARG1, static_cast<uint32_t>(attribute) << 16); write(ARG2, 0); write(ARG3, value && cmd == DME_SET ? *value : 0);
  write(UICCMD, cmd);
  if (!wait(IS, IS_UCCS, IS_UCCS, 500000)) { note("T30Ufs: link command %#x (%#x): no answer\n", cmd, attribute); return false; }
  write(IS, IS_UCCS);
  if (uint32_t result = read(ARG2) & 0xff) { note("T30Ufs: link command %#x (%#x): error %u\n", cmd, attribute, result); return false; }
  if (value && cmd != DME_SET) *value = read(ARG3);
  return true;
}

bool T30Ufs::bringUp(bool resetLines, bool fast)
{
  state("as the bootloader left it");
  if (mtk && (read(MTK_REFCLK) & 3) != 3) {
    secure(8, 1); write(MTK_REFCLK, 1);
    if (!wait(MTK_REFCLK, 3, 3, 3000)) { state("no reference clock"); return false; }
  }
  // Always from the beginning: going on with the bootloader's link failed every time on HelioDarwin's device.
  write(IE, 0); write(HCE, 0);
  if (!wait(HCE, 1, 0, 1000000)) { state("does not switch off"); return false; }
  if (mtk) {
    secure(2, 0); IODelay(15); secure(2, 1); IOSleep(15);       // the flash chip's reset line
    if (resetLines) {
      if (IODeviceMemory *infra = IODeviceMemory::withRange(0x10001000, 0x1000)) {
        if (IOMemoryMap *m = infra->map(kIOMapInhibitCache)) {
          static const struct { uint16_t at; uint8_t bit; } lines[] = { { 0x130, 15 }, { 0x150, 21 }, { 0x140, 7 } };   // controller, crypto, link
          volatile uint8_t *r = reinterpret_cast<volatile uint8_t *>(m->getVirtualAddress());
          for (auto &l : lines) { barrier(); *reinterpret_cast<volatile uint32_t *>(r + l.at) = 1u << l.bit; }
          IODelay(110);
          for (int i = 2; i >= 0; i--) { barrier(); *reinterpret_cast<volatile uint32_t *>(r + lines[i].at + 4) = 1u << lines[i].bit; }
          barrier(); m->release();
        }
        infra->release();
      }
    }
    write(MTK_XOUFS, read(MTK_XOUFS) | 0x80);
  }
  write(HCE, 1); IOSleep(1);
  if (!wait(HCE, 1, 1, 1000000) || !wait(HCS, HCS_UIC, HCS_UIC, 1000000)) { state("does not switch on"); return false; }
  if (mtk) {
    uint32_t v = 0;
    if (!set(0xd0a8, 0) || !set(0x155e, 0) || !uic(DME_GET, 0xd0a6, &v) || !set(0xd0a6, v & ~0x40u)) { state("link settings refused"); return false; }
  }
  bool up = false;
  for (int i = 0; i < 3 && !up; i++) {
    up = uic(DME_LINKSTARTUP) && (read(HCS) & HCS_DEVICE);
    if (!up) { write(IS, read(IS)); IOSleep(1); }
  }
  if (!up) { state("no link to the flash chip"); return false; }
  read(UECPA); read(UECDL); write(IS, read(IS));        // reading clears the errors of the start
  write(UTRLBA, static_cast<uint32_t>(memoryAt)); write(UTRLBAU, static_cast<uint32_t>(memoryAt >> 32));
  write(UTMRLBA, static_cast<uint32_t>(memoryAt + 1024)); write(UTMRLBAU, static_cast<uint32_t>((memoryAt + 1024) >> 32));
  write(UTMRLRSR, 1); write(UTRLRSR, 1);
  if (!wait(HCS, HCS_LISTS, HCS_LISTS, 1000000) || read(UTRLBA) != static_cast<uint32_t>(memoryAt) || read(UTRLBAU) != static_cast<uint32_t>(memoryAt >> 32)) {
    state("does not take the request list"); return false;
  }
  interruptsOn();      // in a repair (at the first start the interrupt is attached later)
  uint8_t nop[32] = {}, answer[32];
  IOReturn error = kIOReturnError;
  for (int i = 0; i < 10 && error; i++) { if (i) IOSleep(1); error = command(nop, 0, nullptr, 0, answer, sizeof(answer)); }
  if (error || (answer[0] & 0x3f) != 0x20) { state("the flash chip does not answer"); return false; }
  uint32_t flag = 1;
  if (query(6, 1, 0, nullptr, nullptr, 0)) { state("fDeviceInit refused"); return false; }
  for (int i = 0; i < 1500; i++) { if (query(5, 1, 0, &flag, nullptr, 0) || !(flag & 1)) break; IOSleep(1); }
  if (flag & 1) { state("the flash chip does not finish its start"); return false; }
  if (mtk && fast && !fastLink()) state("speed change failed, going on slowly");
  errors = 0; retries = 0;       // the first commands may fail while the chip wakes up
  return true;
}

// From the slow start mode to the fastest gear both sides have; the bootloader uses gear 3, rate B
bool T30Ufs::fastLink()
{
  uint32_t tx, rx, ours, theirs;
  if (!uic(DME_GET, 0x1561, &tx) || !uic(DME_GET, 0x1581, &rx) || !uic(DME_GET, 0x1587, &ours) || !uic(DME_PEER_GET, 0x1587, &theirs)) return false;
  const uint32_t gear = IOMin(min(ours, theirs), 3u);
  note("T30Ufs: lanes out %u in %u, gears %u and %u\n", tx, rx, ours, theirs);
  if (!tx || !rx || !gear) return false;
  if (!set(0x1583, gear) || !set(0x1580, rx) || !set(0x1584, 1) || !set(0x1568, gear) || !set(0x1560, tx) || !set(0x1569, 1) || !set(0x156a, 2)) return false;
  write(IS, IS_UPMS);
  if (!set(0x1571, 0x11) || !wait(IS, IS_UPMS, IS_UPMS, 500000)) return false;
  write(IS, IS_UPMS);
  const uint32_t result = read(HCS) >> 8 & 7;
  note("T30Ufs: gear %u, rate B, %u lanes: %s (%u)\n", gear, rx, result == 1 ? "on" : "FAILED", result);
  return result == 1;
}

// ---- commands ----

// data: 0 none, 1 to the chip, 2 from the chip
IOReturn T30Ufs::command(const uint8_t request[32], unsigned data, const Segment *segments, unsigned count, uint8_t *response, uint32_t responseBytes)
{
  if (stackEvery) noteStack(request);
  if (dead) return kIOReturnNotReady;
  const bool mine = repairer == current_thread();
  unsigned slot = 0;
  IOLockLock(slotLock);
  while (repairing && !mine) IOLockSleep(slotLock, &busy, THREAD_UNINT);
  if (dead) { IOLockUnlock(slotLock); return kIOReturnNotReady; }
  if (stopped && request[2] != kDeviceUnit) {
    IOLockUnlock(slotLock);
    if (OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&refused)) == 0) note("T30Ufs: command %#x/%#x after the power-down: refused\n", request[0], request[16]);
    return kIOReturnNotReady;
  }
  while (busy == (1u << kPanicSlot) - 1) IOLockSleep(slotLock, &busy, THREAD_UNINT);
  while (busy >> slot & 1) slot++;
  busy |= 1u << slot;
  inFlight = inFlight + 1; if (inFlight > mostInFlight) mostInFlight = inFlight;
  const uint32_t started = generation;
  IOLockUnlock(slotLock);

  // A request is 32 bytes and a cache line 64. Two requests in one line would overwrite each other's results: cleaning one writes back an
  // old copy of the other. So only every second entry of the list is used.
  const uint32_t entry = slot * kStride, bit = 1u << entry;
  Request *r = reinterpret_cast<Request *>(memory) + entry;
  const uint64_t requestAt = memoryAt + entry * sizeof(Request), commandAt = memoryAt + kBlock * (1 + slot);
  uint8_t *c = memory + kBlock * (1 + slot);
  bzero(c, kSegmentsAt); memcpy(c, request, 32); c[3] = static_cast<uint8_t>(slot);
  if (count) memcpy(c + kSegmentsAt, segments, count * sizeof(Segment));
  bzero(r, sizeof(*r));
  r->control = 1u << 28 | data << 25 | 1u << 24; r->status = 0xf;      // bit 24: raise UTRCS when done (as Linux's UTP_REQ_DESC_INT_CMD)
  r->commandLow = static_cast<uint32_t>(commandAt); r->commandHigh = static_cast<uint32_t>(commandAt >> 32);
  r->response = kResponseAt / 4 << 16 | 512 / 4; r->segments = count ? kSegmentsAt / 4 << 16 | count : 0;
  flush_dcache64(commandAt, kBlock, TRUE); flush_dcache64(requestAt, kLine, TRUE);
  for (unsigned i = 0; i < count; i++) flush_dcache64(segments[i].address, segments[i].lengthMinus1 + 1, TRUE);
  __atomic_or_fetch(&armed, bit, __ATOMIC_ACQ_REL);
  write(UTRLDBR, bit);
  OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&commands));
  // test of the repair: this command is taken for lost while the controller still works on it
  const bool fault = ready && !mine && faultEvery && faultArmed && (!faultOp || (request[0] == 1 && request[16] == faultOp)) &&
    (static_cast<uint32_t>(OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&faultSeen))) + 1) % faultEvery == 0 && static_cast<int32_t>(OSDecrementAtomic(reinterpret_cast<volatile SInt32 *>(&faultsLeft))) > 0;

  IOReturn error = kIOReturnSuccess;
  bool lost = false;      // another thread stopped the controller for a repair
  const uint64_t end = after(5000000), spin = after(spinUs);
  while (read(UTRLDBR) & bit || fault) {
    const uint64_t now = mach_absolute_time();
    const uint32_t is = read(IS);
    if (generation != started) { lost = true; error = kIOReturnAborted; break; }
    if ((is & IS_FATAL) || now > end || fault) {
      note("T30Ufs: command %#x/%#x: %s\n", request[0], request[16], fault ? "no answer (test)" : is & IS_FATAL ? "fatal error" : "no answer"); error = kIOReturnTimeout; break;
    }
    if (now < spin) { IODelay(2); continue; }
    uint64_t step; clock_interval_to_deadline(irqOn ? 2000 : 100, NSEC_PER_USEC, &step);
    if (assert_wait_deadline(r, THREAD_UNINT, step) == THREAD_WAITING) {
      // finished between the check above and assert_wait: the interrupt may have come already, so wake ourselves (only this thread waits on r)
      if (!(read(UTRLDBR) & bit) && !fault) thread_wakeup(r);
      OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&sleeps));
      if (thread_block(THREAD_CONTINUE_NULL) == THREAD_TIMED_OUT && irqOn && !(read(UTRLDBR) & bit))
        OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&backstopFinds));      // the interrupt did not wake it
    }
  }
  __atomic_and_fetch(&armed, ~bit, __ATOMIC_ACQ_REL);
  if (lost) {
  } else if (error) {
    state("command failed");
    if (!ready) {       // during the start: end this attempt, the start tries again
      write(UTRLCLR, ~bit); wait(UTRLDBR, bit, 0, 500000);
      dead = true;
      write(HCE, 0);
    } else if (mine) {  // inside a repair: that attempt fails
      write(UTRLCLR, ~bit); wait(UTRLDBR, bit, 0, 500000);
    }
  } else {
    flush_dcache64(requestAt, kLine, TRUE); flush_dcache64(commandAt + kResponseAt, 512, TRUE);
    for (unsigned i = 0; i < count; i++) flush_dcache64(segments[i].address, segments[i].lengthMinus1 + 1, TRUE);
    if (uint32_t status = reinterpret_cast<volatile Request *>(r)->status & 0xff) { if (request[0] != 0x16) note("T30Ufs: command %#x/%#x: status %#x\n", request[0], request[16], status); error = kIOReturnIOError; }
    if (response) memcpy(response, c + kResponseAt, IOMin(responseBytes, 512u));
    if (read(IS) & 4) { write(IS, 4); OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&linkErrors)); note("T30Ufs: link error corrected: %#x %#x\n", read(UECPA), read(UECDL)); }
  }
  if (error == kIOReturnTimeout && ready && !mine) {
    // The controller may still be working on this slot: it stays taken until the repair has stopped the controller.
    IOLockLock(slotLock); inFlight = inFlight - 1; IOLockUnlock(slotLock);
    repair(started);
    IOLockLock(slotLock); busy &= ~(1u << slot); IOLockWakeup(slotLock, &busy, false); IOLockUnlock(slotLock);
    return kIOReturnIOError;      // the caller repeats it
  }
  IOLockLock(slotLock); busy &= ~(1u << slot); inFlight = inFlight - 1; IOLockWakeup(slotLock, &busy, false); IOLockUnlock(slotLock);
  return lost ? kIOReturnIOError : error;
}

// Primary interrupt context, before the EOI: the line is a level, so what raised it is cleared or masked here. A fatal error stays in IS
// (the waiting thread sees it and repairs; the repair enables it again); only its enable bits go off, or the line would stay raised.
void T30Ufs::onInterrupt()
{
  irqCalls = irqCalls + 1;
  const uint32_t is = read(IS);
  if (is & IS_FATAL) write(IE, IS_UTRCS);
  if (is & IS_UTRCS) write(IS, IS_UTRCS);
  // after clearing: a command that finishes from here on raises the line again
  const uint32_t open = read(UTRLDBR), waiting = __atomic_load_n(&armed, __ATOMIC_ACQUIRE);
  for (unsigned s = 0; s < kPanicSlot; s++) {
    const uint32_t bit = 1u << (s * kStride);
    if ((waiting & bit) && (!(open & bit) || (is & IS_FATAL))) { thread_wakeup(reinterpret_cast<Request *>(memory) + s * kStride); irqWakes = irqWakes + 1; }
  }
}

void T30Ufs::attachInterrupt()
{
  if (!irq) { note("T30Ufs: no interrupt (t30-ufs-irq=0): polling\n"); return; }
  if (!armcpu_spi_attach || !armcpu_spi_count) { note("T30Ufs: the kernel has no armcpu_spi_attach: polling\n"); return; }
  write(IE, 0); write(IS, IS_UTRCS);
  uint32_t readback = 0; uint64_t router = 0;
  const IOReturn rc = armcpu_spi_attach(irq, false, interrupt, this, &readback, &router);
  if (rc != kIOReturnSuccess) { note("T30Ufs: interrupt %u not attached (%#x): polling\n", irq, rc); return; }
  irqOn = true; spinUs = number("t30-ufs-spin", 30);
  interruptsOn();
  note("T30Ufs: interrupt %u attached (level, readback %#x, route %#llx), IE %#x\n", irq, readback, router, read(IE));
}

// Stop first: after HCE 0 the controller writes no memory, so the callers of lost commands may reuse their buffers.
void T30Ufs::repair(uint32_t lost)
{
  IOLockLock(repairLock);
  if (generation != lost || dead) { IOLockUnlock(repairLock); return; }      // repaired already by another thread
  IOLockLock(slotLock); repairing = true; IOLockUnlock(slotLock);
  write(IE, 0); write(HCE, 0);
  const bool off = wait(HCE, 1, 0, 1000000);
  __atomic_add_fetch(&generation, 1, __ATOMIC_ACQ_REL);
  IOLockLock(slotLock);
  for (int i = 0; i < 100 && inFlight; i++) IOLockSleepDeadline(slotLock, &busy, after(10000), THREAD_UNINT);
  const uint32_t running = inFlight;
  IOLockUnlock(slotLock);
  const uint32_t n = __atomic_add_fetch(&repairs, 1, __ATOMIC_RELAXED);
  const uint32_t atRisk = unflushed();     // the chip's reset may drop what its cache still holds
  const uint64_t begin = mach_absolute_time();
  bool up = false;
  if (off && !running && n <= kMaxRepairs) {
    const uint32_t keep[] = { errors, retries };
    repairer = current_thread();
    for (unsigned i = 0; i < 3 && !up; i++) up = bringUp(i > 0, i < 2) && unitReady();      // as at the start
    repairer = nullptr;
    errors = keep[0]; retries = keep[1];
  }
  uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time() - begin, &ns);
  note("T30Ufs: repair %u: %s after %llu ms, %u writes were not flushed%s\n", n, up ? "done" : "FAILED, the controller stays off", ns / 1000000, atRisk,
       !off ? " (it did not stop)" : running ? " (commands still running)" : n > kMaxRepairs ? " (too many)" : "");
  IOLockLock(slotLock);
  if (!up) { dead = true; write(HCE, 0); } else interruptsOn();
  repairing = false; IOLockWakeup(slotLock, &busy, false);
  IOLockUnlock(slotLock);
  IOLockUnlock(repairLock);
}

// The first command after a reset reports the reset (UNIT ATTENTION)
bool T30Ufs::unitReady()
{
  uint8_t cdb[16] = {}, sense = 0;
  IOReturn error = kIOReturnError;
  for (int i = 0; i < 5 && (error = scsi(cdb, 0, nullptr, 0, &sense)) && sense == 6; i++);
  return !error;
}

// opcode 1 read descriptor, 5 read flag, 6 set flag (used for fDeviceInit only)
IOReturn T30Ufs::query(uint8_t opcode, uint8_t what, uint8_t index, uint32_t *value, uint8_t *data, uint32_t bytes)
{
  uint8_t q[32] = {}, answer[512];
  q[0] = 0x16; q[5] = opcode == 6 ? 0x81 : 1; q[12] = opcode; q[13] = what; q[14] = index; setBig(q + 18, bytes, 2);
  if (IOReturn error = command(q, 0, nullptr, 0, answer, sizeof(answer))) return error;
  if ((answer[0] & 0x3f) != 0x36 || answer[6]) return kIOReturnDeviceError;
  if (value) *value = static_cast<uint32_t>(big(answer + 28, 4));
  if (data) { bzero(data, bytes); memcpy(data, answer + 32, IOMin(static_cast<uint32_t>(big(answer + 10, 2)), bytes)); }
  return kIOReturnSuccess;
}

IOReturn T30Ufs::scsi(const uint8_t cdb[16], uint32_t bytes, const Segment *segments, unsigned count, uint8_t *sense, int unit)
{
  uint8_t c[32] = {}, answer[64];
  const bool out = cdb[0] == 0x2a;
  if (out) {     // the last check before a write, whoever asks for it
    const uint64_t at = big(cdb + 2, 4), n = big(cdb + 7, 2);
    if (!writable || !windowAt || !n || at < windowAt || at + n > windowAt + windowBlocks || bytes != n * kBlock) { note("T30Ufs: REFUSED a write to block %llu\n", at); return kIOReturnNotPermitted; }
  }
  c[0] = 1; c[1] = !bytes ? 0 : out ? 0x20 : 0x40; c[2] = unit < 0 ? lun : static_cast<uint8_t>(unit); setBig(c + 12, bytes, 4); memcpy(c + 16, cdb, 16);
  if (IOReturn error = command(c, !bytes ? 0 : out ? 1 : 2, segments, count, answer, sizeof(answer))) return error;
  const uint8_t key = answer[7] ? answer[36] & 0xf : 0;
  if (sense) *sense = key;
  if ((answer[0] & 0x3f) == 0x21 && !answer[7] && !big(answer + 12, 4)) return kIOReturnSuccess;        // and all bytes came
  if (key != 6) note("T30Ufs: SCSI %#x: answer %#x status %#x sense %#x/%#x/%#x missing %u\n", cdb[0], answer[0], answer[7], key, answer[46], answer[47], static_cast<uint32_t>(big(answer + 12, 4)));
  return kIOReturnIOError;
}

// The unit with the partition table: the largest one that is not a boot unit (unit 2 on the tablet)
bool T30Ufs::findDisk()
{
  uint8_t d[64];
  for (uint8_t i = 0; i < 8; i++) {
    if (query(1, 2, i, nullptr, d, 45) || !d[3]) continue;
    const uint64_t n = big(d + 11, 8);
    note("T30Ufs: unit %u: %llu MiB%s\n", i, n >> 8, d[4] ? ", boot" : "");
    if (d[10] == 12 && !d[4] && n > blocks) { blocks = n; lun = i; }
  }
  if (!blocks) { note("T30Ufs: no disk found\n"); return false; }
  if (!unitReady()) return false;
  uint8_t cdb[16] = {};
  cdb[0] = 0x9e; cdb[1] = 0x10; setBig(cdb + 10, 32, 4);
  const Segment s = { bounce->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone), 0, 31 };
  if (scsi(cdb, 32, &s, 1)) return false;
  const uint8_t *p = static_cast<const uint8_t *>(bounce->getBytesNoCopy());
  if (big(p, 8) + 1 != blocks || big(p + 8, 4) != kBlock) { note("T30Ufs: sizes do not agree\n"); return false; }
  note("T30Ufs: unit %u has %llu blocks\n", lun, blocks);
  return true;
}

// Only memory is written here: printing would itself take about 1 KiB of the stack it measures
void T30Ufs::noteStack(const uint8_t request[32])
{
  const uint32_t left = static_cast<uint32_t>(ml_stack_remaining());
  if (left >= __atomic_load_n(&leastStack, __ATOMIC_RELAXED) || __atomic_test_and_set(&stackBusy, __ATOMIC_ACQUIRE)) return;
  if (left < leastStack) {
    stackDepth = OSBacktrace(stackCallers, kStackCallers);
    stackOp = request[0] == 1 ? request[16] : request[0]; stackPid = proc_selfpid(); proc_selfname(stackName, sizeof(stackName));
    __atomic_store_n(&leastStack, left, __ATOMIC_RELEASE);
  }
  __atomic_clear(&stackBusy, __ATOMIC_RELEASE);
}

void T30Ufs::showStack()
{
  while (__atomic_test_and_set(&stackBusy, __ATOMIC_ACQUIRE)) IODelay(10);
  const uint32_t least = leastStack, depth = IOMin(stackDepth, kStackCallers);
  const uint8_t op = stackOp;
  const int pid = stackPid;
  char name[sizeof(stackName)];
  void *callers[kStackCallers];
  memcpy(name, stackName, sizeof(name)); name[sizeof(name) - 1] = 0; memcpy(callers, stackCallers, sizeof(callers));
  __atomic_clear(&stackBusy, __ATOMIC_RELEASE);
  if (least == ~0u || least == stackShown) return;
  stackShown = least;
  char line[kStackCallers * 17 + 1] = "";
  for (uint32_t i = 0, at = 0; i < depth && at < sizeof(line); i++)
    at += static_cast<uint32_t>(snprintf(line + at, sizeof(line) - at, " %llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(callers[i]))));
  IOLog("T30Ufs: stack: least left %u bytes at the start of a command (%#x, %s[%d]); callers:%s\n", least, op, name, pid, line);
}

Segment *T30Ufs::takeList()
{
  IOLockLock(listLock);
  while (listsBusy == (1u << kSegmentLists) - 1) IOLockSleep(listLock, &listsBusy, THREAD_UNINT);
  unsigned i = 0;
  while (listsBusy >> i & 1) i++;
  listsBusy |= 1u << i;
  IOLockUnlock(listLock);
  return segmentLists + i * kMaxSegments;
}

void T30Ufs::giveList(Segment *list)
{
  const unsigned i = static_cast<unsigned>((list - segmentLists) / kMaxSegments);
  IOLockLock(listLock); listsBusy &= ~(1u << i); IOLockWakeup(listLock, &listsBusy, true); IOLockUnlock(listLock);
}

IOReturn T30Ufs::moveBlocks(IOMemoryDescriptor *buffer, uint64_t block, uint64_t count, uint64_t offset, bool out, bool through)
{
  Segment *const s = takeList();
  const IOReturn error = moveBlocks(s, buffer, block, count, offset, out, through);
  giveList(s);
  return error;
}

IOReturn T30Ufs::moveBlocks(Segment *s, IOMemoryDescriptor *buffer, uint64_t block, uint64_t count, uint64_t offset, bool out, bool through)
{
  for (uint64_t done = 0, bytes = count * kBlock; done < bytes;) {
    uint32_t want = static_cast<uint32_t>(IOMin(bytes - done, static_cast<uint64_t>(kMaxTransfer)));
    unsigned n;
    bool direct;
    for (;; want = (want / 2 + kBlock - 1) & ~(kBlock - 1)) {     // less at once if the memory is in too many pieces
      uint32_t at = 0;
      for (n = 0, direct = true; at < want && n < kMaxSegments; n++) {
        IOByteCount length = 0;
        const uint64_t address = buffer->getPhysicalSegment(offset + done + at, &length, kIOMemoryMapperNone);
        length = IOMin(min(length, static_cast<IOByteCount>(want - at)), static_cast<IOByteCount>(kMaxSegment));
        if (!address || !length) return kIOReturnVMError;
        if ((address | length) & (kLine - 1)) { direct = false; break; }        // a shared cache line: use the spare buffer
        s[n] = { address, 0, static_cast<uint32_t>(length - 1) }; at += length;
      }
      if (!direct || at == want) break;
      if (want == kBlock) { direct = false; break; }
    }
    if (!direct) {
      want = IOMin(want, kMaxSegment); n = 1;
      IOLockLock(bounceLock);
      s[0] = { bounce->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone), 0, want - 1 };
      if (out && buffer->readBytes(offset + done, bounce->getBytesNoCopy(), want) != want) { IOLockUnlock(bounceLock); return kIOReturnVMError; }
    }
    uint8_t cdb[16] = {};
    if (out) { cdb[0] = 0x2a; cdb[1] = through ? 8 : 0; setBig(cdb + 2, block + done / kBlock, 4); setBig(cdb + 7, want / kBlock, 2); }
    else { cdb[0] = 0x88; setBig(cdb + 2, block + done / kBlock, 8); setBig(cdb + 10, want / kBlock, 4); }
    IOReturn error = kIOReturnError;
    for (int i = 0; i < 4 && error && error != kIOReturnNotPermitted && !dead; i++) { if (i) OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&retries)); error = scsi(cdb, want, s, n); }
    if (!direct) {
      if (!error && !out && buffer->writeBytes(offset + done, bounce->getBytesNoCopy(), want) != want) error = kIOReturnVMError;
      IOLockUnlock(bounceLock);
    }
    if (error) { OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&errors)); return error; }
    if (out && !through) OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&cached));
    done += want;
  }
  return kIOReturnSuccess;
}

IOReturn T30Ufs::doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 count, IOStorageAttributes *how, IOStorageCompletion *done)
{
  if (!buffer || !done || !done->action || !count || block >= windowBlocks || count > windowBlocks - block || buffer->getLength() < count * kBlock) return kIOReturnBadArgument;
  const bool in = buffer->getDirection() == kIODirectionIn;
  if (!in && ((!changed && !writable) || buffer->getDirection() != kIODirectionOut)) return kIOReturnNotWritable;
  const IOReturn error = !in && writable ? moveBlocks(buffer, windowAt + block, count, 0, true, closing || (how && (how->options & kIOStorageOptionForceUnitAccess)))
    : !in ? keepChange(buffer, block, count) : changed ? readChanged(buffer, block, count) : readBlocks(buffer, windowAt + block, count);
  IOStorage::complete(done, error, error ? 0 : count * kBlock);
  return kIOReturnSuccess;
}

// Everything written so far is safe when this returns. The chip keeps writes in a cache of its own until then.
IOReturn T30Ufs::flush()
{
  if (!writable) return kIOReturnSuccess;
  const uint8_t cdb[16] = { 0x35 };
  const uint32_t target = __atomic_load_n(&cached, __ATOMIC_ACQUIRE);      // writes done before this point are covered by this flush
  IOReturn error = kIOReturnError;
  for (int i = 0; i < 4 && error && !dead; i++) { if (i) OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&retries)); error = scsi(cdb, 0, nullptr, 0); }
  if (error) { OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&errors)); note("T30Ufs: FLUSH FAILED\n"); }
  else for (uint32_t now = __atomic_load_n(&covered, __ATOMIC_RELAXED); static_cast<int32_t>(target - now) > 0 &&
            !__atomic_compare_exchange_n(&covered, &now, target, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);) {}
  return error;
}

// Orderly shutdown: last text into the saved log, then flush. Later writes are written through (doAsyncReadWrite).
void T30Ufs::close(const char *why)
{
  if (!writable || closing) return;
  note("T30Ufs: shutdown (%s): %u writes not yet flushed, %u commands, %u repeated, %u failed, %u repairs\n", why, unflushed(), commands, retries, errors, repairs);
  if (irq) note("T30Ufs: interrupt %s: %llu, %u handler calls, %u wakes, %u sleeps, %u found by the backstop poll\n", irqOn ? "on" : "off",
                armcpu_spi_count ? armcpu_spi_count(irq) : 0, irqCalls, irqWakes, sleeps, backstopFinds);
  __atomic_store_n(&closing, true, __ATOMIC_RELEASE);
  for (int i = 0; i < 300 && __atomic_load_n(&logRunning, __ATOMIC_ACQUIRE); i++) IOSleep(10);
  const bool logBusy = __atomic_load_n(&logRunning, __ATOMIC_ACQUIRE);
  const IOReturn error = flush();
  note("T30Ufs: shutdown: flush %s, %u writes not flushed%s\n", error ? "FAILED" : "done", unflushed(), logBusy ? ", the log is still being saved" : "");
  if (!error && !logBusy && number("t30-ufs-stop", 1)) powerDown();
  IOSleep(300);      // the restart follows at once: give the live log over USB time to carry these last lines
}

// At a panic, once: SYNCHRONIZE CACHE through the panic slot, by polling. Other CPUs may have stopped anywhere, also holding our locks, so
// none is taken; commands they left running finish on their own. Not when the controller is off, being repaired or powered down.
void T30Ufs::panicFlush()
{
  if (!writable || !ready || __atomic_exchange_n(&panicked, true, __ATOMIC_ACQ_REL)) return;
  if (dead || repairing || stopped || !(read(HCE) & 1) || !number("t30-ufs-panic-flush", 1)) { printf("T30Ufs: panic: no flush (controller not usable)\n"); return; }
  const uint32_t open = unflushed();
  uint8_t cdb[16] = { 0x35 };
  unsigned us = 0;
  const bool good = panicCommand(cdb, 0, us);
  printf("T30Ufs: panic: flush %s after %u us (%u writes were not flushed)\n", good ? "done" : "FAILED", us, open);
}

// One command through the panic slot, by polling (no lock, no interrupt: bit 24 stays clear). Data: `bytes` from panicBufferAt, written.
// true: done with GOOD. us: the time it took
bool T30Ufs::panicCommand(const uint8_t cdb[16], uint32_t bytes, unsigned &us)
{
  const uint32_t entry = kPanicSlot * kStride, bit = 1u << entry;
  Request *rq = reinterpret_cast<Request *>(memory) + entry;
  const uint64_t requestAt = memoryAt + entry * sizeof(Request), commandAt = memoryAt + kBlock * (1 + kPanicSlot);
  uint8_t *c = memory + kBlock * (1 + kPanicSlot);
  us = 0;
  if (read(UTRLDBR) & bit) { printf("T30Ufs: panic: its slot is busy\n"); return false; }
  bzero(c, kBlock); c[0] = 1; c[1] = bytes ? 0x20 : 0; c[2] = lun; c[3] = static_cast<uint8_t>(kPanicSlot); setBig(c + 12, bytes, 4); memcpy(c + 16, cdb, 16);
  unsigned n = 0;
  Segment *segment = reinterpret_cast<Segment *>(c + kSegmentsAt);
  for (uint32_t done = 0; done < bytes; done += kMaxSegment, n++) {
    segment[n].address = panicBufferAt + done; segment[n].reserved = 0; segment[n].lengthMinus1 = IOMin(kMaxSegment, bytes - done) - 1;
  }
  bzero(rq, sizeof(*rq));
  rq->control = 1u << 28 | (bytes ? 1u : 0u) << 25; rq->status = 0xf;
  rq->commandLow = static_cast<uint32_t>(commandAt); rq->commandHigh = static_cast<uint32_t>(commandAt >> 32);
  rq->response = kResponseAt / 4 << 16 | 512 / 4; rq->segments = n ? kSegmentsAt / 4 << 16 | n : 0;
  flush_dcache64(commandAt, kBlock, TRUE); flush_dcache64(requestAt, kLine, TRUE);
  if (bytes) flush_dcache64(panicBufferAt, bytes, TRUE);
  write(UTRLDBR, bit);
  for (; us < 3000000 && (read(UTRLDBR) & bit) && !(read(IS) & IS_FATAL); us += 10) IODelay(10);
  flush_dcache64(requestAt, kLine, TRUE); flush_dcache64(commandAt + kResponseAt, 512, TRUE);
  const uint32_t status = reinterpret_cast<volatile Request *>(rq)->status & 0xff;
  const uint8_t *answer = c + kResponseAt;
  return !(read(UTRLDBR) & bit) && !status && (answer[0] & 0x3f) == 0x21 && !answer[7] && !big(answer + 12, 4);
}

// At a panic, from the panic callouts (sync, diagnostics done, end, restart; each time the text so far, at most 4 times): the console
// ring's last text into this start's log place, its last kPanicBlocks blocks, written through (FUA). Its own blocks: the log thread
// (stopped anywhere) never writes them.
void T30Ufs::panicSave(const char *when)
{
  const uint64_t place = __atomic_load_n(&panicPlace, __ATOMIC_ACQUIRE);
  if (!place || panicSaves >= 4 || dead || repairing || stopped || !(read(HCE) & 1)) return;
  panicSaves++;
  const uint64_t logEnd = windowAt + windowBlocks;
  if (place < logEnd - kLogBlocks || place + kPanicBlocks > logEnd) { printf("T30Ufs: panic: text not saved (place %llu)\n", place); return; }
  const uint32_t cap = panicRingCap, room = (kPanicBlocks - 1) * kBlock;
  uint32_t size = panicRing[2]; if (size > cap) size = cap;
  const uint32_t n = IOMin(size, room), from = (panicRing[1] % cap + cap - n) % cap;
  uint8_t *p = panicBytes;
  uint64_t *h = reinterpret_cast<uint64_t *>(p);
  for (uint32_t i = 0; i < n; i++) { const uint32_t x = 12 + (from + i) % cap; p[kBlock + i] = static_cast<uint8_t>(panicRing[x / 4] >> 8 * (x % 4)); }
  const uint32_t blocks = 1 + (n + kBlock - 1) / kBlock;
  bzero(p + kBlock + n, (blocks - 1) * kBlock - n);
  bzero(p, kBlock);
  uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  h[0] = 0x43494e4150303354ull; h[1] = panicNumber; h[2] = n; h[3] = ns / 1000; h[4] = panicSaves;      // "T30PANIC"
  uint8_t cdb[16] = { 0x2a, 8 };      // WRITE(10), FUA
  setBig(cdb + 2, place, 4); setBig(cdb + 7, blocks, 2);
  unsigned us = 0;
  const bool good = panicCommand(cdb, blocks * kBlock, us);
  printf("T30Ufs: panic: text %s (%u bytes, at %s) after %u us\n", good ? "saved" : "NOT saved", n, when, us);
}

// After the last flush: no new commands, wait for those still running, then power condition 3 (PowerDown, JESD220 "Power Mode Control").
// The chip keeps nothing in its cache in that state; the bootloader starts it again with its reset line, as after Android.
void T30Ufs::powerDown()
{
  IOLockLock(slotLock);
  stopped = true;
  for (int i = 0; i < 100 && inFlight; i++) IOLockSleepDeadline(slotLock, &busy, after(10000), THREAD_UNINT);
  const uint32_t running = inFlight;
  if (running) stopped = false;
  IOLockUnlock(slotLock);
  if (running) { note("T30Ufs: shutdown: not powered down, %u commands still running\n", running); return; }
  uint8_t cdb[16] = { 0x1b }, sense = 0;
  cdb[4] = 3 << 4;
  IOReturn error = kIOReturnError;
  for (int i = 0; i < 3 && error && !dead; i++) error = scsi(cdb, 0, nullptr, 0, &sense, kDeviceUnit);      // a unit attention first is normal
  if (error) { IOLockLock(slotLock); stopped = false; IOLockUnlock(slotLock); }
  note("T30Ufs: shutdown: power-down %s (sense %#x), %u commands\n", error ? "FAILED, later writes are written through" : "done", sense, commands);
}

// Is the window ours? It must hold a disk made by rootdisk/gpt.py, and no table of Android's may use a block of it (an Android update might).
bool T30Ufs::mayWrite(const char *name, uint64_t first)
{
  constexpr uint32_t bytes = 1 << 20;
  IOBufferMemoryDescriptor *b = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionIn, bytes, kBlock);
  if (!b) return false;
  const uint8_t *p = static_cast<const uint8_t *>(b->getBytesNoCopy());
  auto little = [p](uint64_t at, unsigned n) { uint64_t v = 0; if (at + n <= bytes) memcpy(&v, p + at, n); return v; };
  diskEnd = 0;
  bool ours = false, unused = strcmp(name, "super") != 0;
  if (!readBlocks(b, windowAt, 8)) {
    static const char label[] = "iBootSystemContainer";
    ours = !memcmp(p + kBlock, "EFI PART", 8) && little(kBlock + 24, 8) == 1 && little(kBlock + 32, 8) < windowBlocks && little(kBlock + 32, 8) > 8;
    diskEnd = little(kBlock + 32, 8) + 1;
    for (unsigned i = 0; i < sizeof(label); i++) ours &= little(2 * kBlock + 56 + 2 * i, 2) == static_cast<uint8_t>(label[i]);
  }
  if (!unused && !readBlocks(b, first, bytes / kBlock) && little(kBlock, 4) == 0x616c4467) {     // liblp's metadata_format.h
    const uint64_t size = little(kBlock + 40, 4), slots = little(kBlock + 44, 4);
    uint64_t used = 0, extents = 0;
    unused = slots && slots <= 4 && size && 3 * kBlock + 2 * slots * size <= bytes;
    for (uint64_t i = 0; i < 2 * slots && unused; i++) {       // the copies too
      const uint64_t h = 3 * kBlock + i * size, t = h + little(h + 8, 4) + little(h + 92, 4), n = little(h + 96, 4), each = little(h + 100, 4);
      if (little(h, 4) != 0x414c5030 || each < 24 || n > 4096 || t + n * each > h + size) { unused = false; break; }
      for (uint64_t k = 0; k < n; k++) if (!little(t + k * each + 8, 4)) { used = IOMax(used, little(t + k * each + 12, 8) + little(t + k * each, 8)); extents++; }
    }
    note("T30Ufs: Android uses super up to %llu MiB (%llu pieces)\n", used >> 11, extents);
    unused = unused && extents && used * 512 <= (windowAt - first) * kBlock;
  }
  b->release();
  if (!ours) note("T30Ufs: no disk of ours in the window\n");
  if (!unused) note("T30Ufs: Android may use the window\n");
  return ours && unused;
}

// ---- changes, in memory only ----

IOReturn T30Ufs::readChanged(IOMemoryDescriptor *buffer, uint64_t block, uint64_t count)
{
  for (uint64_t i = 0; i < count;) {
    uint64_t n = 0;
    bool moved = true;
    IOLockLock(changeLock);
    if (changed[block + i]) { moved = buffer->writeBytes(i * kBlock, piece(changed[block + i] - 1), kBlock) == kBlock; n = 1; }
    else while (i + n < count && !changed[block + i + n]) n++;
    const bool fromMemory = changed[block + i] != 0;
    IOLockUnlock(changeLock);
    if (!moved) return kIOReturnVMError;
    if (!fromMemory) if (IOReturn error = readBlocks(buffer, windowAt + block + i, n, i * kBlock)) return error;
    i += n;
  }
  return kIOReturnSuccess;
}

IOReturn T30Ufs::keepChange(IOMemoryDescriptor *buffer, uint64_t block, uint64_t count)
{
  IOReturn error = kIOReturnSuccess;
  IOLockLock(changeLock);
  for (uint64_t i = 0; i < count && !error; i++) {
    uint32_t n = changed[block + i];
    if (!n) {
      if (changedCount == changedLimit) { IOLog("T30Ufs: no room for more changes (t30-ufs-cow)\n"); error = kIOReturnNoSpace; break; }
      uint8_t *&chunk = pieces[changedCount / kPerChunk];
      if (!chunk && !(chunk = static_cast<uint8_t *>(IOMallocAligned(kPerChunk * kBlock, kBlock)))) { error = kIOReturnNoMemory; break; }
      n = changedCount + 1;
    }
    if (buffer->readBytes(i * kBlock, piece(n - 1), kBlock) != kBlock) { error = kIOReturnVMError; break; }
    if (!changed[block + i]) {
      changed[block + i] = n; changedCount++;
      if (changedCount >= kPerChunk && !(changedCount & (changedCount - 1))) IOLog("T30Ufs: %u MiB of changes in memory\n", changedCount / kPerChunk);
    }
  }
  IOLockUnlock(changeLock);
  return error;
}

// first block and the one after the last
bool T30Ufs::partition(const char *name, uint64_t *first, uint64_t *end)
{
  IOBufferMemoryDescriptor *table = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionIn, 8 * kBlock, kBlock);
  bool found = false;
  if (!table || readBlocks(table, 1, 8)) note("T30Ufs: partition table not readable\n");
  else {
    const uint8_t *t = static_cast<const uint8_t *>(table->getBytesNoCopy());
    auto little = [](const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; };
    if (memcmp(t, "EFI PART", 8) || little(t + 72) != 2) note("T30Ufs: no partition table\n");
    else {
      for (const uint8_t *e = t + kBlock; e + 128 <= t + 8 * kBlock && !found; e += 128) {
        unsigned k = 0;
        while (k < 36 && e[56 + 2 * k] && static_cast<char>(e[56 + 2 * k]) == name[k]) k++;
        if (!k || name[k] || (k < 36 && e[56 + 2 * k])) continue;
        *first = little(e + 32); *end = little(e + 40) + 1;
        found = *first < *end && *end <= blocks;
      }
      if (!found) note("T30Ufs: no partition %s\n", name);
    }
  }
  OSSafeReleaseNULL(table);
  return found;
}

// true if all of the disk is to be published, or the part that was asked for exists
bool T30Ufs::window()
{
  char text[64];
  windowAt = 0; windowBlocks = blocks;
  if (!PE_parse_boot_argn("t30-ufs-window", text, sizeof(text))) return true;
  char *p = text;
  while (*p && *p != ':') p++;
  uint64_t offset = 0, length = 0, first, end;
  if (*p) { *p++ = 0; offset = strtoul(p, &p, 10); if (*p == ':') length = strtoul(p + 1, &p, 10); }
  if (*p || !length || offset > 1 << 20 || length > 1 << 18) { note("T30Ufs: t30-ufs-window not understood\n"); return false; }     // up to 256 GiB: all of userdata
  if (!partition(text, &first, &end)) return false;
  if ((offset + length) << 8 > end - first) { note("T30Ufs: the window does not fit into %s\n", text); return false; }
  windowAt = first + (offset << 8); windowBlocks = length << 8;
  const uint32_t room = IOMin(number("t30-ufs-cow", 0), 4096u);
  if (room && length > 1 << 14) { note("T30Ufs: t30-ufs-cow needs a window of at most 16 GiB (its table is 4 bytes a block)\n"); return false; }
  if (room) {
    changeLock = IOLockAlloc(); changedLimit = room * kPerChunk;
    pieces = static_cast<uint8_t **>(IOMallocAligned(room * sizeof(*pieces), 16));
    uint32_t *table = static_cast<uint32_t *>(IOMallocAligned(windowBlocks * sizeof(*changed), kBlock));
    if (!changeLock || !pieces || !table) { note("T30Ufs: no memory for changes\n"); return false; }
    bzero(pieces, room * sizeof(*pieces)); bzero(table, windowBlocks * sizeof(*changed));
    changed = table;
  }
  if (number("t30-ufs-write", 0)) {
    if (room || windowAt + windowBlocks > UINT32_MAX || !mayWrite(text, first)) { note("T30Ufs: writing not allowed\n"); return false; }
    writable = true;
  }
  note("T30Ufs: window of %llu MiB from block %llu (%s), %s\n", length, windowAt, text, writable ? "WRITABLE" : room ? "changes stay in memory" : "read only");
  return true;
}

// ---- test ----

struct T30Ufs::Reader {
  T30Ufs *ufs; char name[40]; uint64_t block, count; uint8_t want[32]; unsigned wantBytes; uint32_t step; unsigned odd;
  bool right; uint8_t got[32]; uint64_t us; volatile uint32_t done;
};

void T30Ufs::readerThread(void *argument, wait_result_t)
{
  Reader *r = static_cast<Reader *>(argument);
  const uint64_t start = mach_absolute_time();
  // "odd": a start inside a cache line, so that the spare buffer is used
  IOBufferMemoryDescriptor *whole = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionIn, r->step + kBlock, kBlock);
  IOMemoryDescriptor *b = whole ? IOMemoryDescriptor::withAddress(static_cast<uint8_t *>(whole->getBytesNoCopy()) + r->odd, r->step, kIODirectionIn) : nullptr;
  if (b && b->prepare() == kIOReturnSuccess) {
    SHA256_CTX sha; SHA256_Init(&sha);
    uint8_t *p = static_cast<uint8_t *>(whole->getBytesNoCopy()) + r->odd;
    uint64_t at = 0;
    while (at < r->count) {
      const uint64_t n = IOMin(r->count - at, static_cast<uint64_t>(r->step / kBlock));
      memset(p, 0xee, n * kBlock);
      if (r->ufs->readBlocks(b, r->block + at, n)) break;
      SHA256_Update(&sha, p, n * kBlock); at += n;
    }
    SHA256_Final(r->got, &sha);
    r->right = at == r->count && r->wantBytes && !memcmp(r->got, r->want, r->wantBytes);
    b->complete();
  }
  OSSafeReleaseNULL(b); OSSafeReleaseNULL(whole);
  uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time() - start, &ns); r->us = ns / 1000;
  __atomic_store_n(&r->done, 1, __ATOMIC_RELEASE);
}

// true if nothing was asked for or everything was right
bool T30Ufs::check()
{
  static char list[512];
  static Reader items[8], many[8];
  unsigned n = 0, good = 0, goodMany = 0;
  if (!PE_parse_boot_argn("t30-ufs-check", list, sizeof(list))) return true;
  bool ok = true;
  for (char *p = list; *p && n < 8 && ok; n++) {
    Reader &r = items[n];
    unsigned i = 0;
    while (*p && *p != ':' && *p != '/' && *p != ',' && i < sizeof(r.name) - 1) r.name[i++] = *p++;
    uint64_t first = 0, length = 0;
    if (*p == ':') { first = strtoul(p + 1, &p, 10); if (*p == ':') length = strtoul(p + 1, &p, 10); }
    if (*p == '/') {
      auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
      for (p++; r.wantBytes < 32 && digit(p[0]) >= 0 && digit(p[1]) >= 0; p += 2) r.want[r.wantBytes++] = static_cast<uint8_t>(digit(p[0]) << 4 | digit(p[1]));
    }
    if (*p == ',') p++; else if (*p) ok = false;
    uint64_t start, end;
    if (!partition(r.name, &start, &end) || first > (end - start) >> 8 || length > (end - start) >> 8) ok = false;
    else { r.block = start + (first << 8); r.count = length ? length << 8 : end - r.block; if (r.block + r.count > end) ok = false; }
    r.ufs = this; r.step = kMaxTransfer;
  }
  if (!ok || !n) { note("T30Ufs: t30-ufs-check not understood\nUFSTEST: FAILED\n"); return false; }
  for (unsigned i = 0; i < n; i++) {
    Reader &r = items[i];
    readerThread(&r, THREAD_AWAKENED); good += r.right;
    note("UFSTEST: %s, %llu MiB from block %llu: %02x%02x%02x%02x%02x%02x%02x%02x %s, %llu MB/s\n", r.name, r.count >> 8, r.block, r.got[0], r.got[1], r.got[2], r.got[3],
      r.got[4], r.got[5], r.got[6], r.got[7], r.right ? "RIGHT" : "WRONG", r.us ? r.count * kBlock / r.us : 0);
  }
  // Eight at the same time, in pieces of 4 KiB to 1 MiB, one of them through the spare buffer
  const uint32_t before = commands;
  mostInFlight = 0;
  for (unsigned i = 0; i < 8; i++) {
    many[i] = items[i % n]; many[i].done = 0; many[i].right = false;
    static const uint32_t steps[8] = { 4096, 16384, 65536, 1 << 20, 8192, 16384, 262144, 32768 };
    many[i].step = steps[i]; many[i].odd = i == 5 ? 20 : 0;
    thread_t thread;
    if (kernel_thread_start(readerThread, &many[i], &thread) == KERN_SUCCESS) thread_deallocate(thread); else many[i].done = 1;
  }
  for (unsigned i = 0; i < 8; i++) { while (!__atomic_load_n(&many[i].done, __ATOMIC_ACQUIRE)) IOSleep(20); goodMany += many[i].right; }
  note("UFSTEST: at the same time: %u of 8 right, %u commands, up to %u at once\n", goodMany, commands - before, mostInFlight);
  note("UFSTEST: %u repeated, %u failed, %u link errors\n", retries, errors, linkErrors);
  if (irqOn) {
    const uint64_t seen = armcpu_spi_count(irq);
    note("UFSTEST: interrupt %u: %llu times (%u handler calls, %u wakes), %u sleeps, %u found by the backstop poll\n", irq, seen, irqCalls, irqWakes, sleeps, backstopFinds);
    uint64_t gicd = 0;
    if (PE_parse_boot_argn("t30-ufs-gicd", &gicd, sizeof(gicd)))
      if (IODeviceMemory *range = IODeviceMemory::withRange(gicd, 0x10000)) {
        if (IOMemoryMap *m = range->map(kIOMapInhibitCache)) {
          auto r = [&](uint32_t at) { return *reinterpret_cast<volatile uint32_t *>(m->getVirtualAddress() + at); };
          const uint32_t word = irq / 32 * 4, b = 1u << irq % 32;
          note("UFSTEST: GICD_CTLR %#x, line %u pending %u enabled %u active %u, IS %#x IE %#x\n", r(0), irq, !!(r(0x200 + word) & b), !!(r(0x100 + word) & b),
               !!(r(0x300 + word) & b), read(IS), read(IE));
          m->release();
        }
        range->release();
      }
    if (!seen || !irqCalls) {      // it never came: back to polling (the line stays enabled, harmless while IE is 0)
      irqOn = false; write(IE, 0); spinUs = number("t30-ufs-spin", 150);
      note("UFSTEST: the interrupt never came: polling (SPIs without a handler: %llu, last %u)\n", &armcpu_spi_unhandled ? armcpu_spi_unhandled : 0,
           &armcpu_spi_unhandled_id ? armcpu_spi_unhandled_id : 0);
    }
  }
  ok = good == n && goodMany == 8 && !retries && !errors;
  note("UFSTEST: %s, %u of %u parts right\n", ok ? "PASSED" : "FAILED", good, n);
  return ok;
}

// ---- the console's text, saved ----

// A place: one block { "T30LOG1", number of the start, bytes, lost bytes }, then the text. The text is safe before the block counts it.
void T30Ufs::saveLog()
{
  uint64_t at = 0, bytes = 0, number = 0;
  PE_parse_boot_argn("pstore-console", &at, sizeof(at)); PE_parse_boot_argn("pstore-console-size", &bytes, sizeof(bytes));
  if (!at || bytes < 65536 || bytes > 16 << 20 || diskEnd > windowBlocks - kLogBlocks) { note("T30Ufs: log not saved: no place or no text\n"); return; }
  IODeviceMemory *range = IODeviceMemory::withRange(at, bytes);
  IOMemoryMap *m = range ? range->map(kIOMapInhibitCache) : nullptr;
  IOBufferMemoryDescriptor *b = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut, kLogSlot * kBlock, kBlock);
  OSSafeReleaseNULL(range);
  if (!m || !b) { note("T30Ufs: log not saved: no memory\n"); OSSafeReleaseNULL(m); OSSafeReleaseNULL(b); return; }
  const volatile uint32_t *ring = reinterpret_cast<const volatile uint32_t *>(m->getVirtualAddress());      // "DBGC", write index, size, text
  uint8_t *p = static_cast<uint8_t *>(b->getBytesNoCopy());
  uint64_t *h = reinterpret_cast<uint64_t *>(p);
  constexpr uint64_t magic = 0x0031474f4c303354ull;
  const uint64_t base = windowAt + windowBlocks - kLogBlocks;
  for (unsigned i = 0; i < kLogSlots; i++) { if (readBlocks(b, base + i * kLogSlot, 1)) return; if (h[0] == magic && h[1] > number) number = h[1]; }
  // The previous start's panic record (its place's last kPanicBlocks blocks): its lines from "panic(" on, into the console once
  if (number && !readBlocks(b, base + number % kLogSlots * kLogSlot + kLogSlot - kPanicBlocks, kPanicBlocks) &&
      h[0] == 0x43494e4150303354ull && h[1] == number && h[2] <= (kPanicBlocks - 1) * kBlock) {
    const char *t = reinterpret_cast<const char *>(p + kBlock);
    const uint32_t n = static_cast<uint32_t>(h[2]);
    uint32_t at = 0;
    for (uint32_t i = 0; i + 6 <= n; i++) if ((!i || t[i - 1] == '\n') && !memcmp(t + i, "panic(", 6)) { at = i; break; }
    note("T30Ufs: start %llu panicked (record of %u bytes, %llu us after its start, save %llu); its last text:\n", number, n, h[3], h[4]);
    for (uint32_t i = at, lines = 0; i < n && lines < 60; lines++) {      // line by line: the console takes lines
      uint32_t e = i; while (e < n && t[e] != '\n' && e - i < 200) e++;
      char line[208]; memcpy(line, t + i, e - i); line[e - i] = 0;
      for (uint32_t k = 0; k < e - i; k++) if (static_cast<uint8_t>(line[k]) < 32 && line[k] != '\t') line[k] = '.';
      note("T30PANIC| %s\n", line);
      i = e < n && t[e] == '\n' ? e + 1 : e;
    }
  }
  number++;
  const uint64_t place = base + number % kLogSlots * kLogSlot;
  bzero(p, kLogSlot * kBlock); h[0] = magic; h[1] = number;
  auto us = [] { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000; };
  sm8750usb::LogCursor c;
  c.init(static_cast<uint32_t>(bytes) - 12, ring[1], ring[2], us());
  note("T30Ufs: saving the log, start %llu\n", number);
  if (IOBufferMemoryDescriptor *pb = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) |
      static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous), kPanicBlocks * kBlock, kBlock)) {      // the panic's text (kept: never freed)
    panicBytes = static_cast<uint8_t *>(pb->getBytesNoCopy()); panicBufferAt = pb->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    panicRing = ring; panicRingCap = static_cast<uint32_t>(bytes) - 12; panicNumber = number;
    if (panicBytes && panicBufferAt) __atomic_store_n(&panicPlace, place + kLogSlot - kPanicBlocks, __ATOMIC_RELEASE);
  }
  constexpr uint32_t room = (kLogSlot - 1 - kPanicBlocks) * kBlock;
  for (uint32_t have = 0; have < room;) {
    for (int i = 0; i < 50 && !closing; i++) IOSleep(10);
    const bool last = closing;      // one more round with the text up to now, then stop
    c.sync(ring[1], us());
    if (last) { IOSleep(3); c.sync(ring[1], us()); }      // text is readable one sync after it was seen (kSettleUs): all of it, the last time
    uint32_t n = IOMin(c.readable(), room - have);
    if (!n) { if (last) return; continue; }
    const uint32_t first = have / kBlock;
    for (uint32_t i = 0; i < n; i++) { const uint32_t x = 12 + c.index(c.sent + i); p[kBlock + have + i] = static_cast<uint8_t>(ring[x / 4] >> 8 * (x % 4)); }
    c.consume(n); have += n; h[2] = have; h[3] = c.lost;
    if (moveBlocks(b, place + 1 + first, (have - 1) / kBlock - first + 1, (1 + first) * kBlock, true, false) || flush() || moveBlocks(b, place, 1, 0, true, true)) {
      IOLog("T30Ufs: the log can not be saved any more\n"); return;
    }
    if (last) return;
  }
  IOLog("T30Ufs: the log's place is full\n");
}

struct T30Ufs::Writer { T30Ufs *ufs; uint64_t block, count, seed; uint32_t step; unsigned odd; bool write, right; uint64_t wrong; volatile uint32_t done; };

// Every block has contents of its own: a block that landed in another place, an old or a torn one is noticed
static void pattern(uint64_t *p, uint64_t seed, uint64_t block)
{
  uint64_t v = (seed << 32 ^ block) * 0x9e3779b97f4a7c15ull | 1;
  for (unsigned i = 0; i < kBlock / 8; i++) { v ^= v << 13; v ^= v >> 7; v ^= v << 17; p[i] = v; }
}

void T30Ufs::writerThread(void *argument, wait_result_t)
{
  Writer *w = static_cast<Writer *>(argument);
  IOBufferMemoryDescriptor *whole = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut, w->step + kBlock, kBlock);
  IOMemoryDescriptor *b = whole ? IOMemoryDescriptor::withAddress(static_cast<uint8_t *>(whole->getBytesNoCopy()) + w->odd, w->step, w->write ? kIODirectionOut : kIODirectionIn) : nullptr;
  uint64_t *one = static_cast<uint64_t *>(IOMallocAligned(kBlock, kBlock));
  w->right = false; w->wrong = 0;
  if (one && b && b->prepare() == kIOReturnSuccess) {
    uint8_t *p = static_cast<uint8_t *>(whole->getBytesNoCopy()) + w->odd;
    const uint64_t pieces = w->count / (w->step / kBlock), n = w->step / kBlock;
    bool ok = true;
    for (uint64_t i = 0; i < pieces && ok; i++) {
      const uint64_t at = w->block + (i * 7 % pieces) * n;       // not in order; pieces is a power of two
      if (w->write) for (uint64_t k = 0; k < n; k++) { pattern(one, w->seed, at + k); memcpy(p + k * kBlock, one, kBlock); }
      else memset(p, 0xee, w->step);
      ok = !w->ufs->moveBlocks(b, w->ufs->windowAt + at, n, 0, w->write, w->write && i % 16 == 5);
      if (ok && !w->write) for (uint64_t k = 0; k < n; k++) { pattern(one, w->seed, at + k); if (memcmp(p + k * kBlock, one, kBlock)) w->wrong++; }
    }
    w->right = ok && !w->wrong;
    b->complete();
  }
  if (one) IOFreeAligned(one, kBlock);
  OSSafeReleaseNULL(b); OSSafeReleaseNULL(whole);
  __atomic_store_n(&w->done, 1, __ATOMIC_RELEASE);
}

// The first block of the test area says which seed was completely written. What the boot before left must still be there.
bool T30Ufs::writeTest()
{
  static Writer w[8];
  static const uint32_t steps[8] = { 4096, 16384, 65536, 1 << 20, 8192, 16384, 262144, 32768 };
  char text[40], *p = text;
  if (!PE_parse_boot_argn("t30-ufs-wtest", text, sizeof(text))) return true;
  const uint64_t at = strtoul(p, &p, 10) << 8, size = *p == ':' ? strtoul(p + 1, &p, 10) << 8 : 0, part = size / 8;
  IOBufferMemoryDescriptor *b = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut, kBlock, kBlock);
  uint64_t *h = b ? static_cast<uint64_t *>(b->getBytesNoCopy()) : nullptr;
  if (!writable || !h || *p || part < 256 || (part & (part - 1)) || at + size + 1 > windowBlocks - kLogBlocks || readBlocks(b, windowAt + 1, 1) || h[4] >= at) {
    note("UFSWRITE: t30-ufs-wtest not possible\nUFSWRITE: FAILED\n"); OSSafeReleaseNULL(b); return false;
  }
  auto run = [&](uint64_t seed, bool write, unsigned shift) {
    unsigned right = 0; const uint64_t start = mach_absolute_time();
    for (unsigned i = 0; i < 8; i++) {
      w[i] = { this, at + 1 + i * part, part, seed, steps[(i + shift) % 8], (i + shift) % 8 == 5 ? 20u : 0u, write, false, 0, 0 };
      thread_t thread;
      if (kernel_thread_start(writerThread, &w[i], &thread) == KERN_SUCCESS) thread_deallocate(thread); else w[i].done = 1;
    }
    uint64_t wrong = 0, ns;
    for (auto &x : w) { while (!__atomic_load_n(&x.done, __ATOMIC_ACQUIRE)) IOSleep(5); right += x.right; wrong += x.wrong; }
    absolutetime_to_nanoseconds(mach_absolute_time() - start, &ns);
    note("UFSWRITE: %s %llu MiB, round %llu: %u of 8 right, %llu blocks wrong, %llu MB/s\n", write ? "wrote" : "read", size >> 8, seed, right, wrong, size * kBlock * 1000 / IOMax(ns, 1));
    return right == 8;
  };
  constexpr uint64_t magic = 0x7473657457303354ull;
  bool ok = !readBlocks(b, windowAt + at, 1);
  uint64_t seed = ok && h[0] == magic ? h[1] : 0;
  if (seed) ok = run(seed, false, 3); else note("UFSWRITE: no earlier round\n");
  auto mark = [&](uint64_t value) { bzero(h, kBlock); h[0] = value ? magic : 0; h[1] = value; return !moveBlocks(b, windowAt + at, 1, 0, true, false) && !flush(); };
  if (ok) ok = mark(0);      // from here to the next mark the area is unfinished
  if (ok) ok = run(seed + 1, true, 0) && !flush();
  if (ok) ok = run(seed + 1, false, 5) && mark(seed + 1);
  // and what must be refused
  const bool w0 = writable; const uint64_t refusedAt[] = { 0, windowAt - 1, windowAt + windowBlocks };
  unsigned refused = 0; const SInt32 before = static_cast<SInt32>(errors);
  for (uint64_t x : refusedAt) refused += moveBlocks(b, x, 1, 0, true, false) == kIOReturnNotPermitted;
  writable = false; refused += moveBlocks(b, windowAt + at, 1, 0, true, false) == kIOReturnNotPermitted; writable = w0;
  const uint32_t realErrors = static_cast<uint32_t>(before);
  errors = realErrors;
  b->release();
  ok = ok && refused == 4 && !retries && !errors && !linkErrors;
  note("UFSWRITE: %u of 4 wrong places refused, %u repeated, %u failed\nUFSWRITE: %s\n", refused, retries, realErrors, ok ? "PASSED" : "FAILED");
  return ok;
}

void T30Ufs::publish()
{
  if (!number("t30-ufs-disk", 0)) return;
  if (!window()) { note("UFSTEST: FAILED\n"); return; }
  if (writable && number("t30-ufs-log", 0)) {
    thread_t thread;
    logRunning = true;
    if (kernel_thread_start(logThread, this, &thread) == KERN_SUCCESS) thread_deallocate(thread); else logRunning = false;
  }
  if (writable) {      // into the power plane, so that systemWillShutdown comes
    static IOPMPowerState states[2] = { { kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
                                        { kIOPMPowerStateVersion1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 } };
    PMinit();
    if (IOService *root = getPMRootDomain()) root->joinPMtree(this);
    if (registerPowerDriver(this, states, 2) != kIOReturnSuccess) note("T30Ufs: no power management: no flush at shutdown\n");
  }
  if (!writeTest()) return;
  if (writable) if (OSNumber *priority = OSNumber::withNumber(1000ULL, 32)) { setProperty("IOPlatformPanicAction", priority); priority->release(); }
  if (writable) if (OSDictionary *features = OSDictionary::withCapacity(1)) {      // attributes->options is obeyed
    features->setObject(kIOStorageFeatureForceUnitAccess, kOSBooleanTrue); setProperty(kIOStorageFeaturesKey, features); features->release();
  }
  OSDictionary *protocol = OSDictionary::withCapacity(2);
  const OSSymbol *kind = OSSymbol::withCString("UFS"), *in = OSSymbol::withCString(kIOPropertyInternalKey);
  if (protocol && kind && in && protocol->setObject(kIOPropertyPhysicalInterconnectTypeKey, kind) &&
      protocol->setObject(kIOPropertyPhysicalInterconnectLocationKey, in)) setProperty(kIOPropertyProtocolCharacteristicsKey, protocol);
  OSSafeReleaseNULL(protocol); OSSafeReleaseNULL(kind); OSSafeReleaseNULL(in);
  // Flash, not a rotating disk: without this, macOS makes low-priority reads wait 40 to 200 ms (5 to 25 ms on flash) whenever anything else reads
  OSDictionary *device = OSDictionary::withCapacity(1);
  const OSSymbol *medium = OSSymbol::withCString(kIOPropertyMediumTypeSolidStateKey);
  if (device && medium && device->setObject(kIOPropertyMediumTypeKey, medium)) setProperty(kIOPropertyDeviceCharacteristicsKey, device);
  OSSafeReleaseNULL(device); OSSafeReleaseNULL(medium);
  registerService();
  faultArmed = true;      // the test faults count from here
  if (windowAt) nameRoot(nullptr, THREAD_AWAKENED);      // a system disk of ours
}

bool T30Ufs::start(IOService *provider)
{
  if (!number("t30-ufs", 0) || !IOBlockStorageDevice::start(provider)) return false;
  thread_t show;
  if (const uint32_t seconds = number("t30-ufs-again", 0))
    if (kernel_thread_start(again, reinterpret_cast<void *>(static_cast<uintptr_t>(seconds)), &show) == KERN_SUCCESS) thread_deallocate(show);
  mtk = number("t30-ufs-mtk", 1) != 0;
  uint64_t base = 0x11270000;
  PE_parse_boot_argn("t30-ufs-base", &base, sizeof(base));
  slotLock = IOLockAlloc(); bounceLock = IOLockAlloc(); repairLock = IOLockAlloc(); listLock = IOLockAlloc();
  segmentLists = static_cast<Segment *>(IOMallocAligned(kSegmentLists * kMaxSegments * sizeof(Segment), 64));
  if (!listLock || !segmentLists) { note("T30Ufs: no memory for segment lists\n"); return false; }
  leastStack = ~0u; stackShown = ~0u; stackEvery = ml_stack_remaining ? number("t30-ufs-stack", 0) : 0;
  irq = number("t30-ufs-irq", mtk ? 169 : 36); spinUs = number("t30-ufs-spin", 150);
  faultEvery = number("t30-ufs-fault", 0); faultsLeft = number("t30-ufs-faults", 3); faultOp = number("t30-ufs-fault-op", 0);
  const IOOptionBits contiguous = static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
  lists = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, contiguous, kBlock * (1 + kSlots), kBlock);
  bounce = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, contiguous, kMaxSegment, kBlock);
  IODeviceMemory *range = IODeviceMemory::withRange(base, 0x2300);
  map = range ? range->map(kIOMapInhibitCache) : nullptr;
  OSSafeReleaseNULL(range);
  if (!slotLock || !bounceLock || !repairLock || !lists || !bounce || !map) { note("T30Ufs: no memory\n"); return false; }
  regs = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
  memory = static_cast<uint8_t *>(lists->getBytesNoCopy());
  memoryAt = lists->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
  bzero(memory, kBlock * (1 + kSlots));
  flush_dcache64(memoryAt, kBlock * (1 + kSlots), TRUE);
  const uint32_t cap = read(CAP);
  note("T30Ufs: controller at %#llx, version %#x, capabilities %#x, list at %#llx\n", base, read(VER), cap, memoryAt);
  if ((cap & 0x1f) != 31 || !(cap >> 24 & 1)) { note("T30Ufs: not the controller this driver is for\n"); return false; }
  bool up = false;
  for (unsigned i = 0; i < 3 && !up; i++) {     // as HelioDarwin does it, then with the reset lines, then also at the slow start speed
    if (i) { note("T30Ufs: attempt %u\n", i + 1); write(HCE, 0); wait(HCE, 1, 0, 1000000); }
    dead = false; blocks = 0;
    up = bringUp(i || number("t30-ufs-rst", 0), i < 2) && findDisk() && i >= number("t30-ufs-fail", 0);
  }
  if (!up) {
    note("T30Ufs: start failed\nUFSTEST: FAILED\n");
    write(HCE, 0);      // it must not write to our memory any more; the memory is kept all the same
    dead = true;
    return false;
  }
  note("T30Ufs: ready\n");
  ready = true;
  attachInterrupt();
  thread_t thread;
  if (kernel_thread_start(checkThread, this, &thread) == KERN_SUCCESS) thread_deallocate(thread);
  if (stackEvery && kernel_thread_start(stackThread, this, &thread) == KERN_SUCCESS) thread_deallocate(thread);
  return true;
}
