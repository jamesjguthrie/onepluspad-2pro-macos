// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30connshell-host.cpp   the radio driver's shell (drivers/T30Conn.cpp) as it is, on a computer, against the chip model of T30ConnModel.h: commands, refusals, maps, shutdown.
// From drivers/tests (add for the sanitizers: -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all ; for the locks: -O1 -g -fsanitize=thread):
//   T=$(mktemp -d); sed -e '/#include <mach\/mach_time.h>/d' -e '/#include <kern\/thread_call.h>/d' -e '/#include <IOKit/d' -e 's/const uint32_t v = \*p;/const uint32_t v = hostLoad(p);/' -e 's/^    \*p = v;/    hostStore(p, v);/' -e 's/const uint8_t v = \*reinterpret_cast<volatile uint8_t \*>(p);/const uint8_t v = hostLoadByte(p);/' -e 's/^    \*reinterpret_cast<volatile uint8_t \*>(p) = v;/    hostStoreByte(p, v);/' -e 's/return p ? \*p : 0;/return p ? hostLoad(p) : 0;/' -e 's/piece, pa)) \*p = v;/piece, pa)) hostStore(p, v);/' -e 's/void barrier() {.*/void barrier() { hostBarrier(); }/' -e 's/__asm__ volatile("dc civac.*/hostClean(from + i);/' ../T30Conn.cpp > $T/T30Conn.host.inc && sed -e '/^#include [<"]/d' -e '/^#pragma/d' -e '/^#define __PRIVATE_SPI__/d' ../T30WifiGlue.h > $T/T30WifiGlue.host.inc && sed -n -e '/^bool T30Battery::pmicIdle()/,/^}/p' -e '/^int32_t T30Battery::pmicRead(/,/^}/p' -e '/^bool T30Battery::pmicPut(/,/^}/p' -e '/^IOReturn T30Battery::callPlatformFunction(/,/^}/p' ../T30Battery.cpp > $T/T30Battery.host.inc && clang++ -std=c++20 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -I $T -I iokit -I .. t30connshell-host.cpp -o $T/t && $T/t
// The edits lead the driver's six accesses to mapped memory and barrier() here. An access they miss ends the test at once: what the driver has "mapped" can not be read or written.
// Of T30Battery.cpp the four functions between callPlatformFunction and the PMIC wrapper are taken as they are; the wrapper is a small model in front of the chip's.
// Command 3: the three firmware files are made up here, with the sizes and CRC32 of the driver's own table (their last 4 bytes are chosen for that), so the table and the
// check run as they are. iokit/T30RootFile.h puts a made-up disk under the real T30RootFile.h. No real firmware file is opened.
// What this can not show: that the real registers, maps, power plane and T30Battery's start behave as assumed here.
#include <algorithm>
#include <condition_variable>
#include <cstdarg>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <sys/mman.h>
#include <thread>
#include <vector>
#include "kernel.h"

// ---- memory of the kernel's data heap, counted: every piece has to come back, once and with its size ----
struct Heap { std::mutex m; std::map<void *, size_t> pieces; uint32_t taken = 0, wrong = 0; size_t failSize = 0; };
static Heap heap;
static void *hostTake(size_t n, bool zero)
{
  std::lock_guard<std::mutex> g(heap.m); if (n == heap.failSize) return nullptr;
  void *p = malloc(n); memset(p, zero ? 0 : 0xa5, n); heap.pieces[p] = n; heap.taken++; return p;
}
static void hostGive(void *p, size_t n) { std::lock_guard<std::mutex> g(heap.m); const auto i = heap.pieces.find(p); if (i == heap.pieces.end() || i->second != n) { heap.wrong++; return; } heap.pieces.erase(i); free(p); }
#define IOMallocData(n) hostTake(n, false)
#define IOMallocZeroData(n) hostTake(n, true)
#define IOFreeData hostGive

// ---- locks that also hold between threads ----
struct HostLock : IOLock { std::mutex m; std::condition_variable cv; bool taken = false; std::thread::id by; int waiting = 0; };
static int gLocksLeft = -1;      // so many more can be had; -1: no limit
static IOLock *hostLockAlloc() { if (!gLocksLeft) return nullptr; if (gLocksLeft > 0) gLocksLeft--; return new HostLock; }
static uint64_t gLockings = 0;      // how often any lock was taken: a thread that does not sleep shows here
static void hostLock(IOLock *l)
{
  __atomic_fetch_add(&gLockings, 1, __ATOMIC_RELAXED);
  auto *h = static_cast<HostLock *>(l); std::unique_lock<std::mutex> g(h->m);
  if (h->taken && h->by == std::this_thread::get_id()) { puts("lock taken twice by one thread"); abort(); }
  h->waiting++; h->cv.wait(g, [h] { return !h->taken; }); h->waiting--; h->taken = true; h->by = std::this_thread::get_id();
}
static bool hostTry(IOLock *l) { auto *h = static_cast<HostLock *>(l); std::lock_guard<std::mutex> g(h->m); if (h->taken) return false; h->taken = true; h->by = std::this_thread::get_id(); return true; }
static void hostUnlock(IOLock *l)
{
  auto *h = static_cast<HostLock *>(l); { std::lock_guard<std::mutex> g(h->m); if (!h->taken || h->by != std::this_thread::get_id()) { puts("lock let go by one who has it not"); abort(); } h->taken = false; }
  h->cv.notify_all();
}
static int waitingFor(IOLock *l) { auto *h = static_cast<HostLock *>(l); std::lock_guard<std::mutex> g(h->m); return h->waiting; }
static bool isTaken(IOLock *l) { auto *h = static_cast<HostLock *>(l); std::lock_guard<std::mutex> g(h->m); return h->taken; }
#define IOLockAlloc hostLockAlloc
#define IOLockLock hostLock
#define IOLockTryLock hostTry
#define IOLockUnlock hostUnlock

static uint32_t hostLoad(volatile uint32_t *p); static void hostStore(volatile uint32_t *p, uint32_t v); static uint8_t hostLoadByte(volatile uint32_t *p); static void hostStoreByte(volatile uint32_t *p, uint8_t v); static void hostClean(uintptr_t at); static void hostBarrier();
#define private public      // the test looks at the shell's flags and calls the Bus directly
#include "T30Conn.host.inc"
#undef private
#include "T30ConnModel.h"
#include "T30WlanModel.h"
#include "T30WlanAirModel.h"
using namespace t30connmodel;
using t30conn::Fault;

// ---- counting ----
static const char *group = ""; static uint32_t checks = 0, failures = 0, groupChecks = 0, groupFailures = 0;
static bool ok(bool good, const char *f, ...) __printflike(2, 3);
static bool ok(bool good, const char *f, ...)
{
  checks++; groupChecks++; if (good) return true;
  failures++; if (groupFailures++ < 12) { printf("  WRONG %s: ", group); va_list a; va_start(a, f); vprintf(f, a); va_end(a); printf("\n"); }
  return false;
}
static void begin(const char *name) { group = name; groupChecks = groupFailures = 0; }
static void end(const char *what) { printf("%-9s %s: %u checks, %s\n", group, what, groupChecks, groupFailures ? (std::to_string(groupFailures) + " FAILED").c_str() : "good"); fflush(stdout); }

// ---- the tablet: the chip model, the PMIC wrapper, the registry, the log ----
static std::vector<uint32_t> &conn5() { static std::vector<uint32_t> v(kConnBytes / 4); return v; }
static std::vector<uint32_t> &pool6() { static std::vector<uint32_t> v(kPoolBytes / 4); return v; }
struct Range { uint64_t at, size; };
static const char *const kTimeOn = "T30Conn: its time is over: switching the radio off", *const kTimeSupply = "T30Conn: a supply is still on after the radio's time: switching it off";
struct World {
  Chip<World> chip;
  std::vector<std::string> log; std::vector<sysctl_oid *> oids; std::vector<std::string> power; std::vector<Range> maps;
  std::function<void()> onWait, onMemory;                                // at the end of each wait; before the first write of each pass over the memory
  uint32_t cleaned = 0, waited = 0, memoryRuns = 0, silent = 0, early = 0, mapCalls = 0, mapFails = 0, mapWrong = 0, wrapperUses = 0, wrapperBad = 0, searches = 0, memoryUses = 0; bool memoryRead = true;
  uint32_t bootArgument = 1; bool powerDriverFails = false, noChosen = false, noList = false, wrongType = false, battery = true;
  std::string list;
  // the wrapper: 0x880 command, 0x884 data to write, 0x894 data read, 0x8a4 done, 0x8a8 state
  uint32_t fsm = 0, data = 0, out = 0; uint64_t busyTo = 0; uint32_t failWrites = 0; uint16_t failWritesTo = 0;      // the next writes of 0 to this register get lost and time out
  explicit World(uint32_t fill = 0) : chip(*this, fill) { chip.set(kSpmKey, chip.get(kSpmKey) | 1); pieces({ { 0x40000000, 0x3d000000 }, { 0x7d500000, 0x41b00000 }, { 0xbf600000, 0x20000000 }, { 0x100000000, 0x40000000 } }); }
  void pieces(const std::vector<Range> &v) { list.clear(); for (auto &r : v) { list.append(reinterpret_cast<const char *>(&r.at), 8); list.append(reinterpret_cast<const char *>(&r.size), 8); } }
  uint32_t *connMemory() { return conn5().data(); }
  uint32_t *poolMemory() { return pool6().data(); }
  const uint32_t *want = nullptr; std::vector<std::string> wire;         // want: the 5 MB as they must be at the release; nullptr: the reset must stay held
  const uint32_t *expected() { return want; }
  uint32_t offTries = 0;                                                 // ways off with the domain up: each begins with the first step of the bus protection
  void did(What w, uint32_t at, uint32_t v, uint32_t) { offTries += w == kRegister && at == kProtectSet && v == 0x42000; }
  void command(const uint8_t *p, uint32_t n) { ok(want, "bytes went over the serial link"); std::string t; char b[4]; for (uint32_t i = 4; i + 2 < n; i++) { snprintf(b, sizeof b, "%02x", p[i]); t += b; } wire.push_back(t); }
  void firstTouch(uint32_t pa) { char b[20]; snprintf(b, sizeof b, "%#x", pa & ~0xfffu); silent += lastOwn().find(b) == std::string::npos; }
  // the last line but for the late call's own: it has a thread of its own and does not wait for the lock before it says so
  std::string lastOwn() const { size_t n = log.size(); while (n && (log[n - 1] == kTimeOn || log[n - 1] == kTimeSupply)) n--; return n ? log[n - 1] : std::string(); }
  void waits() { waited++; if (onWait) onWait(); }
  void say(const char *, va_list) {}
  uint32_t said(const char *what) const { uint32_t n = 0; for (auto &l : log) n += l.find(what) != l.npos; return n; }
  uint64_t touched() const { return uint64_t(chip.reads) + chip.writes + chip.pmicCalls + memoryUses + wrapperUses; }
  uint32_t wrapperRead(uint32_t at)
  {
    wrapperUses++; if (busyTo && chip.now() >= busyTo) { busyTo = 0; fsm = 0; }
    if (at == 0x8a8) return 0x8000 | fsm << 1;
    if (at != 0x894 || fsm != 6) wrapperBad++;
    return out;
  }
  void wrapperWrite(uint32_t at, uint32_t v)
  {
    wrapperUses++;
    if (at == 0x884) { if (fsm) wrapperBad++; data = v; return; }
    if (at == 0x8a4 && v == 1) { if (fsm == 6) fsm = 0; return; }
    if (at != 0x880 || fsm) { wrapperBad++; return; }
    const uint16_t adr = uint16_t(v & 0xffff); bool good;
    if (v >> 29 & 1) {
      if (failWrites && adr == failWritesTo && !data) { failWrites--; good = false; } else good = chip.pmicWrite(adr, uint16_t(data));
    } else { const int32_t is = chip.pmicRead(adr); good = is >= 0; out = uint32_t(is); if (good) fsm = 6; }
    if (!good) { fsm = 2; busyTo = chip.now() + 15000; }                  // longer than one time limit of the driver, shorter than two
  }
};
static World *W; static std::mutex logLock; static thread_local void (*tOnTimeLine)() = nullptr;      // what happens just when this thread, the late call, has said its line and has no lock yet
static T30Conn *D;
static uint8_t *const kFake = static_cast<uint8_t *>(mmap(nullptr, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0));
void *hostOf(uint64_t pa) { return kFake + pa; }
uint64_t physicalOf(const void *) { abort(); } void *arenaTake(uint64_t) { abort(); } void arenaGive(void *, uint64_t) { abort(); }
static uint32_t paOf(volatile uint32_t *p) { return uint32_t(reinterpret_cast<volatile uint8_t *>(p) - kFake); }
static bool isMemory(uint32_t pa) { return (pa >= kConn && pa - kConn < kConnBytes) || (pa >= kPool && pa - kPool < kPoolBytes); }
static uint32_t hostLoad(volatile uint32_t *p) { const uint32_t pa = paOf(p); if (isMemory(pa)) { W->memoryUses++; W->memoryRead = true; return W->chip.memRead(pa); } if (!W->chip.pmicCalls) W->early++; return W->chip.read(pa); }
static void hostStore(volatile uint32_t *p, uint32_t v) { const uint32_t pa = paOf(p); if (isMemory(pa)) { if (W->memoryRead) { W->memoryRead = false; W->memoryRuns++; if (W->onMemory) W->onMemory(); } W->memoryUses++; W->chip.memWrite(pa, v); return; } if (!W->chip.pmicCalls) W->early++; W->chip.write(pa, v); }
static uint8_t hostLoadByte(volatile uint32_t *p) { const uint32_t pa = paOf(p); if (isMemory(pa)) ok(false, "a single byte read from memory"); return W->chip.readByte(pa); }
static void hostStoreByte(volatile uint32_t *p, uint8_t v) { const uint32_t pa = paOf(p); if (isMemory(pa)) ok(false, "a single byte written to memory"); W->chip.writeByte(pa, v); }
static void hostClean(uintptr_t at) { ok(isMemory(paOf(reinterpret_cast<volatile uint32_t *>(at))) && !W->memoryUses, "cache cleaned at a wrong place or too late"); W->cleaned++; }
static void hostBarrier() { W->chip.barrier(); }
static bool mayMap(uint64_t pa, uint64_t bytes, IOOptionBits how)
{
  if (++W->mapCalls == W->mapFails) return false;
  if (how != IOOptionBits(isMemory(uint32_t(pa)) ? kIOMapWriteCombineCache : kIOMapInhibitCache)) W->mapWrong++;
  for (auto &m : W->maps) if (pa < m.at + m.size && m.at < pa + bytes) W->mapWrong++;
  W->maps.push_back({ pa, bytes }); return true;
}
void IOLog(const char *f, ...)
{
  char b[1000]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a);
  std::lock_guard<std::mutex> g(logLock); std::string s = b; if (!s.empty() && s.back() == '\n') s.pop_back();
  W->log.push_back(s); if (s.find("connsys: ") != s.npos) W->chip.note("%s", b);
  if (tOnTimeLine && s == kTimeOn) { const auto f = tOnTimeLine; tOnTimeLine = nullptr; logLock.unlock(); f(); logLock.lock(); }
}
void IODelay(unsigned us) { W->chip.delay(us); } static bool mine(IOLock *l);
void IOSleep(unsigned ms) { if (gThreads.empty() || mine(D->lock)) W->chip.delay(ms * 1000); else std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }      // the model's time belongs to whoever has the lock
// The model's clock belongs to whoever has the driver's lock. The late call sets its next time without that lock: while a shutdown works beside it, it gets this time instead.
static uint64_t gStill = 0;
static bool mine(IOLock *l) { auto *h = static_cast<HostLock *>(l); std::lock_guard<std::mutex> g(h->m); return h->taken && h->by == std::this_thread::get_id(); }
// Who reads kern.t30_wifi_link or is the late call has no lock either, beside a thread that runs: then the time is the last one that a holder of the lock has left here.
static uint64_t gClock = 0; static thread_local bool tReader = false;
uint64_t mach_absolute_time()
{
  if (tReader) return __atomic_load_n(&gClock, __ATOMIC_ACQUIRE);
  const bool has = mine(D->lock); if (gStill && !has) return gStill; if (!has && !gThreads.empty()) return __atomic_load_n(&gClock, __ATOMIC_ACQUIRE);
  const uint64_t t = W->chip.now() * 1000; __atomic_store_n(&gClock, t, __ATOMIC_RELEASE); return t;
}
boolean_t PE_parse_boot_argn(const char *name, void *to, int size) { if (strcmp(name, "t30-wifi") || size != 4 || W->bootArgument == 1) return 0; memcpy(to, &W->bootArgument, 4); return 1; }
long gObjects = 0; task_t kernel_task = nullptr; OSObject *const kOSBooleanFalse = nullptr; const IORegistryPlane *gIODTPlane = nullptr;
void sysctl_register_oid(sysctl_oid *o) { W->oids.push_back(o); }
void IOService::PMinit() { W->power.push_back("init"); } void IOService::joinPMtree(IOService *) { W->power.push_back("join"); } void IOService::PMstop() { W->power.push_back("stop"); }
IOReturn IOService::registerPowerDriver(IOService *s, IOPMPowerState *p, unsigned long n) { W->power.push_back(s == this && n == 2 && p[1].capabilityFlags == kIOPMPowerOn ? "driver" : "?"); return W->powerDriverFails ? kIOReturnError : kIOReturnSuccess; }
IOService *getPMRootDomain() { static IOService root; return &root; }
OSObject *IORegistryEntry::copyProperty(const char *name) const
{
  if (strcmp(name, "darwinboot-memory-outside") || W->noList) return nullptr;
  if (W->wrongType) return OSString::withCStringNoCopy("x");
  auto *d = new OSData; d->bytes = W->list; return d;
}
IORegistryEntry *IORegistryEntry::fromPath(const char *path, const IORegistryPlane *) { return W->noChosen || strcmp(path, "/chosen") ? nullptr : new IORegistryEntry; }

// T30Battery: the four functions of the real one, the rest is only what they need
struct T30Battery : IOService {
  struct { uint32_t read(uint32_t at) { return W->wrapperRead(at); } void write(uint32_t at, uint32_t v) { W->wrapperWrite(at, v); } } pwrap;
  IOLock *pmicLock = hostLockAlloc(); bool gaugeOk = true, gpuStarted = true; uint32_t pmicErrors = 0, pmicWrites = 0;
  void note(const char *f, ...) __printflike(2, 3) { char b[300]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); IOLog("T30Battery: %s\n", b); }
  bool pmicIdle(); int32_t pmicRead(uint16_t adr); bool pmicPut(uint16_t adr, uint16_t v);
  IOReturn callPlatformFunction(const OSSymbol *name, bool waitForFunction, void *p1, void *p2, void *p3, void *p4) override;
};
#include "T30Battery.host.inc"
static T30Battery *B;
OSDictionary *IOService::serviceMatching(const char *name) { auto *d = new OSDictionary; d->name = name; return d; }
IOService *IOService::waitForMatchingService(OSDictionary *d, uint64_t ns)
{
  W->searches++; ok(!strcmp(d->name, "T30Battery") && ns <= 2000000000ull, "looks for %s, %llu ns", d->name, ns);
  if (!W->battery) { W->chip.delay(uint32_t(ns / 1000)); return nullptr; }
  B->retain(); return B;
}

// ---- one start of the system ----
static void fresh(uint32_t fill = 0, bool startIt = true)
{
  delete W; W = new World(fill); B = new T30Battery; ::owner = nullptr; gMayMap = mayMap;      // the old driver and battery are left behind, as in the kernel
  static IOService provider; D = new T30Conn; if (startIt) ok(D->start(&provider), "start() says no");
}
struct Answer { int error, last; std::string text; };
static int write(const char *v) { sysctl_req r; r.newptr = v; r.in = v; return wifiSwitch(nullptr, nullptr, 0, &r); }
static int number() { sysctl_req r; ok(!wifiSwitch(nullptr, nullptr, 0, &r), "reading kern.t30_wifi fails"); return atoi(r.out.c_str()); }
static std::string text() { sysctl_req r; ok(!wifiState(nullptr, nullptr, 0, &r), "reading kern.t30_wifi_state fails"); return r.out; }
static Answer run(int what) { const int e = write(std::to_string(what).c_str()); return { e, number(), text() }; }
// kern.t30_wifi_link, by a thread of its own that has no lock and may wait for none: it is aborted after 5 s. The line is taken apart strictly.
struct Link { char state[12] = ""; uint32_t gen = 0, lost = 0, reason = 0, in = 0, out = 0, freed = 0, dropped = 0, undec = 0, nack = 0, chan = 0; int dbm = 0; uint32_t left = 0, busy = 0; std::string line; };
static Link apart(const std::string &t)
{
  Link l; l.line = t; int n = 0; char again[300];
  const int k = sscanf(t.c_str(), "v1 %11s gen=%u lost=%u reason=%u in=%u out=%u freed=%u dropped=%u undec=%u nack=%u chan=%u dbm=%d left=%u busy=%u%n", l.state, &l.gen, &l.lost, &l.reason, &l.in, &l.out, &l.freed, &l.dropped, &l.undec, &l.nack, &l.chan, &l.dbm, &l.left, &l.busy, &n);
  snprintf(again, sizeof again, "v1 %s gen=%u lost=%u reason=%u in=%u out=%u freed=%u dropped=%u undec=%u nack=%u chan=%u dbm=%d left=%u busy=%u", l.state, l.gen, l.lost, l.reason, l.in, l.out, l.freed, l.dropped, l.undec, l.nack, l.chan, l.dbm, l.left, l.busy);
  ok(k == 14 && size_t(n) == t.size() && t == again, "the line: \"%s\"", t.c_str()); return l;
}
static std::string linkText() { sysctl_req r; if (wifiLink(nullptr, nullptr, 0, &r)) return "error"; return r.out; }
static Link linkNow()
{
  if (gThreads.empty()) mach_absolute_time();      // leaves the time for the reader
  std::string got; bool done = false; std::thread reader([&] { tReader = true; got = linkText(); __atomic_store_n(&done, true, __ATOMIC_RELEASE); });
  const time_t from = time(nullptr); while (!__atomic_load_n(&done, __ATOMIC_ACQUIRE)) { if (time(nullptr) - from > 5) { puts("kern.t30_wifi_link waits"); abort(); } std::this_thread::yield(); }
  reader.join(); return apart(got);
}
static bool has(const std::string &s, const char *what) { return s.find(what) != s.npos; }
static bool is(const char *who, const Answer &a, int error, int last, const char *what, Fault f = Fault::None)
{
  const std::string fault = std::string("fault: ") + t30conn::name(f) + (f == Fault::None ? "" : " at ");
  return ok(a.error == error && a.last == last && has(a.text, what) && (last == -100 || has(a.text, fault.c_str())), "%s: errno %d (wanted %d), value %d (%d), text \"%s\" (\"%s\", \"%s\")", who, a.error, error, a.last, last, a.text.c_str(), what, fault.c_str());
}
static void rules(const char *who, bool runs = false)
{
  { std::lock_guard<std::mutex> g(heap.m); ok(heap.pieces.empty() && !heap.wrong, "%s: %zu pieces of memory kept, %u given back wrongly", who, heap.pieces.size(), heap.wrong); }
  ok(!gFilesOpen && !gDiskWrong, "%s: %ld files left open, %u wrong uses of the disk", who, gFilesOpen, gDiskWrong);
  ok(!W->chip.broken, "%s: %u broken rules, first: %s (%#x)", who, W->chip.broken, W->chip.firstBroken ? W->chip.firstBroken : "", W->chip.brokenNumber);
  ok(!W->silent, "%s: %u first accesses without a line before", who, W->silent); ok(!W->early, "%s: %u register accesses before the PMIC answered", who, W->early);
  ok(!W->wrapperBad, "%s: %u wrong uses of the PMIC wrapper", who, W->wrapperBad); ok(!W->mapWrong, "%s: %u wrong maps", who, W->mapWrong);
  ok(!D->bus.strange, "%s: %u accesses outside the lists", who, D->bus.strange); ok(!D->conn.refusedCalls(), "%s: conn called twice at a time", who);
  // runs: the connection's own thread may be at work and takes a lock for moments, so it only has to become free
  const auto isFree = [&](IOLock *l) { for (int i = 0; isTaken(l); i++) { if (!runs || i == 200) return false; std::this_thread::sleep_for(std::chrono::microseconds(100)); } return true; };
  ok(isFree(D->lock) && isFree(D->textLock) && isFree(B->pmicLock), "%s: a lock is still held", who); ok(runs ? W->chip.running() && !W->chip.held() && D->conn.on() : !W->chip.running() && W->chip.held() && !D->conn.on(), "%s: the processor %s", who, runs ? "does not run" : "is not held in reset");
}
static void allOff(const char *who)
{
  auto &c = W->chip; ok(c.allOff() && !D->conn.supplied(), "%s: domain %s, reset %s, protection %s, supplies %s, clocks %s", who, c.domainOff() ? "off" : "ON", c.held() ? "held" : "RELEASED", c.protectedAll() ? "on" : "OFF", c.suppliesOff() ? "off" : "ON", c.clocksOff() ? "off" : "ON");
}
static std::string atWork(int what) { return "command " + std::to_string(what) + " is at work"; }
// The outcome asked for by another thread while a command has the driver's lock: it must not wait for that lock.
static std::string textMeanwhile()
{
  std::string got; bool done = false; ok(isTaken(D->lock), "no command is at work"); std::thread reader([&] { sysctl_req r; wifiState(nullptr, nullptr, 0, &r); got = r.out; __atomic_store_n(&done, true, __ATOMIC_RELEASE); });
  const time_t from = time(nullptr); while (!__atomic_load_n(&done, __ATOMIC_ACQUIRE)) { if (time(nullptr) - from > 5) { puts("kern.t30_wifi_state waits for a command"); abort(); } std::this_thread::yield(); }
  reader.join(); return got;
}
// systemWillShutdown() on its own thread, begun while a command is at work: comes back when it has asked for the stop and waits for the lock
static std::thread shutter;
static void shutdownNow()
{
  shutter = std::thread([] { D->systemWillShutdown(0); }); const time_t from = time(nullptr); while (!__atomic_load_n(&D->conn.stopWanted, __ATOMIC_ACQUIRE) || !waitingFor(D->lock)) { if (time(nullptr) - from > 5) { puts("systemWillShutdown() does not call stop() before it waits for the lock"); abort(); } std::this_thread::yield(); } }
