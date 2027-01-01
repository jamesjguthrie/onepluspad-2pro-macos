// SPDX-License-Identifier: BSD-2-Clause-Patent
// The video decoder of the MT6789 ("vdec", 0x16000000). Nothing happens without t30-vdec=1 or 2.
// t30-vdec=1: how the bootloader left it, READ ONLY. t30-vdec=2: the same, and a power-on test that only a command starts, never the boot
// (t30-vdec=3: and the stream decoder also for VideoToolbox, see below):
//   sysctl -w kern.t30_vdec_test=1    power the decoder up, read a few registers, power it down
//   sysctl -w kern.t30_vdec_test=2    the same, and in between let its bit reader read a small stream (T30VdecTest.h)
//   sysctl -w kern.t30_vdec_test=3    decode one picture, look at all memory it changed, and compare it with the right one
//   sysctl -w kern.t30_vdec_test=4    (5, 6) decode a whole small clip (T30VdecClips.h) and compare all its pictures
//   sysctl kern.t30_vdec_test         the last result: -1 not run, 0 good, 1 values or picture differ, 2 a step failed (decoder off again),
//                                     3 it stays on, 4 the memory does not hold the stream
//   sysctl -b kern.t30_vdec_dump      (root) the luma, chroma and motion buffers as the decoder left them; after a clip all pictures, luma and chroma
// Any HEVC or H.264 stream: the user client T30VdecClient (T30VdecABI.h), over T30VdecStream.h. Up to eight at a time, each with its own share of the memory, not
// while a test runs. The decoder has power only while a client is open. userland/hevc/t30dec.cpp uses it, for root.
// t30-vdec=3: also open to VideoToolbox's decoder service (the plug-in userland/t30vt): callers with Apple's entitlement com.apple.private.codec-registry,
// which that service has and which only Apple can give. Its sandbox names no class of ours: getProperty below, as in T30Mali.cpp.
// The same for Safari's graphics process, which decodes H.264 itself (T30VdecWho.h); t30-vdec-web=0 leaves it out (then it decodes in software, as before).
// t30-vdec-fake=1, for the emulator only: plain memory instead of the registers with just enough behind it for the power steps, no read-only part,
// and two tests run once at start (they have to end with result 2 at the bit reader): it exercises the buffers, the lock, the sysctl and the client.
// The read-only part logs, all from blocks that are always powered:
//  (1) SPM (0x10006000): power of the display domain (+0x354, status bit 21), the decoder's parent, and of the decoder (+0x340, bit 16);
//  (2) infracfg_ao (0x10001000): the bus protection in front of the decoder (+0x2d0 enable, +0x2ec state, bits 24 and 25);
//  (3) topckgen (0x10000000): the decoder's clock mux (+0xf0: bits 11:8 source, bit 15 gated);
//  (4) eFuse (0x11c10000): the words with the decoder's fuses (index 1 of the bootloader's list = +0x30; +0x38 is index 2, in case
//      the list is counted from one): bits 7:6 video size, 8 HEVC off, 10 VP9 off, 12 10-bit off, as the vendor's library decodes them.
// It never touches the decoder's own registers (0x16000000-0x1602ffff): a read there while its domain is off hangs the bus.
// Then the memory: DRAM data rate (T30DramRate.h) and the DVFS controller's level (dvfsrc 0x10012000: +0 control, +0xc request, +0xd44
// level), once at start and every 2 s; a line for each change (the first 60) and the properties dram-rate, dram-rate-min, dram-rate-max,
// dram-changes (ioreg -c T30Vdec -l).
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOUserClient.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include "T30DramRate.h"
#include "T30VdecStream.h"
#include "T30VdecWho.h"
#include "T30VdecClip.h"
#include "T30VdecClips.h"

inline void *operator new(size_t, void *where) noexcept { return where; }      // the kernel's C++ has no <new>

