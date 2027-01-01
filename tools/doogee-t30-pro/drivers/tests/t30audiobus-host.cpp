// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30audiobus-host.cpp   drivers/T30AudioBus.h on a computer: its i2c part must do to an invented controller, access for access, what T30Battery.cpp does, which works on the
// tablet; and nothing may be touched that is not on its list. work/audio/build/test.sh makes the two files it includes from today's drivers:
//   bus.inc      T30AudioBus.h without its #include lines        battery.inc   timing(), setUp() and transfer() of T30Battery.cpp
// What this can not show: that the controllers of the amplifiers are clocked and wired as those of the charger.
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "patched/T30Pmic.h"

static uint32_t checks = 0, failures = 0;
static bool ok(bool good, const char *f, ...) __attribute__((format(printf, 2, 3)));
static bool ok(bool good, const char *f, ...) { checks++; if (good) return true; if (failures++ < 25) { char l[400]; va_list a; va_start(a, f); vsnprintf(l, sizeof l, f, a); va_end(a); printf("  WRONG: %s\n", l); } return false; }

// ---- the kernel, as much as the file needs ----
typedef int32_t IOReturn; typedef uint32_t IOOptionBits; typedef uint64_t IOByteCount; typedef struct Task *task_t; static task_t kernel_task = nullptr;
enum { kIOReturnSuccess = 0, kIODirectionInOut = 3, kIOMemoryPhysicallyContiguous = 0x10, kIOMapInhibitCache = 0x100, kIOMapWriteCombineCache = 0x400, kIOMemoryMapperNone = 0x800 };
static uint64_t gNs = 1000000000; static uint64_t gSlept = 0;
static uint64_t mach_absolute_time() { return gNs; } static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *n) { *n = t; }
static void IODelay(unsigned us) { gNs += us * 1000ull; } static void IOSleep(unsigned ms) { gNs += ms * 1000000ull; gSlept += ms; }
static std::string gLog; static void IOLog(const char *f, ...) { char l[400]; va_list a; va_start(a, f); vsnprintf(l, sizeof l, f, a); va_end(a); gLog += l; }
struct IOLock { bool held = false; }; static IOLock *IOLockAlloc() { return new IOLock; } static void IOLockLock(IOLock *l) { if (l->held) abort(); l->held = true; } static void IOLockUnlock(IOLock *l) { if (!l->held) abort(); l->held = false; }
#define OSSafeReleaseNULL(p) do { if (p) (p)->release(); (p) = nullptr; } while (0)
struct OSObject { void release() {} };
struct OSSymbol : OSObject { std::string s; static const OSSymbol *withCString(const char *t) { auto *o = new OSSymbol; o->s = t; return o; } };
struct OSDictionary : OSObject { std::string name; };
static uint32_t gMapped = 0; static bool gNoMap = false; static std::map<uint32_t, uint8_t *> gPages;
struct IOMemoryMap : OSObject { uint8_t *at; uintptr_t getVirtualAddress() { return reinterpret_cast<uintptr_t>(at); } };
struct IODeviceMemory : OSObject {
  uint32_t at = 0; static IODeviceMemory *withRange(uint64_t a, uint64_t n) { if (n != 0x1000) abort(); auto *o = new IODeviceMemory; o->at = uint32_t(a); return o; }
  IOMemoryMap *map(IOOptionBits how) { ok(how == kIOMapInhibitCache, "registers are not cached"); if (gNoMap) return nullptr; gMapped++; auto *m = new IOMemoryMap; m->at = static_cast<uint8_t *>(calloc(1, 0x1000)); gPages[at] = m->at; return m; }
};
static uint64_t gPhysical = 0x90000000, gPiece = 0x30000;
struct IOBufferMemoryDescriptor : OSObject {
  uint8_t *p; static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(task_t, IOOptionBits o, uint64_t n, uint64_t mask) { ok(o & kIOMemoryPhysicallyContiguous && o & kIOMapWriteCombineCache && n == 0x30000 && mask == 0x3fffff000ull, "the ring's memory"); auto *m = new IOBufferMemoryDescriptor; m->p = static_cast<uint8_t *>(aligned_alloc(16384, n)); memset(m->p, 0xa5, n); return m; }
  IOReturn prepare() { return 0; } uint64_t getPhysicalSegment(uint64_t, IOByteCount *n, IOOptionBits) { *n = gPiece; return gPhysical; } void *getBytesNoCopy() { return p; }
};
struct Asked { std::string name; uintptr_t p1, p2, p3; }; static std::vector<Asked> gAsked; static IOReturn gAnswer = 0;
struct IOService : OSObject {
  static OSDictionary *serviceMatching(const char *n) { auto *d = new OSDictionary; d->name = n; return d; }
  static inline IOService *found = nullptr; static IOService *waitForMatchingService(OSDictionary *d, uint64_t) { ok(d->name == "T30Battery", "whom it asks for"); return found; }
  IOReturn callPlatformFunction(const OSSymbol *n, bool, void *a, void *b, void *c, void *) { gAsked.push_back({ n->s, uintptr_t(a), uintptr_t(b), uintptr_t(c) }); if (n->s == "t30-pmic-sound-read" && !gAnswer) *static_cast<int32_t *>(b) = 0x1234; return gAnswer; }
};