static void nothingAfter(const char *who)
{
  const uint64_t before = W->touched(); for (int what : { 0, 1, 11, 2, 3, 4 }) is(who, run(what), EBUSY, -100, "refused: the system goes down");
  ok(W->touched() == before, "%s: a command after the shutdown touched the hardware", who); ok(write("8") == EPERM, "%s: 8 after the shutdown", who); ok(write("12") == EINVAL, "%s: 12 after the shutdown", who); { const Link l = linkNow(); ok(!l.busy && (!l.left || D->left), "%s: %s", who, l.line.c_str()); }
}

// a command that must be refused and leave hardware and disk's files alone
static void refused(const char *who, int what, int error, const char *why) { const uint64_t before = W->touched(); const uint32_t maps = W->mapCalls; is(who, run(what), error, -100, why); ok(W->touched() == before && W->mapCalls == maps, "%s: a refused %d touched the hardware or mapped", who, what); }

// ==== the cases ====
static constexpr bool kSlow = __has_feature(thread_sanitizer);      // a start takes 0.4 s then: the cases without a second thread are run once, not for each fill and value
static void starts()
{
  begin("START"); static IOService provider;
  fresh(); ok(!W->touched() && !W->mapCalls && !W->searches && !W->waited, "start() touched something: %llu accesses, %u maps, %u searches", W->touched(), W->mapCalls, W->searches);
  ok(W->oids.size() == 7 && !strcmp(W->oids[0]->name, "t30_wifi") && !strcmp(W->oids[1]->name, "t30_wifi_state") && !strcmp(W->oids[3]->name, "t30_wifi_link"), "%zu commands registered", W->oids.size()); ok(D->tooLong->priority == THREAD_CALL_PRIORITY_KERNEL, "the late call has priority %d: it sleeps and waits for up to seconds", D->tooLong->priority);
  ok(W->power == std::vector<std::string>({ "init", "join", "driver" }), "power plane: %zu steps", W->power.size());
  ok(number() == 0 && text() == "nothing done yet", "before the first command: %d \"%s\"", number(), text().c_str());
  T30Conn *second = new T30Conn; ok(!second->start(&provider) && ::owner == D && W->oids.size() == 7, "a second one starts"); delete second;
  fresh(0, false); W->bootArgument = 0; ok(!D->start(&provider) && !::owner && W->oids.empty() && W->power.empty(), "t30-wifi=0 does not keep it out");
  fresh(0, false); W->powerDriverFails = true; ok(!D->start(&provider) && !::owner && W->oids.empty() && W->power.back() == "stop", "commands without power management"); ok(!W->touched(), "touched something");
  for (int n : { 0, 1 }) { fresh(0, false); gLocksLeft = n; ok(!D->start(&provider) && !::owner && W->oids.empty() && W->power.empty(), "starts with %d of its two locks", n); gLocksLeft = -1; }
  fresh(0, false); gNoThreadCall = true; ok(!D->start(&provider) && !::owner && W->oids.empty() && W->power.empty(), "starts without the call that switches it off"); gNoThreadCall = false;
  end("nothing touched, two commands, boot argument, second driver, one lock missing, no late call, no power management");
}

static void good()
{
  begin("GOOD");
  for (uint32_t fill : { 0u, ~0u }) for (bool keeps : { false, true }) {
    if (kSlow && (fill || keeps)) continue;
    fresh(fill); W->chip.keepsRegisters = keeps;
    is("2 before 11", run(2), EPERM, -100, "refused: command 11 has not passed since the start"); ok(!W->chip.reads && !W->chip.writes && !W->memoryUses, "2 before 11 touched registers"); ok(!D->used, "a refused command counts");
    Answer a = run(1); is("1", a, 0, 1, "command 1: good"); ok(W->mapCalls == 16 && !W->cleaned, "1 mapped the memory: %u maps", W->mapCalls); ok(!W->chip.writes && !W->memoryUses, "1 wrote %u registers", W->chip.writes);
    ok(has(a.text, "domain off, reset held, VCN18 1.8 V") && has(a.text, "VCN28 0x1 state 0x8000"), "1: values: %s", a.text.c_str());
    size_t from = 0; bool all = true; for (size_t to; from <= a.text.size(); from = to + 1) { to = std::min(a.text.find('\n', from), a.text.size()); all = all && std::find(W->log.begin(), W->log.end(), "T30Conn: " + a.text.substr(from, to - from)) != W->log.end(); }
    ok(all, "1: the text is not in the log line by line"); ok(a.text.size() < 1199, "text cut at %zu", a.text.size());
    is("2 after only a 1", run(2), EPERM, -100, "refused: command 11"); is("0", run(0), 0, 1, "command 0: off"); ok(!W->chip.writes, "0 on an untouched radio wrote %u registers", W->chip.writes);
    std::fill(conn5().begin(), conn5().end(), 0xa5a5a5a5); std::fill(pool6().begin(), pool6().end(), 0xa5a5a5a5);
    a = run(11); is("11", a, 0, 1, "command 11: good, 5 MB and 6 MB: 0 differences"); ok(!W->chip.writes, "11 wrote registers"); ok(W->cleaned == 11 * 1048576 / 64, "%u cache lines cleaned", W->cleaned); ok(W->said("memory: 5 MB: 0 differences, 6 MB: 0 differences, ") == 1, "11: no line with the counts");
    ok(std::all_of(conn5().begin(), conn5().end(), [](uint32_t v) { return !v; }) && std::all_of(pool6().begin(), pool6().end(), [](uint32_t v) { return !v; }), "memory not cleared"); ok(W->memoryUses == 3 * 2 * 11 * 262144u, "%u memory accesses", W->memoryUses);
    long objects = 0;
    for (int i = 0; i < 10; i++) {
      a = run(2); is("2", a, 0, 1, "command 2: good, everything off again"); allOff("2"); if (i == 0) objects = gObjects;
      ok(has(a.text, "chip 0x100c0000 configuration ") && has(a.text, " A-die 0x6631"), "2: ids: %s", a.text.c_str());
    }
    is("1 after 2", run(1), 0, 1, "command 1: good"); is("0 after 2", run(0), 0, 1, "command 0: off");
    ok(gObjects == objects, "%ld objects more after more commands", gObjects - objects); ok(W->mapCalls == 18 && W->searches == 1, "%u maps, %u searches", W->mapCalls, W->searches);
    for (auto &m : W->maps) ok(m.size == 0x1000 || (m.at == kConn && m.size == kConnBytes) || (m.at == kPool && m.size == kPoolBytes), "map %#llx + %#llx", m.at, m.size);
    rules("good run");
  }
  end("1, 0, 11, ten times 2, registers at 0 and all ones, words of the text");
}

static void refusals()
{
  begin("REFUSED");
  fresh(); for (const char *v : { "-1", "-3", "13", "31", "33", "12", "22", "111", "2147483647", "-100", "-2147483648" }) { ok(write(v) == EINVAL, "%s is taken", v); }
  ok(number() == 0 && text() == "nothing done yet" && !W->touched() && !W->mapCalls, "a wrong command left something behind");
  const char *not_ = "refused: not the tablet, or not ready (see the log)";
  fresh(); W->battery = false; long o = 0; for (int i = 0; i < 3; i++) for (int what : { 0, 1, 11, 2 }) { is("no T30Battery", run(what), ENXIO, -100, not_); if (!o) o = gObjects; }
  ok(!W->touched() && !W->mapCalls && gObjects == o, "no T30Battery: touched %llu, maps %u, objects %+ld", W->touched(), W->mapCalls, gObjects - o); ok(W->said("no T30Battery, so no power chip") == 12, "no T30Battery: log");
  W->battery = true; is("T30Battery came later", run(1), 0, 1, "good"); rules("T30Battery came later");
  // the emulator, and the first minute on the tablet
  fresh(); B->gaugeOk = false; for (int what : { 0, 1, 11, 2 }) is("battery not ready", run(what), ENXIO, -100, not_);
  ok(!W->touched(), "battery not ready: %u reads, %u writes, %u uses of the wrapper", W->chip.reads, W->chip.writes, W->wrapperUses); ok(W->said("does not read the power chip (yet)") == 4, "battery not ready: log");
  D->systemWillShutdown(0); ok(!W->touched(), "battery not ready, shutdown: touched"); nothingAfter("battery not ready, shutdown");
  fresh(); B->gaugeOk = false; run(11); B->gaugeOk = true; is("battery ready now", run(1), 0, 1, "good"); ok(W->mapCalls == 16, "mapped twice"); rules("battery ready now");
  fresh(); W->chip.fault.pmicFailAt = 1; is("the PMIC does not answer", run(1), ENXIO, -100, not_); ok(!W->chip.reads && !W->chip.writes, "the PMIC does not answer: registers touched"); is("then it does", run(1), 0, 1, "good"); rules("the PMIC does not answer");
  // the list of macOS's memory
  struct Case { const char *name; std::vector<Range> list; bool free; };
  const uint64_t c = kConn, ce = c + kConnBytes, p = kPool, pe = p + kPoolBytes, top = 0x100000000;
  for (const Case &k : std::vector<Case> {
    { "empty", {}, false }, { "only zeros", { { 0, 0 }, { 0, 0 } }, false }, { "exactly between", { { 0x40000000, c - 0x40000000 }, { ce, p - ce }, { pe, 0x4000 } }, true }, { "only one far above", { { top, 0x4000 } }, false },
    { "zeros between", { { 0, 0 }, { c - 0x4000, 0x4000 }, { 0, 0 }, { ce, p - ce }, { pe, 0x4000 }, { 0, 0 } }, true }, { "a piece of size 0 inside", { { c - 0x4000, 0x4000 }, { c + 0x1000, 0 }, { ce, p - ce }, { pe, 0x4000 } }, true },
    { "a hole too large at its end", { { c - 0x4000, 0x4000 }, { ce + 0x4000, p - ce - 0x4000 }, { pe, 0x4000 } }, false }, { "a hole too large at its start", { { c - 0x8000, 0x4000 }, { ce, p - ce }, { pe, 0x4000 } }, false },
    { "the 6 MB hole too large at its end", { { c - 0x4000, 0x4000 }, { ce, p - ce }, { pe + 0x4000, 0x4000 } }, false }, { "the 6 MB hole too large at its start", { { c - 0x4000, 0x4000 }, { ce, p - ce - 0x4000 }, { pe, 0x4000 } }, false }, { "a piece of size 0 above", { { top, 0 } }, false },
    { "one byte into the 5 MB", { { c - 0x4000, 0x4001 }, { top, 0x4000 } }, false }, { "the last byte of the 5 MB", { { ce - 1, 0x4000 }, { top, 0x4000 } }, false }, { "inside the 5 MB", { { c + 0x4000, 0x4000 }, { top, 0x4000 } }, false },
    { "around the 5 MB", { { 0x40000000, 0x7f000000 }, { top, 0x4000 } }, false }, { "one byte into the 6 MB", { { p - 0x4000, 0x4001 }, { top, 0x4000 } }, false }, { "the last byte of the 6 MB", { { top, 0x4000 }, { pe - 1, 0x4000 } }, false },
    { "around all", { { 0, 0x200000000 } }, false }, { "nothing above", { { 0x40000000, 0x1000000 } }, false }, { "nothing above the 6 MB", { { 0x40000000, 0x1000000 }, { ce, 0x4000 } }, false } }) {
    fresh(); W->pieces(k.list); const Answer a = run(11); const uint32_t maps = W->mapCalls;
    if (k.free) is(k.name, a, 0, 1, "good"); else { is(k.name, a, ENXIO, -100, not_); ok(!W->touched() && !maps && W->said("NOT TOUCHED") == 1, "%s: touched or mapped", k.name); is(k.name, run(0), ENXIO, -100, not_); }
  }
  for (int i = 0; i < 5; i++) {
    fresh(); if (i == 0) W->noChosen = true; if (i == 1) W->noList = true; if (i == 2) W->wrongType = true; if (i == 3) W->list.resize(15); if (i == 4) W->list.clear();
    long before = 0; for (int n = 0; n < 3; n++) { is("no list", run(11), ENXIO, -100, not_); if (!n) before = gObjects; }
    ok(!W->touched() && !W->mapCalls && gObjects == before && W->said("NOT TOUCHED") == 3, "no list (%d): touched, mapped, or %+ld objects", i, gObjects - before);
  }
  // each of the 18 maps fails once
  for (uint32_t n = 17; n <= 18; n++) {      // the memory: only 11 wants it
    fresh(); W->mapFails = n; is("a piece is not mapped", run(11), EIO, -100, "MEMORY NOT GOOD"); ok(!W->memoryUses && !W->chip.writes && W->said("the memory could not be mapped") == 1, "map %u fails: memory touched", n); is("2 after it", run(2), EPERM, -100, "refused");
    W->mapFails = 0; is("1 without it", run(1), 0, 1, "good"); is("mapped now", run(11), 0, 1, "good"); ok(W->maps.size() == 18 && W->mapCalls == 19, "%zu maps, %u calls", W->maps.size(), W->mapCalls); rules("a piece is not mapped");
  }
  for (uint32_t n = 1; n <= 16; n++) {
    fresh(); W->mapFails = n; is("a map fails", run(11), ENXIO, -100, not_); ok(!W->touched() && W->said("not everything could be mapped") == 1, "map %u fails: hardware touched", n);
    const long before = gObjects; W->mapFails = n + 1; is("it fails again", run(1), ENXIO, -100, not_); ok(W->mapCalls == n + 1, "mapped again what was mapped"); W->mapFails = 0;
    is("all mapped", run(1), 0, 1, "good"); ok(W->maps.size() == 16, "%zu maps", W->maps.size()); ok(gObjects - before <= 20, "%+ld objects", gObjects - before); rules("a map fails");
  }
  end("wrong numbers, no T30Battery, not ready, PMIC silent, 25 memory lists, each map failing");
}

static void looks()
{
  begin("LOOK");
  struct Case { const char *name; std::function<void()> make; const char *words; int last; Fault f; };
  const Case cases[] = {
    { "VCN18 not 1.8 V", [] { W->chip.fault.volt18 = 0x800; }, "VCN18 NOT 1.8 V", -100, Fault::None },
    { "reset not held", [] { W->chip.set(kReset, W->chip.get(kReset) & ~kHeld); }, "reset NOT HELD", -100, Fault::None },
    { "domain on", [] { W->chip.leftOn(true, true); }, "domain ON", -100, Fault::None },
    { "PMIC fails on the way", [] { W->chip.fault.pmicFailAt = W->chip.pmicCalls + 4; }, "NOT AS EXPECTED", -1, Fault::Pmic } };
  for (int what : { 1, 11 }) for (const Case &k : cases) {
    fresh(); k.make(); const Answer a = run(what); is(k.name, a, EIO, k.last, "NOT AS EXPECTED", k.f); ok(has(a.text, k.words), "%s: %s", k.name, a.text.c_str());
    ok(!W->memoryUses && !W->chip.writes && !D->memoryGood, "%s: memory or registers written", k.name); is(k.name, run(2), EPERM, -100, "refused: command 11");
    ok(!W->chip.broken, "%s: %s", k.name, W->chip.firstBroken);
  }
  // found on after a panic: 0 puts it off, and so does a restart after a look
  for (bool byShutdown : { false, true }) for (bool runs : { false, true }) for (bool clock : { false, true }) {
    if (kSlow && (byShutdown || runs != clock)) continue;
    fresh(); W->chip.leftOn(runs, clock); if (byShutdown) { run(1); D->systemWillShutdown(0); ok(W->said("shutdown: the radio is off") == 1, "found on: shutdown: log"); }
    else { is("found on: 0", run(0), 0, 1, "command 0: off"); is("found on: 11 after it", run(11), 0, 1, "good"); is("found on: 2 after it", run(2), 0, 1, "good"); }
    allOff("found on"); rules("found on");
  }
  // an old fault must not show in a later good command
  fresh(); D->memoryGood = true; W->chip.fault.chip = 1; is("wrong chip", run(2), EIO, -int(Fault::ChipId), "NOT GOOD", Fault::ChipId); W->chip.fault.chip = 0x100c0000;
  is("OLD FAULT: 1 after a failed 2", run(1), 0, 1, "command 1: good"); is("OLD FAULT: 0 after a failed 2", run(0), 0, 1, "command 0: off");
  W->chip.fault.volt18 = 0x800; is("OLD FAULT: VCN18 wrong after a failed 2 (reached through 1)", run(1), EIO, -100, "NOT AS EXPECTED");
  fresh(); W->chip.fault.pmicFailAt = 3; is("one lost PMIC read", run(1), EIO, -1, "NOT AS EXPECTED", Fault::Pmic); is("OLD FAULT: 1 after a lost PMIC read", run(1), 0, 1, "command 1: good");
  end("values that are not as expected, radio left on, an old fault after a new command");
}

static void memory()
{
  begin("MEMORY");
  struct Case { const char *name; uint32_t at, or_, and_, low, high; }; const int bad = -int(Fault::Memory);
  for (const Case &k : { Case { "a bit at 1 in the 5 MB", kConn + 0x1234, 1, ~0u, 0, 0 }, Case { "a bit at 0 in the 5 MB", kConn + kConnBytes - 4, 0, ~0x80000000u, 0, 0 }, Case { "the first word of the 6 MB", kPool, 0x100, ~0u, 0, 0 },
    Case { "the last word of the 6 MB", kPool + kPoolBytes - 4, 0, ~1u, 0, 0 }, Case { "all bits stuck", 0, 0, 0, 0, 0 }, Case { "an address line", 0, 0, ~0u, 0x400, 0 } }) {
    fresh(); auto &f = W->chip.fault; f.memoryAt = k.at; f.memoryOr = k.or_; f.memoryAnd = k.and_; f.addressLow = k.low; f.addressHigh = k.high;
    is(k.name, run(11), EIO, bad, "MEMORY NOT GOOD", Fault::Memory); ok(W->said("(NOT PASSED)") == 1 && W->said("instead of") >= 1, "%s: log", k.name);
    is(k.name, run(2), EPERM, -100, "refused: command 11"); ok(!W->chip.writes, "%s: registers written", k.name); rules(k.name);
  }
  // good, then bad: 2 is refused again
  W->chip.fault = Faults(); is("good now", run(11), 0, 1, "good"); W->chip.fault.memoryAt = kConn; W->chip.fault.memoryOr = 2; is("bad again", run(11), EIO, bad, "MEMORY NOT GOOD", Fault::Memory); is("2 after a bad 11", run(2), EPERM, -100, "refused"); rules("bad again");
  end("stuck bits and address lines");
}

static void probes()
{
  begin("PROBE");
  struct Case { const char *name; Fault f; std::function<void(Faults &)> make; };
  const Case cases[] = {
    { "VCN18 not 1.8 V", Fault::Supply18Volt, [](Faults &f) { f.volt18 = 0; } }, { "VCN18 without its state", Fault::SupplyReadback, [](Faults &f) { f.pmicNoState = 0x1c66; } }, { "VCN33 without its state", Fault::SupplyReadback, [](Faults &f) { f.pmicNoState = 0x1d2c; } },
    { "0x1c58 stuck", Fault::SupplyReadback, [](Faults &f) { f.pmicStuck = 0x1c58; } }, { "0x1d1e stuck", Fault::SupplyReadback, [](Faults &f) { f.pmicStuck = 0x1d1e; } }, { "status 1 missing", Fault::DomainOn, [](Faults &f) { f.statusNeverOn = 1; } },
    { "status 2 missing", Fault::DomainOn, [](Faults &f) { f.statusNeverOn = 2; } }, { "both missing", Fault::DomainOn, [](Faults &f) { f.statusNeverOn = 3; } }, { "the bus stays shut", Fault::DomainOn, [](Faults &f) { f.protect2Stays = true; } },
    { "no clock", Fault::Clock, [](Faults &f) { f.clockCheck = 0x10000; } }, { "another chip", Fault::ChipId, [](Faults &f) { f.chip = 0x100d0000; } }, { "another configuration", Fault::ChipId, [](Faults &f) { f.config = 2; } },
    { "another version", Fault::ChipId, [](Faults &f) { f.hw = 0x8a01; } }, { "another firmware version", Fault::ChipId, [](Faults &f) { f.fw = 0; } }, { "another A-die", Fault::Adie, [](Faults &f) { f.adie = 0x6635; } },
    { "A-die bus busy", Fault::Adie, [](Faults &f) { f.spiNeverIdle = true; } }, { "A-die silent", Fault::Adie, [](Faults &f) { f.spiNeverReads = true; } } };
  for (uint32_t fill : { 0u, ~0u }) for (const Case &k : cases) {
    fresh(fill); D->memoryGood = true; k.make(W->chip.fault); is(k.name, run(2), EIO, -int(k.f), "command 2: NOT GOOD", k.f); allOff(k.name); rules(k.name);
    W->chip.fault = Faults(); is(k.name, run(2), 0, 1, "good, everything off again"); allOff(k.name); D->systemWillShutdown(0); allOff(k.name); ok(W->said("shutdown: the radio is off") == 1, "%s: shutdown", k.name); rules(k.name);
  }
  // it does not go off: the domain and the supplies stay, nothing starts, 0 works when the fault is gone. One try for each command (each lasts a second), and the probe's own before it
  struct Off { const char *name; std::function<void(Faults &)> make; };
  for (const Off &k : { Off { "protection 1 silent", [](Faults &f) { f.protectSilent = 0x42000; } }, Off { "protection 3 silent", [](Faults &f) { f.protect2Silent = 0x400; } }, Off { "the status stays", [](Faults &f) { f.statusNeverOff = 1; } } }) {
    fresh(); D->memoryGood = true; k.make(W->chip.fault); const int bad = -int(Fault::OffFailed);
    auto tries = [&](const char *when, uint32_t n) { ok(W->offTries == n, "%s: %s: %u tries, expected %u", k.name, when, W->offTries, n); W->offTries = 0; };
    is(k.name, run(2), EIO, bad, "NOT OFF: write 0", Fault::OffFailed); ok(W->chip.suppliesOn(), "%s: supplies cut", k.name); tries("2", 2);
    is(k.name, run(2), EIO, bad, "NOT OFF: write 0", Fault::OffFailed); tries("2 again", 1); is(k.name, run(0), EIO, bad, "command 0: NOT OFF; ", Fault::OffFailed); tries("0", 1);
    Answer a = run(1); ok(a.error == EIO && has(a.text, "NOT AS EXPECTED"), "%s: 1 says good", k.name); a = run(11); ok(a.error == EIO && !W->memoryUses, "%s: 11 touched the memory", k.name);
    ok(W->chip.suppliesOn(), "%s: supplies cut later", k.name); W->chip.fault = Faults(); a = run(0); ok(a.error == 0 && a.last == 1 && has(a.text, "command 0: off"), "%s: 0 afterwards: %s", k.name, a.text.c_str()); allOff(k.name); is(k.name, run(2), EPERM, -100, "refused: command 11"); D->memoryGood = true; is(k.name, run(2), 0, 1, "good"); rules(k.name);
  }
  // two faults in one command, the second of them the one that matters to the user
  fresh(); D->memoryGood = true; W->chip.fault.adie = 1; W->chip.fault.protectSilent = 0x42000; const Answer two = run(2); const bool allOffNow = W->chip.allOff();
  ok(!allOffNow && has(two.text, "command 2: NOT OFF: write 0; fault: ") && two.error == EIO, "wrong A-die, then the domain does not go off: %s", two.text.c_str());
  // every PMIC access fails once, the write having landed or not
  fresh(); D->memoryGood = true; run(2); const uint32_t calls = W->chip.pmicCalls; ok(calls > 20, "%u PMIC calls", calls);
  for (uint32_t n = 1; n <= calls; n++) for (bool lands : { false, true }) {
    fresh(); D->memoryGood = true; W->chip.fault.pmicFailAt = n; W->chip.fault.pmicFailedWriteLands = lands; char who[60]; snprintf(who, sizeof who, "PMIC access %u of %u fails%s", n, calls, lands ? " but lands" : "");
    if (n == 1) is(who, run(2), ENXIO, -100, "refused"); else is(who, run(2), EIO, -1, "NOT GOOD", Fault::Pmic);
    allOff(who); rules(who); is(who, run(2), 0, 1, "good"); allOff(who);
  }
  end("17 faults, 3 ways not to go off, every PMIC access failing once");
}

static void supplies()
{
  begin("SUPPLIES");
  for (uint16_t adr : { uint16_t(0x1d1c), uint16_t(0x1c58) }) for (uint32_t lost = 1; lost <= 6; lost++) {
    fresh(); D->memoryGood = true; W->failWritesTo = adr; W->failWrites = lost; char who[60]; snprintf(who, sizeof who, "%#x: off lost %u times", adr, lost);
    is(who, run(2), EIO, -1, lost >= 5 ? "NOT OFF: write 0" : "NOT GOOD; everything is off again", Fault::Pmic); rules(who);
    ok(D->conn.supplied() == (lost >= 5) && W->chip.suppliesOff() == (lost < 5), "%s: supplied %d", who, D->conn.supplied());      // the probe tries once, the shell four times
  }
  for (uint16_t adr : { uint16_t(0x1d1c), uint16_t(0x1c58) }) for (bool byShutdown : { false, true }) {
    fresh(); D->memoryGood = true; W->failWritesTo = adr; W->failWrites = 1000; is("a supply stays on", run(2), EIO, -1, "NOT OFF: write 0", Fault::Pmic); ok(W->chip.getPmic(adr) == 1 && W->chip.getPmic(0x1c58) == 1 && W->chip.domainOff(), "a supply stays on: state");
    ok(D->conn.supplied(), "a supply stays on: not known"); is("a supply stays on: 0", run(0), EIO, -1, "command 0: NOT OFF", Fault::Pmic); ok(W->said("a supply is still ON") >= 2, "a supply stays on: log");
    if (byShutdown) { D->systemWillShutdown(0); ok(W->said("shutdown: the radio is NOT OFF") == 1, "a supply stays on: shutdown: log"); rules("a supply stays on"); continue; }
    W->failWrites = 0; const Answer a = run(0); ok(a.error == 0 && a.last == 1 && has(a.text, "command 0: off"), "a supply stays on: 0 afterwards: %d %d %s", a.error, a.last, a.text.c_str()); allOff("a supply stays on"); is("a supply stays on: 2", run(2), 0, 1, "good"); rules("a supply stays on");
  }
  // the wrapper takes the write, the register does not
  for (uint16_t adr : { uint16_t(0x1d1c), uint16_t(0x1c58) }) {
    fresh(); D->memoryGood = true; W->onWait = [adr] { if (W->chip.getPmic(adr) == 1 && !W->chip.domainOff()) W->chip.fault.pmicStuck = adr; }; const Answer a = run(2), b = run(1);
    ok(W->chip.getPmic(adr) & 1 && a.error == EIO && a.last == -int(Fault::SupplyReadback) && has(a.text, "command 2: NOT OFF: write 0") && D->conn.supplied(), "%#x keeps its 1: %d %s", adr, a.last, a.text.c_str()); (void)b;
    W->onWait = nullptr; W->chip.fault.pmicStuck = 0; is("it lets go", run(0), 0, 1, "command 0: off"); allOff("it lets go");
  }
  end("the switching off of a supply gets lost 1 to 6 times and for good");
}

