// SPDX-License-Identifier: BSD-2-Clause-Patent
// The MT6789's picture unit ("MDP"), which can turn a picture by 90 degrees (T30MdpUnit.h). Nothing happens without t30-mdp=1, and then only this: the last 66 MB of the
// piece of memory that the loader keeps out of macOS and the registers are mapped (not touched), and a command starts the test, never the boot:
//   sysctl -w kern.t30_mdp_test=SPEED STAGE   two digits; stages 1 to 9: T30MdpTest.h; speeds 0 to 3: 229, 344, 436, 594 MHz. 3 = stage 3 at the lowest
//                                     speed, 33 = the same at the highest. A speed the core voltage is not known to be enough for is refused
//   sysctl kern.t30_mdp_test          the last result: -1 not run, 0 good, 1 pixels differ, 2 a step failed (unit off again), 3 it did not stop: a restart is needed
//   sysctl -w kern.t30_mdp_force=N    for experiments: (offset from 0x1f000000) << 32 | value: this register always gets this value instead. Only registers that hold no
//                                     address and no size; the direction of the turn stays. 0: all as before
// The desktop asks it for its frames only with machdep.t30_turn=3 (NativeGopDisplay, record T30MaliDisplay.h; the way there: T30MdpDesk.h). sysctl kern.t30_mdp_desk: how it did;
// With t30_turn=4 also for frames of 1920x1200, which it enlarges; only once stage 9 was good since the start.
// Writing 0 to kern.t30_mdp_desk starts the count again. After three frames in a row that it could not turn it refuses until the restart, and the GPU does them.
// The core voltage is what T30Battery read from the power chip at its start (nothing changes it under macOS).
// t30-mdp-fake=1, for the emulator only: the model of T30MdpModel.h instead of the registers, and stages 1, 2, 3, 6, 7, 8, 9 and 8 again run at the start.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>
#include "T30MdpModel.h"
#include "T30MaliDisplay.h"