namespace {
uint32_t number(const char *name, uint32_t other) { uint32_t v; return PE_parse_boot_argn(name, &v, sizeof(v)) ? v : other; }

// ---- the power-on test, by hand (t30-vdec=2)
struct Hardware {
  struct Window { uint32_t at, bytes; volatile uint32_t *map; IOMemoryMap *held; } window[6] = {
    { t30vdec::kTop, 0x1000, nullptr, nullptr }, { t30vdec::kInfra, 0x1000, nullptr, nullptr }, { t30vdec::kSpm, 0x1000, nullptr, nullptr },
    { t30vdec::kSmi, 0x3000, nullptr, nullptr }, { t30vdec::kIommu, 0x1000, nullptr, nullptr }, { t30vdec::kBase, 0x30000, nullptr, nullptr } };
  bool open(bool fake)      // maps only, no access
  {
    for (Window &w : window) {
      if (fake) { w.map = static_cast<volatile uint32_t *>(IOMallocZero(w.bytes)); if (!w.map) return false; continue; }
      IODeviceMemory *range = IODeviceMemory::withRange(w.at, w.bytes);
      w.held = range ? range->map(kIOMapInhibitCache) : nullptr;
      OSSafeReleaseNULL(range);
      if (!w.held) return false;
      w.map = reinterpret_cast<volatile uint32_t *>(w.held->getVirtualAddress());
    }
    return true;
  }
  volatile uint32_t *find(uint32_t at)
  {
    for (Window &w : window) if (at - w.at < w.bytes) return w.map + (at - w.at) / 4;
    panic("T30Vdec: no window for %#x", at);
  }
  uint32_t read(uint32_t at) { const uint32_t v = *find(at); __asm__ volatile("dmb oshld" ::: "memory"); return v; }
  void write(uint32_t at, uint32_t v) { __asm__ volatile("dmb oshst" ::: "memory"); *find(at) = v; __asm__ volatile("dsb osh" ::: "memory"); if (pretend) follow(at, v); }
  bool pretend = false;
  void follow(uint32_t at, uint32_t v)      // t30-vdec-fake: what the power steps wait for
  {
    using namespace t30vdec;
    auto set = [this](uint32_t a, uint32_t on, uint32_t off) { volatile uint32_t *p = find(a); *p = (*p & ~off) | on; };
    if (at == kControl) {
      const bool on = (v & kOn) && (v & kOn2);
      for (uint32_t i = 0; i < 2; i++) set(kSpm + 0x16c + 4 * i, on ? kDomain : 0, on ? 0 : kDomain);
      set(at, v & kSramOff ? kSramAck : 0, v & kSramOff ? 0 : kSramAck);
    }
    if (at == kInfra + 0x2d4) set(kInfra + 0x2ec, v, 0);
    if (at == kInfra + 0x2d8) set(kInfra + 0x2ec, 0, v);
    if (at == kTop + 0x8) set(kTop + 0xf0, *find(kTop + 0xf4), 0xf00);
    if (at == kGcon + 0xc) set(kGcon + 0x8, 0, v);
    if (at == kGcon + 0x4) set(kGcon, 0, v);
    if (at == kMisc + 0x100) set(kMisc + 0x104, 0x11, 0);
  }
  uint64_t microseconds() { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000; }
  void rest() { IOSleep(1); }
  void delay(uint32_t us) { IODelay(us); }
  bool known = false;      // it went on and off without trouble since the start: no need to wait for the log any more
  void settle() { if (!known) IOSleep(40); }      // lets the log go out before a step that could hang
  void note(const char *format, ...) __printflike(2, 3)
  {
    char line[400];
    va_list a; va_start(a, format); vsnprintf(line, sizeof(line), format, a); va_end(a);
    IOLog("T30Vdec: test: %s\n", line);
  }
};
// The place of the stream and the pictures: t30-vdec-mem=, t30-vdec-size=, physical, below 4 GB (the decoder's addresses have 32 bits) and NOT
// macOS's memory: the loader keeps the piece out of what it hands over and says so by turning t30-vdec-kept=0 into a 1. Without that 1 nothing here
// touches it.
using t30vdec::Frame;
Hardware hardware;
IOLock *testLock;
Frame frame;
uint32_t testAt, testBytes;
int testResult = -1;
t30vdec::Shares shares;      // the clients' memory; under testLock, as everything here
bool forVideoToolbox, forWeb;
constexpr uint32_t kPage = 4096, kPictureBytes = Frame::kLumaBytes + Frame::kChromaBytes, kClipStages = sizeof(t30vdec::kClips) / sizeof(*t30vdec::kClips);
int lastStage = 0;

bool fillMemory(const t30vdec::Clip *clip)
{
  if (clip) frame.fill(*clip); else frame.fill(kClip, sizeof(kClip));
  __asm__ volatile("dsb sy" ::: "memory");
  if (clip ? frame.holds(*clip) : frame.filled(kClip, sizeof(kClip))) return true;
  hardware.note("memory at %#x does not hold what was written", testAt);
  return false;
}

// Everything the decoder changed in the 8 MB, and the picture. True when the picture is the right one and nothing else was written.
bool lookAtMemory()
{
  struct { const char *name; uint32_t at, bytes; } const part[] = { { "luma", Frame::kLuma, Frame::kLumaBytes }, { "chroma", Frame::kChroma, Frame::kChromaBytes }, { "motion", Frame::kMotion, Frame::kMotionBytes } };
  uint32_t first, last, words, stray = 0;
  for (auto &p : part) {
    const bool any = frame.changed(p.at, p.at + p.bytes, first, last, words);
    hardware.note("%s: %u of %u bytes written%s%#x to %#x", p.name, words * 8, p.bytes, any ? ", from +" : ": ", any ? first - p.at : 0, any ? last - p.at : 0);
  }
  uint32_t lines = 0;
  for (uint32_t at = 2 * kPage; at < Frame::kBytes; at += kPage) {
    bool own = false;
    for (auto &p : part) own |= at >= p.at && at < p.at + p.bytes;
    if (own || !frame.changed(at, at + kPage, first, last, words)) continue;
    stray++;
    if (lines++ < 8) hardware.note("OUTSIDE its buffers: %u bytes at +%#x to %#x", words * 8, first, last);
  }
  const uint64_t luma = frame.hash(Frame::kLuma, 32, t30vdec::kPictureHeight), chroma = frame.hash(Frame::kChroma, 16, t30vdec::kPictureHeight / 2);
  const bool y = luma == t30vdec::kLumaHash, c = chroma == t30vdec::kChromaHash;
  hardware.note("PICTURE: luma %s (%#llx), chroma %s (%#llx), %u pages written outside the buffers", y ? "RIGHT" : "differs", luma, c ? "RIGHT" : "differs", chroma, stray);
  return y && c && !stray;
}

// The same for a clip: every picture against ffmpeg's, the streams untouched, nothing written between the buffers.
bool lookAtClip(const t30vdec::Clip &c)
{
  uint32_t right = 0, stray = 0, lines = 0, first, last, words, motion = 0;
  for (uint32_t k = 0; k < c.count; k++) {
    const uint32_t at = Frame::place(64 + 2 * k, k);
    const uint64_t luma = frame.hash(at, 32, t30vdec::kPictureHeight), chroma = frame.hash(at + Frame::kChromaOn, 16, t30vdec::kPictureHeight / 2);
    const bool y = luma == c.pictures[k].luma, u = chroma == c.pictures[k].chroma;
    right += y && u;
    if (!y || !u) hardware.note("picture %u: luma %s, chroma %s", k, y ? "right" : "DIFFERS", u ? "right" : "DIFFERS");
  }
  for (uint32_t at = c.count * Frame::kStreamApart; at < Frame::kBytes; at += kPage) {
    bool own = false;
    for (uint32_t k = 0; k < c.count; k++) {
      const uint32_t y = Frame::place(64 + 2 * k, k), u = y + Frame::kChromaOn;
      own |= (at >= y && at < y + Frame::kLumaBytes) || (at >= u && at < u + Frame::kChromaBytes);
    }
    for (uint32_t m = 0; m < Frame::kMotions; m++) { const uint32_t v = Frame::place(16 + m, 0); if (at >= v && at < v + Frame::kMotionBytes) { own = true; motion += frame.changed(at, at + kPage, first, last, words) && at == v; } }
    if (own || !frame.changed(at, at + kPage, first, last, words)) continue;
    stray++;
    if (lines++ < 8) hardware.note("OUTSIDE its buffers: %u bytes at +%#x to %#x", words * 8, first, last);
  }
  const bool streams = frame.holds(c);
  hardware.note("PICTURES: %u of %u RIGHT; motion data in %u buffers; streams %s; %u pages written outside the buffers", right, c.count, motion, streams ? "untouched" : "CHANGED", stray);
  return right == c.count && streams && !stray;
}

void runTest(int stage)      // with testLock
{
  const t30vdec::Clip *clip = stage >= 4 ? &t30vdec::kClips[stage - 4] : nullptr;
  lastStage = stage;
  if (!fillMemory(clip)) testResult = 4;
  else {
    hardware.note("stage %d, %s at %#x", stage, clip ? clip->name : "one picture's stream", testAt);
    t30vdec::Test<Hardware> test(hardware, kClip, sizeof(kClip), testAt);
    testResult = test.run(stage, kClipSliceAt);
    if (stage == 3 && testResult != 3 && !lookAtMemory() && !testResult) testResult = 1;
    if (clip && testResult != 3 && !lookAtClip(*clip) && !testResult) testResult = 1;
    hardware.note("stage %d: result %d (%s), %u equal, %u different", stage, testResult, testResult == 0 ? "GOOD" : testResult == 1 ? "values or picture differ" :
                  testResult == 2 ? "a step failed, decoder off" : "the decoder stays on", test.equal, test.different);
  }
}
int testSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  int v = testResult;
  const int error = sysctl_handle_int(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  if (v < 1 || v > 3 + static_cast<int>(kClipStages)) return EINVAL;
#ifdef T30VDEC_NO_RECORDINGS      // the public copy: tests 3 to 6 replay recordings that are not in it (T30VdecPicture.h); decoding does not need them
  if (v > 2) return ENOTSUP;
#endif
  IOLockLock(testLock);
  const bool busy = shares.used() || testResult == 3;      // 3: the decoder stayed on after an earlier run
  if (!busy) runTest(v);
  IOLockUnlock(testLock);
  return busy ? EBUSY : 0;
}
int dump(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
  if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
  if (req->newptr) return EPERM;
  IOLockLock(testLock);
  const uint32_t pictures = lastStage >= 4 ? t30vdec::kClips[lastStage - 4].count : 0, size = pictures ? pictures * kPictureBytes : kPictureBytes + Frame::kMotionBytes;
  uint64_t *copy = req->oldptr ? static_cast<uint64_t *>(IOMallocZero(size)) : nullptr;
  if (copy) {
    uint32_t n = 0;
    auto add = [&](uint32_t from, uint32_t bytes) { for (uint32_t i = 0; i < bytes / 8; i++) copy[n++] = frame.p[from / 8 + i]; };
    for (uint32_t k = 0; k < pictures; k++) { add(Frame::place(64 + 2 * k, k), Frame::kLumaBytes); add(Frame::place(65 + 2 * k, k), Frame::kChromaBytes); }
    if (!pictures) { add(Frame::kLuma, Frame::kLumaBytes); add(Frame::kChroma, Frame::kChromaBytes); add(Frame::kMotion, Frame::kMotionBytes); }
  }
  IOLockUnlock(testLock);
  if (!req->oldptr) return SYSCTL_OUT(req, nullptr, size);
  if (!copy) return ENOMEM;
  const int error = SYSCTL_OUT(req, copy, size);
  IOFree(copy, size);
  return error;
}
// MANUAL: a driver adds it after startup (as in T30Usb). Only root can write it.
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_vdec_test, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, testSwitch, "I", "video decoder test: 1 power only, 2 with the bit reader, 3 one picture, 4-6 whole clips");
// H.264: forces single bits of the five mode registers (T30H264Hw.h, ModeLab; none of them holds an address). Root only.
//   sysctl -w kern.t30_vdec_mode=1RBB   register R (0 to 4), bit BB: 1          =2RBB   0 (BB 99: all bits)          =0   none forced any more
//   =3001 the number of a frame as the vendor writes it, wrong with the lower field first (T30H264Hw.h, frameOrder)          =3000 ours again
t30h264::ModeLab lab; bool labSaid = false;
void sayLab() { const uint32_t *f = lab.found; hardware.note("H.264 mode registers after a reset: mv+220 %#x, vld+ec %#x, vldtop+9c %#x, mc+768 %#x, mc+920 %#x", f[0], f[1], f[2], f[3], f[4]); labSaid = true; }
int labSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  int v = 0; for (uint32_t k = 0; k < t30h264::ModeLab::kCount; k++) v += __builtin_popcount(lab.ones[k] | lab.zeros[k]);
  v += lab.plainOrder;
  const int error = sysctl_handle_int(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  const uint32_t to = static_cast<uint32_t>(v) / 1000, k = static_cast<uint32_t>(v) / 100 % 10, bit = static_cast<uint32_t>(v) % 100;
  if (v == 3000 || v == 3001) { IOLockLock(testLock); lab.plainOrder = v == 3001; IOLockUnlock(testLock); return 0; }
  if (v && (v < 0 || to < 1 || to > 2 || k >= t30h264::ModeLab::kCount || (bit > 31 && bit != 99))) return EINVAL;
  IOLockLock(testLock);
  if (!v) { lab.plainOrder = false; for (uint32_t i = 0; i < t30h264::ModeLab::kCount; i++) lab.ones[i] = lab.zeros[i] = 0; }
  else { const uint32_t mask = bit == 99 ? ~0u : 1u << bit; lab.ones[k] &= ~mask; lab.zeros[k] &= ~mask; (to == 1 ? lab.ones : lab.zeros)[k] |= mask; }
  IOLockUnlock(testLock);
  return 0;
}
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_vdec_mode, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, labSwitch, "I", "video decoder: forced bits of the H.264 mode registers, for experiments");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_vdec_dump, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, dump, "S,t30vdec", "video decoder test: luma, chroma and motion buffers");