static void together()
{
  begin("TOGETHER");
  // from inside each wait of a probe and each pass of the memory test: another command, a wrong one, the outcome
  for (int what : { 2, 11 }) {
    fresh(); D->memoryGood = true; uint32_t tries = 0; const std::string old = atWork(what);
    auto poke = [&] {
      const uint64_t before = W->touched(); for (const char *v : { "0", "1", "2", "11" }) ok(write(v) == EBUSY, "%s while %d runs", v, what);
      ok(write("8") == EPERM && write("12") == EINVAL && number() == 0 && old == text() && W->touched() == before, "while %d runs: something changed, or the text is not \"%s\"", what, old.c_str()); if (tries++ % 8 == 0) ok(textMeanwhile() == old, "while %d runs: the text for another thread", what); };
    W->onWait = poke; W->onMemory = poke; is("the first one", run(what), 0, 1, "good"); ok(tries >= (what == 2 ? 10u : 6u + 54 + 66), "only %u tries", tries); rules("together"); allOff("together");
  }
  // a refusal shows its own text at once; the text of a command that failed is there after it, and "at work" is never left behind
  fresh(); D->memoryGood = true; W->chip.fault.chip = 3; W->onWait = [] { ok(text() == atWork(2), "a 2 that will fail: text while it runs"); }; is("a 2 that fails", run(2), EIO, -int(Fault::ChipId), "command 2: NOT GOOD", Fault::ChipId); W->onWait = nullptr;
  end("commands, wrong commands and questions while another runs");
}

static void shutdowns()
{
  begin("SHUTDOWN");
  fresh(); D->systemWillShutdown(0); ok(!W->touched() && !W->mapCalls && !W->searches, "before any command: touched"); nothingAfter("before any command"); ok(!W->mapCalls && !W->searches, "after it: mapped or searched");
  fresh(); run(11); run(2); D->systemWillShutdown(0); allOff("after 2"); ok(W->said("shutdown: the radio is off") == 1, "after 2: log"); nothingAfter("after 2"); D->systemWillShutdown(0); allOff("twice"); rules("after 2");
  // the stop has come, the lock not yet
  fresh(); D->memoryGood = true; D->conn.stop(); is("stop, then 2", run(2), EIO, -int(Fault::Stopped), "NOT GOOD", Fault::Stopped); ok(!W->chip.writes, "stop, then 2: %u writes", W->chip.writes); is("stop, then 11", run(11), EIO, -int(Fault::Stopped), "MEMORY NOT GOOD", Fault::Stopped); ok(!W->memoryUses, "stop, then 11: memory written");
  // in each of the memory test's 6 passes: it ends after the 64 KB at work. In the very last 64 KB it is simply finished
  const uint64_t five = kConnBytes / 4, six = kPoolBytes / 4;
  for (uint32_t pass = 1; pass <= 7; pass++) {
    fresh(); if (pass < 7) W->onMemory = [&] { if (W->memoryRuns == pass) shutdownNow(); }; else { W->chip.memoryCallAt = 6 * (five + six); W->onWait = [] { if (W->chip.memoryUses != W->chip.memoryCallAt) return; W->chip.memoryCallAt = 0; shutdownNow(); }; }
    const int e = write("11"); shutter.join(); W->onWait = nullptr; const uint64_t uses = pass == 7 ? 6 * (five + six) : (pass <= 3 ? (pass - 1) * 2 * five : 6 * five + (pass - 4) * 2 * six) + 0x4000;
    ok(W->memoryRuns == (pass == 7 ? 6 : pass) && W->memoryUses == uses, "memory pass %u: goes on to %u, %u words, expected %llu", pass, W->memoryRuns, W->memoryUses, uses); ok(e == (pass == 7 ? 0 : EIO), "memory pass %u: errno %d", pass, e); ok(D->memoryGood == (pass == 7), "memory pass %u: good", pass);
    ok(pass == 7 ? number() == 1 : number() == -int(Fault::Stopped) && has(text(), "stopped from outside at memory test"), "memory pass %u: %d %s", pass, number(), text().c_str()); allOff("memory test"); nothingAfter("memory test"); rules("memory test");
  }
  // at each wait of a probe
  fresh(); D->memoryGood = true; run(2); const uint32_t waits = W->waited; uint32_t stopped = 0, whole = 0; ok(waits > 10, "%u waits", waits);
  for (uint32_t n = 1; n <= waits; n++) {
    fresh(); D->memoryGood = true; W->onWait = [&] { if (W->waited == n) shutdownNow(); }; const int e = write("2"); shutter.join(); const int v = number();
    if (!e && v == 1) whole++; else if (e == EIO && v == -int(Fault::Stopped) && has(text(), "NOT GOOD; everything is off again; fault: stopped from outside")) stopped++; else ok(false, "wait %u: errno %d, %d %s", n, e, v, text().c_str());
    allOff("probe"); ok(W->said("shutdown: the radio is off") == 1, "wait %u: log", n); nothingAfter("probe"); rules("probe");
  }
  ok(stopped && whole, "%u stopped, %u ended", stopped, whole); printf("          (a probe has %u waits: %u times stopped, %u times it was already on the way off)\n", waits, stopped, whole);
  // and while a supply does not go off: the shutdown tries again
  fresh(); D->memoryGood = true; W->failWritesTo = 0x1d1c; W->failWrites = 6; W->onWait = [&] { if (W->waited == 12) shutdownNow(); }; write("2"); shutter.join(); allOff("shutdown finishes the supplies"); rules("shutdown finishes the supplies");
  end("before, in, between and after commands; nothing afterwards");
}

static void lists()
{
  begin("LISTS");
  // the shell's Bus: what is not in its lists never reaches the hardware
  fresh(); run(1); auto &b = D->bus; const uint64_t before = W->touched(); uint32_t n = 0;
  for (uint32_t pa : { 0u, 0x10000000u, 0x10000ffcu, 0x10002000u, 0x10004ffcu, 0x10008000u, 0x10026880u, 0x11009000u, 0x18000000u, 0x18001ffcu, 0x18003000u, 0x180b0ffcu, 0x180b2000u, 0x180c2000u, 0x180c7000u, 0xfffffffcu, 0x10001001u, 0x10001002u, 0x7d000000u, 0xbf000000u }) { ok(!b.read(pa), "read %#x", pa); b.write(pa, 1); n += 2; }
  for (uint32_t pa : { 0x7cfffffcu, 0x7d500000u, 0xbefffffcu, 0xbf600000u, 0x7d000002u, 0x10001000u, 0u, 0xfffffffcu }) { ok(!b.memRead(pa), "memory %#x", pa); b.memWrite(pa, 1); n += 2; }
  ok(W->touched() == before && b.strange == n, "%llu accesses came through, %u counted of %u", W->touched() - before, b.strange, n); ok(W->said("REFUSED: not in the lists") == 8, "%u lines", W->said("REFUSED: not in the lists"));
  const Answer a = run(1); is("a command after a strange access", a, 0, 1, "command 1: good"); ok(!has(a.text, "outside the lists") && b.strange == n, "a command tells of strange accesses that were not its own: %s", a.text.c_str());
  b.read(0x18000000); ok(W->said("REFUSED: not in the lists") == 8, "the log is flooded");
  // T30Pmic.h's list against the one in T30Conn.h: pmicSet() of a Conn whose Bus takes everything
  struct Take { int32_t is = 0; uint32_t wrote = 0; std::set<uint32_t> asked; uint32_t read(uint32_t) { return 0; } void write(uint32_t, uint32_t) {} int32_t pmicRead(uint16_t a) { asked.insert(a); return is; } bool pmicWrite(uint16_t, uint16_t) { wrote++; return true; }
    uint32_t memRead(uint32_t) { return 0; } void memWrite(uint32_t, uint32_t) {} void barrier() {} void delay(uint32_t) {} uint64_t now() { return 0; } void note(const char *, ...) {} } take;
  static t30conn::Conn<Take> conn(take); uint64_t compared = 0, allowed = 0, differ = 0;
  auto same = [&](uint32_t adr, uint32_t v, int32_t is) {
    take.is = is; take.wrote = 0; const bool there = conn.pmicSet(uint16_t(adr), uint16_t(v)), here = t30pmic::radioMayWrite(adr, v, is); compared++; allowed += here;
    if (there != here || take.wrote != there) { if (!differ++) ok(false, "%#x to %#x (holds %#x): T30Conn.h %d, T30Pmic.h %d", v, adr, is, there, here); } };
  const uint32_t known[] = { 0x1c58, 0x1c5a, 0x1c60, 0x1c66, 0x1e8c, 0x1d1c, 0x1d1e, 0x1d24, 0x1d2c, 0x1e28, 0x1d88, 0x1d96 };
  for (uint32_t adr = 0; adr < 0x10000; adr++) for (uint32_t v : { 0u, 1u, 2u, 3u, 4u, 0x100u, 0x101u, 0x300u, 0x8000u, 0xffffu }) for (int32_t is : { 0, 0x100, 0xffff, -1 }) same(adr, v, is);
  for (uint32_t adr : known) for (uint32_t v = 0; v < 0x10000; v++) for (int32_t is : { 0, -1 }) same(adr, v, is);
  for (uint32_t bit = 0; bit < 16; bit++) for (uint32_t v = 0; v < 0x10000; v++) { same(0x1e28, v, 1 << bit); same(0x1e28, v, 0xffff ^ 1 << bit); same(0x1e28, v, int32_t(v)); same(0x1e28, v, int32_t(v ^ 1u << bit)); same(0x1e28, v, int32_t(v ^ 0x300)); }
  ok(!differ, "%llu of %llu differ", differ, compared); ok(allowed > 0, "nothing allowed");
  for (uint32_t adr : known) for (uint32_t v : { 0x10000u, 0x10001u, 0x10003u, 0x10100u, 0xffffffffu }) ok(!t30pmic::radioMayWrite(adr, v, 0), "%#x to %#x allowed", v, adr);
  for (uint32_t adr = 0; adr < 0x20000; adr++) { const bool in = std::find(std::begin(known), std::end(known), adr) != std::end(known); if (t30pmic::radioMayRead(adr) != in) ok(false, "read of %#x: %d", adr, !in); if (!in && t30pmic::radioMayWrite(adr, 0, 0)) ok(false, "write to %#x", adr); }
  // what T30Conn.h reads is what may be read
  take.is = 0xc00; take.asked.clear(); t30conn::Look l; conn.look(l); conn.readBack("", t30conn::kVcn18, t30conn::kVcn18Op, t30conn::kVcn18Cfg, t30conn::kVcn18State, t30conn::kVcn18Volt, 0, 0); conn.readBack("", t30conn::kVcn33, t30conn::kVcn33Op, t30conn::kVcn33Cfg, t30conn::kVcn33State, t30conn::kVcn33Volt, 0, 0);
  ok(take.asked == std::set<uint32_t>(std::begin(known), std::end(known)), "T30Conn.h reads %zu registers, T30Pmic.h allows 12", take.asked.size());
  // the real function of T30Battery in front of the wrapper
  fresh(); OSSymbol rd(kT30PmicRead), wr(kT30PmicWrite), other("t30-other"); auto call = [&](const OSSymbol *s, uintptr_t p1, uintptr_t p2) { return B->callPlatformFunction(s, false, reinterpret_cast<void *>(p1), reinterpret_cast<void *>(p2), nullptr, nullptr); };
  int32_t v = 77; const uintptr_t to = reinterpret_cast<uintptr_t>(&v);
  ok(call(&other, 0x1c58, 1) == kIOReturnUnsupported && call(nullptr, 0x1c58, 1) == kIOReturnUnsupported, "another function");
  for (uintptr_t adr : { uintptr_t(0), uintptr_t(0x1c56), uintptr_t(0x0c08), uintptr_t(0x11c58), uintptr_t(0x100001c58) }) ok(call(&rd, adr, to) == kIOReturnNotPermitted && call(&wr, adr, 1) == kIOReturnNotPermitted, "%#lx is taken", adr);
  ok(call(&rd, 0x1c58, 0) == kIOReturnNotPermitted && call(&wr, 0x1c58, 0x10001) == kIOReturnNotPermitted && call(&wr, 0x1c58, uintptr_t(1) << 32) == kIOReturnNotPermitted, "no place, or a value over 16 bits"); ok(!W->touched() && v == 77, "a refused call touched the wrapper");
  B->gaugeOk = false; ok(call(&rd, 0x1c58, to) == kIOReturnNotReady && call(&wr, 0x1c58, 1) == kIOReturnNotReady && !W->touched(), "not ready"); B->gaugeOk = true;
  B->gpuStarted = false; ok(call(&rd, 0x1c58, to) == kIOReturnNotReady && call(&wr, 0x1c58, 0) == kIOReturnNotReady && !W->touched(), "T30Gpu has not started"); B->gpuStarted = true;
  IOLock *lock = B->pmicLock; B->pmicLock = nullptr; ok(call(&rd, 0x1c58, to) == kIOReturnNotReady && !W->touched(), "no lock"); B->pmicLock = lock;
  for (uint32_t adr : known) { W->chip.fault.volt18 = 0xc00; ok(call(&rd, adr, to) == kIOReturnSuccess && v >= 0, "read %#x", adr); }
  for (uint32_t adr : known) for (uint32_t x : { 0u, 1u, 2u, 3u, 0x100u, 0x8000u }) {
    const int32_t is = W->chip.getPmic(uint16_t(adr)); const bool may = t30pmic::radioMayWrite(adr, x, is); const uint32_t c = W->chip.pmicCalls; const IOReturn r = call(&wr, adr, x);
    ok(r == (may ? kIOReturnSuccess : kIOReturnNotPermitted), "%#x to %#x: %#x", x, adr, unsigned(r)); ok(may || W->chip.pmicCalls - c == (adr == 0x1e28), "%#x to %#x reached the chip", x, adr); if (may) ok(W->chip.getPmic(uint16_t(adr)) == x, "%#x to %#x did not arrive", x, adr);
  }
  W->chip.fault.pmicFailAt = W->chip.pmicCalls + 1; ok(call(&rd, 0x1c58, to) == kIOReturnTimeout && v == -1, "a read that fails"); W->chip.fault.pmicFailAt = W->chip.pmicCalls + 1; ok(call(&wr, 0x1c60, 2) == kIOReturnTimeout, "a write that fails"); ok(call(&wr, 0x1c60, 2) == kIOReturnSuccess, "the next one"); ok(!W->wrapperBad && !isTaken(lock), "wrapper used wrongly");
  printf("          (%llu combinations of address, value and present value compared, %llu allowed)\n", compared, allowed);
  end("registers and memory outside the lists; T30Pmic.h = T30Conn.h; T30Battery's own function");
}

// ==== command 3 ====
// The made-up files: header as in work/wifi/firmware/firmware.txt B, code of dice, sizes and CRC32 from the driver's table.
static uint32_t slowCrc(const uint8_t *p, size_t n, uint32_t c = ~0u) { for (size_t i = 0; i < n; i++) { c ^= p[i]; for (int b = 0; b < 8; b++) c = c >> 1 ^ (c & 1 ? 0xedb88320u : 0); } return c; }      // without the inversion at the end
static void sumTo(std::vector<uint8_t> &f, uint32_t crc)      // the last 4 bytes, so that the CRC32 becomes this: 32 steps back from the end
{
  uint32_t c = ~crc; for (int i = 0; i < 32; i++) c = c >> 31 ? (c ^ 0xedb88320u) << 1 | 1 : c << 1;
  c ^= slowCrc(f.data(), f.size() - 4); for (int i = 0; i < 4; i++) f[f.size() - 4 + i] = uint8_t(c >> 8 * i);
}
struct Kind { const char *name; uint8_t type; uint32_t offset, date; }; static constexpr Kind kKinds[3] = { { "mcu", 4, 0, 0x88320 }, { "bt", 0, 0x170000, 0x88300 }, { "wifi", 3, 0x2a0000, 0x88310 } };
static const std::map<std::string, HostFile> &goodFiles()
{
  static const std::map<std::string, HostFile> all = [] {
    std::map<std::string, HostFile> m; uint64_t s = 0x9e3779b97f4a7c15ull;
    for (int i = 0; i < 3; i++) {
      std::vector<uint8_t> f(kFile[i].size); for (auto &b : f) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; b = uint8_t(s >> 40); }
      const Kind &k = kKinds[i]; memcpy(&f[0], "2099010203040506", 16); f[15] = uint8_t('1' + i); memcpy(&f[16], "ALPS", 4); f[20] = f[22] = 0x8a; f[21] = f[23] = 0;
      f[24] = 0x11; f[25] = uint8_t(k.offset >> 8); f[26] = uint8_t(k.offset >> 16); f[27] = 0xf0; f[28] = f[29] = f[30] = 0; f[31] = k.type; memset(&f[32], 0, 14);
      sumTo(f, kFile[i].crc); m[kFile[i].path].bytes = f;
    }
    return m; }();
  return all;
}
static const std::vector<uint32_t> &image()      // the 5 MB at the release: zero, the three codes, the three dates without their last byte, the table of the firmware's log
{
  static const std::vector<uint32_t> v = [] {
    std::vector<uint32_t> w(kConnBytes / 4); auto *b = reinterpret_cast<uint8_t *>(w.data());
    for (int i = 0; i < 3; i++) { const auto &f = goodFiles().at(kFile[i].path).bytes; memcpy(b + kKinds[i].offset, &f[48], f.size() - 48); memcpy(b + kKinds[i].date, &f[0], 15); }
    // the table of the firmware's log: four rings one after the other, each with a head of 0x40 bytes; "the host is there"; the mark
    uint32_t at = 0x40, place = 0x58000; for (uint32_t bytes : { 0x4000u, 0x10000u, 0x10000u, 0x8000u }) { w[place / 4] = at; w[place / 4 + 1] = bytes; place += 8; at += bytes + 0x40; }
    w[0x58020 / 4] = 1; memcpy(b + 0x58038, "EMIFWLOG", 8);
    return w; }();
  return v;
}
static void locksFree(const char *step) { ok((gThreads.empty() ? !isTaken(D->lock) : !mine(D->lock)) && !isTaken(B->pmicLock), "a lock is held while the disk works (%s)", step); }
static void disk() { gFiles = goodFiles(); gDisk = locksFree; }
static void ready(uint32_t fill = 0) { fresh(fill); disk(); D->memoryGood = D->chipGood = true; W->want = image().data(); }      // as after a good 11 and a good 2
static bool times(const std::string &t, unsigned &readyMs, unsigned &calibrationMs) { const size_t at = t.find("\nready after "); return at != t.npos && sscanf(t.c_str() + at, "\nready after %u ms, calibration %u ms", &readyMs, &calibrationMs) == 2; }
static void look2(const char *who) { refused(who, 3, EPERM, "refused: command 2 has not passed since the start"); is(who, run(2), 0, 1, "command 2: good, everything off again"); }      // after a failed 3 the next one is refused until a new 2 was good
static Answer started(const char *who) { const Answer a = run(3); is(who, a, 0, 1, "command 3: good, the processor runs and is calibrated"); rules(who, true); return a; }
static void stopped(const char *who) { is(who, run(0), 0, 1, "command 0: off"); allOff(who); rules(who); }
static const char *const kNo2 = "refused: command 2 has not passed since the start", *const kRuns = "refused: the radio's processor runs: write 0 first", *const kOnBy3 = "\nit was switched on by command 3", *const kNotWell = "command 1: THE FIRMWARE IS NOT WELL, it is still on: write 0; ", *const kLookedOnly = "command 1: NOT AS EXPECTED, it was not switched off: write 0; ", *const kSupplyLeft = "command 0: NOT OFF: only the supplies are left on, write 0 again; ", *const kNoFiles = "refused: a file is not there or not the right one (see the log)";

static void files()
{
  begin("FILES");
  ok(~slowCrc(reinterpret_cast<const uint8_t *>("123456789"), 9) == 0xcbf43926, "the test's CRC32");
  for (int i = 0; i < 3; i++) { const auto &f = goodFiles().at(kFile[i].path).bytes; t30conn::RamFile r; ok(~slowCrc(f.data(), f.size()) == kFile[i].crc && !t30conn::parseRamFile(f.data(), f.size(), r) && r.type == kKinds[i].type, "the made-up file %s", kKinds[i].name); }
  struct Bad { const char *name, *log; std::function<void(HostFile &)> make; bool missing = false; };
  const Bad bads[] = {
    { "missing", "not found", nullptr, true }, { "a link", "not found", [](HostFile &f) { f.link = true; } }, { "a folder", "not a plain file", [](HostFile &f) { f.regular = false; } },
    { "no attributes", "not a plain file", [](HostFile &f) { f.attrError = EIO; } }, { "owner not told", "not a plain file", [](HostFile &f) { f.supported = 6; } }, { "mode not told", "not a plain file", [](HostFile &f) { f.supported = 5; } }, { "size not told", "not a plain file", [](HostFile &f) { f.supported = 3; } },
    { "another owner", "does not belong to root alone", [](HostFile &f) { f.uid = 501; } }, { "its group may write", "does not belong to root alone", [](HostFile &f) { f.mode = 0100664; } }, { "all may write", "does not belong to root alone", [](HostFile &f) { f.mode = 0100646; } },
    { "a byte short", "another size than expected", [](HostFile &f) { f.bytes.pop_back(); } }, { "a byte long", "another size than expected", [](HostFile &f) { f.bytes.push_back(0); } }, { "empty", "another size than expected", [](HostFile &f) { f.bytes.clear(); } },
    { "4 GB more", "another size than expected", [](HostFile &f) { f.sizeSaid = f.bytes.size() + (1ull << 32); } },
    { "read error", "could not be read", [](HostFile &f) { f.readError = EIO; } }, { "shorter than it says", "could not be read", [](HostFile &f) { f.left = 1; } },
    { "first bit wrong", "is not this tablet's file (CRC32)", [](HostFile &f) { f.bytes[0] ^= 1; } }, { "a bit in the middle", "is not this tablet's file (CRC32)", [](HostFile &f) { f.bytes[f.bytes.size() / 2] ^= 0x10; } }, { "last bit wrong", "is not this tablet's file (CRC32)", [](HostFile &f) { f.bytes.back() ^= 0x80; } } };
  for (int i = 0; i < 3; i++) for (const Bad &b : bads) {
    ready(); HostFile &f = gFiles[kFile[i].path]; if (b.missing) gFiles.erase(kFile[i].path); else b.make(f);
    char who[80]; snprintf(who, sizeof who, "%s: %s", kKinds[i].name, b.name); refused(who, 3, ENOENT, kNoFiles); const std::string line = std::string(kFile[i].path) + ": " + b.log;
    ok(W->said(line.c_str()) == 1 && W->said("/private/var/") == 1, "%s: not one line \"%s\"", who, line.c_str()); allOff(who); rules(who);
  }
  ready(); gFiles.clear(); refused("no file at all", 3, ENOENT, kNoFiles); disk(); started("the files came"); stopped("the files came");
  for (int i = 0; i < 3; i++) { ready(); heap.failSize = kFile[i].size; refused("no memory", 3, ENOENT, kNoFiles); ok(W->said("no memory") == 1, "no memory: log"); heap.failSize = 0; rules("no memory"); started("memory again"); stopped("memory again"); }
  // two files changed places: the sizes tell
  ready(); std::swap(gFiles[kFile[0].path], gFiles[kFile[2].path]); refused("mcu and wifi changed places", 3, ENOENT, kNoFiles); rules("changed places");
  // only 3 looks at the disk
  ready(); const uint32_t steps = gDiskSteps; for (int what : { 1, 11, 2, 0 }) run(what); ok(gDiskSteps == steps, "another command than 3 read the disk"); rules("others");
  // while the files are read, nothing is locked: another command goes through, and 3 sees what it did
  struct Mid { const char *name; int what; std::function<void()> before; int error, last; const char *text; bool runs; };
  for (const Mid &m : { Mid { "a 2 meanwhile", 2, nullptr, 0, 1, "command 3: good", true }, Mid { "a bad 2 meanwhile", 2, [] { W->chip.fault.chip = 1; }, EPERM, -100, kNo2, false }, Mid { "a 3 meanwhile", 3, nullptr, EBUSY, -100, kRuns, true } }) {
    ready(); uint32_t inner = 0; gDisk = [&](const char *) { gDisk = locksFree; if (m.before) m.before(); inner = 1 + uint32_t(write(std::to_string(m.what).c_str())); };
    is(m.name, run(3), m.error, m.last, m.text); ok(inner == 1u + (m.before ? EIO : 0), "%s: errno %u", m.name, inner - 1); rules(m.name, m.runs);
  }
  end("each of the three missing or wrong in 19 ways, no memory, read without a lock, nothing kept");
}