// ---- an invented i2c controller, and four chips behind two of them ----
struct Step { char what; uint32_t at, v; bool operator==(const Step &) const = default; };
static std::vector<Step> gTrace;
struct Controller {
  uint32_t reg[0x400] = {}; std::vector<uint8_t> fifo; std::map<uint8_t, std::map<uint8_t, uint8_t>> chip; int fault = 0; unsigned runs = 0; bool paused = false;      // fault: 1 no answer, 2 bus lost, 3 never ready
  // paused: the status is read before the transfer has ended, and the thread only goes on 25 ms later
  uint32_t get(uint32_t at) { gNs += 100; if (at == 0x0c && paused && runs) { paused = false; gNs += 25000000; return 0; } const uint32_t v = reg[at / 4]; gTrace.push_back({ 'r', at, v }); return v; }
  void put(uint32_t at, uint32_t v)
  {
    gNs += 100; gTrace.push_back({ 'w', at, v });
    if (at == 0x0c) { reg[3] &= ~v; return; }
    if (at == 0x38) { fifo.clear(); return; }
    reg[at / 4] = v;
    if (at == 0x24 && v == 1) run();
  }
  uint8_t getByte() { gTrace.push_back({ 'R', 0, 0 }); if (fifo.empty()) { ok(false, "read from an empty data register"); return 0; } const uint8_t v = fifo.front(); fifo.erase(fifo.begin()); return v; }
  void putByte(uint8_t v) { gTrace.push_back({ 'W', 0, v }); fifo.push_back(v); }
  void run()
  {
    runs++; if (fault) { if (fault < 3) reg[3] |= fault == 1 ? 2 : 8; return; }
    const auto c = chip.find(uint8_t(reg[0x94 / 4] >> 1)); if (c == chip.end()) { reg[3] |= 2; return; }
    ok(fifo.size() == reg[0x14 / 4] && !fifo.empty() && reg[0x34 / 4] == 3 && reg[0x10 / 4] == (reg[0x44 / 4] ? 0x3au : 0x28u) && reg[0x18 / 4] == (reg[0x44 / 4] ? 2u : 1u), "a transfer that is not complete");
    uint8_t r = fifo[0]; for (size_t i = 1; i < fifo.size(); i++) c->second[r++] = fifo[i]; fifo.clear(); if (reg[0x44 / 4]) for (uint32_t i = 0; i < reg[0x44 / 4]; i++) fifo.push_back(c->second[r++]); reg[3] |= 1;
  }
};
static std::map<uint32_t, Controller> gControllers; static uint32_t gOther = 0; static std::vector<Step> gOthers;
static Controller *behind(const volatile uint32_t *p, uint32_t &at) { for (auto &[base, page] : gPages) if (reinterpret_cast<const volatile uint8_t *>(p) >= page && reinterpret_cast<const volatile uint8_t *>(p) < page + 0x1000) { at = uint32_t(reinterpret_cast<const volatile uint8_t *>(p) - page); auto c = gControllers.find(base); gOther = base; return c == gControllers.end() ? nullptr : &c->second; } abort(); }
static uint32_t get(const volatile uint32_t *p) { uint32_t at; if (Controller *c = behind(p, at)) return c->get(at); gOthers.push_back({ 'r', gOther + at, *p }); return *p; }
static void put(volatile uint32_t *p, uint32_t v) { uint32_t at; if (Controller *c = behind(p, at)) { c->put(at, v); return; } gOthers.push_back({ 'w', gOther + at, v }); *p = v; }
static uint8_t getByte(volatile uint32_t *p) { uint32_t at; return behind(p, at)->getByte(); }
static void putByte(volatile uint32_t *p, uint8_t v) { uint32_t at; behind(p, at)->putByte(v); }