namespace {
using namespace t30mdp;
uint32_t number(const char *name, uint32_t other) { uint32_t v; return PE_parse_boot_argn(name, &v, sizeof(v)) ? v : other; }

struct Memory {
  bool open()
  {
    // The kernel has no large piece below 4 GB to give. The loader keeps one out of its memory (t30-vdec-mem, t30-vdec-size, and t30-vdec-kept=1 once it is
    // sure): the video decoder's, whose last 66 MB are ours with t30-mdp=1 (T30Vdec.cpp leaves them alone then).
    const uint32_t at = number("t30-vdec-mem", 0), size = number("t30-vdec-size", 0);
    if (number("t30-vdec-kept", 0) != 1 || at < 0x40000000 || at & (kMB - 1) || size & (kMB - 1) || size < Layout::kReserved || at + size < at) return false;
    physicalBase = at + size - Layout::kReserved;
    IODeviceMemory *range = IODeviceMemory::withRange(physicalBase, Layout::kReserved);
    IOMemoryMap *map = range ? range->map(kIOMapCopybackCache) : nullptr;
    OSSafeReleaseNULL(range);
    if (!map) return false;
    bytes = reinterpret_cast<uint8_t *>(map->getVirtualAddress());
    clean(0, Layout::kReserved);
    return true;
  }
  uint32_t base() const { return physicalBase; }
  bool place(Place p)
  {
    if (p == kElsewhere && !haveOther) {      // page by page: with more than a page's alignment (as in metal48) the kernel looks for one piece of memory, and a running system has none of 32 MB
      uint32_t high = 0, higher = 0, runs = 0; uint64_t next = 0;
      for (uint32_t m = 0; m < 2 * Layout::kArea / kMB; m++) {
        if (!other[m]) {
          IOBufferMemoryDescriptor *d = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut, kMB, page_size);
          if (!d) { IOLog("T30Mdp: test: no other memory after %u MB\n", m); return false; }
          if (const IOReturn r = d->prepare(); r != kIOReturnSuccess) { IOLog("T30Mdp: test: other memory not wired after %u MB: %#x\n", m, r); d->release(); return false; }
          other[m] = d; otherBytes[m] = static_cast<uint8_t *>(d->getBytesNoCopy());
        }
        for (uint32_t i = 0; i < kMB / Layout::kPage; i++) { uint64_t &at = otherAt[m * (kMB / Layout::kPage) + i]; at = other[m]->getPhysicalSegment(i * Layout::kPage, nullptr, kIOMemoryMapperNone); high += at >> 32 != 0; higher += at >> 33 != 0; runs += at != next; next = at + Layout::kPage; }
      }
      haveOther = true;
      IOLog("T30Mdp: test: other memory: %u of %u pages lie above 4 GB, %u above 8 GB, in %u runs, the first at %#llx\n", high, kOther, higher, runs, otherAt[0]);
    }
    now = p;
    return true;
  }
  static bool picture(uint32_t at) { return at < Layout::kPictures && at / Layout::kArea & 1; }
  static uint32_t mixed(uint32_t at) { const uint32_t n = Layout::kArea / Layout::kPage; return at / Layout::kArea * Layout::kArea + (at % Layout::kArea / Layout::kPage * 1237 + 77) % n * Layout::kPage; }
  static uint32_t elsewhere(uint32_t at) { return at / Layout::kArea / 2 * Layout::kArea + mixed(at) % Layout::kArea; }
  uint32_t *plainPage(uint32_t at) const { return reinterpret_cast<uint32_t *>(bytes + at); }
  uint32_t *page(uint32_t at) const { return !picture(at) || now == kPlain ? plainPage(at) : now == kMixed ? plainPage(mixed(at)) : reinterpret_cast<uint32_t *>(otherBytes[elsewhere(at) / kMB] + elsewhere(at) % kMB); }
  uint64_t physical(uint32_t at) const { return !picture(at) || now == kPlain ? physicalBase + at : now == kMixed ? physicalBase + mixed(at) : otherAt[elsewhere(at) / Layout::kPage]; }
  void clean(uint32_t from, uint32_t size) const
  {
    for (uint32_t at = from & ~(Layout::kPage - 1); at < from + size; at += Layout::kPage) {
      const uint8_t *p = reinterpret_cast<const uint8_t *>(page(at));
      const uint32_t first = at < from ? (from - at) & ~63u : 0, last = from + size - at < Layout::kPage ? from + size - at : static_cast<uint32_t>(Layout::kPage);
      for (uint32_t i = first; i < last; i += 64) __asm__ volatile("dc civac, %0" :: "r"(p + i) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
  }
  void cleanTables() const { clean(Layout::kTables, Layout::kBytes - Layout::kTables); }
  // the desktop's pictures: the test's (in that other memory, in no order), or a frame's own
  static uint32_t spot(uint32_t n) { return (n * 1237 + 77) % kOther; }
  bool farReady() { const Place before = now; const bool good = place(kElsewhere); now = before; return good; }
  uint32_t *farPage(uint32_t n) const { const uint32_t at = spot(n) * Layout::kPage; return reinterpret_cast<uint32_t *>(otherBytes[at / kMB] + at % kMB); }
  uint64_t farPhysical(uint32_t n) const { return otherAt[spot(n)]; }
  void cleanFar(uint32_t pages) const
  {
    for (uint32_t n = 0; n < pages; n++) { const uint8_t *p = reinterpret_cast<const uint8_t *>(farPage(n)); for (uint32_t i = 0; i < Layout::kPage; i += 64) __asm__ volatile("dc civac, %0" :: "r"(p + i) : "memory"); }
    __asm__ volatile("dsb sy" ::: "memory");
  }
  struct Holder { IOMemoryDescriptor *memory; uint64_t from; uint32_t far; IOMemoryMap *map; } holder[DeskLayout::kSlots] = {};      // whose pages a slot shows; map: for the model only
  void release(Holder &h) { OSSafeReleaseNULL(h.map); if (h.memory) { h.memory->complete(); h.memory->release(); } h = {}; }
  void farSlot(uint32_t slot, uint32_t first) { release(holder[slot]); holder[slot].far = first; }
  // for the model
  uint32_t *deskPage(uint32_t slot, uint32_t page, uint64_t pa)
  {
    Holder &h = holder[slot];
    if (!h.memory) return pa == farPhysical(h.far + page) ? farPage(h.far + page) : nullptr;
    const uint64_t at = (h.from + page) * Layout::kPage;
    if (pa != h.memory->getPhysicalSegment(at, nullptr, kIOMemoryMapperNone)) return nullptr;
    if (!h.map) h.map = h.memory->createMappingInTask(kernel_task, 0, kIOMapAnywhere);
    return h.map ? reinterpret_cast<uint32_t *>(h.map->getVirtualAddress() + at) : nullptr;
  }
  struct { uint32_t at, bytes; IOMemoryMap *map; } panels[2] = {};
  void panel(uint32_t at, uint32_t size)
  {
    for (auto &p : panels) {
      if (p.map && p.at == at) return;
      if (p.map) continue;
      IODeviceMemory *range = IODeviceMemory::withRange(at, size); p = { at, size, range ? range->map(kIOMapWriteCombineCache) : nullptr }; OSSafeReleaseNULL(range); return;
    }
  }
  uint32_t *panelPage(uint32_t at) { for (auto &p : panels) if (p.map && at - p.at < p.bytes) return reinterpret_cast<uint32_t *>(p.map->getVirtualAddress() + (at - p.at)); return nullptr; }
  void put(uint32_t at, uint32_t v) const { *reinterpret_cast<uint32_t *>(bytes + at) = v; }
  uint32_t get(uint32_t at) const { return *reinterpret_cast<const uint32_t *>(bytes + at); }
private:
  static constexpr uint32_t kMB = 1u << 20, kOther = 2 * Layout::kArea / Layout::kPage;
  IOBufferMemoryDescriptor *other[2 * Layout::kArea / kMB] = {}; uint8_t *bytes = nullptr, *otherBytes[2 * Layout::kArea / kMB] = {}; bool haveOther = false; uint32_t physicalBase = 0; Place now = kPlain;
  uint64_t otherAt[kOther] = {};
};
Memory memory;

struct Hardware {
  struct Window { uint32_t at, bytes; volatile uint32_t *map; } window[4] = { { kTop, 0x1000, nullptr }, { kSpm, 0x1000, nullptr }, { kIommu, 0x1000, nullptr }, { kSys, 0xd000, nullptr } };
  bool open(bool fake)      // maps only, no access
  {
    for (Window &w : window) {
      if (fake) { w.map = static_cast<volatile uint32_t *>(IOMallocZero(w.bytes)); if (!w.map) return false; continue; }
      IODeviceMemory *range = IODeviceMemory::withRange(w.at, w.bytes);
      IOMemoryMap *m = range ? range->map(kIOMapInhibitCache) : nullptr;
      OSSafeReleaseNULL(range);
      if (!m) return false;
      w.map = reinterpret_cast<volatile uint32_t *>(m->getVirtualAddress());
    }
    return true;
  }
  volatile uint32_t *find(uint32_t at)
  {
    for (Window &w : window) if (at - w.at < w.bytes) return w.map + (at - w.at) / 4;
    panic("T30Mdp: no window for %#x", at);
  }
  uint32_t read(uint32_t at) { const uint32_t v = *find(at); __asm__ volatile("dmb oshld" ::: "memory"); return v; }
  void write(uint32_t at, uint32_t v)
  {
    for (uint32_t i = 0; i < forcedCount; i++) if (forced[i].at == at) v = forced[i].value;
    volatile uint32_t *p = find(at); const uint32_t old = model ? *p : 0;
    __asm__ volatile("dmb oshst" ::: "memory"); *p = v; __asm__ volatile("dsb osh" ::: "memory");
    if (model && model->written(at, v, old)) { model->end(); model->signs(); }
  }
  void extras(uint32_t open) { for (uint32_t i = 0; i < forcedCount; i++) if (const uint32_t gate = gateOf(forced[i].at); !gate || open & gate) write(forced[i].at, forced[i].value); }      // open: the gates of this picture
  uint64_t nanoseconds() { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns; }
  void delay(uint32_t us) { IODelay(us); }
  void rest(uint32_t ms) { if (ms) IOSleep(ms); }
  void nap(uint32_t us)      // a sleep to the microsecond, as far as the scheduler goes along
  {
    static uint32_t never; uint64_t ticks = 0; nanoseconds_to_absolutetime(uint64_t(us) * 1000, &ticks);
    if (assert_wait_deadline(&never, THREAD_UNINT, mach_absolute_time() + ticks) == THREAD_WAITING) thread_block(THREAD_CONTINUE_NULL);
  }
  void say(const char *format, va_list a) { char line[480]; vsnprintf(line, sizeof(line), format, a); IOLog("T30Mdp: test: %s\n", line); }
  void note(const char *format, ...) __printflike(2, 3) { va_list a; va_start(a, format); say(format, a); va_end(a); }
  bool known = false;      // it went on and off without trouble since the start
  void trust() { known = true; }
  void settle(const char *format, ...) __printflike(2, 3)      // says what is next and lets the log go out before a step that could hang
  {
    if (known) return;
    va_list a; va_start(a, format); say(format, a); va_end(a); IOSleep(40);
  }
  // for the model
  Model<Hardware, Memory> *model = nullptr; uint32_t broken = 0;
  volatile uint32_t &reg(uint32_t at) { return *find(at); }
  uint64_t remembered(uint32_t, uint64_t pa) { return pa; }
  void bad(const char *what, uint32_t n) { if (broken++ < 8) note("RULE BROKEN: %s (%#x)", what, n); }
  // for experiments
  struct { uint32_t at, value; } forced[24]; uint32_t forcedCount = 0;
  bool force(uint32_t offset, uint32_t value)
  {
    static constexpr uint32_t allowed[] = { 0x3020, 0x3028, 0x3030, 0x3038, 0x3200, 0x3240, 0x3248, 0x3250, 0x3258, 0x3260, 0x3268, 0x3270, 0x3278, 0x3280, 0x3288, 0x3290, 0x3298, 0x32a0, 0x32a8, 0xa000, 0xa004, 0xa040, 0xa044, 0xa048,
                                            0xa054, 0xa058, 0xa070, 0xa074, 0xa080, 0xa084, 0xa088, 0xa08c, 0xa0d4, 0xa0dc, 0xa0e0,
                                            // both scalers: filter, steps, sharpening
                                            0x8004, 0x8018, 0x801c, 0x804c, 0x8050, 0x8054, 0x8058, 0x805c, 0x8060, 0x8064, 0x8068, 0x806c, 0x822c, 0x8230, 0x8234, 0x8238, 0x823c, 0x8240, 0x8244, 0x8248, 0x824c, 0x8250, 0x8254,
                                            0x9004, 0x9018, 0x901c, 0x904c, 0x9050, 0x9054, 0x9058, 0x905c, 0x9060, 0x9064, 0x9068, 0x906c, 0x922c, 0x9230, 0x9234, 0x9238, 0x923c, 0x9240, 0x9244, 0x9248, 0x924c, 0x9250, 0x9254 };
    bool good = false; for (const uint32_t a : allowed) good |= a == offset;
    if (!good || (offset == 0xa000 && (value & 0x01f00000) != 0x00100000)) return false;
    uint32_t i = 0; while (i < forcedCount && forced[i].at != kSys + offset) i++;
    if (i == sizeof(forced) / sizeof(*forced)) return false;
    if (i == forcedCount) forcedCount++;
    forced[i] = { kSys + offset, value };
    return true;
  }
};
Hardware hardware;
Unit<Hardware> unit(hardware);
Desk<Hardware, Memory> desk(hardware, memory, unit);
Test<Hardware, Memory> test(hardware, memory, unit, desk);
Model<Hardware, Memory> fakeUnit(hardware, memory);
IOLock *testLock;
int testResult = -1;
bool pretend;

uint32_t coreMillivolts()
{
  if (pretend) return 800;
  uint32_t mv = 0;
  if (OSDictionary *m = IOService::serviceMatching("T30Battery")) {
    if (IOService *battery = IOService::copyMatchingService(m)) {
      OSObject *o = battery->copyProperty("core-millivolts");
      if (OSNumber *n = OSDynamicCast(OSNumber, o)) mv = n->unsigned32BitValue();
      OSSafeReleaseNULL(o); battery->release();
    }
    m->release();
  }
  return mv;
}

struct { uint32_t failures, enlarged; bool tested, dead; } larger;      // its own count: a scaler that does not work must not end the plain turning
int requests(bool enlarge);
int runTest(int stage, uint32_t speed)      // with testLock; an errno
{
  const uint32_t mv = coreMillivolts();
  hardware.note("stage %d at %u MHz (needs %u mV; the core has %u)", stage, kSpeeds[speed].mhz, kSpeeds[speed].millivolts, mv);
  if (speed && mv < kSpeeds[speed].millivolts) { hardware.note("refused"); return ENOTSUP; }
  if (stage >= 6) hardware.known = false;      // its first steps are new
  if (stage == 9) larger = {};
  testResult = stage == 8 ? requests(false) : test.run(stage, speed);
  if (stage == 9 && testResult == 0) {
    larger.tested = true;      // from now on requests are answered; the first ones are the test's
    testResult = requests(true);
    larger.tested = testResult == 0;
  }
  hardware.known = testResult == 0;
  hardware.note("stage %d: result %d (%s)%s", stage, testResult, testResult == 0 ? "GOOD" : testResult == 1 ? "pixels differ" : testResult == 2 ? "a step failed, unit off" : "it did not stop",
                hardware.broken ? ", RULES BROKEN" : "");
  return 0;
}
int testSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  int v = testResult;
  int error = sysctl_handle_int(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  if (v < 1 || v % 10 < 1 || v % 10 > 9 || v / 10 >= static_cast<int>(kSpeedCount)) return EINVAL;
  IOLockLock(testLock);
  error = unit.leftOn ? EBUSY : runTest(v % 10, static_cast<uint32_t>(v) / 10);
  IOLockUnlock(testLock);
  return error;
}

// ---- the desktop's frames
struct { uint32_t turned, refused, mapped, failures; uint64_t ns, most; bool dead, chosen; uint32_t speed; } frames;
void clearCount() { frames.turned = frames.refused = frames.mapped = 0; frames.ns = frames.most = 0; unit.waiting = {}; }
int deskSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  char line[320];
  IOLockLock(testLock);
  const uint32_t n = frames.turned ? frames.turned : 1, strips = unit.waiting.strips;
  snprintf(line, sizeof(line), "%s; %u frames at %u MHz, mean %llu us, most %llu us; strips: asleep %u us, overslept %u of %u, awake %llu us a frame; %u surfaces looked up, %u frames refused",
           frames.dead ? "given up until the restart" : larger.dead ? "ready, enlarging given up" : larger.tested ? "ready, also to enlarge" : "ready", frames.turned, kSpeeds[frames.speed].mhz, frames.ns / n / 1000, frames.most / 1000, unit.napUs, unit.waiting.overslept, strips, unit.waiting.awakeNs / n / 1000,
           frames.mapped, frames.refused);
  IOLockUnlock(testLock);
  const int error = sysctl_handle_string(oidp, line, sizeof(line), req);
  if (error || !req->newptr) return error;
  IOLockLock(testLock); clearCount(); IOLockUnlock(testLock);
  return 0;
}
IOReturn turnFrame(T30MaliTurnRequest *q, uint32_t outWidth = 0, uint32_t outHeight = 0)      // with testLock; outWidth: enlarge it
{
  const bool enlarge = outWidth != 0;
  if (frames.dead || unit.leftOn || (enlarge && (!larger.tested || larger.dead))) return kIOReturnNotReady;
  if (!frames.chosen) {
    const uint32_t mv = coreMillivolts();
    frames.chosen = true; frames.speed = kSpeedCount - 1;
    while (frames.speed && mv < kSpeeds[frames.speed].millivolts) frames.speed--;
    frames.dead = frames.speed < 2;      // slower ones take longer than the GPU's whole frame leaves
    IOLog("T30Mdp: desktop: %u MHz, the core has %u mV%s\n", kSpeeds[frames.speed].mhz, mv, frames.dead ? ": too slow, left to the GPU" : "");
    if (frames.dead) return kIOReturnNotReady;
  }
  const uint64_t began = mach_absolute_time(), from = q->offset / Layout::kPage;
  const uint32_t in = static_cast<uint32_t>(q->offset % Layout::kPage), pages = static_cast<uint32_t>((in + uint64_t(q->rowBytes) * q->height + Layout::kPage - 1) / Layout::kPage);
  int slot = desk.find(q->memory, from, pages);
  q->fresh = slot < 0;
  if (slot < 0) {
    slot = static_cast<int>(desk.oldest());
    Memory::Holder &h = memory.holder[slot];
    if (const IOReturn r = q->memory->prepare(); r != kIOReturnSuccess) return r;
    q->memory->retain();
    Memory::Holder before = h; h = { q->memory, from, 0, nullptr };
    const bool good = desk.map(static_cast<uint32_t>(slot), q->memory, from, pages, [&](uint32_t i) { return q->memory->getPhysicalSegment((from + i) * Layout::kPage, nullptr, kIOMemoryMapperNone); });
    memory.release(before);      // the tables no longer lead there
    if (!good) { desk.slot[slot] = {}; memory.release(h); return kIOReturnUnsupported; }
    if (frames.mapped++ < 12) IOLog("T30Mdp: desktop: surface %u in slot %d: %u pages, the first at %#llx\n", frames.mapped, slot, pages, uint64_t(q->memory->getPhysicalSegment(q->offset, nullptr, kIOMemoryMapperNone)));
  }
  const Picture p = { in, static_cast<uint32_t>(q->panel), q->width, q->height, q->rowBytes, q->panelRowBytes, true, outWidth, outHeight };
  if (pretend) memory.panel(static_cast<uint32_t>(q->panel), q->panelRowBytes * p.wide());
  if (!pretend) unit.napFor(kStrip * p.high() / kSpeeds[frames.speed].mhz);
  const bool good = desk.turn(static_cast<uint32_t>(slot), p, frames.speed, 50000);
  hardware.known = good;
  absolutetime_to_nanoseconds(mach_absolute_time() - began, &q->ns);
  if (!good && enlarge) {
    larger.dead = ++larger.failures >= 3 || unit.leftOn;
    IOLog("T30Mdp: desktop: a frame not enlarged%s\n", larger.dead ? ": given up until stage 9 of the self-test is run again" : "");
    return kIOReturnError;
  }
  if (!good) {
    frames.dead = ++frames.failures >= 3 || unit.leftOn;
    IOLog("T30Mdp: desktop: a frame not turned%s\n", frames.dead ? ": given up until the restart" : "");
    return kIOReturnError;
  }
  if (enlarge) { larger.failures = 0; larger.enlarged++; } else frames.failures = 0;
  frames.turned++; frames.ns += q->ns; if (q->ns > frames.most) frames.most = q->ns;
  return kIOReturnSuccess;
}
bool sound(const T30MaliTurnRequest *q, uint32_t outWidth = 0, uint32_t outHeight = 0)      // whole pages of plain memory, sizes the writer has been seen to do, a panel below 4 GB
{
  const bool enlarge = outWidth || outHeight; const uint32_t wide = enlarge ? outWidth : q->width, high = enlarge ? outHeight : q->height;
  if (enlarge && (q->width != 1920 || q->height != 1200 || outWidth != 2560 || outHeight != 1600)) return false;
  const uint64_t length = q->memory->getLength(), panelBytes = uint64_t(q->panelRowBytes) * wide;
  return wide && high && wide <= 4096 && high <= 4096 && !((wide | high) & 63) && q->rowBytes >= q->width * 4 && q->rowBytes <= 65535 && q->panelRowBytes >= high * 4 &&
         q->panelRowBytes <= 65535 && !((q->rowBytes | q->panelRowBytes | q->offset) & 15) && !(length & (Layout::kPage - 1)) && q->offset < length && uint64_t(q->rowBytes) * q->height <= length - q->offset &&
         !(q->panel & (Layout::kPage - 1)) && q->panel >= 0x40000000 && q->panel + panelBytes <= 0x100000000ull;
}
int requests(bool enlarge)      // stage 8, and the end of stage 9; with testLock, at the speed the desktop gets: 0 good, 1 pixels differ, 2 a step failed, 3 it did not stop
{
  constexpr uint32_t kBuffers = 3, kOffset = 3 * Layout::kPage + 256, kSize = 0x1000000;      // the pictures do not begin with the memory
  IOBufferMemoryDescriptor *buffer[kBuffers] = {};
  int result = 0;
  if (frames.dead) { hardware.note("given up already"); return 2; }
  test.prepareTarget(); clearCount();
  for (uint32_t b = 0; !result && b < kBuffers; b++) {
    buffer[b] = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPageable), kSize, page_size);
    if (!buffer[b]) { hardware.note("no memory for buffer %u", b); result = 2; break; }
    uint8_t *p = static_cast<uint8_t *>(buffer[b]->getBytesNoCopy()); uint32_t *w = reinterpret_cast<uint32_t *>(p + kOffset);
    const Ramps &ramps = decltype(test)::kRamps;
    if (enlarge) for (uint32_t i = 0; i < ramps.width * ramps.height; i++) w[i] = ramps.pixel(i % ramps.width, i / ramps.width);
    else for (uint32_t i = 0; i < Layout::kWidth * Layout::kHeight; i++) w[i] = pixel(b * 5000 + i);
    for (uint32_t i = 0; i < kSize; i += 64) __asm__ volatile("dc civac, %0" :: "r"(p + i) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
  }
  const uint32_t count = pretend ? 4 : 300; const char *what = enlarge ? "enlarged as the display asks" : "as the display asks";
  for (uint32_t n = 0; !result && n < count; n++) {
    const uint32_t b = n % kBuffers;
    T30MaliTurnRequest q = {};
    q.size = sizeof(q); q.rowBytes = Layout::kSourceRow; q.memory = buffer[b]; q.offset = kOffset; q.width = Layout::kWidth; q.height = Layout::kHeight; q.panel = memory.base() + Layout::kTarget; q.panelRowBytes = Layout::kTargetRow;
    const uint32_t wide = enlarge ? Layout::kWidth : 0, high = enlarge ? Layout::kHeight : 0;
    if (enlarge) { q.width = decltype(test)::kRamps.width; q.height = decltype(test)::kRamps.height; q.rowBytes = q.width * 4; }
    const bool look = n < kBuffers + 1 || n + 1 == count;
    if (enlarge && look && n) test.prepareTarget();      // all three pictures are alike: not the one before
    const IOReturn r = sound(&q, wide, high) ? turnFrame(&q, wide, high) : kIOReturnUnsupported;
    if (r != kIOReturnSuccess || q.fresh != (n < kBuffers)) { hardware.note("%s: picture %u: %#x, fresh %u", what, n, r, q.fresh); result = unit.leftOn ? 3 : 2; break; }
    if (look && !(enlarge ? test.judge(what) : test.checkTarget(what, b * 5000))) result = 1;
    if (n == kBuffers && n + 1 < count) clearCount();
  }
  if (frames.turned) hardware.note("%s: %u pictures at %u MHz, mean %llu us, most %llu us; asleep %u us a strip, overslept %u of %u, awake %llu us a picture", what, frames.turned, kSpeeds[frames.speed].mhz,
                                   frames.ns / frames.turned / 1000, frames.most / 1000, unit.napUs, unit.waiting.overslept, unit.waiting.strips, unit.waiting.awakeNs / frames.turned / 1000);
  for (uint32_t s = 0; s < DeskLayout::kSlots; s++) for (IOBufferMemoryDescriptor *b : buffer) if (b && memory.holder[s].memory == b) { desk.slot[s] = {}; memory.release(memory.holder[s]); }
  for (IOBufferMemoryDescriptor *b : buffer) OSSafeReleaseNULL(b);
  clearCount();
  return result;
}
int forceSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  int64_t v = hardware.forcedCount;
  int error = sysctl_handle_quad(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  IOLockLock(testLock);
  if (!v) hardware.forcedCount = 0;
  else if (!hardware.force(static_cast<uint32_t>(uint64_t(v) >> 32), static_cast<uint32_t>(v))) error = EINVAL;
  IOLockUnlock(testLock);
  return error;
}
// MANUAL: a driver adds them after startup (as in T30Usb). Only root can write them.
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_mdp_test, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, testSwitch, "I", "picture unit test: 10 * speed (0-3) + stage (1-9)");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_mdp_desk, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, deskSwitch, "A", "picture unit: the desktop's frames; a write counts anew");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_mdp_force, CTLTYPE_QUAD | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, forceSwitch, "Q", "picture unit test: a register's forced value, for experiments");
}