static void firmware()
{
  begin("FIRMWARE");
  for (uint32_t fill : { 0u, ~0u }) for (bool keeps : { false, true }) {
    if (kSlow && (fill || keeps)) continue;
    fresh(fill); disk(); W->chip.keepsRegisters = keeps; W->want = image().data();
    refused("3 as the first command", 3, EPERM, kNo2); run(1); refused("3 after a 1", 3, EPERM, kNo2); ok(!W->chip.writes && !W->memoryUses, "3 before 11 wrote"); is("11", run(11), 0, 1, "good"); refused("3 after 11, before 2", 3, EPERM, kNo2);
    W->chip.fault.adie = 0x6635; is("a bad 2", run(2), EIO, -int(Fault::Adie), "NOT GOOD", Fault::Adie); refused("3 after a bad 2", 3, EPERM, kNo2); W->chip.fault = Faults(); is("2", run(2), 0, 1, "good");
    Answer a = started("3"); unsigned r = 0, c = 0; ok(times(a.text, r, c) && r >= 30 && r <= 36 && c >= 1200 && c <= 1230, "times %u and %u ms: %s", r, c, a.text.c_str());
    ok(has(a.text, "fault: none") && has(a.text, "chip 0x100c0000 configuration ") && has(a.text, " A-die 0x6631"), "text: %s", a.text.c_str()); ok(W->chip.suppliesOn() && !W->chip.domainOff(), "3: not on");
    ok(W->wire == std::vector<std::string>({ "0104010004", "010204001003c00e", "0114010001", "011004001e000000", "011004001f000000", "0110040020000000", "010502000202" }), "3: %zu commands on the wire, or others", W->wire.size());
    ok(conn5() == image() && std::all_of(pool6().begin(), pool6().end(), [](uint32_t v) { return !v; }), "3: the memory");
    stopped("0 after 3"); is("1 after 0", run(1), 0, 1, "command 1: good"); ok(!has(text(), "switched on by command 3") && !has(text(), "answers"), "1 after 0 says it runs");
    W->chip.fault.chip = 7; is("a bad 2 after a good one", run(2), EIO, -int(Fault::ChipId), "NOT GOOD", Fault::ChipId); refused("3 after it", 3, EPERM, kNo2); W->chip.fault = Faults(); is("2 again", run(2), 0, 1, "good");
    is("11 again", run(11), 0, 1, "good"); look2("3 after a new 11"); long objects = 0;
    for (int i = 0; i < 4; i++) { started("3 again"); stopped("0 again"); if (!i) objects = gObjects; } ok(gObjects == objects && W->maps.size() == 18 && W->mapCalls == 18 && W->searches == 1, "%+ld objects, %u maps", gObjects - objects, W->mapCalls);
  }
  // the memory was never mapped before 3 (then 3 does it), and it can not be mapped
  ready(); started("3 maps the memory"); ok(W->mapCalls == 18 && W->cleaned == 11 * 1048576 / 64, "3: %u maps, %u lines cleaned", W->mapCalls, W->cleaned); stopped("3 maps the memory");
  for (uint32_t n = 17; n <= 18; n++) { ready(); W->mapFails = n; is("no map", run(3), EIO, -100, "command 3: NOT GOOD; everything is off again"); ok(!W->chip.writes && !W->memoryUses && W->said("the memory could not be mapped") == 1, "map %u fails: touched", n); allOff("no map"); rules("no map"); W->mapFails = 0; look2("no map"); started("mapped now"); }
  // the times are the ones that passed
  for (uint32_t ms : { 1u, 100u, 215u }) for (uint32_t cal : { 5u, 5500u }) { ready(); W->chip.fault.readyUs = ms * 1000; W->chip.fault.calibrationUs = cal * 1000; const Answer a = started("other times"); unsigned r = 0, c = 0; ok(times(a.text, r, c) && r + 1 >= ms && r <= ms + 7 && c + 1 >= cal && c <= cal + 25, "%u and %u ms became %u and %u", ms, cal, r, c); }
  // answers with something odd that is no fault
  for (Trick t : { kNoise, kForeign, kSplit, kStray, kOtherTail }) for (uint32_t at : { 0u, 2u, 6u }) { ready(); W->chip.fault.trick = t; W->chip.fault.trickAt = at; char who[40]; snprintf(who, sizeof who, "odd answer %u to command %u", t, at); started(who); stopped(who); }
  // a memory test that fails after the good 2 takes the good 2 back
  ready(); W->chip.fault.memoryAt = kPool; W->chip.fault.memoryOr = 1; is("a bad 11", run(11), EIO, -int(Fault::Memory), "MEMORY NOT GOOD", Fault::Memory); refused("3 after a bad 11", 3, EPERM, kNo2); W->chip.fault = Faults(); is("2 after a bad 11", run(2), EPERM, -100, "refused: command 11"); allOff("after a bad 11"); rules("after a bad 11");
  end("11, 2, 3 in their order; good starts, values, times, off and on again");
}

static void running()
{
  begin("RUNNING");
  for (uint32_t fill : { 0u, ~0u }) {
    ready(fill); started("3"); const uint32_t writes = W->chip.writes, commands = W->chip.commands; const uint64_t mem = W->memoryUses; ok(!W->chip.pulses && !D->conn.missed(), "a clean start");
    for (int i = 0; i < 3; i++) {
      char line[200]; const uint32_t pc = 0x12340 + 4 * W->chip.counterReads; snprintf(line, sizeof line, "T30Conn: firmware: answers, 0x1d1e, state 0x101, program counter %#x %#x, windows %#x %#x, log 0x120 0x3450 0x67 0x89ab, 0 bytes were waiting: 00 00 00 00 00 00 00 00", pc + 4, pc + 8, W->chip.get(kRemapEmi), W->chip.get(kRemapPeri));
      const Answer a = run(1); is("1 while it runs", a, 0, 1, "command 1: good, the firmware answers; "); ok(W->said(line) == 1, "1 while it runs: not in the log: %s", line); ok(has(a.text, "\ndomain ON, reset NOT HELD, VCN18 1.8 V") && has(a.text, kOnBy3), "1 while it runs: %s", a.text.c_str());
      for (int what : { 11, 2, 3 }) refused("while it runs", what, EBUSY, kRuns);
    }
    gFiles.clear(); refused("while it runs, files gone", 3, EBUSY, kRuns); ok(write("8") == EPERM && write("12") == EINVAL, "8 or 12 is taken");
    ok(W->chip.writes == writes + 3 * 11 && W->memoryUses == mem + 3 * 9 && W->chip.commands == commands + 3 && std::all_of(W->wire.begin() + 7, W->wire.end(), [](const std::string &w) { return w == "0104010004"; }) && !W->chip.pulses && D->memoryGood && D->chipGood, "something changed while it runs: %u writes, %llu words of memory", W->chip.writes - writes, W->memoryUses - mem); rules("while it runs", true); disk();      // each 1 reads the four words of the firmware's log and the five a crash leaves, and sends the query (11 bytes)
    // a value that is wrong while it runs
    W->chip.fault.volt18 = 0x800; { const uint32_t sent = W->chip.commands; is("VCN18 wrong while it runs", run(1), EIO, -100, kLookedOnly); ok(sent == W->chip.commands && !D->conn.isStuck() && has(text(), "domain ON, reset NOT HELD, VCN18 NOT 1.8 V") && has(text(), kOnBy3), "VCN18 wrong while it runs: %s", text().c_str()); } W->chip.fault.volt18 = 0xc00; is("right again", run(1), 0, 1, "good"); rules("right again", true);
    // the firmware is not as it should be: said with its reason, and it runs on
    for (uint32_t at : { uint32_t(kRemapEmi), uint32_t(kRemapPeri) }) { const uint32_t was = W->chip.get(at); W->chip.set(at, was ^ 0x10); const Answer a = run(1); is("a window moved", a, EIO, -int(Fault::Memory), kNotWell, Fault::Memory); ok(has(a.text, " at running") && has(a.text, kOnBy3), "a window moved: %s", a.text.c_str()); W->chip.set(at, was); rules("a window moved", true); }
    W->chip.fault.readyGone = true; is("ready word gone", run(1), 0, 1, "command 1: good, the firmware answers; "); W->chip.fault.readyGone = false; rules("ready word gone", true);
    for (int n = 0; n < 2; n++) { W->chip.fault.deaf = !n; const uint64_t t = W->chip.now(); const uint32_t lines = W->said("firmware: DOES NOT ANSWER, 0x1d1e, "); const Answer a = run(1); if (n) { is("it answers again", a, 0, 1, "command 1: good, the firmware answers; "); continue; } is("no answer", a, EIO, -int(Fault::SerialReceive), kNotWell, Fault::SerialReceive); ok(W->chip.now() - t < 800000 && W->said("firmware: DOES NOT ANSWER, 0x1d1e, ") == lines + 1 && has(a.text, kOnBy3), "no answer: %llu us, %s", W->chip.now() - t, a.text.c_str()); rules("no answer", true); }
    { const uint8_t said[] = { 0x80, 0x40, 0x01, 0x00, 0x77, 0x00, 0x00 }; W->chip.speak(said, sizeof said); W->chip.delay(100); is("bytes waiting", run(1), 0, 1, "good"); ok(W->said(", 7 bytes were waiting: 80 40 01 00 77 00 00 00") == 1 && !W->chip.bytesWaiting(), "bytes waiting: not in the log, or left"); is("bytes gone", run(1), 0, 1, "good"); rules("bytes waiting", true); }
    // the PMIC says nothing once: 0 does not ask it first, and tries the supplies again
    W->chip.fault.pmicFailAt = W->chip.pmicCalls + 1; is("0, PMIC silent once", run(0), 0, 1, "command 0: off", Fault::Pmic); allOff("0, PMIC silent once"); rules("0, PMIC silent once"); stopped("0"); is("1 after 0", run(1), 0, 1, "good"); started("3 once more"); stopped("0 once more");
    // the domain goes off by itself
    ready(fill); started("3"); W->chip.fault.statusLost = 3; const Answer a = run(1); ok(a.error == EIO && a.last == -100 && has(a.text, kLookedOnly) && has(a.text, "\ndomain off, reset NOT HELD, ") && !has(a.text, "still on"), "domain lost: %s", a.text.c_str());
    is("domain lost: 0", run(0), 0, 1, "command 0: off"); W->chip.fault = Faults(); allOff("domain lost"); rules("domain lost"); started("domain lost: 3"); stopped("domain lost: 0");
  }
  // others while 3 is at work: at every wait 0, 1, 2 and 11, now and then a 3 (it reads the files each time)
  ready(); uint32_t tries = 0, threes = 0; const std::string old = atWork(3);
  W->onWait = [&] {
    const uint64_t before = W->touched(); for (const char *v : { "0", "1", "2", "11" }) ok(write(v) == EBUSY, "%s while 3 is at work", v);
    if (tries++ % 200 == 0) { gDisk = nullptr; ok(write("3") == EBUSY, "3 while 3 is at work"); threes++; { std::lock_guard<std::mutex> g(heap.m); ok(heap.pieces.size() == 3, "the refused 3 kept memory: %zu", heap.pieces.size()); } }
    ok(write("8") == EPERM && write("12") == EINVAL && number() == 0 && old == text() && W->touched() == before, "while 3 is at work: something changed, or the text"); if (tries % 100 == 1) ok(textMeanwhile() == old, "while 3 is at work: the text for another thread"); };
  started("together"); W->onWait = nullptr; ok(tries > 100 && threes >= 5, "%u tries, %u of 3", tries, threes); stopped("together");
  end("1 looks, 11 2 3 are refused, 0 ends it; others while it starts");
}

static void faults()
{
  begin("FAULTS");
  struct Case { const char *name; Fault f; const char *where; std::function<void(Faults &)> make; };
  auto trick = [](Trick t, uint32_t at, uint32_t n = 1) { return [t, at, n](Faults &f) { f.trick = t; f.trickAt = at; f.trickFor = n; }; };
  const char *query = "query of the serial format", *cal = "radio calibration", *set = "settings before the release";
  const Case cases[] = {
    { "VCN18 not 1.8 V", Fault::Supply18Volt, "voltage of VCN18", [](Faults &f) { f.volt18 = 0; } }, { "VCN33 without its state", Fault::SupplyReadback, "supplies", [](Faults &f) { f.pmicNoState = 0x1d2c; } }, { "the domain does not come", Fault::DomainOn, "domain on", [](Faults &f) { f.statusNeverOn = 3; } },
    { "no clock", Fault::Clock, "connsys clock", [](Faults &f) { f.clockCheck = 0; } }, { "another chip", Fault::ChipId, "chip id", [](Faults &f) { f.chip = 0; } }, { "another A-die", Fault::Adie, "A-die id", [](Faults &f) { f.adie = 0x6635; } },
    { "copy: a bit in mcu", Fault::Copy, "copy", [](Faults &f) { f.memoryAt = kConn + 0x100; f.memoryAnd = 0; } }, { "copy: a bit in bt", Fault::Copy, "copy", [](Faults &f) { f.memoryAt = kConn + 0x170000; f.memoryAnd = 0; } }, { "copy: a bit in wifi", Fault::Copy, "copy", [](Faults &f) { f.memoryAt = kConn + 0x2a0100; f.memoryAnd = 0; } },
    { "copy: a date", Fault::Copy, "copy", [](Faults &f) { f.memoryAt = kConn + 0x88320; f.memoryAnd = 0; } }, { "copy: an address line", Fault::Copy, "copy", [](Faults &f) { f.addressLow = 0x100; } },
    { "window to the memory", Fault::Memory, set, [](Faults &f) { f.remapEmiStuck = true; } }, { "second window", Fault::Memory, set, [](Faults &f) { f.remapPeriStuck = true; } },
    { "never ready", Fault::NotReady, "processor start", [](Faults &f) { f.neverReady = true; } }, { "ready too late", Fault::NotReady, "processor start", [](Faults &f) { f.readyUs = 260000; } },
    { "no clock for the link", Fault::Clock, "serial link", [](Faults &f) { f.btifStuck = true; } }, { "the link does not send", Fault::SerialSend, query, [](Faults &f) { f.txEmptyFor = 5; } }, { "the link stops sending later", Fault::SerialSend, cal, [](Faults &f) { f.txEmptyFor = 11 + 14 + 3; } },
    { "no answer to both queries", Fault::SerialReceive, query, trick(kSilent, 0, 2) }, { "the MCU never answers", Fault::SerialReceive, query, [](Faults &f) { f.deaf = true; } }, { "no answer to the calibration", Fault::SerialReceive, cal, trick(kSilent, 2) }, { "calibration over 6 s", Fault::SerialReceive, cal, [](Faults &f) { f.calibrationUs = 6500000; } },
    { "only noise", Fault::SerialReceive, query, trick(kEndless, 0) }, { "half a calibration answer", Fault::SerialReceive, cal, trick(kCutShort, 2) }, { "a calibration answer too long", Fault::SerialReceive, cal, trick(kTooLong, 2) },
    { "wrong answers to both queries", Fault::SerialReceive, query, trick(kWrongOp, 0, 2) }, { "not an answer to the calibration", Fault::SerialReceive, cal, trick(kNotAnEvent, 2) }, { "17 frames before the calibration's answer", Fault::SerialReceive, cal, [](Faults &f) { f.unasked = 17; f.unaskedAt = 2; } }, { "wrong length", Fault::Answer, query, trick(kBadLength, 0) }, { "no state", Fault::Answer, query, trick(kNoStatus, 0) },
    { "query refused", Fault::Answer, query, trick(kBadStatus, 0) }, { "calibration says error", Fault::Answer, cal, trick(kBadStatus, 2) }, { "a word of the log's table", Fault::Copy, "copy", [](Faults &f) { f.memoryAt = kConn + 0x5803c; f.memoryAnd = 0; } } };
  for (uint32_t fill : { 0u, ~0u }) for (const Case &k : cases) {
    if (kSlow && fill) continue;
    ready(fill); k.make(W->chip.fault); if (k.f == Fault::Copy && fill) std::fill(conn5().begin(), conn5().end(), fill); const Answer a = run(3); is(k.name, a, EIO, -int(k.f), "command 3: NOT GOOD; everything is off again", k.f);
    ok(has(a.text, (std::string(" at ") + k.where).c_str()) && !has(a.text, "ready after"), "%s: %s", k.name, a.text.c_str()); allOff(k.name); rules(k.name);
    W->chip.fault = Faults(); is(k.name, run(1), 0, 1, "command 1: good"); ok(D->memoryGood, "%s: a failed 3 took the 11 back", k.name); look2(k.name); if (kSlow) continue; started(k.name); stopped(k.name);
  }
  // what a start gets over: the query's answer after a pulse, events nobody asked for, and the five commands that are not needed
  struct Over { const char *name; uint32_t pulses, without; std::function<void(Faults &)> make; };
  const Over overs[] = {
    { "the MCU sleeps", 1, 0, [](Faults &f) { f.asleep = true; } }, { "the first query without an answer", 1, 0, trick(kSilent, 0) }, { "a wrong answer to the first query", 1, 0, trick(kWrongOp, 0) }, { "16 frames before each answer", 0, 0, [](Faults &f) { f.unasked = 16; } },
    { "Bluetooth: not an answer", 0, 1, trick(kNotAnEvent, 1) }, { "1e: half an answer", 0, 1, trick(kCutShort, 3) }, { "1f: too long", 0, 1, trick(kTooLong, 4) }, { "20: wrong length", 0, 1, trick(kBadLength, 5) }, { "FM: no answer", 0, 1, trick(kSilent, 6) }, { "FM says error", 0, 1, trick(kBadStatus, 6) },
    { "all behind the calibration silent", 0, 4, trick(kSilent, 3, 4) }, { "all behind the calibration refused", 0, 4, trick(kBadStatus, 3, 4) } };
  for (const Over &k : overs) { ready(); k.make(W->chip.fault); const Answer a = started(k.name); ok(has(a.text, "; fault: none\n"), "%s: %s", k.name, a.text.c_str()); char bits[60]; snprintf(bits, sizeof bits, "\ncommands without a good answer (bits): %#x\n", D->conn.missed()); ok(has(a.text, "commands without") == (k.without != 0) && (!k.without || (has(a.text, bits) && uint32_t(__builtin_popcount(D->conn.missed())) == k.without && D->conn.missed() == (k.without == 4 ? 0x78u : 1u << W->chip.fault.trickAt))), "%s: missed %#x: %s", k.name, D->conn.missed(), a.text.c_str());
    ok(W->chip.pulses == k.pulses && W->chip.commands == 7 + k.pulses && W->said("the start goes on without it") == k.without, "%s: %u pulses, %u commands, went on without %u", k.name, W->chip.pulses, W->chip.commands, W->said("the start goes on without it")); W->chip.fault = Faults(); is(k.name, run(1), 0, 1, "good, the firmware answers"); ok(!has(text(), "commands without"), "%s: a 1 tells of the start", k.name); stopped(k.name); }
  // right sum, but not a file for this chip: the table was made from a wrong file
  for (int i = 0; i < 3; i++) for (uint32_t at : { 16u, 20u, 26u, 31u }) { ready(); auto &f = gFiles[kFile[i].path].bytes; f[at] ^= 0x41; sumTo(f, kFile[i].crc); is("wrong header", run(3), EIO, -int(Fault::File), "command 3: NOT GOOD; everything is off again", Fault::File); ok(!W->memoryUses && !W->chip.writes, "wrong header: touched"); allOff("wrong header"); rules("wrong header"); }
  // every PMIC access of a start fails once, the write having landed or not
  ready(); run(3); const uint32_t calls = W->chip.pmicCalls;
  for (uint32_t n = 1; n <= calls; n++) for (bool lands : { false, true }) {
    if (kSlow && n % 6 != 2) continue;
    ready(); W->chip.fault.pmicFailAt = n; W->chip.fault.pmicFailedWriteLands = lands; char who[60]; snprintf(who, sizeof who, "3: PMIC access %u of %u fails%s", n, calls, lands ? " but lands" : "");
    if (n == 1) is(who, run(3), ENXIO, -100, "refused: not the tablet"); else is(who, run(3), EIO, -1, "command 3: NOT GOOD; everything is off again", Fault::Pmic);
    ok(!W->memoryUses, "%s: memory written", who); allOff(who); rules(who); if (n % 6 == 0) { look2(who); started(who); stopped(who); }
  }
  end("34 faults of a start, 12 things it gets over, wrong headers, every PMIC access: right name and place, all off, 3 works after a new 2");
}

static void notOff()
{
  begin("NOT OFF");
  struct Off { const char *name; std::function<void(Faults &)> make; }; const int bad = -int(Fault::OffFailed);
  const Off offs[] = { { "protection 1 silent", [](Faults &f) { f.protectSilent = 0x42000; } }, { "protection 3 silent", [](Faults &f) { f.protect2Silent = 0x400; } }, { "the status stays", [](Faults &f) { f.statusNeverOff = 1; } } };
  for (const Off &k : offs) for (int how : { 0, 1, 2 }) {      // by 0 on a good start; within a start that fails; by the shutdown
    auto tries = [&](const char *when, uint32_t n) { ok(W->offTries == n, "%s: %s: %u tries, expected %u", k.name, when, W->offTries, n); W->offTries = 0; };
    ready(); if (how != 1) { started(k.name); k.make(W->chip.fault); } else { k.make(W->chip.fault); W->chip.fault.neverReady = true; }
    if (how == 2) { const uint64_t t = W->chip.now(); D->systemWillShutdown(0); tries("shutdown", 1); ok(W->chip.now() - t < 1300000, "%s: the shutdown took %llu us", k.name, W->chip.now() - t); ok(W->said("shutdown: the radio is NOT OFF") == 1 && W->chip.suppliesOn(), "%s: shutdown: log", k.name); rules(k.name); continue; }
    if (how == 0) is(k.name, run(0), EIO, bad, "command 0: NOT OFF; ", Fault::OffFailed); else is(k.name, run(3), EIO, -int(Fault::NotReady), "command 3: NOT OFF: write 0", Fault::NotReady);
    tries("first", how == 0 ? 1 : 2); rules(k.name); ok(W->chip.suppliesOn(), "%s: supplies cut", k.name); const uint64_t mem = W->memoryUses; Answer a = run(1); ok(a.error == EIO && has(a.text, "NOT AS EXPECTED") && has(a.text, "domain ") && !has(a.text, "switched on by command 3"), "%s: 1: %s", k.name, a.text.c_str());
    if (how == 1) { refused(k.name, 3, EPERM, kNo2); D->chipGood = true; } tries("looks", 0); is(k.name, run(3), EIO, bad, "command 3: NOT OFF: write 0", Fault::OffFailed); tries("3", 1); is(k.name, run(0), EIO, bad, "command 0: NOT OFF; ", Fault::OffFailed); tries("0", 1);
    ok(run(11).error == EIO, "%s: 11", k.name); refused(k.name, 3, EPERM, kNo2); is(k.name, run(2), EPERM, -100, "refused: command 11"); tries("11", 0); ok(W->memoryUses == mem && W->chip.suppliesOn(), "%s: memory touched or supplies cut", k.name);
    W->chip.fault = Faults(); a = run(0); ok(!a.error && a.last == 1 && has(a.text, "command 0: off"), "%s: 0 afterwards: %s", k.name, a.text.c_str()); tries("0 afterwards", 1); allOff(k.name); D->memoryGood = true; look2(k.name); started(k.name); stopped(k.name);
  }
  // the reset does not hold: off, but said
  ready(); started("reset stuck"); W->chip.fault.resetStuck = true; is("reset stuck", run(0), EIO, bad, "command 0: NOT OFF; ", Fault::OffFailed); ok(W->chip.domainOff() && W->chip.suppliesOff(), "reset stuck: domain or supplies on"); is("reset stuck: 1", run(1), EIO, -100, "reset NOT HELD"); W->chip.fault = Faults(); stopped("reset holds again"); started("reset holds again");
  // the switching off of a supply gets lost: the shell tries four times, a start that fails once more itself
  for (uint16_t adr : { uint16_t(0x1d1c), uint16_t(0x1c58) }) for (bool inStart : { false, true }) for (uint32_t lost = 1; lost <= 6; lost++) {
    if (kSlow && lost != 4) continue;
    ready(); if (inStart) W->chip.fault.neverReady = true; else started("supply"); W->failWritesTo = adr; W->failWrites = lost; const bool comes = lost < (inStart ? 5u : 4u); const Answer a = run(inStart ? 3 : 0); char who[70]; snprintf(who, sizeof who, "%#x: off lost %u times%s", adr, lost, inStart ? " in a start" : "");
    if (inStart) is(who, a, EIO, -int(Fault::NotReady), comes ? "command 3: NOT GOOD; everything is off again" : "command 3: NOT OFF: write 0", Fault::NotReady);
    else ok(comes ? !a.error && a.last == 1 && has(a.text, "command 0: off") : a.error == EIO && a.last == -1 && has(a.text, kSupplyLeft), "%s: %d %d %s", who, a.error, a.last, a.text.c_str());
    rules(who); ok(D->conn.supplied() == !comes && W->chip.suppliesOff() == comes, "%s: supplied %d", who, D->conn.supplied()); if (!comes) { const Answer b = run(0); ok(!b.error && b.last == 1, "%s: the next 0: %s", who, b.text.c_str()); } allOff(who);
  }
  end("a running radio, a failed start and a shutdown whose way off fails; supplies");
}