bool offerTest(bool fake)      // at start: only the lock, the maps and the switches
{
  testAt = number("t30-vdec-mem", 0);
  constexpr uint32_t kPictureUnit = 0x4200000;      // the end of the piece is T30Mdp's when that is on (T30Mdp.cpp)
  const uint32_t all = number("t30-vdec-size", 0), size = number("t30-mdp", 0) && all > kPictureUnit ? all - kPictureUnit : all;
  if (number("t30-vdec-kept", 0) != 1) { hardware.note("the loader did not keep %#x bytes at %#x: not touched", size, testAt); return false; }
  if (testAt < 0x40000000 || (testAt & 0xfffff) || size < Frame::kBytes || testAt + size < testAt || (size & 0xfffff)) { hardware.note("t30-vdec-mem=%#x, t30-vdec-size=%#x: not usable", testAt, size); return false; }
  testBytes = size;
  IODeviceMemory *range = IODeviceMemory::withRange(testAt, size);
  IOMemoryMap *map = range ? range->map(kIOMapWriteCombineCache) : nullptr;
  OSSafeReleaseNULL(range);
  if (!map) return false;
  frame.p = reinterpret_cast<volatile uint64_t *>(map->getVirtualAddress());
  for (uint32_t i = 0; i < size; i += 64) __asm__ volatile("dc civac, %0" :: "r"(map->getVirtualAddress() + i) : "memory");      // lines the bootloader may have left
  __asm__ volatile("dsb sy" ::: "memory");
  testLock = IOLockAlloc();
  if (!testLock || !hardware.open(fake)) return false;
  sysctl_register_oid(&sysctl__kern_t30_vdec_test);
  sysctl_register_oid(&sysctl__kern_t30_vdec_dump);
  sysctl_register_oid(&sysctl__kern_t30_vdec_mode);
  if (fake) {
    hardware.write(t30vdec::kSpm + 0x16c, t30vdec::kDisplay); hardware.write(t30vdec::kSpm + 0x170, t30vdec::kDisplay);
    hardware.write(t30vdec::kTop + 0xf0, t30vdec::kSlowSource << 8); hardware.write(t30vdec::kControl, 0x1112);
    hardware.pretend = true;
    IOLockLock(testLock); runTest(3); runTest(5); IOLockUnlock(testLock);
  }
  return true;
}