// ---- T30Battery's, as it is today ----
static uint64_t microseconds() { return gNs / 1000; } static uint32_t number(const char *, uint32_t other) { return other; } static void note(const char *, ...) {}
struct Area { Controller *c; uint32_t plain = 0; uint32_t read(uint32_t at) { return c ? c->get(at) : plain; } void write(uint32_t at, uint32_t v) { c->put(at, v); } };
struct T30Battery { Area top { nullptr }, i2c { nullptr }; Area *bus = &i2c; bool setUp(Area &a, const char *name); int transfer(uint8_t address, const uint8_t *out, unsigned outBytes, uint8_t *in, unsigned inBytes); };
#include "battery.inc"

#define T30_AUDIO_BUS_TEST
#include "bus.inc"

int main()
{
  // nothing before open(), and open() says no without T30Battery or without the registers
  { Bus b; ok(!gMapped && gAsked.empty(), "nothing before the first command"); gNoMap = true; ok(!b.open(), "no registers"); gNoMap = false; ok(!b.open() && !b.ready, "no T30Battery"); ok(b.pmicRead(0x2408) == -1 && !b.pmicUpdate(0x2408, 1, 1), "and no power chip"); static IOService s; IOService::found = &s; ok(b.open() && b.open() && gMapped == 10 && gOthers.empty(), "open, once, and nothing is read"); }
  gPages.clear(); gControllers[0x11e01000]; gControllers[0x1101a000];
  Bus b; ok(b.open(), "open"); for (uint32_t c : { 0x11e01000u, 0x1101a000u }) for (uint8_t a : { 0x58, 0x59 }) { auto &r = gControllers[c].chip[a]; r[0] = 0x76; r[0x59] = 0xd0; }
  gControllers[0x1101a000].chip[0x11][0] = gControllers[0x1101a000].chip[0x6a][0] = 1;
  // registers
  b.write(0x10005118, 1u << 17); ok(gOthers.size() == 1 && gOthers[0] == Step { 'w', 0x10005118, 1u << 17 } && b.read(0x10005118) == 1u << 17, "a register"); b.read(0x11211b00); ok(gOthers.back().at == 0x11211b00, "the second page of the AFE");
  { const size_t n = gOthers.size(); for (uint32_t a : { 0x10005001u, 0x10002000u, 0x11212000u, 0x1120f000u, 0x11e03000u, 0u, 0xffffffffu, 0x11017000u }) { b.write(a, 1); ok(b.read(a) == 0, "outside the list"); } ok(gOthers.size() == n && gLog.find("REFUSED") != gLog.npos, "nothing outside the list is touched"); }
  // i2c: the same accesses as T30Battery's, for the three clocks, good and bad transfers, both controllers
  for (uint32_t sel = 0; sel < 3; sel++) for (unsigned controller : { 1u, 6u }) {
    Controller &c = gControllers[controller == 1 ? 0x11e01000 : 0x1101a000]; T30Battery t; t.top.plain = sel << 8 | 0xf0f; t.top.plain = (t.top.plain & ~0x300u) | sel << 8; t.i2c.c = &c; *reinterpret_cast<uint32_t *>(gPages[0x10000000] + 0xb0) = t.top.plain;
    gTrace.clear(); ok(t.setUp(t.i2c, "x"), "T30Battery sets up"); const auto want = gTrace; gTrace.clear(); ok(b.i2cSetUp(controller), "sets up"); ok(gTrace.size() == want.size() + 2 && std::equal(want.begin(), want.end(), gTrace.begin()), "clock %u: another set-up than T30Battery's", sel);
    for (int fault = 0; fault < 4; fault++) for (uint8_t address : { 0x58, 0x59 }) for (int kind = 0; kind < 3; kind++) {
      c.fault = fault; const uint8_t out[2] = { uint8_t(kind == 2 ? 0x05 : 0x00), 0x0e }; const unsigned outs = kind == 2 ? 2 : 1, ins = kind == 2 ? 0 : kind == 1 ? 4 : 1; uint8_t x[16] = {}, y[16] = {};
      gTrace.clear(); c.reg[3] = 0; c.fifo.clear(); const uint64_t t0 = gNs; const int r1 = t.transfer(address, out, outs, x, ins); const auto w = gTrace; gTrace.clear(); c.reg[3] = 0; c.fifo.clear(); const uint64_t t1 = gNs; const int r2 = b.i2c(controller, address, out, outs, y, ins);
      ok(r1 == r2 && r2 == -fault && !memcmp(x, y, 16) && (fault == 3 ? gTrace.size() == w.size() + 1 : w == gTrace), "controller %u, fault %d, kind %d: %d and %d, %zu and %zu accesses", controller, fault, kind, r1, r2, w.size(), gTrace.size()); ok(gNs - t1 <= t1 - t0 + 20000 && gNs - t1 < 30000000, "and not longer");
      if (!fault && kind == 0) ok(y[0] == 0x76, "the id"); if (!fault && kind == 2) ok(c.chip[address][5] == 0x0e, "the write");
    }
    c.fault = 0;
    { const uint8_t reg0 = 0; uint8_t v = 0; c.reg[3] = 0; c.fifo.clear(); c.paused = true; const int rc = b.i2c(controller, 0x58, &reg0, 1, &v, 1); ok(!c.paused && rc == 0 && v == 0x76, "a thread that was held up for 25 ms while it waited: %d, %#x", rc, v); c.paused = false; }      // 30 Dec 2026, metal77: 2 of 100 ids lost
  }
  *reinterpret_cast<uint32_t *>(gPages[0x10000000] + 0xb0) = 3 << 8; ok(!b.i2cSetUp(1), "a clock that nobody knows");
  { const uint8_t out[17] = {}; uint8_t in[17]; gTrace.clear(); for (uint8_t a : { 0x11, 0x6a, 0x57, 0x5a, 0x00 }) ok(b.i2c(6, a, out, 1, in, 1) == -4, "address %#x", a); ok(b.i2c(5, 0x58, out, 1, in, 1) == -4 && b.i2c(1, 0x58, out, 17, in, 0) == -4 && b.i2c(1, 0x58, out, 1, in, 17) == -4 && b.i2c(1, 0x58, out, 0, in, 1) == -4, "other shapes"); ok(gTrace.empty(), "a refused transfer touches nothing"); }
  // the power chip
  gAsked.clear(); ok(b.pmicRead(0x2408) == 0x1234 && b.pmicUpdate(0x240a, 0x700, 0x300), "the power chip"); ok(gAsked.size() == 2 && gAsked[0].name == kT30PmicSoundRead && gAsked[0].p1 == 0x2408 && gAsked[1].name == kT30PmicSoundUpdate && gAsked[1].p1 == 0x240a && gAsked[1].p2 == 0x700 && gAsked[1].p3 == 0x300, "as T30Pmic.h has it"); gAnswer = int(0xe00002d6); ok(b.pmicRead(0x2408) == -1 && !b.pmicUpdate(0x240a, 0x700, 0x300), "an error is an error");
  // the ring
  { uint64_t at = 0; uint32_t *w = b.openRing(at), *w2 = b.openRing(at); ok(w && w == w2 && at == gPhysical, "one ring for ever"); bool zero = true; for (int i = 0; i < 49152; i++) zero &= !w[i]; ok(zero, "all zeros"); b.ringWrite(49151, 7); ok(w[49151] == 7, "its last frame"); b.ringWrite(49152, 7); Bus c; gPiece = 0x4000; at = 1; c.openRing(at); ok(at == 0, "in two pieces: no address, so it is refused"); }
  { const uint64_t t = b.now(); b.delay(100); ok(b.now() - t == 100 && !gSlept, "short waits"); b.delay(1500); ok(gSlept == 2, "long ones sleep"); b.delay(0); }
  printf("bus       %u checks, %s\n", checks, failures ? "FAILED" : "good"); return failures != 0;
}