static void startShutdowns()
{
  begin("SHUTDOWN3");
  ready(); D->systemWillShutdown(0); ok(!W->touched() && !W->mapCalls, "before 3: touched"); nothingAfter("before 3"); rules("before 3");
  ready(); started("after 3"); D->systemWillShutdown(0); ok(W->said("shutdown: the radio is off") == 1, "after 3: log"); allOff("after 3"); nothingAfter("after 3"); rules("after 3"); D->systemWillShutdown(0); allOff("twice"); rules("twice");
  ready(); D->conn.stop(); is("stop, then 3", run(3), EIO, -int(Fault::Stopped), "command 3: NOT GOOD; everything is off again", Fault::Stopped); ok(!W->chip.writes && !W->memoryUses, "stop, then 3: written"); rules("stop, then 3");
  // at each step of the disk: the shutdown does not wait for it
  for (uint32_t n = 1; n <= 12; n++) {
    ready(); uint32_t step = 0; gDisk = [&](const char *s) { locksFree(s); if (++step == n) D->systemWillShutdown(0); };
    is("while the files are read", run(3), EBUSY, -100, "refused: the system goes down"); ok(step == 12, "%u steps of the disk", step); ok(!W->touched() && !W->mapCalls, "while the files are read: touched"); disk(); allOff("while the files are read"); nothingAfter("while the files are read"); rules("while the files are read");
  }
  // at the waits of a start: around each new line of the log, and some of the others
  ready(); std::set<uint32_t> at; size_t lines = 0; W->onWait = [&] { if (W->log.size() != lines) { lines = W->log.size(); at.insert(W->waited); if (!kSlow) at.insert(W->waited + 1); } }; run(3); const uint32_t waits = W->waited; W->onWait = nullptr;
  const uint32_t others = kSlow ? 10 : 80;
  for (uint32_t i = 0; i <= others; i++) at.insert(1 + uint32_t(uint64_t(waits - 1) * i / others));
  at.erase(at.upper_bound(waits), at.end()); ok(waits > 100 && at.size() > (kSlow ? 15u : 30u), "%u waits, %zu tried", waits, at.size());
  std::set<std::string> places;
  for (uint32_t n : at) {
    ready(); uint64_t mem = 0; W->onWait = [&] { if (W->waited == n) { mem = W->memoryUses; shutdownNow(); } }; const int e = write("3"); shutter.join(); W->onWait = nullptr; const std::string t = text();
    ok(e == EIO && number() == -int(Fault::Stopped) && has(t, "command 3: NOT GOOD; everything is off again; fault: stopped from outside at "), "wait %u: errno %d, %d %s", n, e, number(), t.c_str()); const size_t p = t.find(" at "); if (p != t.npos) places.insert(t.substr(p + 4, t.find('\n') - p - 4));
    ok(W->memoryUses == mem, "wait %u: the copy went on after the stop", n); allOff("in a start"); ok(W->said("shutdown: the radio is off") == 1, "wait %u: log", n); nothingAfter("in a start"); rules("in a start");
  }
  // within the memory: the clearing ends after the 64 KB at work; the files are written to their end, but not read back
  uint64_t files = 11; for (int i = 0; i < 3; i++) files += (kFile[i].size - 48 + 3) / 4 + 4;
  for (int how = 0; how < 4; how++) {
    const uint64_t all = kConnBytes / 4, at[] = { 1, 40 * 0x4000 + 77, all, all + files }, end[] = { 0x4000, 41 * 0x4000, all + files, all + files };
    ready(); W->chip.memoryCallAt = at[how]; W->onWait = [] { if (W->chip.memoryUses != W->chip.memoryCallAt) return; W->chip.memoryCallAt = 0; shutdownNow(); }; const int e = write("3"); shutter.join(); W->onWait = nullptr; ok(e == EIO && number() == -int(Fault::Stopped) && W->memoryUses == end[how], "in the copy, word %llu: %d %d, %u words, expected %llu", at[how], e, number(), W->memoryUses, end[how]); allOff("in the copy"); nothingAfter("in the copy"); rules("in the copy"); }
  // at each wait of a 0 on a running radio: 0 ends as always
  ready(); started("0"); const uint32_t from = W->waited; run(0); const uint32_t offWaits = W->waited - from; ok(offWaits > 1, "%u waits of a 0", offWaits);
  for (uint32_t n = 1; n <= offWaits; n++) { if (kSlow && n % 3 != 1) continue; ready(); started("0"); const uint32_t base = W->waited; W->onWait = [&] { if (W->waited == base + n) shutdownNow(); }; const int z = write("0"); shutter.join(); W->onWait = nullptr; ok(!z && number() == 1 && has(text(), "command 0: off"), "in a 0, wait %u: %d %s", n, z, text().c_str()); allOff("in a 0"); nothingAfter("in a 0"); rules("in a 0"); }
  printf("          (a start has %u waits, %zu of them tried, %zu different steps; a 0 has %u)\n", waits, at.size(), places.size(), offWaits); ok(places.size() >= (kSlow ? 8u : 11u), "only %zu steps", places.size());
  end("before, in and after a start, while the files are read, in the copy, in a 0");
}

// ==== what allows what ====
static void permissions()
{
  begin("ALLOWED");
  auto now = [](const char *who, bool memory, bool chip) { ok(D->memoryGood == memory && D->chipGood == chip, "%s: memory %d (expected %d), chip %d (%d)", who, D->memoryGood, memory, D->chipGood, chip); };
  auto bad = [](const char *who, int what, std::function<void(Faults &)> make, Fault f) { make(W->chip.fault); const Answer a = run(what); ok(a.error == EIO && a.last == -int(f), "%s: %d %d %s", who, a.error, a.last, a.text.c_str()); W->chip.fault = Faults(); };
  fresh(); disk(); W->want = image().data(); now("at the start", false, false); run(1); run(0); now("1 and 0 allow nothing", false, false); run(2); run(3); now("refused", false, false);
  run(11); now("11", true, false); run(2); now("2", true, true); run(1); run(0); now("1 and 0 take nothing", true, true); gFiles.clear(); refused("no files", 3, ENOENT, kNoFiles); now("a refused 3 takes nothing", true, true); disk();
  W->chip.fault.pmicFailAt = W->chip.pmicCalls + 1; is("not reachable", run(2), ENXIO, -100, "refused"); now("a refused 2 takes nothing", true, true); W->chip.fault = Faults();
  started("3"); now("3", true, true); refused("11 while it runs", 11, EBUSY, kRuns); refused("2 while it runs", 2, EBUSY, kRuns); now("refused while it runs", true, true); stopped("0"); now("0", true, true);
  // each at work: what it is about to show does not count meanwhile
  W->onWait = [&] { now("while 11 is at work", false, false); }; run(11); now("a new 11", true, false); W->onWait = [&] { now("while 2 is at work", true, false); }; run(2); now("a new 2", true, true); W->onWait = nullptr;
  bad("a bad 2", 2, [](Faults &f) { f.chip = 1; }, Fault::ChipId); now("a bad 2", true, false); refused("3 after a bad 2", 3, EPERM, kNo2); run(2);
  bad("a bad 3", 3, [](Faults &f) { f.neverReady = true; }, Fault::NotReady); now("a bad 3", true, false); refused("3 after a bad 3", 3, EPERM, kNo2); run(2); started("3 after a new 2"); stopped("0");
  bad("a 3 without its processor", 3, [](Faults &f) { f.deaf = true; }, Fault::SerialReceive); now("a 3 without its processor", true, false); run(2);
  bad("a bad 11", 11, [](Faults &f) { f.memoryAt = kConn; f.memoryOr = 1; }, Fault::Memory); now("a bad 11", false, false); is("2 after a bad 11", run(2), EPERM, -100, "refused: command 11"); refused("3 after a bad 11", 3, EPERM, kNo2);
  run(11); run(2); W->chip.fault.volt18 = 0; is("an 11 that only looks", run(11), EIO, -100, "NOT AS EXPECTED"); now("an 11 that only looks", false, false); W->chip.fault = Faults(); allOff("permissions"); rules("permissions");
  end("what 11, 2 and 3 allow and take back, good, bad, refused and while at work");
}

// ==== the PMIC is dead while it runs ====
static void dead(int how, bool on) { if (how) B->gaugeOk = !on; else W->chip.fault.pmicDead = on; }      // the wrapper times out; or T30Battery says that it is not ready
// What a 0 can do then: all but the supplies.
static void domainOnly(const char *who, int what)
{
  const std::string t = text(); auto &c = W->chip; ok(number() == -int(Fault::Pmic) && has(t, what ? "NOT OFF: write 0; fault: " : kSupplyLeft) && (what || has(t, "fault: PMIC access at off")), "%s: %d %s", who, number(), t.c_str()); ok(c.domainOff() && c.held() && c.protectedAll() && c.clocksOff() && !c.running() && !D->conn.on(), "%s: domain, reset, protection or clocks", who);
  ok(c.suppliesOn() && D->conn.supplied(), "%s: supplies %d, supplied() %d", who, c.suppliesOn(), D->conn.supplied()); ok(W->said("the domain is off, but a supply is still ON (VCN33 1, VCN18 1): off has to be called again") >= 1, "%s: not in the log", who); rules(who);
}
static void deadPmic()
{
  begin("NO PMIC");
  for (uint32_t fill : { 0u, ~0u }) for (int how = 0; how < 2; how++) {
    if (kSlow && fill) continue;
    ready(fill); started("PMIC dead"); dead(how, true); is("1, PMIC dead", run(1), ENXIO, -100, "refused: not the tablet, or not ready"); rules("1, PMIC dead", true);
    for (int i = 0; i < 2; i++) { const uint64_t t = W->chip.now(); const uint32_t uses = W->chip.connUses; ok(run(0).error == EIO, "0, PMIC dead: errno"); domainOnly("0, PMIC dead", 0); ok(W->chip.now() - t < 2000000, "0, PMIC dead: %llu us", W->chip.now() - t); ok(!i || uses == W->chip.connUses, "the second 0 touched 0x18xxxxxx"); }
    for (int what : { 1, 11, 2, 3 }) is("PMIC dead, off", run(what), ENXIO, -100, "refused: not the tablet, or not ready"); ok(W->chip.suppliesOn(), "supplies");
    dead(how, false); const Answer a = run(1); is("PMIC back: 1", a, 0, 1, "command 1: good; "); ok(has(a.text, "domain off, reset held") && has(a.text, "\nVCN18 0x1 state "), "PMIC back: 1: %s", a.text.c_str()); stopped("PMIC back"); started("PMIC back: 3"); stopped("PMIC back: 0");
    // a shutdown with a dead PMIC, and before any command nothing is touched for a 0
    ready(fill); started("PMIC dead, shutdown"); dead(how, true); { const uint64_t t = W->chip.now(); D->systemWillShutdown(0); ok(W->said("shutdown: the radio is NOT OFF") == 1 && W->chip.domainOff() && W->chip.held() && W->chip.suppliesOn() && W->chip.now() - t < 2000000, "PMIC dead, shutdown: %llu us", W->chip.now() - t); } rules("PMIC dead, shutdown");
    ready(fill); dead(how, true); is("PMIC dead, 0 as the first command", run(0), ENXIO, -100, "refused: not the tablet, or not ready"); ok(!D->used && !W->chip.reads && !W->chip.writes, "a first 0 without the PMIC touched registers");
  }
  end("a 0 on a running radio: domain, reset and clocks go off, the supplies stay and are told; it comes back");
}

// ==== the firmware crashes, the domain drops: value, text and log ====
static void lastWords()
{
  begin("CRASHED"); const int bad = -int(Fault::Crashed); static const char words[] = "<ASSERT> 100%s%n%d in soc2.c";
  auto speak = [&] { W->chip.speakFrame(5, reinterpret_cast<const uint8_t *>(words), sizeof words - 1); }; auto told = [&](uint32_t n, const char *who) { ok(W->said("T30Conn: connsys: the firmware says: <ASSERT> 100%s%n%d in soc2.c") == n, "%s: its words are not in the log as they came", who); };
  for (uint32_t fill : { 0u, ~0u }) {
    if (kSlow && fill) continue;
    // in the calibration, and in a command that is not needed
    for (uint32_t at : { 3u, 5u }) { ready(fill); bool done = false; W->onWait = [&] { if (!done && W->wire.size() == at) { done = true; W->chip.hush(); speak(); } }; const Answer a = run(3); W->onWait = nullptr; is("crash in a start", a, EIO, bad, "command 3: NOT GOOD; everything is off again; ", Fault::Crashed); ok(has(a.text, at == 3 ? " at radio calibration" : " at sharing 1f") && !has(a.text, "commands without"), "crash in a start: %s", a.text.c_str()); told(1, "crash in a start"); allOff("crash in a start"); rules("crash in a start"); W->chip.fault = Faults(); look2("crash in a start"); started("after a crash"); is("after a crash", run(1), 0, 1, "good, the firmware answers"); stopped("after a crash"); }
    // while it runs: by its words. It stays on until a 0; the time goes on
    auto goesOn = [&](const char *who) { rules(who, true); ok(D->tooLong->waits && D->tooLong->entered == 1, "%s: the time", who); for (int what : { 11, 2, 3 }) refused(who, what, EBUSY, kRuns); stopped(who); W->chip.fault = Faults(); started("3 after it"); is("1 after it", run(1), 0, 1, "good, the firmware answers"); stopped("3 after it"); };
    ready(fill); started("crash while it runs"); speak(); W->chip.delay(1000);
    for (int i = 0; i < 2; i++) { const Answer a = run(1); is("crash while it runs", a, EIO, bad, kNotWell, Fault::Crashed); ok(has(a.text, kOnBy3) && W->said("firmware: DOES NOT ANSWER, ") == uint32_t(i + 1) && W->chip.commands == 7, "crash while it runs: %s", a.text.c_str()); } told(1, "crash while it runs"); goesOn("crash while it runs");
    // what it leaves in memory is only told: the answer decides
    ready(fill); started("crash words"); conn5()[0x88000 / 4] = 5; conn5()[0x8801c / 4] = 0xf0090000; conn5()[0x88024 / 4] = 7; memcpy(&conn5()[0x90000 / 4], "%s%n%x..", 8);
    for (uint32_t i = 1; i <= 3; i++) { W->chip.fault.deaf = i == 2; const Answer a = run(1); if (i == 2) is("crash words, no answer", a, EIO, -int(Fault::SerialReceive), kNotWell, Fault::SerialReceive); else is("crash words, it answers", a, 0, 1, "command 1: good, the firmware answers; "); ok(W->said("T30Conn: connsys: crash words 0x5 0, trace 0xf0090000 + 0x7, packets 0") == i && W->said("T30Conn: connsys: trace: %s%n%x.") == i && W->chip.commands == 7 + i, "crash words, look %u: not in the log, or %u commands", i, W->chip.commands); }
    goesOn("crash words");
    // the domain drops: one status word or both, waiting for the processor and while it runs
    for (uint8_t lost : { uint8_t(1), uint8_t(2), uint8_t(3) }) {
      ready(fill); uint32_t uses = 0, polls = 0; W->chip.fault.neverReady = true; W->onWait = [&] { if (W->chip.running() && ++polls == 3) { W->chip.dies(lost); uses = W->chip.connUses; } }; const Answer a = run(3); W->onWait = nullptr; is("domain drops in a start", a, EIO, -int(Fault::DomainOn), "command 3: NOT GOOD; everything is off again; ", Fault::DomainOn); ok(has(a.text, " at processor start") && uses == W->chip.connUses && W->said("the domain has gone off by itself") == 2, "domain drops in a start: %u accesses, %s", W->chip.connUses - uses, a.text.c_str()); allOff("domain drops in a start"); rules("domain drops in a start"); W->chip.fault = Faults(); look2("domain drops in a start"); started("3 after it"); 
      W->chip.dies(lost); uses = W->chip.connUses; for (int i = 0; i < 2; i++) { const Answer b = run(1); is("domain drops while it runs", b, EIO, lost == 3 ? -100 : -int(Fault::DomainOn), "command 1: ", lost == 3 ? Fault::None : Fault::DomainOn); ok(!has(b.text, "good"), "domain drops while it runs: %s", b.text.c_str()); } is("domain drops while it runs: 0", run(0), 0, 1, "command 0: off"); ok(uses == W->chip.connUses, "domain drops while it runs: %u accesses to 0x18xxxxxx", W->chip.connUses - uses); allOff("domain drops while it runs"); rules("domain drops while it runs"); }
  }
  end("last words in a start and while it runs, crash words, the domain drops; its text goes into the log as it is");
}

// ==== accesses outside the lists ==== each command answers for its own
static void strangers()
{
  begin("STRANGE");
  const std::string told = " accesses outside the lists were refused"; auto once = [](uint32_t &left) { return [&left] { if (left && !--left) D->bus.read(0x18000000); }; };
  for (int what : { 2, 3, 11, 1, 0 }) for (uint32_t at : { 1u, 5u }) {
    if (kSlow && at == 5) continue;
    ready(); if (what <= 1) { started("strange"); if (at == 5 && what == 1) continue; } const uint32_t entered = D->tooLong->entered; uint32_t left = at; W->onWait = once(left); const Answer a = run(what); W->onWait = nullptr; char who[40]; snprintf(who, sizeof who, "strange access in a %d", what);
    ok(a.error == EIO && a.last == -100 && D->bus.strange == 1 && has(a.text, ("\n1" + told).c_str()), "%s: %d %d, %u, %s", who, a.error, a.last, D->bus.strange, a.text.c_str()); ok(D->conn.on() == (what == 1) && D->tooLong->entered == entered, "%s: on %d, or the late call was set", who, D->conn.on());
    // it counts before the outcome is told and before anything is allowed
    if (what >= 2) { ok(has(a.text, what == 11 ? "command 11: MEMORY NOT GOOD; fault: none" : what == 2 ? "command 2: NOT GOOD; everything is off again; fault: none" : "command 3: NOT GOOD; everything is off again; fault: none"), "%s: %s", who, a.text.c_str()); ok(D->memoryGood == (what != 11) && !D->chipGood, "%s: memory %d, chip %d", who, D->memoryGood, D->chipGood); allOff(who);
      refused(who, 3, EPERM, kNo2); if (what == 11) is(who, run(2), EPERM, -100, "refused: command 11 has not passed since the start"); }
    else { ok(has(a.text, what ? "command 1: THE FIRMWARE IS NOT WELL, it is still on: write 0; fault: none" : "command 0: NOT OFF; fault: none"), "%s: %s", who, a.text.c_str()); if (!what) allOff(who); }
    const Answer b = run(1); is(who, b, 0, 1, "command 1: good"); ok(!has(b.text, "outside the lists") && D->bus.strange == 1, "%s: the next command tells of it: %s", who, b.text.c_str()); is(who, run(0), 0, 1, "command 0: off"); allOff(who); ok(!W->chip.broken, "%s: %s", who, W->chip.firstBroken);
    if (what >= 2) { if (what == 11) is(who, run(11), 0, 1, "good"); is(who, run(2), 0, 1, "command 2: good"); ok(!run(3).error && D->conn.on() && !run(0).error, "%s: no 3 after a new %s", who, what == 11 ? "11 and 2" : "2"); }
  }
  end("one access outside the lists in each command: that one fails and allows nothing, the next does not know of it");
}

// ==== the processor goes off by itself ====
static void timer()
{
  begin("TIMER");
  constexpr uint64_t kSecond = 1000000000ull; const char *const line = kTimeOn, *const supply = kTimeSupply;      // the two lines it can say
  auto pass = [](double seconds) { W->chip.delay(uint32_t(seconds * 1e6)); }; auto ring = [] { return ringThreadCall(D->tooLong); }; auto left = [&] { return D->tooLong->waits ? double(int64_t(D->tooLong->due - mach_absolute_time())) / kSecond : -1.0; };
  auto elsewhere = [] { __atomic_store_n(&D->offAt, mach_absolute_time(), __ATOMIC_RELEASE); std::thread t([] { D->tooLong->waits = false; D->tooLong->what(D->tooLong->with, nullptr); }); t.join(); };      // the call comes on its own thread, now: its time is over
  // it fires
  for (uint32_t fill : { 0u, ~0u }) { if (kSlow && fill) continue; ready(fill); started("fires"); ok(D->tooLong->entered == 1 && left() > 299.9 && left() <= 300, "after a 3: entered %u times, in %.3f s", D->tooLong->entered, left()); pass(299); ok(!ring() && D->conn.on(), "after 299 s"); is("1 after 299 s", run(1), 0, 1, "good"); ok(D->tooLong->entered == 1, "1 moved the time"); pass(1);
    ok(ring() && !D->conn.on(), "after 300 s"); ok(number() == 1 && has(text(), "command 0: off; fault: none") && W->said(line) == 1, "fired: %d %s", number(), text().c_str()); ok(D->tooLong->entered == 1 && left() < 0, "fired: entered again"); allOff("fired"); rules("fired"); started("3 after it"); ok(D->tooLong->entered == 2 && left() > 299.9, "the second 3"); stopped("3 after it"); }
  // nobody else sets it
  ready(); for (int what : { 1, 11, 2, 0, 4 }) run(what); W->chip.fault.neverReady = true; run(3); W->chip.fault = Faults(); run(3); ok(!D->tooLong->entered, "set without a good 3");
  // it finds it off
  ready(); started("finds it off"); stopped("finds it off"); is("a look", run(1), 0, 1, "good"); { const std::string t = text(); const uint64_t touched = W->touched(); const size_t lines = W->log.size(); pass(301); const size_t n = W->log.size(); ok(ring() && left() < 0 && t == text() && touched == W->touched() && n == W->log.size() && n == lines && number() == 1, "finds it off: did something"); } rules("finds it off");
  // a second start moves it
  ready(); started("moved"); pass(100); stopped("moved"); pass(100); started("moved: 3"); ok(D->tooLong->entered == 2 && left() > 299.9 && left() <= 300, "moved: %.3f s", left()); pass(150); ok(!ring() && D->conn.on(), "moved: the first time still counts"); pass(149); ok(!ring(), "moved: 299 s"); pass(1); ok(ring() && !D->conn.on() && W->said(line) == 1, "moved: does not fire"); allOff("moved"); rules("moved");
  // it meets a command at work (a look, twice): it does not wait, comes again 5 s later, and then switches it off
  ready(); started("meets a 1"); pass(300); for (int i = 0; i < 2; i++) { bool met = false; W->onWait = [&] { if (met) return; met = true; elsewhere(); }; is("met", run(1), 0, 1, "command 1: good"); W->onWait = nullptr; ok(met && D->conn.on() && D->tooLong->entered == 2u + uint32_t(i) && left() > 4.9 && left() <= 5, "meets a 1: on %d, entered %u, %.3f s", D->conn.on(), D->tooLong->entered, left()); rules("meets a 1", true); pass(4.9); ok(!ring(), "meets a 1: too early"); pass(0.1); }
  ok(ring() && !D->conn.on() && left() < 0, "meets a 1: not off 5 s later"); allOff("meets a 1"); rules("meets a 1");
  // it meets a 0 or a 3 at work: nothing to do for it. (It can not fire in a 3 on a processor that runs: that 3 is refused.)
  ready(); started("meets a 0"); { uint32_t n = 0; W->onWait = [&] { if (D->conn.on()) return; n++; elsewhere(); }; is("meets a 0", run(0), 0, 1, "command 0: off"); W->onWait = nullptr; ok(n > 3 && D->tooLong->entered == 1 + n && left() > 59 && left() <= 60 && !W->said(line) && W->said(supply) == n, "meets a 0: %u times, entered %u, %.3f s", n, D->tooLong->entered, left());
    const uint64_t touched = W->touched(); const size_t lines = W->log.size(); pass(60); const uint64_t now = W->touched(); ok(ring() && left() < 0 && now == touched && W->touched() == touched && W->log.size() == lines, "meets a 0: the call after it did something"); } allOff("meets a 0"); rules("meets a 0");
  { uint32_t n = 0; const uint32_t entered = D->tooLong->entered; W->onWait = [&] { if (n++ < 40) elsewhere(); }; started("meets a 3"); W->onWait = nullptr; ok(n > 40 && D->tooLong->entered == entered + 1 && !D->supplyTries && left() > 299.9 && !W->said(line), "meets a 3: entered %u, %.3f s", D->tooLong->entered, left()); stopped("meets a 3"); }
  // the system goes down: before it, while a look is at work and the shutdown waits for that, and while the shutdown switches off
  ready(); started("after a shutdown"); D->systemWillShutdown(0); { const uint64_t touched = W->touched(); pass(300); const uint64_t now = W->touched(); ok(ring() && now == W->touched() && now == touched && left() < 0 && !W->said(line), "after a shutdown: did something"); } nothingAfter("after a shutdown"); rules("after a shutdown");
  ready(); started("shutdown waits"); pass(300); { bool met = false; W->onWait = [&] { if (met) return; met = true; shutdownNow(); elsewhere(); }; write("1"); shutter.join(); W->onWait = nullptr; ok(met && D->tooLong->entered == 2 && left() > 4 && !D->conn.on(), "shutdown waits: entered %u, %.3f s", D->tooLong->entered, left()); allOff("shutdown waits"); const uint64_t touched = W->touched(); pass(5); ok(ring() && left() < 0 && touched == W->touched(), "shutdown waits: it does not end"); } nothingAfter("shutdown waits"); rules("shutdown waits");
  ready(); started("in a shutdown"); { uint32_t n = 0; W->onWait = [&] { n++; elsewhere(); }; D->systemWillShutdown(0); W->onWait = nullptr; ok(n > 3 && D->tooLong->entered == 1 + n && W->said("shutdown: the radio is off") == 1 && !W->said(line) && W->said(supply) == n, "in a shutdown: %u times, entered %u", n, D->tooLong->entered); const uint64_t touched = W->touched(); const size_t lines = W->log.size(); pass(60); ok(ring() && left() < 0 && touched == W->touched() && lines == W->log.size(), "in a shutdown: the call after it did something"); } allOff("in a shutdown"); nothingAfter("in a shutdown"); rules("in a shutdown");
  // it can not go off: said, and one try
  ready(); started("stuck"); W->chip.fault.protectSilent = 0x42000; pass(300); W->offTries = 0; ok(ring() && W->offTries == 1 && number() == -int(Fault::OffFailed) && has(text(), "command 0: NOT OFF; ") && left() < 0 && !D->left && D->tooLong->entered == 1, "stuck: %u tries, %d %s", W->offTries, number(), text().c_str()); W->chip.fault = Faults(); stopped("stuck");
  // one PMIC access gets lost just then, each of the first in turn: it goes off all the same, and nothing is left to do
  { uint32_t calls = 0; ready(); started("PMIC"); { const uint32_t c = W->chip.pmicCalls; run(0); calls = W->chip.pmicCalls - c; } ok(calls >= 4, "a 0 has %u PMIC accesses", calls);
    for (uint32_t n = 1; n <= calls; n++) for (bool lands : { false, true }) { if (kSlow && n > 1) continue; ready(); started("PMIC silent once"); pass(300); W->chip.fault.pmicFailAt = W->chip.pmicCalls + n; W->chip.fault.pmicFailedWriteLands = lands; ok(ring() && !D->conn.on() && left() < 0 && number() == 1 && has(text(), "command 0: off; fault: PMIC access at off"), "PMIC access %u lost at the end of the time: %.3f s, %d %s", n, left(), number(), text().c_str()); allOff("PMIC silent once"); rules("PMIC silent once"); stopped("PMIC silent once"); } }
  // the PMIC is dead from then on: the processor and its domain go off, the supplies can not, and that is told. It tries them again each 60 s
  auto deadAtTheEnd = [&](const char *who, int how) { ready(); started(who); pass(300); dead(how, true); ok(ring() && W->said(line) == 1 && !W->said(supply), "%s: does not fire", who); domainOnly(who, 0); ok(D->tooLong->entered == 2 && left() > 59.9 && left() <= 60 && D->supplyTries == 1 && D->left, "%s: entered %u, %.3f s, %u tries", who, D->tooLong->entered, left(), D->supplyTries); };
  // n more tries that bring nothing: each asks for the supplies only
  auto tryMore = [&](const char *who, uint32_t n) { for (uint32_t i = 0; i < n; i++) { const uint32_t uses = W->chip.connUses, said = W->said(supply), entered = D->tooLong->entered, tries = D->supplyTries; pass(59.5); ok(!ring(), "%s: too early", who); pass(0.5); const uint64_t t = W->chip.now(); ok(ring(), "%s: try %u does not come", who, i); ok(uses == W->chip.connUses && W->said(supply) == said + 1 && W->said(line) == 1 && W->chip.now() - t < 2000000, "%s: try %u: 0x18xxxxxx, the log, or %llu us", who, i, W->chip.now() - t); domainOnly(who, 0);
    ok(tries < 30 ? D->tooLong->entered == entered + 1 && left() > 59.9 && left() <= 60 && D->supplyTries == tries + 1 : D->tooLong->entered == entered && left() < 0, "%s: after try %u: entered %u, %.3f s, %u tries", who, i, D->tooLong->entered, left(), D->supplyTries); } };
  auto quiet = [&](const char *who) { const uint64_t touched = W->touched(); const size_t lines = W->log.size(); const uint32_t entered = D->tooLong->entered; ok(left() < 0, "%s: it still waits", who); pass(4000); ok(!ring() && touched == W->touched() && lines == W->log.size() && entered == D->tooLong->entered, "%s: not quiet", who); };
  auto tryThatWorks = [&](const char *who) { const uint32_t uses = W->chip.connUses, entered = D->tooLong->entered; pass(60); ok(ring() && number() == 1 && has(text(), "command 0: off; fault: none") && uses == W->chip.connUses && entered == D->tooLong->entered && !D->left, "%s: the PMIC is back: %d %s", who, number(), text().c_str()); allOff(who); rules(who); quiet(who); };
  for (int how = 0; how < 2; how++) {
    for (uint32_t tries : { 0u, 1u, 5u, 29u }) { if (kSlow && tries != 1) continue; deadAtTheEnd("PMIC back after some tries", how); tryMore("PMIC back after some tries", tries); dead(how, false); tryThatWorks("PMIC back after some tries"); }
    // it never comes back: 30 tries, then quiet. A 0 by hand, or a new start, works; the new start has 30 tries again
    deadAtTheEnd("PMIC never back", how); tryMore("PMIC never back", 30); ok(D->tooLong->entered == 31 && W->said(supply) == 30, "PMIC never back: entered %u, %u tries told", D->tooLong->entered, W->said(supply)); quiet("PMIC never back"); ok(D->left && W->chip.suppliesOn(), "PMIC never back: the supplies"); dead(how, false);
    if (how) stopped("PMIC never back: 0"); started("PMIC never back: 3"); ok(!D->supplyTries && D->tooLong->entered == 32 && left() > 299.9, "a new start: %u tries, %.3f s", D->supplyTries, left());
    if (!kSlow) { W->log.clear(); pass(300); dead(how, true); ok(ring() && D->supplyTries == 1, "a new start: does not fire"); tryMore("a new start", 30); quiet("a new start"); dead(how, false); } stopped("a new start");
    // a 0 by hand between the tries: nothing is left to do
    deadAtTheEnd("a 0 between", how); tryMore("a 0 between", 2); dead(how, false); stopped("a 0 between"); { const uint64_t touched = W->touched(); const size_t lines = W->log.size(); pass(60); ok(ring() && left() < 0 && touched == W->touched() && lines == W->log.size(), "a 0 between: did something"); } quiet("a 0 between");
    // it comes while a 3 is at work on the supply that was left: that 3 goes on, and its 5 minutes count
    deadAtTheEnd("meets a 3, supply left", how); dead(how, false); { uint32_t n = 0; W->onWait = [&] { if (++n == 10) elsewhere(); }; started("meets a 3, supply left"); W->onWait = nullptr; ok(n > 10 && W->said(supply) == 1 && D->tooLong->entered == 4 && !D->supplyTries && left() > 299.9 && left() <= 300, "meets a 3, supply left: entered %u, %u tries, %.3f s", D->tooLong->entered, D->supplyTries, left()); } stopped("meets a 3, supply left");
    // the system goes down between two tries. The PMIC is back: off. It is not: said, and the tries that are left touch nothing
    deadAtTheEnd("shutdown between, PMIC back", how); tryMore("shutdown between, PMIC back", 2); dead(how, false); D->systemWillShutdown(0); ok(W->said("shutdown: the radio is off") == 1 && !D->left, "shutdown between, PMIC back: log"); allOff("shutdown between, PMIC back"); { const uint64_t touched = W->touched(); const size_t lines = W->log.size(); pass(60); ok(ring() && left() < 0 && touched == W->touched() && lines == W->log.size(), "shutdown between, PMIC back: did something"); } nothingAfter("shutdown between, PMIC back"); rules("shutdown between, PMIC back");
    deadAtTheEnd("shutdown between, PMIC dead", how); tryMore("shutdown between, PMIC dead", 2); D->systemWillShutdown(0); ok(W->said("shutdown: the radio is NOT OFF") == 1 && W->chip.suppliesOn() && W->chip.domainOff() && D->left, "shutdown between, PMIC dead: log"); { const uint64_t touched = W->touched(); uint32_t n = 0; while (n < 100 && left() >= 0) { pass(60); ok(ring(), "shutdown between, PMIC dead: does not come"); n++; } ok(n == 28 && touched == W->touched() && has(text(), "refused: the system goes down"), "shutdown between, PMIC dead: %u more calls, or touched", n); } nothingAfter("shutdown between, PMIC dead"); rules("shutdown between, PMIC dead"); quiet("shutdown between, PMIC dead");
    // it goes down while a try is at work: the shutdown waits for that try and then makes its own
    for (bool back : { false, true }) { const char *who = back ? "shutdown in a try, PMIC back" : "shutdown in a try, PMIC dead"; deadAtTheEnd(who, how); pass(60); bool met = false; W->onWait = [&] { if (met) return; met = true; if (back) dead(how, false); gStill = W->chip.now() * 1000; shutdownNow(); }; ok(ring(), "%s: does not come", who); shutter.join(); gStill = 0; W->onWait = nullptr; ok(met && W->said(back ? "shutdown: the radio is off" : "shutdown: the radio is NOT OFF") == 1 && D->left == !back, "%s: log", who); if (back) allOff(who); else ok(W->chip.domainOff() && W->chip.suppliesOn(), "%s: domain or supplies", who); const uint64_t touched = W->touched(); pass(60); ring(); ok(touched == W->touched() && (!back || left() < 0), "%s: the next call touched something", who); nothingAfter(who); rules(who); }
  }
  // a supply that is left by a failed 3, or by a 2: no good start, so no call was ever set
  for (int what : { 3, 2 }) { ready(); if (what == 3) W->chip.fault.neverReady = true; W->failWritesTo = 0x1c58; W->failWrites = 6; const Answer a = run(what); ok(a.error == EIO && has(a.text, "NOT OFF: write 0; ") && D->conn.supplied() && D->left, "a supply left by a %d: %s", what, a.text.c_str()); if (!D->tooLong->entered) printf("          (OPEN: a supply that a failed %d leaves on: nothing tries it again before the next 0 or the shutdown)\n", what); W->failWrites = 0; W->chip.fault = Faults(); stopped("a supply left without a start"); }
  end("fires, finds it off, moved, meets commands and a shutdown, stuck, PMIC silent once or dead; a supply left on: 30 tries, back, never back, a new start, a 3, a 0 and a shutdown meanwhile");
}