struct Area {      // no write on purpose
  IOMemoryMap *map = nullptr;
  bool open(uint64_t at, uint64_t bytes)
  {
    IODeviceMemory *range = IODeviceMemory::withRange(at, bytes);
    map = range ? range->map(kIOMapInhibitCache | kIOMapReadOnly) : nullptr;
    OSSafeReleaseNULL(range);
    return map;
  }
  uint32_t read(uint32_t offset)
  {
    const uint32_t v = *reinterpret_cast<const volatile uint32_t *>(map->getVirtualAddress() + offset);
    __asm__ volatile("dmb oshld" ::: "memory");
    return v;
  }
  void close() { OSSafeReleaseNULL(map); }
};
constexpr uint32_t kEveryMs = 2000, kLines = 60;
}

class T30Vdec : public IOService {
  OSDeclareDefaultStructors(T30Vdec)
public:
  bool start(IOService *provider) override;
  using IOService::newUserClient;
  IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties, IOUserClient **handler) override;
  // The kernel asks this at each open; the process whose name (16 characters) it gets skips the sandbox's verdict (T30Mali.cpp says more). Ours is below.
  OSObject *getProperty(const char *key) const override;
  using IOService::getProperty;
private:
  void note(const char *format, ...) __printflike(2, 3);
  void decoder();
  void memory(IOTimerEventSource *);
  Area phyNao, phyAo, dvfsrc;
  IOWorkLoop *loop = nullptr;
  IOTimerEventSource *timer = nullptr;
  T30DramRate last = { 0, ~0u, ~0u };
  uint32_t least = ~0u, most = 0, changes = 0;
  bool offered = false; OSString *grant[t30vdec::kProgramCount] = {};
};