class T30Mdp : public IOService {
  OSDeclareDefaultStructors(T30Mdp)
public:
  bool start(IOService *provider) override;
  IOReturn callPlatformFunction(const OSSymbol *name, bool waitForFunction, void *p1, void *p2, void *p3, void *p4) override;
};
OSDefineMetaClassAndStructors(T30Mdp, IOService)

IOReturn T30Mdp::callPlatformFunction(const OSSymbol *name, bool waitForFunction, void *p1, void *p2, void *p3, void *p4)
{
  const bool enlarge = name && name->isEqualTo(kT30MdpEnlargeFunction);
  if (!enlarge && (!name || !name->isEqualTo(kT30MdpTurnFunction))) return IOService::callPlatformFunction(name, waitForFunction, p1, p2, p3, p4);
  T30MaliTurnRequest *q = static_cast<T30MaliTurnRequest *>(p1);      // the larger record begins with it
  if (!q || q->size != (enlarge ? sizeof(T30MdpEnlargeRequest) : sizeof(*q)) || !q->memory) return kIOReturnBadArgument;
  const uint32_t wide = enlarge ? static_cast<T30MdpEnlargeRequest *>(p1)->outWidth : 0, high = enlarge ? static_cast<T30MdpEnlargeRequest *>(p1)->outHeight : 0;
  if (enlarge && (!wide || !high)) return kIOReturnBadArgument;
  if (!sound(q, wide, high)) return kIOReturnUnsupported;
  if (!IOLockTryLock(testLock)) { frames.refused++; return kIOReturnBusy; }      // the self-test
  const IOReturn r = turnFrame(q, wide, high);
  if (r != kIOReturnSuccess) frames.refused++;
  IOLockUnlock(testLock);
  return r;
}