// ==== command 4: the Wi-Fi firmware ====
using Core = t30wlanmodel::Core<Chip<World>>; using WlanFault = t30wlan::Fault;
static const std::vector<uint8_t> &wifiImage()      // made up, with the size of the real one and a content whose CRC32 is the one in the driver's table
{
  static const std::vector<uint8_t> v = [] {
    struct { uint32_t at, bytes; uint8_t feature; } const parts[] = { { 0x77000, 0xdf0, 0x27 }, { 0x2013400, 0x110, 7 }, { 0x40100000, 0x2660, 7 }, { 0xf02f0000, 0x7ec80, 0x80 }, { 0xf0386000, 0x27ac0, 0x80 } };
    auto put = [](uint8_t *p, uint32_t w) { for (int i = 0; i < 4; i++) p[i] = uint8_t(w >> 8 * i); };
    std::vector<uint8_t> f; uint32_t s = 99; for (auto &p : parts) for (uint32_t i = 0; i < p.bytes; i++) { s = s * 1103515245 + 12345; f.push_back(uint8_t(s >> 16)); }
    f.resize(f.size() + 0x88); for (auto &p : parts) { uint8_t r[40] = {}; put(r + 16, p.at); put(r + 20, p.bytes); r[24] = p.feature; f.insert(f.end(), r, r + 40); }
    const uint8_t t[32] = { 0x0e, 0, 5, 2, 1 }; f.insert(f.end(), t, t + 32); sumTo(f, kImage.crc); f.resize(f.size() + 4); put(&f[f.size() - 4], kImage.crc); return f; }();
  return v;
}
static std::unique_ptr<Core> gCore;
static void wifi(bool runs = true) { ready(); gFiles[kImage.path].bytes = wifiImage(); gCore = std::make_unique<Core>(W->chip, pool6().data(), conn5().data()); gCore->expect(wifiImage().data(), wifiImage().size()); if (runs) started("3 before 4"); }
static bool is4(const char *who, const Answer &a, WlanFault f, const char *what) { return ok(a.error == EIO && a.last == -40 - int(f) && has(a.text, what) && has(a.text, t30wlan::name(f)), "%s: errno %d, value %d, \"%s\"", who, a.error, a.last, a.text.c_str()); }
static void wifiCore()
{
  begin("WIFI"); ok(wifiImage().size() == kImage.size, "%zu bytes", wifiImage().size()); const char *no3 = "refused: command 3 has not started the radio's processor", *noFile = "refused: a file is not there";
  wifi(false); refused("4 before 3", 4, EPERM, no3); started("3"); Answer a = run(4); is("4", a, 0, 1, "command 4: good, the Wi-Fi firmware runs and answers"); ok(has(a.text, "Wi-Fi: the firmware runs; fault: none"), "text: %s", a.text.c_str()); rules("4", true); ok(gCore->on() && gCore->ready, "it does not run"); ok(W->said("address present, 6 bytes") == 1 && !W->said("d1 d2") && !W->said("d4d3d2d1"), "the address");
  ok(D->tooLong->waits && D->tooLong->entered == 2, "4 does not set the time again"); refused("a second 4", 4, EBUSY, "refused: the Wi-Fi firmware runs already"); for (int what : { 11, 2, 3 }) refused("while it runs", what, EBUSY, kRuns);
  for (int i = 0; i < 20; i++) { a = run(1); is("1", a, 0, 1, "good, the firmware answers"); ok(has(a.text, "the Wi-Fi firmware was started by command 4; events "), "1: %s", a.text.c_str()); } rules("1 after 4", true);
  stopped("0 after 4"); ok(!gCore->on() && gCore->stops == 1, "the engine was not stopped"); refused("4 after 0", 4, EPERM, no3); started("3 again"); is("4 again", run(4), 0, 1, "good"); D->systemWillShutdown(0); ok(W->said("shutdown: the radio is off") == 1 && !gCore->on(), "shutdown while it runs"); allOff("shutdown"); rules("shutdown"); nothingAfter("shutdown");
  // the late call
  wifi(); run(4); W->chip.delay(301000000); ok(ringThreadCall(D->tooLong), "the late call does not come"); ok(!gCore->on(), "the late call leaves the engine on"); allOff("the late call"); rules("the late call");
  // a stop() that could not reach the engine (the firmware has the registers and keeps them) must not refuse the next 4
  wifi(); run(4); gCore->fault.keepsOwn = true; gCore->takeAway(); run(0); ok(!D->conn.on() && !D->wlan.on(), "0 without the registers"); W->chip.broken = 0; gCore->fault = {}; started("3 after it"); is("4 after it", run(4), 0, 1, "good"); stopped("after it");
  // the file
  wifi(); gFiles.erase(kImage.path); refused("no image", 4, ENOENT, noFile); gFiles[kImage.path].bytes = wifiImage(); gFiles[kImage.path].bytes[5] ^= 1; refused("another image", 4, ENOENT, noFile); ok(W->said("is not this tablet's file (CRC32)") == 1, "log"); auto &g = gFiles[kImage.path].bytes; { uint32_t c = t30conn::crc32(g.data(), g.size() - 4); for (int i = 0; i < 4; i++) g[g.size() - 4 + i] = uint8_t(c >> 8 * i); } refused("another image with a good sum of its own", 4, ENOENT, noFile);
  gFiles[kImage.path].bytes = wifiImage(); heap.failSize = kImage.size; refused("no memory", 4, ENOENT, noFile); heap.failSize = 0; is("then good", run(4), 0, 1, "good"); stopped("then good");
  // faults: all goes off, and 2 is wanted again
  struct Case { const char *name; WlanFault f; std::function<void(t30wlanmodel::Faults &)> set; };
  for (const Case &k : std::vector<Case> { { "keeps the registers", WlanFault::Own, [](auto &f) { f.keepsOwn = true; } }, { "blocks stay", WlanFault::Send, [](auto &f) { f.blocksStuck = true; } }, { "silent", WlanFault::NoAnswer, [](auto &f) { f.silentAt = 2; } }, { "never ready", WlanFault::NotReady, [](auto &f) { f.neverReady = true; } }, { "crash", WlanFault::Crashed, [](auto &f) { f.crash = true; } }, { "abilities", WlanFault::Answer, [](auto &f) { f.abilities = 2; } } }) {
    wifi(); k.set(gCore->fault); is4(k.name, run(4), k.f, "command 4: NOT GOOD; everything is off again"); ok(!gCore->on(), "%s: the engine is on", k.name); allOff(k.name); rules(k.name); refused(k.name, 3, EPERM, kNo2); gCore->fault = {}; is(k.name, run(2), 0, 1, "good"); started(k.name); is(k.name, run(4), 0, 1, "command 4: good"); ok(has(text(), "Wi-Fi: the firmware runs; fault: none"), "%s: the old fault is still told", k.name); stopped(k.name); }
  wifi(); run(4); gCore->fault.unready = true; is4("1, not ready", run(1), WlanFault::NotReady, "THE FIRMWARE IS NOT WELL, it is still on: write 0"); rules("1, not ready", true); stopped("1, not ready");
  wifi(); run(4); W->chip.dies(3); a = run(1); ok(a.error == EIO && a.last < 0, "1, dead: %s", a.text.c_str()); run(0); ok(!W->chip.broken && !D->conn.on() && !D->wlan.on(), "dead: %s", W->chip.firstBroken); 
  // a shutdown at every few waits of a 4
  uint32_t waits = 0; wifi(); W->onWait = [&] { waits++; }; run(4); W->onWait = nullptr;
  for (uint32_t n = 1; n <= waits; n += kSlow ? 9 : 2) { wifi(); uint32_t i = 0; W->onWait = [&] { if (++i == n) shutdownNow(); }; a = run(4); W->onWait = nullptr; if (shutter.joinable()) shutter.join(); ok(W->said("shutdown: the radio is off") == 1 && !gCore->on(), "shutdown at wait %u of %u: %s", n, waits, a.text.c_str()); allOff("shutdown in 4"); rules("shutdown in 4"); }
  gCore.reset(); end("4 in its order, the file, faults, 1 and 0, the late call, shutdown at the waits of a 4");
}