OSDefineMetaClassAndStructors(T30Vdec, IOService)

static bool entitled(task_t task, const char *name)
{
  OSObject *e = IOUserClient::copyClientEntitlement(task, name);
  const bool yes = e == kOSBooleanTrue;
  OSSafeReleaseNULL(e);
  return yes;
}

OSObject *T30Vdec::getProperty(const char *key) const
{
  if (!key || strcmp(key, "NativeSandboxGrantProcess")) return IOService::getProperty(key);
  char name[17] = {};
  proc_selfname(name, sizeof(name));
  if (!grant[0]) return nullptr;
  const unsigned i = t30vdec::skipsSandbox(name, forWeb, [](const char *e) { return entitled(current_task(), e); });
  return i < t30vdec::kProgramCount ? grant[i] : nullptr;
}

// ---- any stream, for several clients in turn
namespace {
t30vdec::Engine<Hardware> engine(hardware);
struct StreamMemory {      // a client's share as the CPU sees it: not cached, writes combined
  uint32_t from = 0;
  void copy(uint32_t at, const uint8_t *data, uint32_t bytes) { memcpy(place(at), data, bytes); }
  void zero(uint32_t at, uint32_t bytes) { volatile uint8_t *p = place(at); while (bytes--) *p++ = 0; }
  void fence() { __asm__ volatile("dsb sy" ::: "memory"); }
  // What the last client left there is nobody else's business: a picture with missing parts would show it.
  void wipe(uint32_t bytes) { volatile uint64_t *p = reinterpret_cast<volatile uint64_t *>(place(0)); for (uint32_t i = 0; i < bytes / 8; i++) p[i] = 0; fence(); renew(0, bytes); }
  uint8_t *place(uint32_t at) const { return reinterpret_cast<uint8_t *>(const_cast<uint64_t *>(frame.p)) + from + at; }
  // A client with a cached view must not see lines the CPU fetched before the decoder wrote the picture.
  void renew(uint32_t at, uint32_t bytes) const
  {
    const uint8_t *p = place(at & ~63u), *const end = place(at + bytes);
    for (; p < end; p += 64) __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
  }
};
using Stream = t30vdec::AnyStream<Hardware, StreamMemory>; using HevcStream = t30vdec::HevcStream<Hardware, StreamMemory>; using H264Stream = t30vdec::H264Stream<Hardware, StreamMemory>;
static constexpr size_t kStreamSize = sizeof(H264Stream) > sizeof(HevcStream) ? sizeof(H264Stream) : sizeof(HevcStream);
}