bool T30Mdp::start(IOService *provider)
{
  if (!number("t30-mdp", 0) || !IOService::start(provider)) return false;
  pretend = number("t30-mdp-fake", 0);
  testLock = IOLockAlloc();
  if (!testLock || !memory.open()) { IOLog("T30Mdp: the loader has not kept memory for it: no test\n"); return false; }
  if (!hardware.open(pretend)) { IOLog("T30Mdp: cannot map the registers\n"); return false; }
  sysctl_register_oid(&sysctl__kern_t30_mdp_test);
  sysctl_register_oid(&sysctl__kern_t30_mdp_desk);
  sysctl_register_oid(&sysctl__kern_t30_mdp_force);
  IOLog("T30Mdp: ready, memory at %#x; sysctl -w kern.t30_mdp_test=1 (nothing touched so far)\n", memory.base());
  if (pretend) {
    hardware.reg(kSpm + 0x16c) = kDisplay; hardware.reg(kSpm + 0x170) = kDisplay; hardware.reg(kTop + 0x20) = 0x707; hardware.reg(kSys + 0x100) = 0xffff; hardware.reg(kReaderPort) = 1; hardware.reg(kWriterPort) = 1; hardware.reg(kWriter + 0x1c) = 7;
    hardware.reg(kIommu) = 4;
    hardware.model = &fakeUnit; test.frames = 2; test.repeats = 1;
    IOLockLock(testLock); constexpr int stages[] = { 1, 2, 3, 6, 7, 8, 9, 8 }; for (const int stage : stages) runTest(stage, 3); IOLockUnlock(testLock);
  }
  registerService();
  return true;
}