// ==== commands 5 to 7: a whole connection, with a pretend supplicant at the control socket ====
using Air = t30wlanmodel::Air<Core>; static std::unique_ptr<Air> gAir; using Bytes = std::vector<uint8_t>;
static void locked(const std::function<void()> &f) { IOLockLock(D->lock); f(); mach_absolute_time(); IOLockUnlock(D->lock); }
static bool until(const char *what, const std::function<bool()> &f) { for (int i = 0; i < 20000; i++) { bool y = false; locked([&] { W->chip.delay(500); y = f(); }); if (y) return true; std::this_thread::sleep_for(std::chrono::microseconds(100)); } return ok(false, "never: %s", what); }
static void threadsEnd() { for (auto &t : gThreads) t.join(); gThreads.clear(); }
static Bytes calibration() { Bytes n(2050); for (size_t i = 0; i < 2048; i++) n[i] = uint8_t(i * 3); const uint8_t own[6] = { 2, 0x11, 0x22, 0x33, 0x44, 0x55 }; memcpy(&n[4], own, 6); uint8_t c = 0; for (size_t i = 0; i < 2048; i++) c = i & 1 ? c ^ n[i] : uint8_t(c + n[i]); n[2048] = 0xaa; n[2049] = c; return n; }
static const char *kNv = "/private/var/t30wifi/WIFI", *kProf = "/private/var/t30wifi/profile";
static void profile(const char *t) { HostFile f; f.mode = 0100600; f.bytes.assign(t, t + strlen(t)); gFiles[kProf] = f; }
static void air() { wifi(); is("4", run(4), 0, 1, "good"); gAir = std::make_unique<Air>(*gCore); gAir->bad = [](const char *w, uint32_t v) { W->chip.breakRule(w, v); }; gCore->outside = gAir.get(); gFiles[kNv].bytes = calibration(); profile("ssid=test\nsecurity=wpa2-psk\npsk=not-a-real-one\n"); gToSupplicant.clear(); gFramesIn.clear(); gLinks.clear(); }
static int fromSupplicant(uint16_t type, const Bytes &body, uint32_t unit = 7) { sm8750_wifi_8021x_hdr h = { type, uint16_t(sizeof h + body.size()), 9 }; Bytes b(sizeof h); memcpy(b.data(), &h, sizeof h); b.insert(b.end(), body.begin(), body.end()); return gControl.r.ctl_send(&gControl, unit, nullptr, mbufOf(b), 0); }
template <class T> static Bytes bytesOf(const T &v) { Bytes b(sizeof v); memcpy(b.data(), &v, sizeof v); return b; }
static int got(uint16_t type, int state = -1) { std::lock_guard<std::mutex> g(gNetLock); int n = 0; for (auto &m : gToSupplicant) { uint16_t t; memcpy(&t, m.data(), 2); uint32_t s = 0; memcpy(&s, m.data() + 12, 4); n += t == type && (state < 0 || int(s) == state); } return n; }
static bool shake()      // the four messages, shortened: one packet, two keys, the word that all is well
{
  const uint32_t g = D->generation; sm8750_wifi_8021x_eapol e = {}; e.generation = g; memcpy(e.peer, gAir->ap.bssid, 6); e.pdu_len = 8; Bytes b = bytesOf(e); b.insert(b.end(), { 2, 3, 0, 4, 1, 2, 3, 4 });
  sm8750_wifi_8021x_key k = {}; k.generation = g; k.cipher = 4; k.key_len = 16; memset(k.key, 0x5c, 16); auto k2 = k; k2.group = 1; k2.index = 1; sm8750_wifi_8021x_request q = {}; q.generation = g;
  return ok(!fromSupplicant(SM8750_WIFI_8021X_EAPOL_TX, b) && !fromSupplicant(SM8750_WIFI_8021X_KEY, bytesOf(k)) && !fromSupplicant(SM8750_WIFI_8021X_KEY, bytesOf(k2)) && !fromSupplicant(SM8750_WIFI_8021X_AUTHORIZE, bytesOf(q)), "orders not taken") && until("open", [] { return D->station.state() == T30Conn::Station::State::Open; });
}
static void online()
{
  begin("NETWORK"); sockaddr_ctl who = { 7 }; const char *noFile = "refused: a file is not there";
  wifi(false); for (int what : { 5, 6, 7 }) refused("before 4", what, EPERM, "refused: command 4 has not started");
  for (int round = 0; round < (kSlow ? 1 : 3); round++) {
    air(); refused("6 before 5", 6, EPERM, "refused: command 5"); refused("7 before 5", 7, EPERM, "refused: command 5"); Answer a = run(5); is("5", a, 0, 1, "command 5: good"); ok(has(a.text, "station: ready; 1 networks"), "%s", a.text.c_str()); is("5 again", run(5), 0, 1, "good"); is("1", run(1), 0, 1, "good, the firmware answers"); rules("5", true); ok(!gAir->onAir, "5 sent something");
    ok(!gControl.r.ctl_connect(&gControl, &who, nullptr), "connect"); { sockaddr_ctl other = { 8 }; ok(gControl.r.ctl_connect(&gControl, &other, nullptr) == EBUSY, "a second supplicant"); } ok(fromSupplicant(SM8750_WIFI_8021X_KEY, Bytes(80)) == ENOTCONN, "a key before the connection is kept");
    a = run(6); is("6", a, 0, 1, "command 6: good, associated"); until("EAPOL to the supplicant", [] { return got(SM8750_WIFI_8021X_EAPOL_RX) == 1; }); ok(got(SM8750_WIFI_8021X_LINK, 1) >= 1, "no LINK"); is("a second 6", run(6), EPERM, -100, "refused"); is("5 while connected", run(5), EBUSY, -100, "refused: connected"); if (!shake()) return;
    ok(gLinks.size() && gLinks.back() && got(SM8750_WIFI_8021X_LINK, 2) >= 1, "the link of the interface");
    Bytes f = gAir->eth(gAir->ap.bssid, 0x0800, Bytes(1000, 3)); memcpy(&f[6], gAir->own, 6); int went = 0; for (int i = 0; i < 600; i++) { mbuf_t m = mbufOf(f); const uint32_t e = t30glue::queueFrame(m); mbuf_freem(m); if (e) until("room", [] { return gAir->fromStation.size() > 20; }); else went++; if (i % 100 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
    until("all frames went", [&] { return int(gAir->fromStation.size()) == went + 1; }); ok(gAir->fromStation.back() == f, "a frame changed");
    // no room: the thread must not spin, commands get in, nothing is a fault
    locked([] { gAir->tokens.clear(); gAir->holdTokens = true; gCore->dataStuck = true; }); for (int i = 0; i < 250; i++) { mbuf_t m = mbufOf(f); t30glue::queueFrame(m); mbuf_freem(m); } for (int i = 0; i < 10; i++) is("1 while stuck", run(1), 0, 1, "CONNECTED"); locked([] { gCore->dataStuck = false; gAir->holdTokens = false; if (gAir->tokens.size()) gAir->free(gAir->tokens); gAir->tokens.clear(); });
    locked([] { gAir->toStation(gAir->eth(gAir->own, 0x0800, Bytes(300, 4)), true, true, 1000); }); until("a frame in", [] { std::lock_guard<std::mutex> g(gNetLock); return gFramesIn.size() == 1; });
    locked([] { ok(D->tooLong->due > mach_absolute_time() + 7000 * NSEC_PER_SEC, "the time after a join"); });
    if (round == 0) { is("7", run(7), 0, 1, "command 7: good"); ok(gAir->deauths == 1 && !gLinks.back(), "7: link"); is("6 again", run(6), 0, 1, "good"); if (!shake()) return; sm8750_wifi_8021x_request q = {}; q.generation = D->generation; q.reason = 15; fromSupplicant(SM8750_WIFI_8021X_LEAVE, bytesOf(q)); until("left", [] { return D->station.state() == T30Conn::Station::State::Ready; }); is("0", run(0), 0, 1, "off"); }
    if (round == 1) { locked([] { W->chip.delay(4000000000u); W->chip.delay(4000000000u); D->tooLong->waits = false; }); D->timeIsUp(D, nullptr); }
    if (round == 2) { D->systemWillShutdown(0); }
    threadsEnd(); ok(!gCore->on() && !D->serving, "round %d: still on", round); allOff("end"); rules("end"); ok(!gMbufs, "%d mbufs kept", gMbufs); gControl.r.ctl_disconnect(&gControl, 7, nullptr);
    { std::lock_guard<std::mutex> g(logLock); for (auto &l : W->log) ok(!has(l, "not-a-real") && !has(l, "ssid=test") && !has(l, "11:22") && !has(l, "5c5c"), "a secret in the log: %s", l.c_str()); } }
  // a fault while connected: all goes off by itself; and when it does not go off, it is tried again soon
  for (int pmic = 0; pmic < 2; pmic++) { air(); run(5); gControl.r.ctl_connect(&gControl, &who, nullptr); is("6", run(6), 0, 1, "good"); locked([&] { if (pmic) { W->failWritesTo = 0x1c58; W->failWrites = 6; } gCore->crashNow(); }); threadsEnd(); ok(!gCore->on() && number() == -40 - int(WlanFault::Crashed) && has(text(), "the connection ended with a fault"), "fault: %s", text().c_str()); if (pmic && !D->conn.supplied()) ok(false, "no supply left on"); if (pmic) { ok(D->tooLong->due < mach_absolute_time() + 6 * NSEC_PER_SEC, "not tried again soon"); W->chip.delay(6000000); ringThreadCall(D->tooLong); } allOff("fault"); refused("3 after a fault", 3, EPERM, kNo2); gControl.r.ctl_disconnect(&gControl, 7, nullptr); }
  // files
  air(); gFiles[kNv].bytes[100] ^= 1; refused("calibration data changed", 5, ENOENT, noFile); gFiles.erase(kNv); refused("no calibration data", 5, ENOENT, noFile); gFiles[kNv].bytes = calibration(); is("5", run(5), 0, 1, "good");
  for (const char *t : { "", "ssid=\n", "psk=x\n", "ssid=123456789012345678901234567890123\n" }) { profile(t); refused("a wrong profile", 6, ENOENT, noFile); } profile("ssid=test\n"); gFiles[kProf].mode = 0100644; refused("others can read it", 6, ENOENT, noFile); gFiles.erase(kProf); refused("no profile", 6, ENOENT, noFile);
  profile("ssid=other"); Answer a = run(6); is("another name", a, ENETUNREACH, -100, "command 6: no network of this name"); ok(D->wlan.on() && !D->serving, "a name that is not there switches the radio off"); profile("psk=x\nssid=test\r\n"); is("then", run(6), 0, 1, "good"); is("0 while associated", run(0), 0, 1, "off"); threadsEnd(); allOff("0 while associated"); rules("0 while associated");
  // a shutdown at some of the waits of 5 and 6
  uint32_t waits = 0; air(); W->onWait = [&] { waits++; }; run(5); run(6); run(0); W->onWait = nullptr; threadsEnd();
  for (uint32_t n = 1; n <= waits; n += waits / (kSlow ? 8 : 60) + 1) { air(); uint32_t i = 0; std::thread::id me = std::this_thread::get_id(); W->onWait = [&] { if (std::this_thread::get_id() == me && ++i == n) shutdownNow(); }; run(5); if (i < n) run(6); locked([] { W->onWait = nullptr; }); if (shutter.joinable()) shutter.join(); else D->systemWillShutdown(0); threadsEnd(); ok(!gCore->on(), "shutdown at %u", n); { const Link l = linkNow(); ok(!strcmp(l.state, "off") && !l.lost && !l.busy && !l.left, "shutdown at %u: %s", n, l.line.c_str()); } allOff("shutdown in 5 or 6"); rules("shutdown in 5 or 6"); }
  gCore.reset(); gAir.reset(); end("5, 6, the supplicant's part, 600 frames, no room, 7, 0, late call, shutdown, faults, files, secrets");
}

// ==== stage 6: 8, kern.t30_wifi_link, the errors of 6, connections that are lost ====
static const sockaddr_ctl kWho = { 7 };
static void ready5(const char *who) { air(); is(who, run(5), 0, 1, "command 5: good"); sockaddr_ctl w = kWho; ok(!gControl.r.ctl_connect(&gControl, &w, nullptr), "%s: connect", who); }
static bool join(const char *who) { const int before = got(SM8750_WIFI_8021X_EAPOL_RX); return is(who, run(6), 0, 1, "command 6: good, associated") && until("the first message", [&] { return got(SM8750_WIFI_8021X_EAPOL_RX) > before; }); }
static bool connect(const char *who) { ready5(who); return join(who) && shake(); }
static void finish(const char *who) { run(0); threadsEnd(); allOff(who); rules(who); ok(!gMbufs, "%s: %d mbufs kept", who, gMbufs); gControl.r.ctl_disconnect(&gControl, 7, nullptr); }
static void after(double seconds) { locked([&] { while (seconds > 0) { const double s = std::min(seconds, 4000.0); W->chip.delay(uint32_t(s * 1e6)); seconds -= s; } }); }
static void sentAway(uint8_t reason) { const uint8_t r[2] = { reason, 0 }; gAir->reply(0xc0, r, 2); }      // under the lock
static void notHeard() { uint8_t e[4] = {}; gCore->tell(0x13, e, 4); }
static void givesUp(uint16_t reason) { sm8750_wifi_8021x_request q = {}; q.generation = D->generation; q.reason = reason; ok(!fromSupplicant(SM8750_WIFI_8021X_LEAVE, bytesOf(q)), "LEAVE is not taken"); }
static bool isReady() { return D->station.state() == T30Conn::Station::State::Ready; }
static bool like(const char *who, const char *state, uint32_t gen, uint32_t lost, uint32_t reason, uint32_t busy = 0)
{
  const Link l = linkNow(); const bool there = !strcmp(state, "associated") || !strcmp(state, "connected");
  return ok(!strcmp(l.state, state) && l.gen == gen && l.lost == lost && l.reason == reason && l.busy == busy && (l.chan != 0) == there && (l.dbm != 0) == there, "%s: \"%s\" (wanted %s, gen %u, lost %u, reason %u, busy %u)", who, l.line.c_str(), state, gen, lost, reason, busy);
}
// The connection's thread stands still outside the lock, as while a command waits: what then changes is the command's own work.
struct Calm
{
  Calm() { __atomic_fetch_add(&D->waiting, 1, __ATOMIC_ACQ_REL); uint64_t last = ~0ull; for (int same = 0; same < 10 && !gThreads.empty();) { uint64_t now = 0; IOLockLock(D->lock); now = W->touched(); IOLockUnlock(D->lock); same = now == last ? same + 1 : 0; last = now; std::this_thread::sleep_for(std::chrono::milliseconds(3)); } }
  ~Calm() { __atomic_fetch_sub(&D->waiting, 1, __ATOMIC_ACQ_REL); }
};
static size_t lines() { std::lock_guard<std::mutex> g(logLock); return W->log.size(); }
// 8: its answer, and that it leaves everything alone but the time, and that only when it may
static void eight(const char *who, int error)
{
  const Calm c; const uint64_t touched = W->touched(), due = D->tooLong->due; const uint32_t maps = W->mapCalls, disk = gDiskSteps, entered = D->tooLong->entered, orders = gAir ? uint32_t(gAir->orders.size()) : 0; const size_t log = lines(); const int last = number(); const std::string t = text(); Link a = linkNow();
  const int e = write("8"); Link b = linkNow(); ok(e == error, "%s: 8 gives %d, wanted %d", who, e, error);
  ok(W->touched() == touched && W->mapCalls == maps && gDiskSteps == disk && lines() == log && number() == last && text() == t && (!gAir || gAir->orders.size() == orders), "%s: 8 is not quiet", who);
  if (error) ok(D->tooLong->due == due && D->tooLong->entered == entered && a.line == b.line, "%s: a refused 8 changes the time, or \"%s\" to \"%s\"", who, a.line.c_str(), b.line.c_str());
  else { const uint32_t want = uint32_t(joinedMinutes) * 60; const std::string x = " left=" + std::to_string(a.left) + " ", y = " left=" + std::to_string(b.left) + " "; std::string l = a.line; l.replace(l.find(x), x.size(), y); ok(D->tooLong->entered == entered + 1 && D->tooLong->due == D->offAt && b.left == want && l == b.line, "%s: 8 did not set the time, or \"%s\" to \"%s\"", who, a.line.c_str(), b.line.c_str()); }
}
static void minutes(const char *v) { sysctl_req r; r.newptr = v; r.in = v; ok(!wifiMinutes(nullptr, nullptr, 0, &r), "kern.t30_wifi_minutes = %s", v); }

static void stayOn()
{
  begin("STAY ON"); minutes("20"); auto due = [] { return double(int64_t(D->tooLong->due - mach_absolute_time())) / 1e9; };
  gAir.reset(); fresh(); disk(); eight("after a start", EPERM); run(1); eight("after 1", EPERM); ready(); eight("after 2", EPERM); wifi(); eight("after 3", EPERM); is("4", run(4), 0, 1, "good"); eight("after 4", EPERM); stopped("0"); eight("after 0", EPERM);
  ready5("8"); eight("after 5", EPERM); if (!join("8")) return; eight("associated", 0); if (!shake()) return; eight("connected", 0);
  // while frames go both ways: all arrive, nothing else is told
  Bytes f = gAir->eth(gAir->ap.bssid, 0x0800, Bytes(700, 3)); memcpy(&f[6], gAir->own, 6); int went = 0; const size_t before = gAir->fromStation.size(), log = lines(); const std::string t = text(); uint64_t number_ = 1;
  for (int i = 0; i < 300; i++) { mbuf_t m = mbufOf(f); if (t30glue::queueFrame(m)) until("room", [&] { return gAir->fromStation.size() >= before + size_t(went); }); else went++; mbuf_freem(m); if (i % 3 == 0) { locked([&] { gAir->toStation(gAir->eth(gAir->own, 0x0800, Bytes(90, 4)), true, true, number_++); }); ok(write("8") == 0, "8 during traffic, %d", i); } }
  until("all frames", [&] { std::lock_guard<std::mutex> g(gNetLock); return gAir->fromStation.size() == before + size_t(went) && gFramesIn.size() == 100; }); ok(lines() == log && text() == t && number() == 1, "8 during traffic: something was told"); { const Link l = linkNow(); ok(l.in == 100 && l.out == uint32_t(went) + 1 && !l.lost && !strcmp(l.state, "connected"), "after traffic: %s", l.line.c_str()); }
  // the time: 8 moves it, again and again; without 8 it ends the connection, and that is no loss
  for (int i = 0; i < 4; i++) { after(1100); ok(linkNow().left <= 100 && !ringThreadCall(D->tooLong), "too early"); ok(write("8") == 0 && due() > 1199 && due() <= 1200, "8 after 1100 s: %.3f s", due()); }
  minutes("3"); ok(write("8") == 0 && linkNow().left == 180, "another number of minutes"); minutes("20"); ok(write("8") == 0 && linkNow().left == 1200, "and back");
  // the late call has said its line, and 8 comes before it has the lock: the new time counts, also 5 s later
  after(1201); { const Link l = linkNow(); ok(l.left == 1 && !strcmp(l.state, "connected"), "time over, call not there yet: %s", l.line.c_str()); } tOnTimeLine = [] { ok(write("8") == 0, "8 against the late call"); }; ok(ringThreadCall(D->tooLong), "does not come"); ok(!tOnTimeLine, "not met"); ok(D->conn.on() && due() > 1190 && due() <= 1200 && D->tooLong->waits, "8 against the late call: in %.3f s", due()); like("8 against the late call", "connected", 1, 0, 0); ok(W->said("its time was set anew meanwhile: it stays on") == 1, "log"); after(100); ok(!ringThreadCall(D->tooLong) && D->conn.on(), "8 against the late call: off all the same");
  // a call that comes although the time has been moved enters itself again for that time; a later try does not go before a time set since
  const uint32_t over = W->said(kTimeOn); D->tooLong->waits = false; D->timeIsUp(D, nullptr); ok(W->said(kTimeOn) == over && D->conn.on() && D->tooLong->waits && D->tooLong->due == D->offAt && due() > 1000, "a call of an old time"); D->tryAgainIn(5, D->offAt - 1); ok(D->tooLong->due == D->offAt && due() > 1000, "a later try takes a new time away"); 
  // an EARLIER time is set between the late call's look and its entering: that one counts, on each of its ways. Else the radio would stay on for the longer time
  const auto sooner = [] { minutes("5"); ok(write("8") == 0, "8 before the late call enters"); }; const auto is5 = [&](const char *who) { ok(!tBeforeEnter, "%s: not met", who); ok(D->tooLong->waits && D->tooLong->due == D->offAt && due() > 290 && due() <= 300, "%s: the call comes in %.3f s, set were 300", who, due()); minutes("20"); ok(write("8") == 0, "8"); };
  D->tooLong->waits = false; tBeforeEnter = sooner; D->timeIsUp(D, nullptr); is5("a call of an old time");
  after(1201); tOnTimeLine = [] { ok(write("8") == 0, "8 against the late call"); tBeforeEnter = [] { minutes("5"); ok(write("8") == 0, "8 before the late call enters"); }; }; ok(ringThreadCall(D->tooLong) && !tOnTimeLine, "does not come"); is5("a call that found a new time under the lock");
  tBeforeEnter = sooner; D->tryAgainIn(5, D->offAt - 1); is5("a later try that is not needed");
  tBeforeEnter = [] { D->offAgainIn(5); }; D->tryAgainIn(60, D->offAt); ok(D->tooLong->due == D->offAt && due() <= 5, "a later try: in %.3f s, set were 5", due()); ok(write("8") == 0, "8");
  after(1200); ok(ringThreadCall(D->tooLong), "never comes"); threadsEnd(); like("time over", "off", 1, 0, 3); ok(!linkNow().left, "left after it"); eight("after the time", EPERM); allOff("time over"); rules("time over"); gControl.r.ctl_disconnect(&gControl, 7, nullptr);
  if (!connect("8, 7")) return; is("7", run(7), 0, 1, "command 7: good"); eight("after 7", EPERM); if (!join("again") || !shake()) return; locked([] { sentAway(7); }); until("sent away", isReady); eight("after a loss", EPERM); ok(join("again") && shake(), "again"); eight("connected again", 0); locked([] { gCore->crashNow(); }); threadsEnd(); eight("after a fault", EPERM); gControl.r.ctl_disconnect(&gControl, 7, nullptr);
  if (!connect("8, shutdown")) return; D->systemWillShutdown(0); threadsEnd(); eight("after a shutdown", EPERM); rules("8, shutdown"); gControl.r.ctl_disconnect(&gControl, 7, nullptr); minutes("120");
  gCore.reset(); gAir.reset(); end("8 in each state, during traffic, the time after it, against the late call");
}

// A command, and at each of its waits the line: the state before it and busy=1
static Answer watched(int what, const char *who, uint32_t *looks = nullptr)
{
  const Link before = linkNow(); uint32_t n = 0; const std::thread::id me = std::this_thread::get_id();
  locked([&] { W->onWait = [&, me] { if (std::this_thread::get_id() != me || (n++ % 97 && n > 20)) return; Link l = linkNow(); ok(l.busy == 1 && !strcmp(l.state, before.state) && l.gen == before.gen && l.lost == before.lost && l.reason == before.reason && l.chan == before.chan && l.dbm == before.dbm, "%s: during %d: \"%s\", before \"%s\"", who, what, l.line.c_str(), before.line.c_str()); }; });
  const Answer a = run(what); locked([] { W->onWait = nullptr; }); if (looks) *looks = n; ok(!linkNow().busy, "%s: busy after %d", who, what); return a;
}
static void linkLines()
{
  begin("LINK"); minutes("120"); uint32_t n = 0;
  fresh(); ok(linkNow().line == "v1 off gen=0 lost=0 reason=0 in=0 out=0 freed=0 dropped=0 undec=0 nack=0 chan=0 dbm=0 left=0 busy=0", "after a start: %s", linkNow().line.c_str()); ok(!W->touched(), "reading it touches something");
  { sysctl_req r; r.newptr = "x"; r.in = "x"; wifiLink(nullptr, nullptr, 0, &r); ok(linkNow().line.compare(0, 7, "v1 off ") == 0, "changed by writing"); }
  wifi(false); for (int what : { 1, 2, 3 }) { is("1 to 3", watched(what, "off", &n), 0, 1, "good"); ok(what == 1 || n > 3, "%d: %u waits", what, n); like("1 to 3", what == 3 ? "radio" : "off", 0, 0, 0); } ok(linkNow().left == 300, "after 3: %u s", linkNow().left);
  is("1", watched(1, "radio"), 0, 1, "good"); is("4", watched(4, "radio", &n), 0, 1, "good"); ok(n > 3, "4: %u", n); like("4", "firmware", 0, 0, 0); is("0", watched(0, "firmware", &n), 0, 1, "off"); like("0", "off", 0, 0, 0); ok(!linkNow().left && D->tooLong->waits, "off, and the old time is told");
  air(); like("4", "firmware", 0, 0, 0); is("5", watched(5, "firmware", &n), 0, 1, "good"); ok(n > 20, "5: %u", n); like("5", "ready", 0, 0, 0); sockaddr_ctl w = kWho; gControl.r.ctl_connect(&gControl, &w, nullptr);
  is("6", watched(6, "ready", &n), 0, 1, "good"); ok(n > 20, "6: %u", n); like("6", "associated", 1, 0, 0); { const Link l = linkNow(); ok(l.chan == 36 && l.dbm == -50 && l.left > 7190 && l.left <= 7200, "6: %s", l.line.c_str()); } until("first message", [] { return got(SM8750_WIFI_8021X_EAPOL_RX) == 1; }); if (!shake()) return; like("keys", "connected", 1, 0, 0);
  // the driver's other locks held by somebody: also then it does not wait
  { const Calm c; IOLockLock(D->lock); IOLockLock(D->textLock); IOLockLock(t30glue::glue.gate); like("all locks taken", "connected", 1, 0, 0); IOLockUnlock(t30glue::glue.gate); IOLockUnlock(D->textLock); IOLockUnlock(D->lock); }
  // strength and numbers
  locked([] { gAir->hand(gAir->eth(gAir->own, 0x0800, Bytes(80, 4)), 1u << 23 | 1u << 1, 4u << 12, 1, 0x4208, -71); gAir->toStation(gAir->eth(gAir->own, 0x0800, Bytes(80, 4)), false, false, 0); }); until("in", [] { return D->station.numbers.in == 1 && D->station.numbers.undecrypted == 1; }); { Link l; locked([&] { }); for (int i = 0; i < 2000; i++) { l = linkNow(); if (l.in == 1 && l.undec == 1) break; } ok(l.in == 1 && l.undec == 1 && l.out == 1 && l.freed == 1 && !l.dropped && !l.nack, "numbers: %s", l.line.c_str()); }
  is("1", watched(1, "connected"), 0, 1, "good"); is("7", watched(7, "connected", &n), 0, 1, "good"); ok(n, "7 has no wait"); like("7", "ready", 1, 0, 3); ok(linkNow().left > 290 && linkNow().left <= 300, "after 7: %u", linkNow().left);
  // each kind of loss
  if (!join("a") || !shake()) return; locked([] { sentAway(7); }); until("sent away", isReady); like("sent away", "ready", 2, 1, 7); ok(!gLinks.back(), "the interface's link"); if (!join("b")) return; like("associated again", "associated", 3, 1, 7); if (!shake()) return; locked([] { notHeard(); }); until("not heard", isReady); like("not heard", "ready", 3, 2, 4);
  if (!join("c")) return; givesUp(15); until("gives up", isReady); like("gives up", "ready", 4, 3, 15); ok(linkNow().left > 7000, "a loss changes the time: %u", linkNow().left); if (!join("d")) return; locked([] { sentAway(15); }); until("sent away before the keys", isReady); like("sent away before the keys", "ready", 5, 4, 15);
  if (!join("e") || !shake()) return; is("0", watched(0, "connected", &n), 0, 1, "off"); ok(n > 3, "0: %u", n); threadsEnd(); like("0", "off", 6, 4, 3); ok(!linkNow().left, "left after 0"); gControl.r.ctl_disconnect(&gControl, 7, nullptr);
  // a fault: the connection's thread switches off (busy), then it has ended. With a supply left on the timer is still told
  for (int pmic = 0; pmic < 2; pmic++) { if (!connect("fault")) return; uint32_t looks = 0; locked([&] { if (pmic) { W->failWritesTo = 0x1c58; W->failWrites = 6; } W->onWait = [&] { if (gCore->on() && D->wlan.fault() == WlanFault::None) return; looks++; like("during the switching off", "connected", 1, 0, 0, 1); }; gCore->crashNow(); }); threadsEnd(); W->onWait = nullptr; ok(looks > 2, "%u looks during it", looks); like("fault", "off", 1, 1, 0); const Link l = linkNow(); ok(pmic ? l.left > 0 && l.left <= 5 : !l.left, "fault: %s", l.line.c_str()); if (pmic) { W->chip.delay(6000000); ok(ringThreadCall(D->tooLong), "not tried again"); ok(!linkNow().left, "left after it"); } allOff("fault"); gControl.r.ctl_disconnect(&gControl, 7, nullptr); }
  // 7, 0 and a shutdown while the access point sends us away: during them, and when it was already there as they began to wait for the lock
  for (int what : { 7, 0, -1 }) for (int how = 0; how < 4; how++) {
    if (!connect("ends")) return; const char *who = what == 7 ? "7 while sent away" : what ? "shutdown while sent away" : "0 while sent away"; auto now = [how] { if (how & 1) notHeard(); else { Bytes d(26); d[0] = 0xc0; memcpy(&d[4], gAir->own, 6); memcpy(&d[10], gAir->ap.bssid, 6); memcpy(&d[16], gAir->ap.bssid, 6); d[24] = 7; gAir->hand(d); } }; auto act = [what] { if (what < 0) D->systemWillShutdown(0); else write(std::to_string(what).c_str()); };
    if (how < 2) { bool did = false; const std::thread::id me = std::this_thread::get_id(); locked([&] { W->onWait = [&, me] { if (did || std::this_thread::get_id() != me) return; did = true; now(); }; }); act(); locked([] { W->onWait = nullptr; }); ok(did, "%s: no wait in it", who); }
    else { IOLockLock(D->lock); for (int i = 0; i < 5000 && !waitingFor(D->lock); i++) std::this_thread::sleep_for(std::chrono::microseconds(200)); ok(waitingFor(D->lock) == 1, "the connection's thread does not wait"); const int had = __atomic_load_n(&D->waiting, __ATOMIC_ACQUIRE); std::thread t(act); while (__atomic_load_n(&D->waiting, __ATOMIC_ACQUIRE) == had) std::this_thread::yield(); now(); IOLockUnlock(D->lock); t.join(); }
    if (what == 7) { for (int i = 0; i < 20; i++) until("more passes", [] { return true; }); } else threadsEnd();
    const Link l = linkNow(); ok(!l.lost && l.gen == 1 && !strcmp(l.state, what == 7 ? "ready" : "off"), "%s, way %d: %s", who, how, l.line.c_str()); ok(!D->ending, "%s: ending %d", who, D->ending); if (what < 0) { threadsEnd(); gControl.r.ctl_disconnect(&gControl, 7, nullptr); } else { if (what == 7) { ok(join(who) && shake(), "%s: again", who); locked([] { sentAway(8); }); until("then lost", isReady); like("a loss after it", "ready", 2, 1, 8); } finish(who); } }
  // a crash at some of the waits of a 6: an association that was told is lost, one that was not is nothing
  uint32_t waits = 0; ready5("crash in 6"); { const std::thread::id me = std::this_thread::get_id(); W->onWait = [&, me] { waits += std::this_thread::get_id() == me; }; } run(6); locked([] { W->onWait = nullptr; }); finish("crash in 6"); uint32_t told = 0, cases = 0;
  for (uint32_t k = 1; k <= waits; k += k < (kSlow ? 4 : 12) ? 1 : std::max(1u, waits / (kSlow ? 6 : 40))) { const uint32_t at = waits - k + 1; ready5("crash in 6"); uint32_t i = 0; const std::thread::id me = std::this_thread::get_id(); W->onWait = [&, me] { if (std::this_thread::get_id() == me && ++i == at) gCore->crashNow(); }; const Answer a = run(6); locked([] { W->onWait = nullptr; }); threadsEnd(); const Link l = linkNow(); cases++; told += l.gen; ok(!strcmp(l.state, "off") && l.lost == l.gen && !l.busy && !l.reason && (a.error == EIO || l.gen == 1), "a crash at wait %u of %u: %d, %s", at, waits, a.error, l.line.c_str()); allOff("crash in 6"); gControl.r.ctl_disconnect(&gControl, 7, nullptr); }
  ok(told < cases, "no crash before the association");
  // the domain drops at the last waits: also between the association and the word of it, where the connection has no number yet
  uint32_t between = 0; for (uint32_t at = waits; at && at + (kSlow ? 6 : 16) > waits; at--) { ready5("dead in 6"); uint32_t i = 0; const std::thread::id me = std::this_thread::get_id(); W->onWait = [&, me] { if (std::this_thread::get_id() == me && ++i == at) W->chip.dies(3); }; run(6); locked([] { W->onWait = nullptr; }); threadsEnd(); const Link l = linkNow(); between += !l.gen && gAir->peerState == 2; ok(!strcmp(l.state, "off") && l.lost == l.gen && !l.busy, "dead at wait %u of %u: %s", at, waits, l.line.c_str()); gControl.r.ctl_disconnect(&gControl, 7, nullptr); }
  ok(between, "none of them between the association and the word of it"); gCore.reset(); gAir.reset(); end("each state, each command from the inside, all locks taken, each kind of end, sent away during 7, 0 and a shutdown, crashes in a 6");
}

static void whyNot()
{
  begin("WHY NOT"); struct Case { const char *name; int error; const char *text; std::function<void()> set; };
  for (const Case &k : std::vector<Case> { { "not heard", ENETUNREACH, "no network of this name", [] { gAir->ap.ssid = { 'x' }; } }, { "radar channel", ENETUNREACH, "no network of this name", [] { gAir->ap.channel = 52; } }, { "WPA3 only", EPROTONOSUPPORT, "protection is not supported", [] { gAir->ap.psk = false; } }, { "open", EPROTONOSUPPORT, "protection is not supported", [] { gAir->ap.secure = false; } }, { "protected management", EPROTONOSUPPORT, "protection is not supported", [] { gAir->ap.pmf = true; } },
    { "silent", ECONNREFUSED, "does not answer", [] { gAir->fault.silent = true; } }, { "refuses 1", ECONNREFUSED, "refuses", [] { gAir->fault.authState = 1; } }, { "refuses 2", ECONNREFUSED, "refuses", [] { gAir->fault.assocState = 17; } }, { "no channel", EIO, "does not give the channel", [] { gAir->fault.noGrant = true; } }, { "a scan without end", EIO, "fault", [] { gAir->fault.scanHangs = true; } } }) {
    ready5(k.name); k.set(); const Answer a = run(6); is(k.name, a, k.error, -100, k.text); like(k.name, "ready", 0, 0, 0); ok(D->conn.on() && !D->serving, "%s: the radio", k.name); gAir->fault = {}; gAir->ap = Air::Ap(); ok(join(k.name) && shake(), "%s: a good one afterwards", k.name); like(k.name, "connected", 1, 0, 0); is("a second 6", run(6), EPERM, -100, "refused"); finish(k.name); }
  ready5("crash"); gCore->crashNow(); const Answer a = run(6); ok(a.error == EIO && a.last == -40 - int(WlanFault::Crashed), "crash: %d %s", a.error, a.text.c_str()); like("crash", "off", 0, 0, 0); allOff("crash"); refused("then", 6, EPERM, "refused: command 4"); gControl.r.ctl_disconnect(&gControl, 7, nullptr);
  gCore.reset(); gAir.reset(); end("each reason of a 6 has its error, and the radio stays on but for a fault");
}

// Lost and joined again 60 times, each kind of loss in turn: nothing may be used up
static void again()
{
  begin("AGAIN"); constexpr uint32_t kRounds = 60; if (!connect("again")) return; uint64_t in = 0, out = 1; uint32_t lost = 0;
  for (uint32_t i = 1; i <= kRounds; i++) {
    Bytes f = gAir->eth(gAir->ap.bssid, 0x0800, Bytes(200 + i, uint8_t(i))); memcpy(&f[6], gAir->own, 6); const size_t before = gAir->fromStation.size(); const uint8_t all[6] = { 255, 255, 255, 255, 255, 255 };
    for (int k = 0; k < 20; k++) { mbuf_t m = mbufOf(f); ok(!t30glue::queueFrame(m), "round %u: a frame is not taken", i); mbuf_freem(m); } out += 20;
    locked([&] { for (uint32_t k = 1; k <= 10; k++) gAir->toStation(gAir->eth(k & 1 ? gAir->own : all, 0x0800, Bytes(60, uint8_t(i))), true, true, k + (k & 1 ? 0 : 5), k & 1 ? 0 : 1); }); in += 10;      // the packet numbers begin again with new keys
    if (!until("frames", [&] { return gAir->fromStation.size() == before + 20 && D->station.numbers.in == in && !D->station.onTheirWay(); })) return;
    ok(gAir->fromStation.back() == f, "round %u: a frame changed", i);
    const bool held = i % 3 == 0; if (held) { locked([] { gAir->tokens.clear(); gAir->holdTokens = true; }); for (int k = 0; k < 40; k++) { mbuf_t m = mbufOf(f); t30glue::queueFrame(m); mbuf_freem(m); } out += 40; if (!until("held", [] { return gAir->tokens.size() == 40; })) return; }      // lost while the chip still has frames
    const uint32_t kind = i % 4; locked([&] { if (kind == 0) sentAway(7); if (kind == 1) notHeard(); }); if (kind == 2) givesUp(15);
    if (kind == 3) {                                                   // at its second message: the last packet is not reported as gone, so the pair key waits, and then we are sent away
      is("7", run(7), 0, 1, "good"); if (!join("second message")) return; out++; const uint32_t g = D->generation;
      locked([&] { if (!held) gAir->tokens.clear(); gAir->holdTokens = true; }); sm8750_wifi_8021x_eapol e = {}; e.generation = g; e.pdu_len = 8; Bytes b = bytesOf(e); b.insert(b.end(), { 2, 3, 0, 4, 1, 2, 3, 4 }); sm8750_wifi_8021x_key k = {}; k.generation = g; k.cipher = 4; k.key_len = 16; sm8750_wifi_8021x_request q = {}; q.generation = g;
      const int results = got(SM8750_WIFI_8021X_RESULT); const std::thread::id me = std::this_thread::get_id(); uint32_t w = 0; locked([&] { W->onWait = [&, me] { if (std::this_thread::get_id() != me && D->station.eapolsOut && ++w == 5) sentAway(2); }; });
      ok(!fromSupplicant(SM8750_WIFI_8021X_EAPOL_TX, b) && !fromSupplicant(SM8750_WIFI_8021X_KEY, bytesOf(k)) && !fromSupplicant(SM8750_WIFI_8021X_AUTHORIZE, bytesOf(q)), "orders"); if (!until("lost at the second message", isReady)) return; until("both are answered", [&] { return got(SM8750_WIFI_8021X_RESULT) == results + 2; }); locked([] { W->onWait = nullptr; }); ok(w >= 5 && !gAir->pair, "round %u: %u waits, a key without a connection", i, w);
    } else if (!until("lost", isReady)) return;
    lost++; if (held || kind == 3) { locked([] { gAir->holdTokens = false; gAir->free(gAir->tokens); gAir->tokens.clear(); }); }
    if (!until("all numbers back", [] { return !D->station.onTheirWay(); })) return; locked([&] { uint32_t used = 0; for (uint8_t u : D->station.used) used += u != 0; ok(!used && !D->station.eapolsOut && t30glue::glue.slotHead == t30glue::glue.slotTail && t30glue::glue.orderHead == t30glue::glue.orderTail && !t30glue::glue.up, "round %u: %u numbers, %u EAPOL kept, or a place", i, used, D->station.eapolsOut); });
    { mbuf_t m = mbufOf(f); ok(t30glue::queueFrame(m) == ENETDOWN, "round %u: a frame without a link", i); mbuf_freem(m); } ok(gThreads.size() == 1 && !gMbufs, "round %u: %zu threads, %d mbufs", i, gThreads.size(), gMbufs); { std::lock_guard<std::mutex> g(heap.m); ok(heap.pieces.empty(), "round %u: memory kept", i); }
    like("lost", "ready", D->generation, lost, kind == 0 ? 7 : kind == 1 ? 4 : kind == 2 ? 15 : 2); if (!join("again") || !shake()) return; out++; const Link l = linkNow(); ok(l.lost == lost && l.gen == i + 1 + i / 4 + (i % 4 == 3) && !strcmp(l.state, "connected") && l.in == in && l.out == uint32_t(out), "round %u: %s, wanted in %llu, out %llu", i, l.line.c_str(), in, out); }
  // that line belongs to the rounds of kind 3, once in each
  ok(W->said("was not reported as gone") == kRounds / 4, "a new join waits for an old packet: %u", W->said("was not reported as gone")); finish("again"); like("off", "off", D->generation, lost, 3); gCore.reset(); gAir.reset(); end("60 times lost and joined again: keys, group key, frames; numbers, places, memory and threads come back");
}

static void readers()
{
  begin("READERS");
  { Snapshot s; bool stop = false; uint32_t wrong[3] = {}, seen[3] = {}; std::vector<std::thread> t;      // the snapshot alone: what is read is one writing, and never an older one than before
    for (int k = 0; k < 3; k++) t.emplace_back([&, k] { uint32_t v[kLinkWords], last = 0; while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE)) { s.read(v); for (uint32_t i = 1; i < kLinkWords; i++) wrong[k] += v[i] != (v[0] ? v[0] * (i + 1) : 0); wrong[k] += v[0] < last; seen[k] += v[0] != last; last = v[0]; } });
    const uint32_t many = kSlow ? 100000 : 2000000; for (uint32_t n = 1; n <= many; n++) { uint32_t v[kLinkWords]; for (uint32_t i = 0; i < kLinkWords; i++) v[i] = n * (i + 1); s.write(v); if (n % 1000 == 0) std::this_thread::yield(); } __atomic_store_n(&stop, true, __ATOMIC_RELEASE); for (auto &r : t) r.join(); for (int k = 0; k < 3; k++) ok(!wrong[k] && seen[k] > 5, "reader %d: %u wrong of %u", k, wrong[k], seen[k]);
    // a writer that is interrupted half way holds nobody up
    uint32_t v[kLinkWords]; for (uint32_t i = 0; i < 5; i++) s.page[(s.turn + 1) & 1][i] = 99; s.read(v); ok(v[0] == many, "half of a writing is shown"); }
  // the driver itself: three threads read without a pause while everything happens
  bool stop = false; uint32_t wrong[3] = {}, reads[3] = {}; std::string first[3]; std::vector<std::thread> t; ready5("readers");
  for (int k = 0; k < 3; k++) t.emplace_back([&, k] { tReader = true; uint32_t gen = 0, lost = 0, in = 0, out = 0; while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE)) { const std::string x = linkText(); Link l; const int n = sscanf(x.c_str(), "v1 %11s gen=%u lost=%u reason=%u in=%u out=%u freed=%u dropped=%u undec=%u nack=%u chan=%u dbm=%d left=%u busy=%u", l.state, &l.gen, &l.lost, &l.reason, &l.in, &l.out, &l.freed, &l.dropped, &l.undec, &l.nack, &l.chan, &l.dbm, &l.left, &l.busy); const bool there = !strcmp(l.state, "associated") || !strcmp(l.state, "connected");
    if (n != 14 || l.gen < gen || l.lost < lost || l.in < in || l.out < out || l.lost > l.gen || l.freed > l.out || (l.chan != 0) != there || (l.dbm != 0) != there || (there && !l.gen)) { if (!wrong[k]++) first[k] = x; } gen = l.gen; lost = l.lost; in = l.in; out = l.out; reads[k]++; } });
  for (int round = 0; round < (kSlow ? 4 : 12); round++) { if (!join("readers") || !shake()) break; Bytes f = gAir->eth(gAir->ap.bssid, 0x0800, Bytes(300, 1)); memcpy(&f[6], gAir->own, 6); for (int i = 0; i < 200; i++) { mbuf_t m = mbufOf(f); t30glue::queueFrame(m); mbuf_freem(m); if (i % 10 == 0) { write("8"); locked([&] { gAir->toStation(gAir->eth(gAir->own, 0x0800, Bytes(60, 1)), true, true, uint64_t(i) + 1); }); } } run(1); if (round & 1) run(7); else { locked([] { sentAway(7); }); until("lost", isReady); } }
  if (join("readers") && shake()) { locked([] { gCore->crashNow(); }); } threadsEnd(); __atomic_store_n(&stop, true, __ATOMIC_RELEASE); for (auto &r : t) r.join(); for (int k = 0; k < 3; k++) ok(!wrong[k] && reads[k] > 100, "reader %d: %u wrong of %u, first: %s", k, wrong[k], reads[k], first[k].c_str());
  like("the end", "off", D->generation, (kSlow ? 2 : 6) + 1, 0); allOff("readers"); rules("readers"); gControl.r.ctl_disconnect(&gControl, 7, nullptr); gCore.reset(); gAir.reset(); end("the snapshot alone, half written, and three readers during joins, traffic, 8, 1, 7, losses and a fault");
}