class T30VdecClient : public IOUserClient {
  OSDeclareDefaultStructors(T30VdecClient)
public:
  bool initWithTask(task_t owningTask, void *securityID, UInt32 type) override;
  bool start(IOService *provider) override;
  IOReturn clientClose() override;
  IOReturn clientDied() override { return clientClose(); }
  void free() override;
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override;
  IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override;
private:
  static IOReturn method(OSObject *target, void *, IOExternalMethodArguments *args);
  IOReturn fetch(IOExternalMethodArguments *args);
  void decode(T30VdecAbiPicture &p);
  void shut();      // with door and testLock
  // door: this client's own lock, always taken before testLock. The unit is copied under it alone: its pages may have to come from a disk or from another
  // program, and the other clients must not wait for that.
  IOLock *door = nullptr; IOMemoryDescriptor *view = nullptr;
  StreamMemory memory;
  void *place = nullptr; Stream *stream = nullptr; uint8_t *unit = nullptr;
  uint32_t filled = 0, unitBytes = 0, wanted = 0, codec = kT30VdecHevc; t30vdec::Shares::Share share; bool cached = false;
};

static bool mayDecode(task_t task, void *securityID)
{
  if (IOUserClient::clientHasPrivilege(securityID, kIOClientPrivilegeAdministrator) == kIOReturnSuccess) return true;
  return forVideoToolbox && t30vdec::mayOpen(forWeb, [task](const char *e) { return entitled(task, e); });
}

OSDefineMetaClassAndStructors(T30VdecClient, IOUserClient)

// This form, the one IOServiceOpen calls: when the shorter one refuses, IOService's own version of this one goes on and makes the client named by
// IOUserClientClass, without our checks (metal36 in the emulator: "nobody" got in). So no IOUserClientClass here, and the client checks again itself.
IOReturn T30Vdec::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *, IOUserClient **handler)
{
  if (type >> 16 >= kT30VdecCodecs) return kIOReturnUnsupported;
  if ((type & 0xffff) > testBytes >> 20) return kIOReturnNoMemory;
  if (!offered) return kIOReturnNotReady;
  if (!mayDecode(owningTask, securityID)) return kIOReturnNotPrivileged;
  T30VdecClient *c = new T30VdecClient;
  if (!c || !c->initWithTask(owningTask, securityID, type)) { OSSafeReleaseNULL(c); return kIOReturnNoMemory; }
  if (!c->attach(this)) { c->release(); return kIOReturnError; }
  if (!c->start(this)) { c->detach(this); c->release(); return kIOReturnExclusiveAccess; }
  *handler = c;
  return kIOReturnSuccess;
}

bool T30VdecClient::initWithTask(task_t owningTask, void *securityID, UInt32 type)
{
  wanted = (type & 0xffff) << 20; codec = type >> 16;      // newUserClient has checked them
  door = IOLockAlloc();
  return door && mayDecode(owningTask, securityID) && IOUserClient::initWithTask(owningTask, securityID, type);
}

bool T30VdecClient::start(IOService *provider)
{
  if (!IOUserClient::start(provider)) return false;
  IOLockLock(testLock);
  bool good = testResult != 3 && shares.take(testBytes, wanted, share);
  if (good) {
    IOLockUnlock(testLock); memory.from = share.from; memory.wipe(share.bytes); IOLockLock(testLock);      // nobody else has this share, and they need not wait
    view = IODeviceMemory::withRange(testAt + share.from, share.bytes);
    place = IOMallocZero(kStreamSize);
    if (place) {
      const uint32_t at = testAt + share.from;
      if (codec == kT30VdecH264) { H264Stream *s = new (place) H264Stream(engine, memory, at, share.bytes); s->experiment(&lab); stream = s; } else stream = new (place) HevcStream(engine, memory, at, share.bytes);
    }
    if (stream) { unitBytes = stream->unitBytes(); unit = static_cast<uint8_t *>(IOMallocZero(unitBytes)); }
    good = unit && view && testResult != 3 && stream->open();
    if (!good) shut();
  }
  IOLockUnlock(testLock);
  if (!good) IOUserClient::stop(provider);
  return good;
}

void T30VdecClient::shut()
{
  if (stream && !stream->close()) testResult = 3;      // its power stays on: nobody may use it any more
  if (stream && !engine.count()) hardware.known = testResult != 3 && engine.proven;
  // The mappings go before the memory does: a client may keep its connection's port, and with it a view of what the next one decodes.
  if (view) { while (IOMemoryMap *m = removeMappingForDescriptor(view)) { m->unmap(); m->release(); } OSSafeReleaseNULL(view); }
  if (share.bytes) shares.give(share);
  share = {}; stream = nullptr;
  if (place) { IOFree(place, kStreamSize); place = nullptr; }
  if (unit) { IOFree(unit, unitBytes); unit = nullptr; }
}