// ==== what macOS's Wi-Fi menu asks for: 9, 10, the password to the supplicant, scans, off (T30WifiMenu.h, T30WifiFront.h) ====
using TheMenu = decltype(t30glue::menu);
static int setMenu(const char *v) { sysctl_req r; r.newptr = v; r.in = v; return wifiMenu(nullptr, nullptr, 0, &r); }
static std::string menuLine() { sysctl_req r; ok(!wifiMenuState(nullptr, nullptr, 0, &r), "reading kern.t30_wifi_menu_state fails"); return r.out; }
static void newMenu() { t30glue::menu.~TheMenu(); new (&t30glue::menu) TheMenu(t30glue::menuSys); }      // a new start of macOS
static struct sm8750_wifi_assoc_snapshot shown() { struct sm8750_wifi_assoc_snapshot s; ok(!::sm8750_wifi_assoc_snapshot(&s), "snapshot"); return s; }
static sm8750_wifi_profile asked(const std::string &name, const char *psk = "SECRET-password") { sm8750_wifi_profile p = {}; p.magic = SM8750_WIFI_PROFILE_MAGIC; p.version = SM8750_WIFI_PROFILE_VERSION; p.security = Sm8750WifiSecWpa2Psk; p.ssid_len = uint8_t(name.size()); memcpy(p.ssid, name.data(), name.size()); p.psk_len = uint8_t(strlen(psk)); memcpy(p.psk, psk, strlen(psk)); return p; }
static void menus()
{
  begin("MENU"); sockaddr_ctl w = kWho; const int was = gPublished;
  { struct sm8750_wifi_reg_channels c; ok(!sm8750_wifi_reg_channels(&c) && c.count == 22, "%u channels", c.count); std::set<int> f; for (uint32_t i = 0; i < c.count; i++) f.insert(c.channels[i].frequency); fresh(); int n = 0; for (int k = 1; k < 200; k++) if (D->station.mayUse(uint8_t(k))) { n++; ok(f.count(k <= 14 ? 2407 + 5 * k : 5000 + 5 * k), "channel %d is not told", k); } ok(n == 22, "%d", n); }
  // 9 touches nothing of the radio
  newMenu(); air(); run(0); const uint64_t touched = W->touched(); ok(!setMenu("2") && setMenu("7") == EINVAL, "mode"); ok(write("9") == 0 && gPublished == was + 1, "9"); ok(W->touched() == touched, "9 touches the radio"); { auto keep = gFiles[kNv]; gFiles.erase(kNv); ok(write("9") == ENOENT, "9 without the file"); gFiles[kNv] = keep; } ok(!shown().associated && shown().power, "after 9");
  // macOS joins: no file is read, the password goes before the LINK of the same generation, and nowhere else
  for (int round = 0; round < 3; round++) {
    newMenu(); setMenu("2"); air(); gFiles.erase(kProf); t30glue::menu.isPublished(); is("5", run(5), 0, 1, "good"); ok(!gControl.r.ctl_connect(&gControl, &w, nullptr), "connect"); ok(write("10") == ECANCELED, "10 without a wish"); ok(isReady() && D->wlan.on(), "10 without a wish changed something"); eight("ready, for the menu", 0);
    { uint32_t serial = 0, n = 0; int how = 1; after(3); ok(!sm8750_wifi_scan(nullptr, nullptr, 0, &serial) && has(menuLine(), "want=scan"), "%s", menuLine().c_str()); run(5); ok(sm8750_wifi_scan_done(&how, &n) == serial && !how && n >= 1, "scan: %d", how); auto l = std::make_unique<sm8750wifi::a80211::ScanSnapshot>(); t30_wifi_scan_list(l.get()); ok(l->count == 1 && l->bss[0].channel == 36 && l->bss[0].freq == 5180 && l->bss[0].rsnLength > 2 && !memcmp(l->bss[0].ssid, "test", 4), "list: %u", l->count); }
    auto p = asked("elsewhere"); ok(!sm8750_wifi_net_menu_join_profile(&p) && has(menuLine(), "want=join"), "wish"); ok(write("10") == ENETUNREACH && shown().associate_result == 9 && D->wlan.on(), "a name that is not there");
    p = asked("test"); ok(!sm8750_wifi_net_menu_join_profile(&p), "wish"); { std::lock_guard<std::mutex> g(gNetLock); gToSupplicant.clear(); } is("10", run(10), 0, 1, "command 10: good, associated"); ok(!shown().authorized && shown().associated && shown().associate_result == 0, "associated"); until("the first message", [] { return got(SM8750_WIFI_8021X_EAPOL_RX) >= 1; });
    { std::lock_guard<std::mutex> g(gNetLock); size_t prof = 99, link = 99; for (size_t i = 0; i < gToSupplicant.size(); i++) { uint16_t type; memcpy(&type, gToSupplicant[i].data(), 2); if (type == SM8750_WIFI_8021X_PROFILE && prof == 99) { prof = i; sm8750_wifi_8021x_profile q; ok(gToSupplicant[i].size() == sizeof(sm8750_wifi_8021x_hdr) + sizeof q, "size"); memcpy(&q, gToSupplicant[i].data() + sizeof(sm8750_wifi_8021x_hdr), sizeof q); ok(q.generation == D->generation && q.psk_len == 15 && !memcmp(q.psk, "SECRET-password", 15) && q.ssid_len == 4 && !memcmp(q.ssid, "test", 4), "the profile message"); } if (type == SM8750_WIFI_8021X_LINK && link == 99) link = i; } ok(prof < link && link < 99, "PROFILE %zu, LINK %zu", prof, link); }
    if (round == 1) { gControl.r.ctl_disconnect(&gControl, 7, nullptr); { std::lock_guard<std::mutex> g(gNetLock); gToSupplicant.clear(); } ok(!gControl.r.ctl_connect(&gControl, &w, nullptr), "again"); until("the password for a new supplicant", [] { return got(SM8750_WIFI_8021X_PROFILE) == 1 && got(SM8750_WIFI_8021X_LINK, 1) == 1; }); }
    if (!shake()) return; { const auto s = shown(); ok(s.authorized && s.associate_result == 1 && s.channel == 36 && s.frequency_mhz == 5180 && s.rssi_dbm == -50 && !memcmp(s.ssid, "test", 4) && !memcmp(s.bssid, gAir->ap.bssid, 6) && has(menuLine(), "joins=1"), "open: %s", menuLine().c_str()); }
    if (round == 0) { ok(!sm8750_wifi_user_control(SM8750_WIFI_USER_LEAVE) && !shown().associated && has(menuLine(), "want=leave"), "leave"); is("7", run(7), 0, 1, "good"); ok(has(menuLine(), "want=stay") && isReady(), "%s", menuLine().c_str()); eight("after a leave", 0); }
    if (round == 1) { int gave = -1; std::thread off([&] { gave = sm8750_wifi_user_control(SM8750_WIFI_USER_OFF); }); while (!has(menuLine(), "want=off")) std::this_thread::sleep_for(std::chrono::milliseconds(1)); ok(write("5") == ECANCELED && write("10") == ECANCELED && write("2") == ECANCELED, "a command after off"); is("0", run(0), 0, 1, "off"); off.join(); ok(!gave, "off"); ok(!shown().power && !sm8750_wifi_assoc_radio_usable(), "still shown as on"); }
    if (round == 2) { locked([] { sentAway(7); }); until("lost", isReady); ok(!shown().associated && shown().associate_result == 2, "a lost connection"); ok(!t30glue::menu.join(asked("test")), "again"); locked([] { gCore->crashNow(); }); D->command(1, false); threadsEnd(); ok(!sm8750_wifi_assoc_radio_usable(), "usable after a fault"); }
    const auto &m = t30glue::menu; if (round < 2) ok(!memmem(&m, sizeof m, "SECRET-password", 15), "the password is kept"); run(0); threadsEnd(); allOff("menu"); rules("menu"); ok(!gMbufs, "%d mbufs", gMbufs); gControl.r.ctl_disconnect(&gControl, 7, nullptr);
    { std::lock_guard<std::mutex> g(logLock); for (auto &l : W->log) ok(!has(l, "SECRET") && !has(l, "elsewhere"), "a secret in the log: %s", l.c_str()); } ok(!has(text(), "SECRET") && !has(menuLine(), "test"), "a secret in a sysctl"); }
  // looking only: 6 as always, and macOS changes nothing
  newMenu(); setMenu("1"); ready5("look only"); t30glue::menu.isPublished(); { auto p = asked("test"); ok(sm8750_wifi_net_menu_join_profile(&p) == EPERM && sm8750_wifi_user_control(SM8750_WIFI_USER_OFF) == EPERM, "taken"); } eight("ready, look only", EPERM); if (!join("look only") || !shake()) return; ok(shown().authorized && got(SM8750_WIFI_8021X_PROFILE) == 0, "shown"); ok(setMenu("0") == EBUSY && !setMenu("2"), "mode afterwards"); finish("look only");
  // a shutdown at some of the waits of a 10
  uint32_t waits = 0; for (uint32_t n = 0; n == 0 || n <= waits; n += n ? waits / (kSlow ? 5 : 25) + 1 : 1) { newMenu(); setMenu("2"); air(); run(5); t30glue::menu.join(asked("test")); uint32_t i = 0; const std::thread::id me = std::this_thread::get_id(); W->onWait = [&] { if (std::this_thread::get_id() == me && ++i == n) shutdownNow(); }; run(10); if (!n) waits = i; locked([] { W->onWait = nullptr; }); if (shutter.joinable()) shutter.join(); else D->systemWillShutdown(0); threadsEnd(); ok(!gCore->on(), "shutdown at %u of 10", n); { const auto s = shown(); ok(has(menuLine(), "want=join") || !memmem(&t30glue::menu, sizeof t30glue::menu, "SECRET-password", 15), "shutdown at %u of 10: the password is kept: %s, result %u", n, menuLine().c_str(), s.associate_result); } allOff("shutdown in 10"); rules("shutdown in 10"); }
  newMenu(); gCore.reset(); gAir.reset(); end("9 and 10, the password's way, scans, leave, off, look only, a new supplicant, shutdown, secrets");
}

// ==== work/wifi/roam: macOS's list while connected (kern.t30_wifi_air 1), only the channels asked for, a join right after a list ====
static int beside(const char *v) { sysctl_req r; r.newptr = v; r.in = v; return wifiAir(nullptr, nullptr, 0, &r); }
static bool listed(uint32_t serial, int want, const char *who) { int how = -1; uint32_t n; return until(who, [&] { return sm8750_wifi_scan_done(&how, &n) == serial; }) && ok(how == want, "%s: %d", who, how); }
static bool menuOnline(const char *who)
{
  newMenu(); setMenu("2"); air(); t30glue::menu.isPublished(); sockaddr_ctl w = kWho; auto o = gAir->ap; o.bssid[5] = 9; o.channel = 6; o.ssid = { 'o' }; gAir->others = { o }; is(who, run(5), 0, 1, "good"); ok(!gControl.r.ctl_connect(&gControl, &w, nullptr), "connect");
  auto p = asked("test"); ok(!sm8750_wifi_net_menu_join_profile(&p), "wish"); const size_t was = gAir->scans.size(); is(who, run(10), 0, 1, "command 10: good, associated"); ok(gAir->scans.size() == was + 1 && gAir->scans.back() == std::vector<uint8_t>({ 36 }), "%s: a join right after a list listens on %zu channels", who, gAir->scans.back().size()); return until("the first message", [] { return got(SM8750_WIFI_8021X_EAPOL_RX) >= 1; }) && shake();
}
static void besides()
{
  begin("BESIDE"); fresh(); uint32_t s = 0; ok(beside("2") == EINVAL && beside("-1") == EINVAL && !beside("0"), "values"); auto l = std::make_unique<sm8750wifi::a80211::ScanSnapshot>();
  { newMenu(); setMenu("2"); air(); run(5); after(3); ok(!t30_wifi_scan(0x1fff, 0, &s), "ask"); is("5 for 2.4 GHz", run(5), 0, 1, "good"); ok(gAir->scans.back().size() == 13 && gAir->scans.back()[0] == 1, "%zu channels", gAir->scans.back().size()); is("5 without an ask", run(5), 0, 1, "good"); ok(gAir->scans.back().size() == 22, "%zu channels", gAir->scans.back().size()); run(0); threadsEnd(); }
  // right after a list only where the name was heard; if one of them is not heard again, its beacon may be lost: then everywhere, or the join would take what is left
  { newMenu(); setMenu("2"); air(); t30glue::menu.isPublished(); sockaddr_ctl w = kWho; auto o = gAir->ap; o.bssid[5] = 9; o.channel = 6; o.signal = -60; gAir->others = { o }; run(5); ok(!gControl.r.ctl_connect(&gControl, &w, nullptr), "connect"); gAir->others.clear(); auto p = asked("test"); ok(!sm8750_wifi_net_menu_join_profile(&p), "wish"); is("a lost beacon", run(10), 0, 1, "command 10: good, associated"); const auto &all = gAir->scans; ok(all.back().size() == 22 && all[all.size() - 2] == std::vector<uint8_t>({ 6, 36 }), "a lost beacon: %zu channels", all.back().size()); finish("a lost beacon"); }
  // without the switch: as before
  if (!menuOnline("off")) return; after(20); { const size_t was = gAir->scans.size(); ok(!t30_wifi_scan(0, 0, &s), "ask"); listed(s, EBUSY, "without the switch"); ok(gAir->scans.size() == was, "it listened"); t30_wifi_scan_list(l.get()); ok(l->count == 2 && !l->bss[0].ageMs, "the old list"); }
  // with it: frames wait in the ring and all go, the supplicant's orders wait too, the connection does not notice
  ok(!beside("1"), "on"); { const size_t was = gAir->scans.size(), out = gAir->fromStation.size(); const uint32_t gen = D->generation; ok(!t30_wifi_scan(0, 0, &s), "ask"); ok(until("away", [] { return D->station.away(); }), "away"); Bytes f = gAir->eth(gAir->ap.bssid, 0x0800, Bytes(500, 3)); memcpy(&f[6], gAir->own, 6); int went = 0; for (int i = 0; i < 100; i++) { mbuf_t m = mbufOf(f); went += !t30glue::queueFrame(m); mbuf_freem(m); }
    sm8750_wifi_8021x_key k = {}; k.generation = gen; k.cipher = 4; k.key_len = 16; k.group = 1; k.index = 2; memset(k.key, 0x5c, 16); ok(!fromSupplicant(SM8750_WIFI_8021X_KEY, bytesOf(k)), "a key"); { const uint64_t from = __atomic_load_n(&gLockings, __ATOMIC_RELAXED); std::this_thread::sleep_for(std::chrono::milliseconds(200)); const uint64_t many = __atomic_load_n(&gLockings, __ATOMIC_RELAXED) - from; ok(D->station.away() && many < 4000, "the thread does not sleep while an order waits for the radio: %llu lockings in 0.2 s", many); }
    listed(s, 0, "beside the connection"); ok(gAir->scans.size() == was + 11, "%zu slices", gAir->scans.size() - was); ok(until("the frames", [&] { return gAir->fromStation.size() == out + size_t(went); }) && went == 100, "%d frames", went); ok(gAir->group[2] == 6, "the key"); ok(D->generation == gen && shown().authorized && linkNow().lost == 0, "the connection"); t30_wifi_scan_list(l.get()); ok(l->count == 2 && l->bss[0].ageMs < 8000, "the list: %u", l->bss[0].ageMs);
    ok(!t30_wifi_scan(0x1fff, 0, &s), "again"); listed(s, 0, "a young list"); ok(gAir->scans.size() == was + 11, "it listened again at once"); }
  // 7, 0, a loss, a fault and a shutdown while the radio is away
  rules("beside", true); finish("beside");
  for (int how = 0; how < 5; how++) { if (!menuOnline("ends")) return; ok(!beside("1"), "on"); after(20); ok(!t30_wifi_scan(0, 0, &s) && until("away", [] { return D->station.away(); }), "away"); if (how == 0) is("7", run(7), 0, 1, "good"); if (how == 1) is("0", run(0), 0, 1, "off"); if (how == 2) { locked([] { notHeard(); }); until("lost", isReady); ok(has(menuLine(), "want=scan"), "the ask is forgotten: %s", menuLine().c_str()); is("5", run(5), 0, 1, "good"); listed(s, 0, "after a loss"); } if (how == 3) locked([] { gCore->crashNow(); }); if (how == 4) D->systemWillShutdown(0); if (how == 1 || how > 2) { threadsEnd(); int e; uint32_t n; ok(sm8750_wifi_scan_done(&e, &n) == s && e == ENXIO, "end %d: %d", how, e); } if (how < 3) run(0); threadsEnd(); ok(!gCore->on(), "end %d: on", how); allOff("beside"); if (how != 3) rules("beside"); gControl.r.ctl_disconnect(&gControl, 7, nullptr); }
  // The connection ends, and macOS listens on one band, or on all, before it joins again: the join finds the near access point on 6 and not the far one that is still heard on 36
  beside("0"); for (int how = 0; how < 4; how++) { if (!menuOnline("joins after a loss")) return; after(20); if (how & 1) is("7", run(7), 0, 1, "good"); else { locked([] { notHeard(); }); until("lost", isReady); }
    auto far = gAir->ap; far.signal = -87; gAir->ap.bssid[5] = 0x66; gAir->ap.channel = 6; gAir->ap.signal = -56; gAir->others = { far }; ok(!t30_wifi_scan(how < 2 ? 1u << 13 : 0, 0, &s), "ask"); is("5", run(5), 0, 1, "good"); listed(s, 0, "the band");
    auto p = asked("test"); ok(!sm8750_wifi_net_menu_join_profile(&p), "wish"); const int before = got(SM8750_WIFI_8021X_EAPOL_RX); run(10); ok(D->station.network().channel == 6 && D->station.state() == T30Conn::Station::State::Associated, "joined on channel %u", D->station.network().channel); ok(gAir->scans.back().size() == 22, "listened on %zu channels", gAir->scans.back().size());
    if (D->station.network().channel == 6) { until("the first message", [&] { return got(SM8750_WIFI_8021X_EAPOL_RX) > before; }); shake(); rules("joins after a loss", true); } finish("joins after a loss"); }
  newMenu(); gCore.reset(); gAir.reset(); end("a list while connected in 11 slices, frames and a key wait, a young list, 5 ends while the radio is away, channels, joins after a loss, no busy waiting");
}

int main(int argc, char **argv)      // K/N: only every N-th group, from the K-th (0 ..) on, so that parts can run side by side
{
  if (kFake == MAP_FAILED) { puts("no address space"); return 2; }
  unsigned part = 0, parts = 1; if (argc > 1 && (sscanf(argv[1], "%u/%u", &part, &parts) != 2 || part >= parts)) { puts("K/N"); return 2; }
  void (*const groups[])() = { starts, good, refusals, looks, memory, probes, supplies, together, shutdowns, lists, files, firmware, running, faults, notOff, startShutdowns, permissions, deadPmic, lastWords, strangers, timer, wifiCore, online, stayOn, linkLines, whyNot, again, readers, menus, besides }; unsigned ran = 0;
  for (unsigned i = 0; i < sizeof groups / sizeof *groups; i++) if (i % parts == part) { groups[i](); ran++; }
  printf("GROUPS %u of %zu\n", ran, sizeof groups / sizeof *groups);
  printf("%s: %u checks, %u failed\n", failures ? "FAILED" : "ALL GOOD", checks, failures); return failures ? 1 : 0;
}