IOReturn T30VdecClient::clientClose()
{
  IOLockLock(door); IOLockLock(testLock);
  if (stream) shut();
  IOLockUnlock(testLock); IOLockUnlock(door);
  if (!isInactive()) terminate();
  return kIOReturnSuccess;
}

void T30VdecClient::free()
{
  if (testLock) { IOLockLock(testLock); if (stream) shut(); IOLockUnlock(testLock); }
  if (door) IOLockFree(door);
  IOUserClient::free();
}

IOReturn T30VdecClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory)
{
  if (type != kT30VdecMemoryPlain && type != kT30VdecMemoryCached) return kIOReturnBadArgument;
  IOLockLock(door);
  IOMemoryDescriptor *range = stream ? view : nullptr;
  if (range) { range->retain(); if (type == kT30VdecMemoryCached) cached = true; }
  IOLockUnlock(door);
  if (!range) return kIOReturnNotOpen;
  *memory = range; *options = kIOMapReadOnly | (type == kT30VdecMemoryCached ? kIOMapCopybackCache : kIOMapWriteCombineCache);
  return kIOReturnSuccess;
}

IOReturn T30VdecClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *)
{
  static const IOExternalMethodDispatch table[kT30VdecMethods] = {
    { &method, 0, 0, 0, sizeof(T30VdecAbiInfo) }, { &method, 0, kIOUCVariableStructureSize, 0, sizeof(T30VdecAbiPicture) }, { &method, 1, 0, 0, 0 }, { &method, 0, 0, 0, 0 } };
  if (selector >= kT30VdecMethods) return kIOReturnUnsupported;
  return IOUserClient::externalMethod(selector, args, const_cast<IOExternalMethodDispatch *>(&table[selector]), this, nullptr);
}

IOReturn T30VdecClient::fetch(IOExternalMethodArguments *args)      // the unit is copied first: the caller cannot change it under the parser
{
  filled = 0;
  if (IOMemoryDescriptor *d = args->structureInputDescriptor) {
    const IOByteCount length = d->getLength();
    if (length > unitBytes) { filled = ~0u; return kIOReturnSuccess; }
    const IOReturn wired = d->prepare(kIODirectionOut);
    if (wired != kIOReturnSuccess) return wired;
    filled = static_cast<uint32_t>(d->readBytes(0, unit, length));
    d->complete(kIODirectionOut);
    if (filled != length) return kIOReturnVMError;
  } else {
    filled = args->structureInputSize;
    if (filled > unitBytes || (filled && !args->structureInput)) return kIOReturnBadArgument;
    memcpy(unit, args->structureInput, filled);
  }
  return kIOReturnSuccess;
}

void T30VdecClient::decode(T30VdecAbiPicture &p)
{
  if (filled == ~0u) { p = {}; p.status = kT30VdecTooLarge; return; }
  stream->decode(unit, filled, p);
  if (codec == kT30VdecH264 && !labSaid && p.status == kT30VdecPicture) sayLab();
  if (cached && p.status == kT30VdecPicture) { memory.renew(p.lumaAt, p.lumaBytes); memory.renew(p.chromaAt, p.chromaBytes); }
}

IOReturn T30VdecClient::method(OSObject *target, void *, IOExternalMethodArguments *args)
{
  T30VdecClient *c = static_cast<T30VdecClient *>(target);
  if (args->selector < kT30VdecRelease && !args->structureOutput) return kIOReturnBadArgument;
  IOLockLock(c->door);
  IOReturn rc = !c->stream ? kIOReturnNotOpen : args->selector == kT30VdecDecode ? c->fetch(args) : kIOReturnSuccess;
  if (rc != kIOReturnSuccess) { IOLockUnlock(c->door); return rc; }
  IOLockLock(testLock);
  switch (args->selector) {
  case kT30VdecInfo: c->stream->info(*static_cast<T30VdecAbiInfo *>(args->structureOutput)); break;
  case kT30VdecDecode: c->decode(*static_cast<T30VdecAbiPicture *>(args->structureOutput)); break;
  case kT30VdecRelease: if (args->scalarInput[0] < t30h264::kSlots) c->stream->release(static_cast<uint32_t>(args->scalarInput[0])); else rc = kIOReturnBadArgument; break;
  case kT30VdecFlush: c->stream->flush(); break;
  default: rc = kIOReturnUnsupported;
  }
  IOLockUnlock(testLock); IOLockUnlock(c->door);
  return rc;
}

void T30Vdec::note(const char *format, ...)
{
  char line[400];
  va_list a; va_start(a, format); vsnprintf(line, sizeof(line), format, a); va_end(a);
  IOLog("T30Vdec: %s\n", line);
}

void T30Vdec::decoder()
{
  Area spm, infra, top, fuse;
  if (spm.open(0x10006000, 0x1000)) {
    const uint32_t s1 = spm.read(0x16c), s2 = spm.read(0x170);
    const struct { const char *name; uint32_t control, bit; } domain[] = { { "display", 0x354, 21 }, { "decoder", 0x340, 16 } };
    for (auto &d : domain) {
      const uint32_t c = spm.read(d.control), on = (s1 >> d.bit & 1) + (s2 >> d.bit & 1);
      note("power, %s domain: %s, control %#x (reset released %u, isolated %u, on %u %u, clock off %u, SRAM off %u acknowledged %u)", d.name,
           on == 2 ? "ON" : on ? "HALF ON" : "off", c, c & 1, c >> 1 & 1, c >> 2 & 1, c >> 3 & 1, c >> 4 & 1, c >> 8 & 1, c >> 12 & 1);
      if (d.bit == 16) setProperty("decoder-power", on, 32);
    }
    note("power status words %#x %#x", s1, s2);
    spm.close();
  } else note("cannot map the power controller");
  if (infra.open(0x10001000, 0x1000)) {
    note("bus protection: enable %#x, state %#x (the decoder's bits 24 and 25)", infra.read(0x2d0), infra.read(0x2ec));
    infra.close();
  } else note("cannot map infracfg");
  if (top.open(0x10000000, 0x1000)) {
    static const char *const from[] = { "26 MHz", "univpll 192M/2", "univpll/5/4", "mainpll/5", "mainpll/5/2", "mmpll/6/2", "univpll/5/2", "mainpll/4/2", "univpll/4/2" };
    const uint32_t v = top.read(0xf0), i = v >> 8 & 15;
    note("clock mux word %#x: source %u%s%s, %s", v, i, i < 9 ? " = " : "", i < 9 ? from[i] : "", v >> 15 & 1 ? "gated" : "running");
    top.close();
  } else note("cannot map the clock muxes");
  if (fuse.open(0x11c10000, 0x1000)) {
    static constexpr uint32_t words[] = { 0x30, 0x38 };
    for (uint32_t at : words) {
      const uint32_t v = fuse.read(at);
      note("fuses +%#x: %#x: video %u, HEVC %s, VP9 %s, 10-bit %s", at, v, v >> 6 & 3, v >> 8 & 1 ? "OFF" : "allowed", v >> 10 & 1 ? "OFF" : "allowed",
           v >> 12 & 1 ? "OFF" : "allowed");
    }
    fuse.close();
  } else note("cannot map the fuses");
}

void T30Vdec::memory(IOTimerEventSource *)
{
  auto rate = [this] { return t30DramRate([this](unsigned area, uint32_t at) { return (area ? phyAo : phyNao).read(at); }); };
  T30DramRate r = rate();
  const T30DramRate again = rate();
  if (r.rate == again.rate && r.level == again.level) {      // else it changed in between: the next round sees it
    if (r.rate != last.rate || r.level != last.level) {
      if (last.level != ~0u) changes++;
      if (changes < kLines)
        note("memory: %u MT/s (settings row %u, PLL %u); DVFS control %#x, request %#x, level %#x", r.rate, r.level, r.pll, dvfsrc.read(0), dvfsrc.read(0xc), dvfsrc.read(0xd44));
      last = r;
      if (r.rate < least) least = r.rate;
      if (r.rate > most) most = r.rate;
      setProperty("dram-rate", r.rate, 32); setProperty("dram-rate-min", least, 32); setProperty("dram-rate-max", most, 32); setProperty("dram-changes", changes, 32);
    }
  }
  if (timer) timer->setTimeoutMS(kEveryMs);
}

bool T30Vdec::start(IOService *provider)
{
  if (!number("t30-vdec", 0) || !IOService::start(provider)) return false;
  const bool fake = number("t30-vdec-fake", 0);
  if (!fake) decoder();
  if (fake) note("FAKE registers (emulator)");
  else if (phyNao.open(0x10236000, 0x1000) && phyAo.open(0x10238000, 0x2000) && dvfsrc.open(0x10012000, 0x1000)) {
    loop = IOWorkLoop::workLoop();
    timer = loop ? IOTimerEventSource::timerEventSource(this, OSMemberFunctionCast(IOTimerEventSource::Action, this, &T30Vdec::memory)) : nullptr;
    if (timer && loop->addEventSource(timer) != kIOReturnSuccess) OSSafeReleaseNULL(timer);
    if (timer) timer->setTimeoutMS(1); else memory(nullptr);
  } else note("cannot map the memory controller");
  forVideoToolbox = number("t30-vdec", 0) >= 3;
  if (number("t30-vdec", 0) >= 2) { offered = offerTest(fake);
    forWeb = forVideoToolbox && number("t30-vdec-web", 1);
    if (offered && forVideoToolbox) { for (unsigned i = 0; i < t30vdec::kProgramCount; i++) grant[i] = OSString::withCString(t30vdec::kPrograms[i].name); note("open to VideoToolbox's decoder service%s", forWeb ? " and Safari's graphics process" : ""); }
    note("power-on test and stream decoder: %s", offered ? "sysctl -w kern.t30_vdec_test=1 to 6; t30dec" : "NOT available"); }
  note("done (nothing written)");
  registerService();
  return true;
}
