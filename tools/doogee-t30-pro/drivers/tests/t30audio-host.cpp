// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef T30_AUDIO_HOST_AGAIN
#define T30_AUDIO_HOST_AGAIN
// t30audio-host.cpp   macOS's side of the speakers on a computer: T30AudioModel.h, T30AudioDevice.cpp and T30Audio.cpp as they are, with an invented clock, an invented
// coreaudiod, an invented DMA and invented amplifiers. From drivers/tests:
//   T=$(mktemp -d); for f in T30Audio.cpp T30AudioDevice.cpp T30AudioDevice.h T30AudioModel.h; do sed '/^#include </d' ../$f > $T/$f; done
//   clang++ -std=c++20 -O2 -Wall -Wextra -Wno-unused-parameter -I $T t30audio-host.cpp -o $T/bare          as it is built today, without the sound hardware: group bare
//   clang++ ... '-DT30_AUDIO_HARDWARE="t30audio-host.cpp"' ... -I . -o $T/full                              with the invented hardware (at the end of this file)
//   $T/bare ; for g in position stamps chain rings device hardware found orders; do $T/full $g & done; wait
//   the same with -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all ; and with -fsanitize=thread: $T/full threads
// What this can not show: that the real coreaudiod takes the device, that the real registers behave like the invented ones, how punctual the kernel's timer is.
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <errno.h>
#include <functional>
#include <map>
#include <mach/message.h>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

// ---- counting ----
static const char *group = ""; static std::atomic<uint32_t> checks { 0 }, failures { 0 };
static bool ok(bool good, const char *f, ...) __attribute__((format(printf, 2, 3)));
static bool ok(bool good, const char *f, ...)
{
  checks++; if (good) return true;
  if (failures++ < 25) { char line[400]; va_list a; va_start(a, f); vsnprintf(line, sizeof line, f, a); va_end(a); printf("  WRONG %s: %s\n", group, line); fflush(stdout); }
  return false;
}
struct Random { uint64_t s; explicit Random(uint64_t seed) : s(seed * 0x9e3779b97f4a7c15ull | 1) {} uint32_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return uint32_t(s >> 16); } uint32_t below(uint32_t n) { return next() % n; } };

// ==== a kernel, as much of it as the two drivers need ====
// Two ways to run. gThreads false: one thread, the time stands still until pass() moves it, everything that waits is rung in its order. true: real threads, real time.
static bool gThreads = false;
static uint64_t gPerSecond = 24000000; static uint64_t gNow = 1000000;
static uint64_t toTicks(double seconds) { return uint64_t(seconds * double(gPerSecond)); }
static uint64_t mach_absolute_time()
{
  if (!gThreads) return gNow;
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());      // gPerSecond is 1e9 then
}
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = uint64_t((unsigned __int128)t * 1000000000 / gPerSecond); }
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *t) { *t = uint64_t((unsigned __int128)ns * gPerSecond / 1000000000); }
#ifndef NSEC_PER_SEC
#define NSEC_PER_SEC 1000000000ull
#endif
typedef int32_t IOReturn; typedef uint32_t UInt32; typedef uint32_t IOOptionBits; typedef struct FakeTask *task_t; typedef uintptr_t io_user_reference_t;
enum : IOReturn { kIOReturnSuccess = 0, kIOReturnNoMemory = int(0xe00002bd), kIOReturnNotPrivileged = int(0xe00002c1), kIOReturnBadArgument = int(0xe00002c2), kIOReturnUnsupported = int(0xe00002c7),
  kIOReturnNotOpen = int(0xe00002cd), kIOReturnOffline = int(0xe00002d7), kIOReturnNotReady = int(0xe00002d8), kIOReturnNotPermitted = int(0xe00002e2) };
enum { kIODirectionInOut = 3, kIOMemoryKernelUserShared = 0x20000 };
static const uint32_t page_size = 16384; static task_t kernel_task = nullptr;
static std::mutex gLogLock; static std::vector<std::string> gLog;
static void IOLog(const char *f, ...) __attribute__((format(printf, 1, 2)));
static void IOLog(const char *f, ...) { char line[600]; va_list a; va_start(a, f); vsnprintf(line, sizeof line, f, a); va_end(a); std::lock_guard<std::mutex> g(gLogLock); gLog.push_back(line); }
static uint32_t said(const char *what) { std::lock_guard<std::mutex> g(gLogLock); uint32_t n = 0; for (auto &l : gLog) n += l.find(what) != l.npos; return n; }

// Locks that know who has them, and in what order they were ever taken: a pair that was once taken the other way round could hang the kernel one day.
struct IOLock { std::mutex m; std::atomic<bool> held { false }; };
static thread_local std::vector<IOLock *> tHeld; static std::mutex gOrderLock; static std::set<std::pair<IOLock *, IOLock *>> gOrder;
static bool reaches(IOLock *a, IOLock *b, int deep = 0) { if (a == b) return true; if (deep > 6) return false; for (auto &e : gOrder) if (e.first == a && reaches(e.second, b, deep + 1)) return true; return false; }
static void took(IOLock *l)
{
  std::lock_guard<std::mutex> g(gOrderLock);
  for (IOLock *h : tHeld) if (gOrder.insert({ h, l }).second) ok(!reaches(l, h), "two locks were taken in both orders");
  tHeld.push_back(l); l->held = true;
}
static IOLock *IOLockAlloc() { return new IOLock; }
static void IOLockFree(IOLock *l) { std::lock_guard<std::mutex> g(gOrderLock); if (l->held) { puts("lock freed while held"); abort(); } std::erase_if(gOrder, [l](auto &e) { return e.first == l || e.second == l; }); delete l; }
static void IOLockLock(IOLock *l) { for (IOLock *h : tHeld) if (h == l) { puts("lock taken twice by one thread"); abort(); } if (!gThreads && l->held) { puts("hangs: lock held"); abort(); } l->m.lock(); took(l); }
static bool IOLockTryLock(IOLock *l) { for (IOLock *h : tHeld) if (h == l) return false; if (!l->m.try_lock()) return false; took(l); return true; }
static void IOLockUnlock(IOLock *l) { if (tHeld.empty() || std::erase(tHeld, l) != 1) { puts("lock let go by one who has it not"); abort(); } l->held = false; l->m.unlock(); }

// Calls that come later. ONCE: never beside itself. Anything else that happens at a time (coreaudiod's cycles, the kernel's termination) is a call too.
typedef void *thread_call_param_t; typedef void (*thread_call_func_t)(thread_call_param_t, thread_call_param_t);
enum thread_call_priority_t { THREAD_CALL_PRIORITY_HIGH, THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_PRIORITY_USER, THREAD_CALL_PRIORITY_LOW, THREAD_CALL_PRIORITY_KERNEL_HIGH };
enum { THREAD_CALL_OPTIONS_ONCE = 1 };
struct thread_call { std::function<void()> what; int group = 0; bool waits = false, runs = false; uint64_t due = 0, runDue = 0; std::condition_variable cv; std::thread t; };
typedef thread_call *thread_call_t;
static std::recursive_mutex gCallLock; static std::vector<thread_call *> gCalls; static std::atomic<bool> gQuit { false };
static std::function<uint64_t(thread_call *)> gLate;      // how much later than wished a call comes, in ticks
static std::mutex gThreadCallLock;
static thread_call_t newCall(std::function<void()> what, int priority = 0)
{
  auto *c = new thread_call; c->what = std::move(what); c->group = priority;
  std::lock_guard<std::recursive_mutex> g(gCallLock); gCalls.push_back(c);
  if (gThreads) c->t = std::thread([c] {
    std::unique_lock<std::mutex> l(gThreadCallLock);
    while (!gQuit) {
      if (!c->waits) { c->cv.wait_for(l, std::chrono::milliseconds(20)); continue; }
      const uint64_t now = mach_absolute_time();
      if (now < c->due) { c->cv.wait_for(l, std::chrono::nanoseconds(c->due - now)); continue; }
      c->waits = false; c->runs = true; l.unlock(); c->what(); l.lock(); c->runs = false; c->cv.notify_all();
    }
  });
  return c;
}
static thread_call_t thread_call_allocate_with_options(thread_call_func_t f, thread_call_param_t p, thread_call_priority_t pri, uint32_t options) { if (options != THREAD_CALL_OPTIONS_ONCE) abort(); return newCall([f, p] { f(p, nullptr); }, pri); }
static bool thread_call_enter_delayed(thread_call_t c, uint64_t due)
{
  if (gThreads) { std::lock_guard<std::mutex> g(gThreadCallLock); const bool was = c->waits; c->waits = true; c->due = due; c->cv.notify_all(); return was; }
  const bool was = c->waits; c->waits = true; c->due = due; c->runDue = due + (gLate ? gLate(c) : 0); return was;
}
static bool thread_call_enter(thread_call_t c) { return thread_call_enter_delayed(c, mach_absolute_time()); }
static bool thread_call_cancel_wait(thread_call_t c)
{
  if (!gThreads) { const bool was = c->waits; c->waits = false; return was; }
  std::unique_lock<std::mutex> l(gThreadCallLock); const bool was = c->waits; c->waits = false; c->cv.wait(l, [c] { return !c->runs; }); return was;
}
static void (*gMoved)(uint64_t) = nullptr;                // the time went on: the DMA reads
static bool (*gBlocked)(thread_call *) = nullptr;         // it would wait for a lock that this one thread holds
static uint64_t gEvents = 0;
static void setNow(uint64_t t) { if (t > gNow) { if (gMoved) gMoved(t); gNow = t; } }
static void passTicks(uint64_t n)
{
  const uint64_t to = gNow + n;
  for (;;) {
    thread_call *c = nullptr;
    for (thread_call *i : gCalls) if (i->waits && !i->runs && i->runDue <= to && (!c || i->runDue < c->runDue) && !(gBlocked && gBlocked(i))) c = i;
    if (!c) break;
    setNow(c->runDue); c->waits = false; c->runs = true; gEvents++; c->what(); c->runs = false;
  }
  setNow(to);
}
static void pass(double seconds) { passTicks(toTicks(seconds)); }
static void IOSleep(unsigned ms) { for (IOLock *l : tHeld) (void)l; if (gThreads) std::this_thread::sleep_for(std::chrono::milliseconds(ms)); else pass(ms / 1000.0); }

// Objects, counted.
static std::atomic<long> gObjects { 0 };
struct OSMetaClass {
  const void *a = nullptr, *b = nullptr; const OSMetaClass *link; const char *name; struct OSObject *(*make)() = nullptr;      // the superclass is the third word, as in the kernel
  constexpr OSMetaClass(const char *n, const OSMetaClass *up, struct OSObject *(*m)() = nullptr) : link(up), name(n), make(m) {}
  const OSMetaClass *getSuperClass() const { return link; }
  static const OSMetaClass *getMetaClassWithName(const struct OSSymbol *);
};
#define OSDeclareDefaultStructors(c) public: c() = default; static const OSMetaClass *const metaClass; const OSMetaClass *getMetaClass() const override { return metaClass; } private:
#define OSDefineMetaClassAndStructors(c, s) static OSMetaClass c##Meta(#c, s::metaClass, []() -> OSObject * { return new c; }); const OSMetaClass *const c::metaClass = &c##Meta; static const bool c##Known = (knownClasses().push_back(&c##Meta), true);
static std::vector<const OSMetaClass *> &knownClasses() { static std::vector<const OSMetaClass *> v; return v; }
#define OSDynamicCast(t, p) dynamic_cast<t *>(p)
#define OSTypeAlloc(t) new t
#define OSSafeReleaseNULL(p) do { if (p) (p)->release(); (p) = nullptr; } while (0)
struct OSObject {
  mutable std::atomic<int> refs { 1 };
  OSObject() { gObjects++; } virtual ~OSObject() { gObjects--; }
  virtual const OSMetaClass *getMetaClass() const { return nullptr; }
  virtual void free() { delete this; }
  void retain() const { refs++; }
  void release() const { const int was = refs--; if (was < 1) { puts("released once too often"); abort(); } if (was == 1) const_cast<OSObject *>(this)->free(); }
};
struct OSString : OSObject { std::string s; static OSString *withCString(const char *t) { auto *o = new OSString; o->s = t; return o; } };
struct OSSymbol : OSString { static const OSSymbol *withCString(const char *t) { auto *o = new OSSymbol; o->s = t; return o; } bool isEqualTo(const char *t) const { return s == t; } };
const OSMetaClass *OSMetaClass::getMetaClassWithName(const OSSymbol *n) { for (auto *m : knownClasses()) if (n->s == m->name) return m; return nullptr; }
struct OSNumber : OSObject { uint64_t v = 0; unsigned bits = 0; static OSNumber *withNumber(uint64_t v, unsigned bits) { auto *o = new OSNumber; o->v = bits == 64 ? v : v & 0xffffffff; o->bits = bits; return o; } uint32_t unsigned32BitValue() const { return uint32_t(v); } };
struct OSBoolean : OSObject { bool v; explicit OSBoolean(bool b) : v(b) {} void free() override { puts("a boolean was let go of"); abort(); } };
static OSBoolean *const kOSBooleanTrue = new OSBoolean(true), *const kOSBooleanFalse = new OSBoolean(false);
struct OSArray : OSObject { std::vector<OSObject *> v; static OSArray *withCapacity(unsigned) { return new OSArray; } bool setObject(OSObject *o) { o->retain(); v.push_back(o); return true; } ~OSArray() { for (auto *o : v) o->release(); } };
struct OSDictionary : OSObject {
  std::map<std::string, OSObject *> v; static OSDictionary *withCapacity(unsigned) { return new OSDictionary; }
  bool setObject(const char *k, OSObject *o) { o->retain(); auto &at = v[k]; if (at) at->release(); at = o; return true; }
  OSObject *getObject(const char *k) const { auto i = v.find(k); return i == v.end() ? nullptr : i->second; }
  ~OSDictionary() { for (auto &e : v) e.second->release(); }
};
struct IORegistryEntry : OSObject {
  std::mutex pm; OSDictionary *p = OSDictionary::withCapacity(0); ~IORegistryEntry() { p->release(); }
  void setProperty(const char *k, OSObject *o) { std::lock_guard<std::mutex> g(pm); p->setObject(k, o); }
  void setProperty(const char *k, const char *s) { OSString *o = OSString::withCString(s); setProperty(k, o); o->release(); }
  OSObject *look(const char *k) const { return p->getObject(k); }
  uint64_t number(const char *k) { std::lock_guard<std::mutex> g(pm); auto *n = dynamic_cast<OSNumber *>(p->getObject(k)); return n ? n->v : ~0ull; }
  bool isTrue(const char *k) { std::lock_guard<std::mutex> g(pm); return p->getObject(k) == kOSBooleanTrue; }
  void setName(const char *) {}
};
struct IOPMPowerState { unsigned long v[12]; }; enum { kIOPMPowerStateVersion1 = 1, kIOPMPowerOn = 2 };
struct IOUserClient;
static std::mutex gTreeLock; static thread_call_t gReaper = nullptr; static std::vector<struct IOService *> gDying; static std::atomic<bool> gNeverEnds { false };
struct IOService : IORegistryEntry {
  static const OSMetaClass *const metaClass;
  IOService *provider = nullptr; std::vector<IOService *> clients; std::atomic<bool> inactive { false };
  virtual bool init(OSDictionary * = nullptr) { return true; }
  virtual bool start(IOService *) { return true; }
  virtual IOReturn newUserClient(task_t, void *, UInt32, OSDictionary *, IOUserClient **);
  virtual IOReturn callPlatformFunction(const OSSymbol *, bool, void *, void *, void *, void *) { return kIOReturnUnsupported; }
  virtual OSObject *getProperty(const char *k) const { return look(k); }
  virtual IOReturn setProperties(OSObject *) { return kIOReturnUnsupported; }
  virtual void systemWillShutdown(IOOptionBits) {}
  void PMinit() {} void PMstop() {} void joinPMtree(IOService *) {} IOReturn registerPowerDriver(IOService *, IOPMPowerState *, unsigned long) { return kIOReturnSuccess; }
  void registerService() {}
  bool attach(IOService *to) { std::lock_guard<std::mutex> g(gTreeLock); if (to->inactive) return false; provider = to; to->retain(); retain(); to->clients.push_back(this); return true; }
  void detach(IOService *from) { { std::lock_guard<std::mutex> g(gTreeLock); if (provider != from) return; provider = nullptr; std::erase(from->clients, this); } from->release(); release(); }
  IOService *getProvider() const { std::lock_guard<std::mutex> g(gTreeLock); return provider; }
  bool isInactive() const { return inactive; }
  // As the kernel does it: at once inactive with all that hangs on it, taken apart from the leaves by a thread of its own.
  bool terminate() { mark(); if (gReaper) thread_call_enter_delayed(gReaper, mach_absolute_time() + gPerSecond / 500); return true; }
  void mark() { std::vector<IOService *> c; { std::lock_guard<std::mutex> g(gTreeLock); c = clients; if (!inactive.exchange(true)) { retain(); gDying.push_back(this); } } for (auto *i : c) i->mark(); }
  static IOService *getResourceService() { static IOService *r = new IOService; return r; }
};
static constexpr OSMetaClass kServiceMeta("IOService", nullptr); const OSMetaClass *const IOService::metaClass = &kServiceMeta;
static IOService *getPMRootDomain() { return nullptr; }
static void reap()
{
  if (gNeverEnds) return;
  std::vector<IOService *> d; { std::lock_guard<std::mutex> g(gTreeLock); d.swap(gDying); }
  for (size_t left = d.size(), before = left + 1; left && left < before;) { before = left; for (auto *&s : d) if (s) { bool leaf; { std::lock_guard<std::mutex> g(gTreeLock); leaf = s->clients.empty(); } if (leaf) { if (auto *p = s->getProvider()) s->detach(p); s->release(); s = nullptr; left--; } } }
  std::erase(d, nullptr); if (!d.empty()) { std::lock_guard<std::mutex> g(gTreeLock); gDying.insert(gDying.end(), d.begin(), d.end()); }
}
struct IOMemoryDescriptor : OSObject { uint8_t *at = nullptr; uint64_t bytes = 0; void free() override { memset(at, 0xee, bytes); std::free(at); delete this; } uint64_t getLength() const { return bytes; } };
struct IOBufferMemoryDescriptor : IOMemoryDescriptor {
  static IOBufferMemoryDescriptor *inTaskWithOptions(task_t, IOOptionBits, uint64_t n, uint64_t align) { auto *m = new IOBufferMemoryDescriptor; m->bytes = n; m->at = static_cast<uint8_t *>(aligned_alloc(align, (n + align - 1) / align * align)); memset(m->at, 0xa5, n); return m; }
  void *getBytesNoCopy() { return at; }
};
struct IOExternalMethodArguments { const uint64_t *scalarInput; uint32_t scalarInputCount; const void *structureInput; uint32_t structureInputSize; uint64_t *scalarOutput; uint32_t scalarOutputCount; };
struct IOExternalMethodDispatch;
static std::atomic<int> gPorts { 0 };
struct FakeTask { bool entitled, platform; };
static FakeTask gHost = { true, true }; static thread_local task_t tTask = &gHost; static task_t current_task() { return tTask; }      // whose thread it is
struct IOUserClient : IOService {
  static const OSMetaClass *const metaClass;
  virtual IOReturn clientClose() { return kIOReturnUnsupported; }
  virtual IOReturn externalMethod(uint32_t, IOExternalMethodArguments *, IOExternalMethodDispatch *, OSObject *, void *) { return kIOReturnUnsupported; }
  virtual IOReturn clientMemoryForType(UInt32, IOOptionBits *, IOMemoryDescriptor **) { return kIOReturnUnsupported; }
  virtual IOReturn registerNotificationPort(mach_port_t, UInt32, io_user_reference_t) { return kIOReturnUnsupported; }
  static void releaseNotificationPort(mach_port_t p) { if (!p) abort(); gPorts--; }
  static OSObject *copyClientEntitlement(task_t t, const char *n) { if (strcmp(n, "com.apple.private.audio.driver-host") || !t->entitled) return nullptr; auto *b = OSNumber::withNumber(1, 32); return b; }
};
static constexpr OSMetaClass kClientMeta("IOUserClient", &kServiceMeta); const OSMetaClass *const IOUserClient::metaClass = &kClientMeta;
static OSMetaClass gFamilyDevice("IOAudio2Device", &kServiceMeta), gFamilyClient("IOAudio2DeviceUserClient", &kClientMeta);
static const bool gFamilyKnown = (knownClasses().push_back(&gFamilyDevice), knownClasses().push_back(&gFamilyClient), true);
static int task_get_platform_binary(task_t t) { return t->platform; }
static uint32_t gKextLoads = 0; static int OSKextLoadKextWithIdentifier(const char *n) { gKextLoads += !strcmp(n, "com.apple.iokit.IOAudio2Family"); return 0; }
IOReturn IOService::newUserClient(task_t, void *, UInt32, OSDictionary *, IOUserClient **handler)
{
  auto *name = dynamic_cast<OSString *>(look("IOUserClientClass")); if (!name) return kIOReturnUnsupported;
  for (auto *m : knownClasses()) if (name->s == m->name && m->make) {
    auto *c = dynamic_cast<IOUserClient *>(m->make()); if (!c->attach(this)) { c->release(); return kIOReturnUnsupported; }
    if (!c->start(this)) { c->detach(this); c->release(); return kIOReturnUnsupported; }
    *handler = c; return kIOReturnSuccess;
  }
  return kIOReturnUnsupported;
}
static thread_local const char *tName = "coreaudiod"; static void proc_selfname_(char *b, int n) { strlcpy(b, tName, size_t(n)); }
#define proc_selfname proc_selfname_
static int proc_selfpid() { return 77; }
static std::mutex gSentLock; static std::vector<std::vector<uint8_t>> gSent;
static int mach_msg_send_from_kernel(mach_msg_header_t *h, uint32_t n) { std::lock_guard<std::mutex> g(gSentLock); if (h->msgh_size != n) abort(); gSent.push_back({ reinterpret_cast<uint8_t *>(h), reinterpret_cast<uint8_t *>(h) + n }); return 0; }
static uint32_t gBootArgument = 1; static bool PE_parse_boot_argn(const char *n, void *to, int size) { if (strcmp(n, "t30-audio") || size != 4) abort(); memcpy(to, &gBootArgument, 4); return true; }
static void *IOMallocZeroData(size_t n) { return calloc(1, n); } static void IOFreeData(void *p, size_t) { free(p); }
struct sysctl_req { const void *newptr = nullptr; int in = 0; std::string out; };
struct sysctl_oid { const char *name; int (*handler)(sysctl_oid *, void *, int, sysctl_req *); };
static std::vector<sysctl_oid *> gOids; static void sysctl_register_oid(sysctl_oid *o) { gOids.push_back(o); }
#define SYSCTL_OID_MANUAL(parent, nbr, nm, kind, a1, a2, handler, fmt, descr) static sysctl_oid sysctl_##parent##_##nm = { #nm, handler }
#define OID_AUTO 0
static int sysctl_handle_int(sysctl_oid *, int *v, int, sysctl_req *r) { r->out = std::to_string(*v); if (r->newptr) *v = r->in; return 0; }
static int sysctl_handle_string(sysctl_oid *, char *t, size_t, sysctl_req *r) { r->out = t; return r->newptr ? EPERM : 0; }

// ==== the invented hardware ====
// A DMA reads ring 2 whenever it likes, also while the engine writes there. That is meant so, and the only thing that the thread sanitizer shall not judge.
__attribute__((noinline, no_sanitize("thread"))) static uint32_t dmaReads(const volatile uint32_t *p) { return *p; }
struct Tablet {
  std::mutex m;
  bool power = false, dl1 = false, gain = false, codec = false, amps = false;
  bool noBegin = false, noLoud = false, noOff = false, stuck = false; int garbage = 0;      // faults. garbage: so many readings of the position are nonsense
  int stepResult = 1; double stepSeconds = 0.05; bool stepLoud = false;
  double ppm = 0; uint32_t burst = 16; uint64_t read = 0, from = 0; double parts = 0;      // DMA: frames read since it runs, the time of the last look
  alignas(16384) uint32_t ring[49152] = {};
  bool record = false; std::vector<uint32_t> played; uint64_t firstPlayed = 0;
  uint32_t begins = 0, louds = 0, offs = 0, cuts = 0, wrongUse = 0, looks = 0, mostSound = 0; int32_t loudest = 0; uint64_t lastHeard = 0, heard = 0; std::string bad;
  std::function<void(const char *)> during;
  void wrong(const char *what) { wrongUse++; bad = what; }
  // for the reviewers' findings
  unsigned offMs = 0; double codecMs = 15; std::function<void()> duringOff; bool mayPlay = true, sick = false; uint32_t wells = 0, watches = 0, nows = 0, onAfterCut = 0; uint64_t cutAt = 0;
  void ampsOn() { amps = true; if (cutAt && !dl1) onAfterCut++; }
  bool audible() const { return dl1 && gain && codec && amps; }
  // The DMA goes on to the time t and takes what is in the ring at that moment.
  void advance(uint64_t t)
  {
    if (!dl1) { from = t; return; }
    if (t <= from) return;
    if (!stuck) {
      parts += double(t - from) * 48000.0 * (1 + ppm * 1e-6) / double(gPerSecond);
      const uint64_t to = uint64_t(parts) / burst * burst;
      for (; read < to; read++) {
        const uint32_t v = dmaReads(&ring[read % 49152]);
        if (record) played.push_back(v);
        const int32_t l = abs(int16_t(v & 0xffff)), r = abs(int16_t(v >> 16)); if (l > loudest) loudest = l; if (r > loudest) loudest = r;
        if (v && audible()) { lastHeard = t; heard++; }
      }
    }
    from = t;
  }
  uint32_t sound() const { uint32_t n = 0; for (uint32_t v : ring) n += v != 0; return n; }
  void start() { dl1 = true; read = 0; parts = 0; from = mach_absolute_time(); }
};
static Tablet *W;
static void movedTo(uint64_t t) { if (W) W->advance(t); }

// ==== the drivers ====
#define private public
#include "T30AudioModel.h"
#include "T30AudioDevice.h"
#include "T30AudioDevice.cpp"
#include "T30Audio.cpp"
#undef private
using namespace t30audio;

// ==== an invented coreaudiod ====
// It does what is known of the real one: opens, maps, starts, reads the time page twice until equal, and writes each buffer of 512 frames before its first frame is
// kSafety away from being taken. It also judges the clock: the time line may never jump.
struct Coreaudiod {
  FakeTask task { true, true }; T30AudioClient *client = nullptr; TimePage *page = nullptr; uint32_t *ring = nullptr; IOMemoryDescriptor *mapped[2] = {};
  bool noService = false, noClient = false;                // the sandbox says no to the service, to the client
  bool playing = false, writing = true; uint64_t next = 0, seed = 0, written = 0; thread_call_t cycle = nullptr; double worstJump = 0; bool first = true; uint64_t lastSample = 0, lastHost = 0, stampSeen = 0;
  int32_t level = 16000; std::recursive_mutex own;      // its cycle runs on another thread than its calls
  uint32_t signal(uint64_t f) const { const int16_t v = int16_t(lrint(level * sin(double(f) * 2 * M_PI * 1000 / 48000))); return uint32_t(uint16_t(v)) * 0x10001u; }
  Coreaudiod() { cycle = newCall([this] { turn(); }); }
  ~Coreaudiod() { if (cycle) cycle->waits = false; }
  IOReturn open()
  {
    if (!gDevice) return kIOReturnOffline;
    const auto granted = [] { auto *g = dynamic_cast<OSString *>(gDevice->getProperty("NativeSandboxGrantProcess")); return g && g->s == tName; };
    if (!granted() && noService) return kIOReturnNotPermitted;
    struct As { task_t was = tTask; ~As() { tTask = was; } } as; tTask = &task;
    IOUserClient *c = nullptr; const IOReturn r = gDevice->newUserClient(&task, &task, 0, nullptr, &c);
    if (r) return r;
    if (!granted() && noClient) { c->clientClose(); c->release(); return kIOReturnNotPermitted; }      // as is_io_service_open_extended does it
    client = static_cast<T30AudioClient *>(c); return 0;
  }
  IOReturn port() { gPorts++; const IOReturn r = client->registerNotificationPort(0x1234, 0, 5); if (r) gPorts--; return r; }      // the kernel lets go of a port that was refused
  IOReturn map()
  {
    IOOptionBits o = 1; IOReturn r = client->clientMemoryForType(0, &o, &mapped[0]); if (r) return r;
    r = client->clientMemoryForType(0x10000001, &o, &mapped[1]); if (r) return r;
    page = reinterpret_cast<TimePage *>(mapped[0]->at); ring = reinterpret_cast<uint32_t *>(mapped[1]->at);
    ok(mapped[0]->bytes >= 0x28 && mapped[1]->bytes == 7680 * 4, "sizes of the shared memory");
    return 0;
  }
  IOReturn call(uint32_t s, std::vector<uint64_t> in = {}, uint64_t *out = nullptr, const void *st = nullptr, uint32_t n = 0) { uint64_t o = 99; IOExternalMethodArguments a = { in.data(), uint32_t(in.size()), st, n, &o, out ? 1u : 0u }; const IOReturn r = client->externalMethod(s, &a, nullptr, nullptr, nullptr); if (out) *out = o; return r; }
  void stamp(uint64_t &s, uint64_t &h) { uint64_t s2, h2; do { s = __atomic_load_n(&page->sample, __ATOMIC_ACQUIRE); h = __atomic_load_n(&page->host, __ATOMIC_ACQUIRE); s2 = __atomic_load_n(&page->sample, __ATOMIC_ACQUIRE); h2 = __atomic_load_n(&page->host, __ATOMIC_ACQUIRE); } while (s != s2 || h != h2); }
  double frame(uint64_t now) { uint64_t s, h; stamp(s, h); return double(s) + (double(now) - double(h)) * 48000 / double(gPerSecond); }
  IOReturn play()
  {
    std::lock_guard<std::recursive_mutex> g(own);
    const IOReturn r = call(10); if (r) return r;
    const uint64_t s = __atomic_load_n(&page->seed, __ATOMIC_ACQUIRE); seed = s; first = true;
    playing = true; next = uint64_t(std::max(0.0, frame(mach_absolute_time()))) + 480 + 512; thread_call_enter_delayed(cycle, mach_absolute_time());
    return 0;
  }
  void turn()
  {
    std::lock_guard<std::recursive_mutex> g(own);
    if (!playing) return;
    const uint64_t now = mach_absolute_time(); uint64_t s, h; stamp(s, h);
    if (!first && s != lastSample) {                        // a new stamp against what the last one foretold
      const double jump = fabs((double(h) - double(lastHost)) * 48000 / double(gPerSecond) - double(s - lastSample)) / 48; stampSeen++;
      if (jump > worstJump) worstJump = jump;
      if (!gThreads) ok(s > lastSample && h > lastHost && s % 7680 == 0, "a time stamp went back or is not at the ring's beginning: %llu at %llu after %llu at %llu", (unsigned long long)s, (unsigned long long)h, (unsigned long long)lastSample, (unsigned long long)lastHost);
    }
    first = false; lastSample = s; lastHost = h;
    if (writing) for (uint32_t i = 0; i < 512; i++) __atomic_store_n(ring + (next + i) % 7680, signal(next + i), __ATOMIC_RELAXED);
    written = next + 512; __atomic_store_n(&page->writeEnd, written, __ATOMIC_RELAXED);
    next += 512;
    // its next buffer when that is 512 + kSafety frames away
    const double due = double(h) + (double(next) - 992 - double(s)) * double(gPerSecond) / 48000;
    thread_call_enter_delayed(cycle, due > double(now) ? uint64_t(due) : now + gPerSecond / 1000);
  }
  IOReturn halt() { std::lock_guard<std::recursive_mutex> g(own); playing = false; return call(11); }
  IOReturn hog(uint32_t pid, bool direct = false)
  {
    auto *h = OSDictionary::withCapacity(1); auto *n = OSNumber::withNumber(pid, 32); h->setObject("exclusive access owner", n); n->release(); const task_t was = tTask; tTask = &task;
    const IOReturn r = direct ? gDevice->setProperties(h) : client->setProperties(h); tTask = was; h->release(); return r;
  }
  void unmap() { for (auto *&m : mapped) OSSafeReleaseNULL(m); page = nullptr; ring = nullptr; }
  // The process is gone: no stop, no thanks. The kernel closes the client and lets go of everything.
  void die() { std::lock_guard<std::recursive_mutex> g(own); playing = false; if (client) { client->clientClose(); client->release(); client = nullptr; } unmap(); }
};
static T30Audio *D;
static int sysctl(int v) { sysctl_req r; r.newptr = &r; r.in = v; return gOids[0]->handler(gOids[0], nullptr, 0, &r); }
static std::string state() { sysctl_req r; gOids[1]->handler(gOids[1], nullptr, 0, &r); return r.out; }
static int lastResult() { sysctl_req r; gOids[0]->handler(gOids[0], nullptr, 0, &r); return atoi(r.out.c_str()); }
static bool has(const std::string &s, const char *what) { return s.find(what) != s.npos; }

// A tablet that has just started. The driver's one object lives for good, so each scene takes a new one and forgets the old.
struct Scene {
  Tablet t; long objects;
  Scene()
  {
    W = &t; owner = nullptr; gOids.clear(); gCalls.clear(); gLog.clear(); gSent.clear(); gLate = nullptr; gNeverEnds = false; gPorts = 0; gDying.clear();
    gReaper = newCall(reap); gMoved = movedTo; gBlocked = [](thread_call *c) { return D && c == D->worker && D->slow->held; };
    const_cast<OSMetaClass *>(T30AudioDevice::metaClass)->link = IOService::metaClass; const_cast<OSMetaClass *>(T30AudioClient::metaClass)->link = IOUserClient::metaClass;
    IOService::getResourceService();
    t.from = gNow; D = new T30Audio; ok(D->start(IOService::getResourceService()), "the driver starts"); objects = gObjects;
  }
  // Nothing may be left of what the scene made.
  void empty(const char *when)
  {
    ok(gObjects == objects, "%s: %ld objects are left", when, long(gObjects) - objects); ok(gPorts == 0, "%s: %d ports are left", when, int(gPorts));
    ok(!D->engine.running && !D->users.count, "%s: somebody still plays", when); ok(!t.sound(), "%s: sound is left in ring 2", when);
    ok(!t.wrongUse, "%s: hardware used wrongly, %s", when, t.bad.c_str());
  }
  ~Scene() { W = nullptr; gMoved = nullptr; }
};
static const uint8_t *entry(OSArray *a, uint32_t id, OSDictionary *&d) { d = nullptr; for (auto *o : a->v) { auto *c = dynamic_cast<OSDictionary *>(o); if (dynamic_cast<OSNumber *>(c->getObject("control ID"))->v == id) d = c; } return nullptr; }
static uint64_t in(OSDictionary *d, const char *k) { auto *n = d ? dynamic_cast<OSNumber *>(d->getObject(k)) : nullptr; return n ? n->v : ~0ull; }

// ==== the tests ====
static void testPosition()
{
  for (uint64_t rate : { 24000000ull, 13000000ull, 1000000000ull }) {
    const Clock c { rate }; Random rnd(rate);
    // 100,000 readings at uneven times, some of them after more than a turn: the count is what was played, to the 4 frames of the register and the burst
    Position p; uint64_t t = 12345; double real = 700; ok(p.begin(uint32_t(real) * 4, t), "begin"); uint64_t worst = 0;
    for (int i = 0; i < 100000; i++) {
      const uint64_t step = c.ms(1 + rnd.below(i % 1000 ? 60 : 5000)); t += step; real += double(step) * 48000 / double(rate) * 1.0003;
      const uint64_t f = uint64_t(real); const bool good = p.update(uint32_t(f % kOutFrames) * 4, t, c);
      if (!good || p.total > f || f - p.total > 4) { ok(false, "reading %d: %llu instead of %llu", i, (unsigned long long)p.total, (unsigned long long)f); return; }
      worst = std::max(worst, f - p.total);
    }
    ok(p.total > 1ull << 27 && worst <= 4 && !p.wrong, "position over many turns, %llu frames", (unsigned long long)p.total);
  }
  const Clock c { 24000000 };
  { Position p; p.total = (1ull << 32) - 100; p.readAt = p.movedAt = 1000; const uint32_t at = uint32_t(p.total % kOutFrames); ok(p.update((at + 240) % kOutFrames * 4, 1000 + c.ms(5), c) && p.total == (1ull << 32) + 140, "past 2^32 frames"); }
  { Position p; p.begin(4000, 1000); ok(!p.update(kOutFrames * 4, 2000, c) && !p.update(~0u, 2000, c) && p.wrong == 2 && p.total == 1000, "outside the ring counts for nothing"); }
  { Position p; p.begin(4000, 1000); ok(!p.update(4000 - 64, 1000 + c.ms(5), c) && p.total == 1000, "backwards counts for nothing"); ok(p.update(4000 + 1920, 1000 + c.ms(10), c) && p.total == 1480, "and the next good one makes up for it"); }
  { Position p; p.begin(0, 0); uint64_t t = 0; bool early = false; for (int i = 0; i < 12; i++) { t += c.ms(5); p.update(0, t, c); early |= p.stalled(t, c); } ok(!early, "standing for 60 ms is no stall yet"); t += c.ms(5); p.update(0, t, c); ok(p.stalled(t, c), "standing for 65 ms is"); }
  { Position p; p.begin(0, 0); uint64_t t = 0; for (int i = 0; i < 1000; i++) { t += c.ms(5); p.update(0, t, c); } ok(p.total == 0, "a standing DMA is not taken for whole turns"); }
  { Position p; p.begin(0, 0); ok(p.update(2400 * 4, c.ms(50), c) && !p.stalled(c.ms(50), c) && p.total == 2400, "a tick that is 50 ms late is no stall"); }
}

static void testStamps()
{
  // 24 hours, a tick every 5 ms, some up to 50 ms late. Without hardware: every stamp exact. With it: the hardware's clock wrong by ppm, read in bursts, and read late.
  for (uint64_t rate : { 24000000ull, 13000000ull, 1000000000ull }) for (double ppm : { 0.0, 100.0, -100.0, 900.0 }) for (bool measured : { false, true }) {
    if (!measured && ppm != 0.0) continue;
    if (measured && rate != 24000000 && ppm != -100.0) continue;
    const Clock c { rate }; Random rnd(uint64_t(ppm + 2000)); Stamps s; const uint64_t zero = 5000000000ull; s.begin(zero);
    uint64_t t = zero, last = 0, lastHost = zero, count = 0; double worst = 0, worstStep = 0; const double speed = 48000 * (1 + (measured ? ppm * 1e-6 : 0)) / double(rate); const uint64_t end = zero + rate * 86400;
    while (t < end) {
      t += c.ms(5) + (rnd.below(100) ? rnd.below(uint32_t(c.ms(1))) : rnd.below(uint32_t(c.ms(45))));
      const uint64_t f = measured ? uint64_t(double(t - zero) * speed) / 16 * 16 : s.frameAt(t, c);
      if (!s.passed(f, t, measured, c)) continue;
      count++;
      if (s.sample % kInFrames || s.sample <= last || s.host <= lastHost || s.host > t) { ok(false, "stamp %llu after %llu", (unsigned long long)s.sample, (unsigned long long)last); return; }
      const double truth = double(zero) + double(s.sample) / speed, off = fabs(double(s.host) - truth) / double(rate) * 1e6;
      if (count > 40 && off > worst) worst = off;            // us
      worstStep = std::max(worstStep, fabs(double(s.host - lastHost) - double(s.sample - last) * double(rate) / 48000) / double(rate) * 1e6);
      last = s.sample; lastHost = s.host;
    }
    ok(count + 1 >= uint64_t(86400 * 6.25 * (1 + ppm * 1e-6)) && count <= uint64_t(86400 * 6.25 * (1 + ppm * 1e-6)) + 1, "%llu stamps in 24 hours", (unsigned long long)count);
    ok(worst < (measured ? 1000 : 0.2), "24 h, %.0f ppm, clock %llu, %s: worst stamp %.2f us off", ppm, (unsigned long long)rate, measured ? "measured" : "exact", worst);
    ok(worstStep <= (!measured ? 0.2 : ppm > 500 ? 1000 : 251), "one stamp to the next: %.2f us", worstStep);
  }
  { const Clock c { 24000000 }; Stamps s; s.begin(100); ok(s.passed(kInFrames * 5 + 10, 100 + c.ticks(kInFrames * 5 + 10), false, c) && s.sample == kInFrames * 5 && s.host == 100 + c.ticks(kInFrames * 5), "nobody came for five turns: one stamp, for the last"); }
  { const Clock c { 24000000 }; Stamps s; s.begin(100); ok(s.passed(kInFrames * 5 + 10, 100 + c.ticks(kInFrames * 5 + 10), true, c) && s.sample == kInFrames * 5 && s.host == 100 + c.ticks(kInFrames * 5), "the same with the hardware's position"); }
  { const Clock c { 13000000 }; ok(c.ticks(48000ull * 86400 * 3650) == 13000000ull * 86400 * 3650 && c.frames(13000000ull * 86400 * 3650) == 48000ull * 86400 * 3650, "ten years do not overflow"); }
}

static double decibel(double a) { return 20 * log10(a); }
// Low shelf of 252 Hz, -12 dB, Q 0.7, calculated from its analogue form and not from the coefficients. w: the frequency, 1 at 252 Hz
static double shelfGain(double f)
{
  const double g = pow(10, -12 / 40.0), q = 0.7, w = tan(M_PI * f / 48000) / tan(M_PI * 252 / 48000), m = sqrt(g) * w / q;
  return g * hypot(g - w * w, m) / hypot(1 - g * w * w, m);
}
static void testChain()
{
  const double at[] = { -58, -40, -17, 0 }; const int where[] = { 1, 20, 60, 100 };
  for (int p = 1; p <= 100; p++) { int i = 0; while (i < 2 && p > where[i + 1]) i++; const double want = at[i] + (at[i + 1] - at[i]) * (p - where[i]) / (where[i + 1] - where[i]); ok(fabs(decibel(double(kVolume[p]) / kOne) - want) < 0.001 && kVolume[p] > kVolume[p - 1], "volume %d %%: %.3f dB instead of %.3f", p, decibel(double(kVolume[p]) / kOne), want); }
  ok(!kVolume[0] && kVolume[100] == kOne, "the curve's ends");
  // tones through the whole chain at 100 %: the level is peak/full scale, less what a second order Butterworth takes at 300 Hz
  for (double f : { 50.0, 100.0, 300.0, 1000.0, 8000.0, 20000.0 }) {
    Chain c; c.setPeak(kPeakMost); c.setVolume(100, false); c.restart(); c.open = true; c.fadeIn(1);
    double sum = 0; for (int i = 0; i < 96000; i++) { const Frame o = c.next({ int16_t(lrint(20000 * sin(i * 2 * M_PI * f / 48000))), 0 }); if (i >= 48000) sum += double(o.l) * o.l; if (o.r) { ok(false, "left sound came out right"); break; } }
    const double got = sqrt(sum / 48000 * 2), k = tan(M_PI * f / 48000) / tan(M_PI * 300 / 48000), want = 20000 * kPeakMost / 32768.0 * k * k / sqrt(1 + k * k * k * k) * shelfGain(f);
    ok(fabs(got - want) < 1.0 + want * 0.002, "%.0f Hz: %.2f instead of %.2f", f, got, want);
  }
  // the worst that can come in never gets above the limit, and the limiter does it, not the clamp
  for (int peak : { 328, int(kPeakPlay), int(kPeakMost) }) for (int kind = 0; kind < 6; kind++) {
    Random rnd(uint64_t(kind + 1)); Chain c; c.setPeak(peak); c.setVolume(100, false); c.restart(); c.open = true; int most = 0;
    for (int i = 0; i < 200000; i++) {
      const int16_t a = kind == 0 ? 32767 : kind == 1 ? (i / 24 % 2 ? 32767 : -32768) : kind == 2 ? int16_t(rnd.next()) : kind == 3 ? (i / 80 % 2 ? -32768 : 32767) : kind == 4 ? (rnd.below(2) ? 32767 : -32768) : int16_t(i % 9973 ? 0 : -32768);
      if (!(rnd.next() % 5000)) c.setVolume(rnd.below(101), !rnd.below(9));
      const Frame o = c.next({ a, int16_t(~a) }); most = std::max({ most, abs(o.l), abs(o.r) });
    }
    ok(most <= peak && (!kind || most > peak / 4), "peak %d, signal %d: %d came out", peak, kind, most); ok(!c.clamped, "peak %d, signal %d: the clamp had to help %u times", peak, kind, c.clamped); ok(c.loudest == most, "the loudest sample is counted");
  }
  { Chain c; c.setPeak(32767); ok(c.peak == kPeakMost, "nobody gets a limit above -2 dBFS"); c.peak = 32767; c.setVolume(100, false); c.restart(); c.open = true; int most = 0; for (int i = 0; i < 9000; i++) { const Frame o = c.next({ int16_t(i / 24 % 2 ? 32767 : -32767), 0 }); most = std::max(most, abs(o.l)); } ok(most == kPeakMost && c.clamped, "even a wrong limit ends at the clamp (%d)", most); }
  { Chain c; c.setVolume(100, false); c.restart(); c.open = true; for (int i = 0; i < 10000; i++) c.next({ int16_t(20000 * sin(i * .1)), 12345 }); int n = 0, zeros = 0; while (n < 48000 && zeros < 4000) { const Frame o = c.next({ 0, 0 }); zeros = o.l || o.r ? 0 : zeros + 1; n++; } ok(n - zeros < 2400, "silence in is silence out after %d frames", n - zeros); }
  { Chain c; c.setVolume(100, false); c.restart(); for (int i = 0; i < 9000; i++) { const Frame o = c.next({ 32767, -32768 }); if (o.l || o.r) { ok(false, "sound before the amplifiers are ready"); break; } } ok(c.fade == 0, "the fade waits for them"); }
  // fade: 50 ms from nothing, never a step up of more than the fade allows; volume: no step
  { Chain c; c.setPeak(kPeakMost); c.setVolume(100, false); c.restart(); c.open = true; double early = 0, full = 0; for (int i = 0; i < 4800; i++) { const Frame o = c.next({ int16_t(i / 6 % 2 ? 30000 : -30000), 0 }); if (i < 240) early = std::max(early, fabs(double(o.l))); if (i > 2400) full = std::max(full, fabs(double(o.l))); } ok(early < full * 0.11 && early > 0, "fade in: %.0f in the first 5 ms, %.0f in the end", early, full); }
  { Chain c; c.setPeak(kPeakMost); c.setVolume(100, false); c.restart(); c.open = true; c.fadeIn(1); int32_t before = c.volume, worst = 0; c.setVolume(0, false); for (int i = 0; i < 300; i++) { c.next({ 1000, 1000 }); worst = std::max(worst, before - c.volume); before = c.volume; } ok(c.volume == 0 && worst < kOne / 200, "volume goes down in small steps (%d)", worst); c.setVolume(55, true); for (int i = 0; i < 300; i++) c.next({ 1, 1 }); ok(c.volume == 0, "muted"); c.setVolume(55, false); for (int i = 0; i < 300; i++) c.next({ 1, 1 }); ok(c.volume == kVolume[55], "and back"); c.setVolume(4000, false); ok(c.target == kOne, "more than 100 %% is 100 %%"); }
}

// The engine with the invented DMA, tick by tick. lateMs: how late some ticks come. What the DMA has read must be, frame for frame, what the chain makes of what was written.
struct Bench {
  Tablet t; Engine e; alignas(16384) uint32_t in[kInFrames] = {}; TimePage page = {}; uint64_t now = 1000; uint64_t written = 0; uint32_t most = 0; bool writes = true;
  static uint32_t signal(uint64_t f) { const uint16_t a = uint16_t(int(f * 7919 % 24001) - 12000), b = uint16_t(int(f * 104729 % 20011) - 10000); return a | uint32_t(b) << 16; }
  explicit Bench(double ppm = 0) { gPerSecond = 24000000; gNow = now; e.clock.perSecond = gPerSecond; t.ppm = ppm; t.record = true; e.attach(in, &page); e.chain.setVolume(100, false); }
  uint32_t bytes() { return uint32_t(t.read % kOutFrames) * 4; }
  void go(double ms) { now += uint64_t(ms * 24000); t.advance(now); gNow = now; }
  // macOS has written everything up to T + kSafety at this moment, by its own reckoning
  void write() { if (!writes) return; const uint64_t to = page.sample + e.clock.frames(now - page.host) + kSafety + 200; if (written + kInFrames < to) written = to - kInFrames; for (; written < to; written++) in[written % kInFrames] = signal(written); }
  Tick tick() { const uint32_t b = bytes(); const Tick r = e.tick(now, t.dl1 ? &b : nullptr); most = std::max(most, uint32_t(e.end - e.position.total)); return r; }
  void stop() { const uint32_t b = bytes(); e.stop(now, t.dl1 ? &b : nullptr); }
  void begin() { e.start(now); written = 0; write(); }
  bool join() { e.out = t.ring; if (!t.dl1) { t.start(); t.from = now; } const bool r = e.join(bytes(), now); e.open(true); return r; }
};
static void testRings()
{
  // Ticks of 5 ms, some late but within the lead: nothing is lost, over both rings' ends many times, whatever the hardware's clock does.
  for (double ppm : { 0.0, 200.0, -200.0 }) for (double late : { 0.0, 4.0, 12.0 }) {
    Random rnd(uint64_t(late + 3)); auto b = std::make_unique<Bench>(ppm); b->begin(); for (int i = 0; i < 37; i++) { b->go(5); b->write(); b->tick(); }
    ok(b->join(), "the hardware joins"); const uint64_t from = b->e.done, base = uint64_t(int64_t(from) - b->e.shift + kLead); uint32_t worstSound = 0; int n = 0;
    for (; n < 2000; n++) { b->write(); b->go(5 + (rnd.below(4) ? 0 : late * rnd.below(100) / 100)); b->write(); if (b->tick() != Tick::Again) break; if (n % 50 == 0) worstSound = std::max(worstSound, b->t.sound()); }
    ok(n == 2000 && !b->e.lost && !b->e.holes && b->e.joined, "ppm %.0f late %.0f: %llu frames lost", ppm, late, (unsigned long long)b->e.lost);
    ok(b->most <= kLead && worstSound <= kLead + 16, "ppm %.0f: %u frames ahead of the DMA, %u with sound in ring 2", ppm, b->most, worstSound);
    Chain c; c.setVolume(100, false); c.restart(); c.open = true; uint64_t wrong = 0, compared = 0, f = from;
    for (uint64_t p = 0; p < b->t.played.size(); p++) { const uint32_t want = p < base ? 0 : packed(c.next(unpacked(Bench::signal(f++)))); compared++; wrong += b->t.played[p] != want; }
    ok(!wrong && compared > 9 * 48000, "ppm %.0f late %.0f: %llu of %llu frames are not the right ones", ppm, late, (unsigned long long)wrong, (unsigned long long)compared);
  }
  // Late by more than the lead: a hole of zeros, never old sound, the time line and all later frames right.
  for (double late : { 25.0, 50.0, 200.0, 1500.0, 5000.0 }) {
    auto b = std::make_unique<Bench>(30); b->begin(); b->join(); const uint64_t base = uint64_t(int64_t(b->e.done) - b->e.shift + kLead); std::vector<uint32_t> want; Chain c; c.setVolume(100, false); c.restart(); c.open = true;
    for (int i = 0; i < 200; i++) { b->go(5); b->write(); b->tick(); }
    const uint64_t heldTo = b->e.end; const double before = double(b->e.done) - double(b->now) * 48000 / 24e6; b->go(late); b->write(); const Tick r = b->tick();
    ok(r == Tick::Again && b->e.joined, "%.0f ms late is no stall", late); ok(b->e.lost >= uint64_t((late - 20) * 48) && b->e.lost <= uint64_t(late * 48 + 8) && b->e.hole + b->e.holes, "%.0f ms late: %llu frames lost", late, (unsigned long long)b->e.lost);
    ok(fabs(double(b->e.done) - double(b->now) * 48000 / 24e6 - before) < 40 + late * 0.01, "%.0f ms late: the time line goes on", late);
    // everything in ring 2 is now within the next 20 ms
    uint32_t outside = 0; for (uint32_t i = 0; i < kOutFrames; i++) { const uint32_t ahead = uint32_t((i + kOutFrames - b->t.read % kOutFrames) % kOutFrames); outside += b->t.ring[i] && ahead >= kLead; } ok(!outside, "%.0f ms late: %u old frames are left in ring 2", late, outside);
    // the hole is zeros (after more than a second the last 20 ms come once a turn: nobody was there to clear them)
    if (late < 1000) { uint32_t n = 0; for (uint64_t p = heldTo; p < b->e.position.total; p++) n += b->t.played[p] != 0; ok(!n, "%.0f ms late: %u frames in the hole are not zero", late, n); }
    for (int i = 0; i < 100; i++) { b->go(5); b->write(); b->tick(); } ok(b->e.holes == 1, "%.0f ms late: one hole", late); (void)base;
    // from the hole on every input frame comes out at its own time: correlate the last 100 ms with what was written
    uint32_t same = 0, all = 0; for (uint64_t p = b->t.played.size() - 4800; p < b->t.played.size(); p++) { const uint64_t f = uint64_t(int64_t(p) + b->e.shift - kLead); const int a = int16_t(b->t.played[p]), s = int16_t(Bench::signal(f)); if (abs(s) > 8000) { all++; same += (a < 0) == (s < 0); } } ok(same > all * 95 / 100, "%.0f ms late: later frames are at their places (%u of %u)", late, same, all);
  }
  // macOS dies: what is in ring 1 plays once and never again.
  { auto b = std::make_unique<Bench>(); b->begin(); b->join(); for (int i = 0; i < 100; i++) { b->go(5); b->write(); b->tick(); } b->writes = false; const size_t at = b->t.played.size(); for (int i = 0; i < 400; i++) { b->go(5); b->tick(); } size_t last = at; for (size_t p = at; p < b->t.played.size(); p++) if (b->t.played[p]) last = p; ok(last - at < 160 * 48, "macOS writes no more: %zu ms until silence", (last - at) / 48); uint32_t n = 0; for (uint32_t v : b->in) n += v != 0; ok(!n && !b->t.sound(), "both rings are empty"); }
  // We die: the DMA goes round. At most 20 ms of each 1024 sound.
  { auto b = std::make_unique<Bench>(); b->begin(); b->join(); for (int i = 0; i < 300; i++) { b->go(5); b->write(); b->tick(); } const size_t at = b->t.played.size(); b->go(10240); uint32_t n = 0; for (size_t p = at; p < b->t.played.size(); p++) n += b->t.played[p] != 0; ok(n > 0 && n <= 11 * kLead, "a dead kernel: %u of %zu frames sound", n, b->t.played.size() - at); }
  // A stop: down to zero within the lead without a jump, ring 2 cleared, the ticks end by themselves. And a start while the last sound still runs out.
  { auto b = std::make_unique<Bench>(); b->e.chain.setPeak(kPeakMost); b->begin(); b->join(); for (int i = 0; i < 100; i++) { b->go(5); b->write(); b->tick(); } b->stop(); const size_t at = b->t.played.size(); int n = 0; for (; n < 50; n++) { b->go(5); if (b->tick() == Tick::Idle) break; } ok(n >= 3 && n < 6 && !b->t.sound(), "after a stop the ticks end (%d)", n); int early = 0, end = 0; for (size_t p = at; p < b->t.played.size(); p++) { const int v = abs(int16_t(b->t.played[p])); if (p < at + 200) early = std::max(early, v); if (p >= at + 860) end = std::max(end, v); } ok(early > 5 * end && end < early / 5, "it fades: %d, then %d", early, end); }
  { auto b = std::make_unique<Bench>(); b->begin(); b->join(); for (int i = 0; i < 100; i++) { b->go(5); b->write(); b->tick(); } const uint64_t seed = b->page.seed; b->stop(); b->go(5); b->tick(); ok(b->e.content(), "still something in ring 2"); b->begin(); ok(b->page.seed == seed + 1 && b->page.sample == 0 && b->page.host == b->now, "a new start: new seed, time 0 is now"); b->go(5); ok(b->join(), "joins while the old sound runs out"); for (int i = 0; i < 200; i++) { b->write(); b->go(5); b->write(); if (b->tick() != Tick::Again) ok(false, "ticks end"); } ok(!b->e.lost && b->t.sound() <= kLead && b->most <= kLead, "and plays"); }
  // The very tick that joins is late, and the DMA has only just begun: the frames since the last tick belong to places before the DMA's first one. (Unsigned, those were places
  // near 2^64, and clearing up to there held the lock for ever. Found by the group threads.)
  for (double late : { 5.0, 19.0, 21.0, 30.0, 50.0, 400.0 }) for (double dma : { 0.0, 0.4, 3.0, 18.0 }) {
    auto b = std::make_unique<Bench>(); b->begin(); for (int i = 0; i < 20; i++) { b->go(5); b->write(); b->tick(); }
    b->go(late); b->e.out = b->t.ring; b->t.start(); b->t.from = b->now; b->go(dma); b->write(); ok(b->join(), "joins"); b->tick();
    const bool sane = b->e.end - b->e.clean <= kOutFrames && b->e.end <= b->e.position.total + kLead; ok(sane, "joined %.0f ms late, %.1f ms after the DMA began: sound from %llu to %llu", late, dma, (unsigned long long)b->e.clean, (unsigned long long)b->e.end); if (!sane) continue;
    for (int i = 0; i < 40; i++) { b->write(); b->go(5); b->write(); ok(b->tick() == Tick::Again, "goes on"); } ok(b->t.sound() && b->t.sound() <= kLead && b->most <= kLead, "and plays"); b->e.leave(); ok(!b->t.sound() && !b->e.content(), "and ends");
  }
  // The hardware goes: the time goes on by the host clock from the same place.
  { auto b = std::make_unique<Bench>(300); b->begin(); for (int i = 0; i < 10; i++) { b->go(5); b->write(); b->tick(); } b->join(); for (int i = 0; i < 1000; i++) { b->go(5); b->write(); b->tick(); } b->t.stuck = true; Tick r = Tick::Again; int n = 0; for (; n < 100 && r == Tick::Again; n++) { b->go(5); b->write(); r = b->tick(); } ok(r == Tick::Stalled && n >= 12 && n <= 14, "a standing DMA is seen after %d ms", n * 5); const uint64_t t = b->e.done; b->e.leave(); ok(!b->t.sound() && !b->e.joined && !b->e.chain.open, "all sound out of ring 2"); b->tick(); ok(b->e.done - t > 12 * 200 && b->e.done - t < 15 * 240, "the time makes up for the standstill: %llu frames", (unsigned long long)(b->e.done - t)); const uint64_t d = b->e.done, s = b->page.sample; for (int i = 0; i < 200; i++) { b->go(5); b->write(); ok(b->tick() == Tick::Again, "goes on"); } ok(b->e.done - d >= 47990 && b->e.done - d <= 48010 && b->page.sample > s, "a second is a second: %llu", (unsigned long long)(b->e.done - d)); }
  // The register says nonsense now and then.
  { Random rnd(5); auto b = std::make_unique<Bench>(); b->begin(); b->join(); bool good = true; for (int i = 0; i < 3000; i++) { b->go(5); b->write(); const uint32_t bad = rnd.below(2) ? 0xffffffff : uint32_t((b->t.read + 20000 + rnd.below(20000)) % kOutFrames) * 4, b1 = b->bytes(); good &= b->e.tick(b->now, i % 7 ? &b1 : &bad) == Tick::Again; } ok(good && b->e.position.wrong > 400 && !b->e.lost, "nonsense from the register is passed over: %u times, %llu lost", b->e.position.wrong, (unsigned long long)b->e.lost); }
  // 24 hours are already over when the hardware comes; and 2^32 frames go by while it plays.
  { auto b = std::make_unique<Bench>(50); b->begin(); b->now += 24000000ull * 89478 - 24000 * 100; gNow = b->now; b->t.from = b->now; b->tick(); ok(b->e.done < 1ull << 32, "shortly before 2^32 frames"); b->join(); for (int i = 0; i < 1000; i++) { b->write(); b->go(5); b->write(); b->tick(); } ok(b->e.done > 1ull << 32 && b->e.joined && b->t.sound() && !(b->e.holes), "a day later: %llu", (unsigned long long)b->e.done); }
  // users
  { Users u; User a, b, c; bool first; ok(!u.start(a, first), "no device, no start"); a.session = b.session = u.attach(); ok(u.start(a, first) && first && u.start(a, first) && !first && u.count == 1, "twice started counts once"); ok(u.start(b, first) && !first, "a second client"); ok(!u.stop(c) && u.count == 2, "who has not started can not stop"); ok(!u.stop(a) && !u.stop(a) && u.count == 1, "nor stop twice"); ok(u.close(b) && !u.start(b, first) && !u.count, "closed is closed"); u.start(a, first); u.detach(); ok(!u.stop(a) && !u.start(a, first), "the device is gone"); c.session = u.attach(); ok(u.start(c, first) && first && !u.close(a) && !u.close(b) && u.count == 1, "late ends of the old ones do not touch the new"); }
}

// ---- the drivers without sound: what a 60 gives
static void playSilently(Scene &s, Coreaudiod &a, double seconds)
{
  ok(!a.open() && !a.port() && !a.map() && !a.play(), "coreaudiod opens and plays");
  const uint64_t t0 = gNow; pass(seconds);
  const double want = double(gNow - t0) * 48000 / double(gPerSecond);
  ok(fabs(a.frame(gNow) - want) < 2, "the time line after %.1f s: %.1f instead of %.1f", seconds, a.frame(gNow), want);
  ok(a.worstJump < 0.001, "no jump in the silent clock (%.4f ms)", a.worstJump); ok(a.stampSeen >= uint64_t(seconds * 6) - 1, "%llu stamps", (unsigned long long)a.stampSeen);
  ok(gDevice->isTrue("is running"), "is running");
}
static void testDevice()
{
  for (uint64_t rate : { 24000000ull, 13000000ull, 1000000000ull }) {
    gPerSecond = rate; Scene s; ok(!s.t.begins && !s.t.offs && !gDevice && gOids.size() == 2, "nothing at boot"); ok(has(state(), "nothing done yet") && lastResult() == 0, "the text before anything");
    { Coreaudiod a; ok(sysctl(60) == 0 && lastResult() == 1, "60"); ok(!s.t.begins && !s.t.louds, "60 leaves the hardware alone"); playSilently(s, a, 10);
      ok(D->engine.sounding > 400000 && !D->engine.lost, "the frames were taken: %llu", (unsigned long long)D->engine.sounding); ok(has(state(), "output: there, 1 playing, clock of the timer"), "text: %s", state().c_str());
      ok(!a.halt(), "stop"); ok(!gDevice->isTrue("is running"), "is not running"); pass(0.02); const uint64_t e = gEvents; pass(5); ok(gEvents - e < 20, "no timer when nobody plays (%llu)", (unsigned long long)(gEvents - e));
      ok(!a.play() && a.seed == 2, "again, with a new seed %llu", (unsigned long long)a.seed); pass(1); a.die(); pass(1); }
    ok(sysctl(0) == 0 && t30AudioGone() && !gDevice, "0 takes the device away"); pass(1); s.empty("the simple life");
  }
  gPerSecond = 24000000;
  // commands
  { Scene s; for (int v : { -1, 6, 8, 59, 62, 1000 }) ok(sysctl(v) == EINVAL, "command %d", v); ok(sysctl(0) == 0, "0 with nothing there"); ok(sysctl(60) == 0 && sysctl(60) == 0, "60 twice"); auto *was = gDevice; ok(gDevice == was && sysctl(61) == EBUSY && lastResult() == -1, "61 needs a new device"); ok(sysctl(0) == 0 && sysctl(61) == 0 && sysctl(60) == 0 && sysctl(0) == 0, "0, 61, 60, 0"); for (int i = 0; i < 20; i++) ok(sysctl(60) == 0 && sysctl(0) == 0, "on and off, %d", i); pass(1); s.empty("on and off"); ok(gKextLoads > 20 && T30AudioDevice::metaClass->getSuperClass() == &gFamilyDevice && T30AudioClient::metaClass->getSuperClass() == &gFamilyClient, "our classes hang under the family's"); }
  { Scene s; gBootArgument = 0; auto *d = new T30Audio; owner = nullptr; ok(!d->start(IOService::getResourceService()), "t30-audio=0: stays out"); gBootArgument = 1; d->release(); owner = D; }
  { Scene s; std::string n = gFamilyDevice.name; gFamilyDevice.name = "else"; ok(sysctl(60) == EIO && has(state(), "IOAudio2Family's classes") && !gDevice, "without the family no device"); gFamilyDevice.name = "IOAudio2Device"; ok(sysctl(60) == 0 && sysctl(0) == 0, "and later with it"); s.empty("no family"); }
  // what macOS reads
  { Scene s; Coreaudiod a; sysctl(60); ok(!a.open(), "open"); for (IORegistryEntry *e : { static_cast<IORegistryEntry *>(gDevice), static_cast<IORegistryEntry *>(a.client) }) {
      ok(dynamic_cast<OSString *>(e->look("device UID"))->s == "T30Speaker" && dynamic_cast<OSString *>(e->look("device name"))->s == "Speaker", "names"); ok(e->number("io buffer frame size") == 7680 && e->number("output safety offset") == 480 && e->number("output latency") == 960 && e->number("sample rate") == 48000ull << 32 && e->number("transport type") == 0x626c746e, "numbers");
      auto *st = dynamic_cast<OSArray *>(e->look("output streams")); ok(st && st->v.size() == 1 && !e->look("input streams"), "one stream, out"); auto *f = dynamic_cast<OSDictionary *>(dynamic_cast<OSDictionary *>(st->v[0])->getObject("current format")); ok(in(f, "bytes per frame") == 4 && in(f, "channels per frame") == 2 && in(f, "bits per channel") == 16 && in(f, "format ID") == 0x6c70636d && in(f, "format flags") == 12, "its format");
      auto *cs = dynamic_cast<OSArray *>(e->look("controls")); OSDictionary *v, *m, *src; entry(cs, 1, v); entry(cs, 2, m); entry(cs, 3, src); ok(cs->v.size() == 3 && in(v, "class") == 0x766c6d65 && in(v, "base class") == 0x6c65766c && in(m, "class") == 0x6d757465 && in(m, "base class") == 0x746f676c && in(v, "maximum value") == 100 && in(m, "maximum value") == 1 && in(src, "value") == 0x6973706b, "controls"); auto *range = dynamic_cast<OSDictionary *>(dynamic_cast<OSArray *>(v->getObject("range map"))->v[0]); ok(in(range, "integer steps") == 100 && int64_t(in(range, "start db value")) == -(60ll << 32) && int64_t(in(range, "db per step")) * 100 <= 60ll << 32 && int64_t(in(range, "db per step")) * 100 > (60ll << 32) - (1 << 16), "range map"); }
    a.port(); uint64_t o = 0; ok(!a.call(2, { 1, 55 }, &o) && o == 55 && D->percent == 55 && D->engine.chain.target == kVolume[55], "volume 55"); OSDictionary *v; entry(dynamic_cast<OSArray *>(gDevice->look("controls")), 1, v); ok(in(v, "value") == 55, "and can be read"); ok(!a.call(2, { 2, 1 }, &o) && o == 1 && D->mute && D->engine.chain.target == 0, "mute");
    ok(gSent.size() == 2, "two notices"); if (gSent.size() == 2) { uint32_t w[16]; memcpy(w, gSent[0].data(), 64); ok(gSent[0].size() == 64 && w[7] == 1 && w[8] == 1 && w[9] == 0x6376616c && w[10] == 55 && w[2] == 0x1234, "the notice as macOS reads it"); }
    for (std::vector<uint64_t> bad : std::vector<std::vector<uint64_t>> { { 1, 101 }, { 1, ~0ull }, { 2, 2 }, { 3, 0 }, { 0, 0 }, { 1ull << 32 | 1, 5 }, { 1 }, {} }) ok(a.call(2, bad) == kIOReturnBadArgument, "a wrong control"); ok(D->percent == 55 && D->mute, "changes nothing");
    int64_t r = 48000ll << 32; ok(!a.call(4, {}, nullptr, &r, 8), "48 kHz"); r = 44100ll << 32; ok(a.call(4, {}, nullptr, &r, 8) == kIOReturnUnsupported && a.call(4) == kIOReturnUnsupported, "no other rate"); struct { int64_t rate; uint32_t v[8]; } f = { 48000ll << 32, { 0x6c70636d, 12, 4, 1, 4, 2, 16, 0 } }; ok(!a.call(5, { 1 }, nullptr, &f, 40) && a.call(5, { 1 }, nullptr, &f, 39) == kIOReturnBadArgument && a.call(5, { 1 }) == kIOReturnBadArgument, "the one format"); f.v[6] = 32; ok(a.call(5, { 1 }, nullptr, &f, 40) == kIOReturnUnsupported, "no other"); ok(!a.call(3) && !a.call(6) && !a.call(12) && a.call(7) == kIOReturnUnsupported, "the rest");
    IOOptionBits op; IOMemoryDescriptor *md; ok(a.client->clientMemoryForType(1, &op, &md) == kIOReturnBadArgument && a.client->clientMemoryForType(0x10000002, &op, &md) == kIOReturnBadArgument, "no other memory"); auto *h = OSDictionary::withCapacity(1); auto *n = OSNumber::withNumber(77, 32); h->setObject("exclusive access owner", n); n->release(); ok(!a.client->setProperties(h) && gDevice->number("exclusive access owner") == 77, "hog"); h->release(); gPorts++; ok(a.client->registerNotificationPort(5, 1, 0) == kIOReturnBadArgument, "another type of port"); gPorts--; a.port(); ok(gPorts == 1, "an exchanged port is let go of"); a.die(); sysctl(0); sysctl(60); ok(D->percent == 55 && D->mute, "the volume lives on"); sysctl(0); pass(1); s.empty("reading"); }
  // who may
  { Scene s; sysctl(60); for (int i = 0; i < 3; i++) { Coreaudiod a; a.task = { i == 1, i == 2 }; ok(a.open() == kIOReturnNotPrivileged, "no entitlement, or not Apple's"); } T30AudioDoor d; t30AudioDoor(d); ok(d.refused == 3 && !d.let, "refused and counted"); sysctl(0); s.empty("strangers"); }
  { Scene s; sysctl(60); Coreaudiod a; a.noService = true; ok(a.open() == kIOReturnNotPermitted, "the sandbox refuses the service"); ok(has(state(), "asked 1 let in 0 refused 0"), "it can be seen: %s", state().c_str()); a.noService = false; a.noClient = true; ok(a.open() == kIOReturnNotPermitted, "the sandbox refuses the client"); ok(has(state(), "let in 1 refused 0 closed 1 unused 1"), "it can be seen: %s", state().c_str()); a.noService = true; sysctl(0); sysctl(61); ok(!a.open() && !a.map() && !a.play(), "61 gets past it"); tName = "evil"; ok(!gDevice->getProperty("NativeSandboxGrantProcess"), "the driver gives the grant to nobody else"); Coreaudiod e; e.noService = true; ok(e.open() == kIOReturnNotPermitted, "but only coreaudiod"); e.noService = false; e.task.entitled = false; ok(e.open() == kIOReturnNotPrivileged, "and never without the entitlement"); tName = "coreaudiod"; a.die(); sysctl(0); pass(1); s.empty("sandbox"); }
  // coreaudiod dies, and the device is taken away, after each of its steps and at many times of its playing; a new coreaudiod comes before the old one's end is seen
  for (int step = 0; step < 24; step++) for (int how = 0; how < 4; how++) {
    Scene s; Coreaudiod a, b; sysctl(60);
    if (step > 0) a.open();
    if (step > 1) a.port();
    if (step > 2) a.map();
    if (step > 3) a.play();
    if (step > 4) pass(0.0013 * (step - 4) * (step - 4));
    if (how == 0) a.die();                                                          // dies, then 0
    if (how == 1) { ok(sysctl(0) == 0, "0 at step %d", step); if (a.client && step > 3) ok(a.play() == kIOReturnOffline && !D->engine.running, "no start on a device that is gone"); if (a.client && step > 3) { a.call(2, { 1, 99 }); ok(D->percent != 99, "nor a volume"); } a.die(); }
    if (how == 2) { ok(!b.open() && !b.map() && !b.play(), "a second one"); pass(0.05); a.die(); ok(D->users.count == 1 && D->engine.running, "the old one's end does not stop the new"); const double f = b.frame(gNow); pass(1); ok(fabs(b.frame(gNow) - f - 48000) < 2 && b.worstJump < 0.001, "its time goes on"); ok(gDevice->isTrue("is running"), "it runs"); b.halt(); ok(!D->engine.running && !gDevice->isTrue("is running"), "and it can stop"); b.die(); }
    if (how == 3) { sysctl(0); sysctl(60); ok(!b.open() && !b.map() && !b.play(), "the next device"); pass(0.02); a.die(); ok(D->users.count == 1 && D->engine.running, "a client of the last device can not stop it"); pass(0.5); ok(b.stampSeen > 1, "time stamps"); ok(b.ring != a.ring, "its own memory"); b.die(); }
    ok(sysctl(0) == 0, "0 in the end"); pass(1); s.empty("a death"); ok(!D->ticking, "no timer is left");
  }
  { Scene s; Coreaudiod a; sysctl(60); a.open(); a.port(); a.map(); a.play(); a.client->clientClose(); a.client->clientClose(); ok(!D->engine.running && gPorts == 0, "closed twice"); ok(a.play() == kIOReturnOffline && !a.call(11), "a start after the close (another thread was in between)"); gPorts++; ok(a.client->registerNotificationPort(7, 0, 0) == kIOReturnNotOpen, "a port after the close"); gPorts--; a.die(); sysctl(0); pass(1); s.empty("closed twice"); }
  { Scene s; Coreaudiod a; sysctl(60); a.open(); a.map(); a.play(); gNeverEnds = true; ok(sysctl(0) == EIO && has(state(), "still ending"), "the kernel does not finish"); ok(sysctl(60) == EBUSY, "no second device beside it"); ok(!D->engine.running && !D->engine.in, "its memory is let go of all the same"); a.die(); gNeverEnds = false; gDevice->terminate(); ok(sysctl(0) == 0 && sysctl(60) == 0 && sysctl(0) == 0, "later it does"); pass(1); s.empty("slow end"); }
  // a timer that comes late, up to 50 ms, and now and then much later: the clock does not care
  { Scene s; Coreaudiod a; sysctl(60); Random rnd(9); gLate = [&](thread_call *c) -> uint64_t { return c == D->timer ? toTicks(rnd.below(3) ? 0 : rnd.below(500) / 10000.0) : 0; }; playSilently(s, a, 30); ok(!D->engine.lost && D->lateTicks > 100, "late ticks: %u, lost %llu", D->lateTicks, (unsigned long long)D->engine.lost); gLate = nullptr; a.die(); sysctl(0); pass(1); s.empty("late"); }
}

// ---- with the invented hardware: a 7
static void ready(Scene &s) { for (int i = 1; i <= 5; i++) ok(sysctl(i) == 0, "step %d: %s", i, state().c_str()); ok(!s.t.amps && !s.t.codec && !s.t.dl1, "the steps end with everything off"); }
static void testHardware()
{
  gPerSecond = 24000000;
  { Scene s; ok(sysctl(7) == EPERM && sysctl(2) == EPERM && sysctl(5) == EPERM, "not without the steps before"); ok(sysctl(1) == 0 && sysctl(3) == EPERM && sysctl(2) == 0 && sysctl(3) == 0, "in their order"); s.t.stepResult = 0; ok(sysctl(4) == EIO, "a bad 4"); s.t.stepResult = 1; ok(sysctl(5) == EPERM && sysctl(4) == 0 && sysctl(5) == 0, "must be made good first"); s.t.stepResult = 0; ok(sysctl(2) == EIO && sysctl(4) == EPERM && sysctl(7) == EPERM, "a bad 2 takes back all after it"); s.t.stepResult = 1; s.t.noOff = true; ok(sysctl(2) == EIO && has(state(), "did not say that it is off"), "an amplifier that does not go off: no command"); ok(sysctl(0) == EIO && has(state(), "NOT OFF"), "and 0 says so"); s.t.noOff = false; ok(sysctl(0) == 0, "until it does"); }
  { Scene s; s.t.noOff = true; ok(sysctl(60) == 0, "a 60 needs no amplifier that nobody has used"); s.t.noOff = false; ok(sysctl(0) == 0, "0"); pass(1); s.empty("60 alone"); }
  { Scene s; for (int i = 1; i < 5; i++) sysctl(i); s.t.stepLoud = true; s.t.stepSeconds = 20; const uint64_t t = gNow; double cutAt = 0; s.t.during = [&](const char *) { if (s.t.cuts && !cutAt && gNow - t > gPerSecond) cutAt = double(gNow - t) / gPerSecond; }; const uint32_t cuts = s.t.cuts; sysctl(5); ok(s.t.cuts > cuts && double(gNow - t) / gPerSecond < 3.3, "a step 5 that does not end is cut after 3 s (%.2f)", double(gNow - t) / gPerSecond); ok(!s.t.amps, "off"); }
  // playing
  for (double ppm : { 0.0, 150.0, -150.0 }) {
    Scene s; ready(s); s.t.ppm = ppm; Coreaudiod a; ok(sysctl(7) == 0, "7"); pass(1); ok(!s.t.begins && !s.t.amps, "nobody plays: nothing is on"); a.open(); a.port(); a.map(); const uint64_t t = gNow; ok(!a.play() && gNow == t, "a start does not wait for the hardware"); pass(0.3); ok(s.t.audible() && D->engine.joined, "it is loud after 0.3 s"); a.call(2, { 1, 100 }); pass(20);
    ok(s.t.heard > 19 * 45000 && !D->engine.lost, "heard %llu frames, lost %llu", (unsigned long long)s.t.heard, (unsigned long long)D->engine.lost); ok(s.t.loudest <= kPeakPlay && s.t.loudest > kPeakPlay / 4, "never above the limit: %d", s.t.loudest); ok(a.worstJump < 0.27, "ppm %.0f: the clock changes softly (%.3f ms)", ppm, a.worstJump);
    const double drift = (a.frame(gNow) - double(D->engine.position.total) - double(D->engine.shift)); ok(fabs(drift) < 300, "macOS's time is the hardware's (%.0f frames)", drift); ok(has(state(), "clock of the hardware") && has(state(), "hardware: loud"), "text: %s", state().c_str());
    a.halt(); pass(0.06); ok(!s.t.sound() && gNow - s.t.lastHeard > toTicks(0.03) && !D->ticking, "silent after a stop"); ok(s.t.amps, "still on for a moment"); a.play(); pass(0.2); ok(s.t.begins == 1 && gNow - s.t.lastHeard < toTicks(0.01), "a quick start finds it on"); a.halt(); pass(2); ok(s.t.amps, "2 s"); pass(2); ok(!s.t.amps && !s.t.codec && !s.t.dl1, "all off some seconds later");
    a.play(); pass(1); ok(s.t.begins == 2 && s.t.audible(), "and on again"); const uint64_t dead = gNow; a.die(); pass(1); ok(s.t.lastHeard - dead < toTicks(0.025), "coreaudiod dies: silent after %.1f ms", double(s.t.lastHeard - dead) / 24000); ok(sysctl(0) == 0 && !s.t.amps, "0"); pass(1); s.empty("playing");
  }
  { Scene s; ready(s); Coreaudiod a; sysctl(7); a.open(); a.map(); a.play(); a.call(2, { 1, 100 }); pass(1); a.writing = false; const uint64_t t = gNow; pass(2); ok(s.t.lastHeard - t < toTicks(0.16), "coreaudiod hangs: silent after %.0f ms", double(s.t.lastHeard - t) / 24000); a.die(); sysctl(0); s.empty("hanging"); }
  // faults: whatever fails, macOS's clock goes on without a jump and everything is off
  for (int fault = 0; fault < 5; fault++) {
    Scene s; ready(s); Coreaudiod a; sysctl(7); s.t.noBegin = fault == 0; s.t.noLoud = fault == 1; a.open(); a.map(); a.play(); a.call(2, { 1, 100 }); pass(2); const uint64_t t = gNow; const uint32_t cuts = s.t.cuts;
    if (fault == 2) s.t.stuck = true;
    if (fault == 3) s.t.garbage = 1000000;
    if (fault == 4) { gLate = [&](thread_call *c) -> uint64_t { return c == D->timer ? toTicks(5) : 0; }; pass(0.02); gLate = nullptr; }      // the timer hangs for 5 s
    pass(1); ok(!s.t.amps && !s.t.codec && !s.t.dl1 && !s.t.sound(), "fault %d: everything is off", fault); if (fault > 1) ok(s.t.cuts > cuts && (s.t.lastHeard < t || s.t.lastHeard - t < toTicks(0.2)), "fault %d: cut after %.0f ms", fault, double(int64_t(s.t.lastHeard - t)) / 24000);
    pass(9); ok(fabs(a.frame(gNow) - a.frame(t) - double(gNow - t) / 500) < 400, "fault %d: the time goes on", fault); ok(a.worstJump < 3.0, "fault %d: jump %.3f ms", fault, a.worstJump); ok(D->failed && has(state(), "GAVE UP") && D->engine.running, "fault %d: it says so and macOS plays on", fault); const uint32_t n = s.t.begins; a.halt(); a.play(); pass(1); ok(s.t.begins == n, "fault %d: no second try by itself", fault); s.t.noBegin = s.t.noLoud = s.t.stuck = false; s.t.garbage = 0; ok(sysctl(7) == 0, "a new 7"); pass(1); ok(s.t.audible() && D->engine.joined, "fault %d: gone, it plays again", fault); a.die(); sysctl(0); pass(1); s.empty("a fault");
  }
  { Scene s; ready(s); Coreaudiod a; sysctl(7); a.open(); a.map(); a.play(); a.call(2, { 1, 100 }); pass(1); const uint32_t c = s.t.cuts; Random rnd(4); gLate = [&](thread_call *k) -> uint64_t { return k == D->timer && !rnd.below(10) ? toTicks(rnd.below(451) / 10000.0) : 0; }; pass(30); gLate = nullptr; ok(s.t.cuts == c && s.t.audible() && !D->failed && D->engine.holes > 5, "ticks up to 50 ms late cut nothing (%llu holes, %llu frames)", (unsigned long long)D->engine.holes, (unsigned long long)D->engine.lost); ok(a.worstJump < 0.27, "nor move the clock (%.3f)", a.worstJump); a.die(); sysctl(0); s.empty("late with sound"); }
  // coreaudiod dies, starts again or is gone while the hardware comes up or goes down
  for (int at = 0; at < 5; at++) for (int what = 0; what < 3; what++) {
    Scene s; ready(s); Coreaudiod a, b; sysctl(7); a.open(); a.map(); b.open(); b.map(); int n = 0; bool done = false; s.t.during = [&](const char *) { if (n++ != at * 3 || done) return; done = true; if (what == 0) a.die(); if (what == 1) { a.halt(); a.play(); } if (what == 2) { b.play(); a.die(); } };
    a.play(); pass(6); const bool plays = what != 0; ok(done && s.t.audible() == plays && D->engine.running == plays, "event %d in the middle of moment %d", what, at); s.t.during = nullptr; a.die(); b.die(); pass(4); ok(!s.t.amps && !s.t.dl1, "off in the end"); sysctl(0); pass(1); s.empty("in the middle");
  }
  // the louder levels: written out here, one after the other, each only after the one before has sounded clean
  { const int most[] = { 1036, 3276, 10362, 26031 }; Scene s; ok(sysctl(71) == EPERM, "71 without the steps"); ready(s); for (int v : { 71, 72, 73 }) ok(sysctl(v) == EPERM, "%d before a 7", v);
    Coreaudiod a; ok(!sysctl(7), "7"); a.open(); a.map(); a.call(2, { 1, 100 }); pass(1); ok(sysctl(71) == EPERM, "nobody has played yet"); ok(!sysctl(7), "7 again"); a.play(); a.call(2, { 1, 100 });
    for (int i = 0; i < 4; i++) {
      if (i) { if (i < 3) ok(sysctl(71 + i) == EPERM, "no level is left out"); s.t.loudest = 0; ok(!sysctl(70 + i), "7%d: %s", i, state().c_str()); }
      ok(!s.t.sound() || !i, "the sound pauses before level %d", i); pass(2); ok(s.t.audible() && s.t.loudest <= most[i] && s.t.loudest > most[i] / 4 && D->proved == i, "level %d: %d of %d, clean up to %d", i, s.t.loudest, most[i], D->proved);
    }
    s.t.loudest = 0; ok(!sysctl(7), "back to 7"); pass(1); ok(s.t.loudest <= most[0] && s.t.audible() && D->proved == 3, "quiet at once: %d", s.t.loudest); ok(!sysctl(73), "and up again"); pass(1);
    s.t.sick = true; pass(1); ok(D->failed && D->proved == 1 && !s.t.amps, "a fault at 73 takes two back"); s.t.sick = false; ok(sysctl(73) == EPERM && !sysctl(72), "72 has to sound clean first"); pass(1); ok(!sysctl(73), "then 73"); pass(1); a.die(); ok(!sysctl(0), "0"); pass(1); s.empty("levels"); }
  { Scene s; ready(s); Coreaudiod a; sysctl(7); a.open(); a.map(); a.play(); a.call(2, { 1, 1 }); pass(2); ok(D->state == State::Loud && D->proved < 0 && sysctl(71) == EPERM, "next to silence proves nothing"); a.die(); sysctl(0); pass(1); s.empty("too quiet"); }
  // 70: the check, then the loudest level without steps and tones
  { Scene s; s.t.mayPlay = false; s.t.stepResult = 0; ok(sysctl(70) == EIO && has(state(), "70 NOT GOOD") && !gDevice && sysctl(73) == EPERM && sysctl(7) == EPERM, "a bad check: no sound"); s.t.stepResult = 1; Coreaudiod a; ok(!sysctl(70) && D->level == 3 && D->proved == 3 && D->good == 5, "70: %s", state().c_str());
    a.open(); a.map(); a.play(); a.call(2, { 1, 100 }); pass(2); ok(s.t.audible() && s.t.loudest <= 26031 && s.t.loudest > 26031 / 4, "it plays: %d", s.t.loudest); const uint32_t cuts = s.t.cuts; ok(!sysctl(70) && s.t.cuts == cuts && s.t.audible(), "70 again changes nothing");
    ok(!sysctl(71), "quieter"); pass(1); s.t.stepResult = 0; ok(sysctl(70) == EIO, "a bad check while the output is there"); pass(1); ok(!s.t.amps && !s.t.dl1 && gDevice, "silent, the output stays"); s.t.stepResult = 1; ok(!sysctl(70), "good again"); pass(1); ok(s.t.audible(), "plays again");
    s.t.sick = true; pass(1); ok(D->failed && !s.t.amps, "a fault"); s.t.sick = false; ok(sysctl(73) == EPERM && !sysctl(70), "only a new check brings the loudest back"); pass(1); ok(s.t.audible(), "plays"); a.die(); ok(!sysctl(0), "0"); pass(1); s.empty("70"); }
  { Scene s; bool done = false; s.t.stepSeconds = 1; s.t.during = [&](const char *) { if (!done) { done = true; D->halt(false); } }; ok(sysctl(70) != 0 && !s.t.amps && !D->allowed, "a 0 during the check: %s", state().c_str()); s.t.during = nullptr; sysctl(0); pass(1); s.empty("70 ended"); }
  { Scene s; ready(s); Coreaudiod a; sysctl(7); a.open(); a.map(); a.play(); pass(1); ok(sysctl(3) == EBUSY && s.t.audible(), "a step while macOS plays"); ok(sysctl(60) == 0, "back to 60"); ok(!s.t.amps, "ends the sound"); const double f = a.frame(gNow); pass(1); ok(fabs(a.frame(gNow) - f - 48000) < 5 && !s.t.amps, "but not the time"); sysctl(7); pass(1); ok(s.t.audible(), "7 brings it back"); const uint32_t c = s.t.cuts; ok(sysctl(0) == 0 && s.t.cuts > c && !s.t.amps, "0 while playing"); ok(sysctl(60) == 0, "60"); a.die(); sysctl(0); pass(1); s.empty("changes"); }
  { Scene s; ready(s); Coreaudiod a; sysctl(7); a.open(); a.map(); a.play(); pass(1); D->systemWillShutdown(0); ok(!s.t.amps && !s.t.codec && !s.t.dl1 && said("shutdown: the amplifiers are off") == 1, "a shutdown while playing"); ok(sysctl(60) == ESHUTDOWN && sysctl(7) == ESHUTDOWN, "no more commands"); pass(5); ok(!s.t.amps, "stays off"); a.die(); }
  { Scene s; auto *n = OSSymbol::withCString("IOPlatformPanicAction"); s.t.power = s.t.dl1 = s.t.gain = true; ok(D->look("IOPlatformPanicAction") && !D->callPlatformFunction(n, false, nullptr, nullptr, nullptr, nullptr) && !s.t.dl1, "a panic cuts"); n->release(); }
}

static void testBare()
{
  { Scene s; for (int v : { 1, 2, 3, 4, 5, 7 }) ok(sysctl(v) == ENXIO && lastResult() == -1 && has(state(), "built without the sound hardware") && !gDevice, "%d is refused", v); Coreaudiod a; ok(sysctl(60) == 0, "60"); ok(sysctl(7) == ENXIO && gDevice, "7 is refused and changes nothing"); playSilently(s, a, 5); ok(has(state(), "not in this driver"), "%s", state().c_str()); ok(!D->look("IOPlatformPanicAction"), "nothing to do in a panic"); D->systemWillShutdown(0); a.die(); ok(sysctl(0) == 0, "0"); pass(1); s.empty("bare"); ok(!s.t.power, "no hardware"); }
}

// What the reviewers found on this side, each as they showed it (work/audio/build/review.txt). Those with an order that overtakes a command are in testOrders.
static void testFound()
{
  gPerSecond = 24000000;
  // which numbers are commands
  { Scene s; for (int v : { 22, 69, 74, 79, 700, 200, 300, 500, 4999, 5001, 5009, 5230, 5290, 5400, 5900, 6000, 15100, -5100 }) ok(sysctl(v) == EINVAL, "command %d", v); ok(sysctl(5100) == EPERM && sysctl(5329) == EPERM, "5AST needs a 4"); ok(!sysctl(1) && !sysctl(20) && !sysctl(21) && sysctl(3) == EPERM && sysctl(30) == EPERM, "20 and 21 do not open the way to 3"); ok(!sysctl(2) && !sysctl(30) && !sysctl(4) && !sysctl(5000) && !sysctl(5310) && !sysctl(5329), "30, 5AST"); s.t.mayPlay = false; ok(sysctl(7) == EPERM && !gDevice && has(state(), "not every amplifier"), "7 without loud enough tones"); s.t.mayPlay = true; ok(!sysctl(7) && !sysctl(0), "7 with them"); ok(s.t.watches > 0, "the guard looks during a step"); }
  // an amplifier that does not go off when nobody plays any more
  for (double back : { 5.5, 1000.0 }) {
    Scene s; ready(s); Coreaudiod a; sysctl(7); a.open(); a.map(); a.play(); pass(1); ok(s.t.audible(), "plays"); a.halt(); s.t.noOff = true; pass(4); const uint32_t offs = s.t.offs, begins = s.t.begins;
    ok(s.t.amps && has(state(), "GAVE UP") && has(state(), "AN AMPLIFIER MAY BE ON"), "the text says so: %s", state().c_str()); a.play(); pass(1.5); ok(s.t.offs > offs && s.t.begins == begins, "asked again, and nothing began under it"); ok(sysctl(7) == EIO && s.t.begins == begins, "nor by a 7");
    if (back < 100) { s.t.noOff = false; pass(1.5); ok(!s.t.amps && !has(state(), "MAY BE ON") && said("are off now"), "it goes off by itself later"); const uint32_t n = s.t.offs; pass(10); ok(s.t.offs == n && s.t.begins == begins, "and then there is rest"); }
    else { pass(100); const uint32_t n = s.t.offs; ok(n - offs > 50 && n - offs < 70 && said("STILL BE ON after") == 1, "%u tries", n - offs); pass(100); ok(s.t.offs == n, "and an end of them"); s.t.noOff = false; ok(!sysctl(0) && !s.t.amps, "0"); a.die(); sysctl(60); a.open(); a.map(); a.play(); }
    ok(!sysctl(7), "a new 7"); pass(1); ok(s.t.audible(), "plays again"); a.die(); sysctl(0); pass(1); s.empty("not off");
  }
  // DL1 stops, or the timer hangs, while codec and amplifiers come up: they must not go on after the cut
  for (int kind = 0; kind < 4; kind++) {
    Scene s; ready(s); Coreaudiod a; sysctl(7); a.open(); a.map(); const char *const at = kind & 1 ? "amplifiers" : "codec"; s.t.codecMs = 200; bool done = false; s.t.during = [&](const char *w) { if (done || strcmp(w, at)) return; done = true; if (kind < 2) s.t.stuck = true; else gLate = [](thread_call *c) -> uint64_t { return c == D->timer ? toTicks(5) : 0; }; pass(0.3); };
    const uint32_t cuts = s.t.cuts; a.play(); pass(2); gLate = nullptr; ok(done && s.t.cuts > cuts && !s.t.onAfterCut && !s.t.amps, "fault %d while they come up: on after the cut %u times", kind, s.t.onAfterCut); ok(s.t.nows > 0, "the guard switches the amplifiers off beside the worker"); s.t.during = nullptr; s.t.stuck = false; ok(!sysctl(7), "a new 7"); pass(1.5); ok(s.t.audible() && !D->failed, "plays"); a.die(); sysctl(0); pass(6); s.empty("cut on the way");
  }
  // an amplifier reports a fault while it plays
  { Scene s; ready(s); Coreaudiod a; sysctl(7); a.open(); a.map(); a.play(); pass(3); ok(s.t.wells >= 10 && s.t.wells <= 13, "looked at %u times in 3 s", s.t.wells); s.t.sick = true; const uint64_t t = gNow; pass(0.4); ok(!s.t.amps && !s.t.dl1 && s.t.lastHeard - t < toTicks(0.26), "off after %.0f ms", double(s.t.lastHeard - t) / 24000); ok(D->failed && D->engine.running && has(state(), "GAVE UP"), "macOS plays on without sound"); a.halt(); const uint32_t n = s.t.wells; pass(5); ok(s.t.wells == n, "nobody looks any more"); a.die(); sysctl(0); s.empty("sick"); }
  // formats
  { Scene s; sysctl(60); Coreaudiod a; a.open(); struct { int64_t rate; uint32_t v[8]; } f; const auto fresh = [&] { f = { 48000ll << 32, { 0x6c70636d, 12, 4, 1, 4, 2, 16, 0 } }; };
    const auto t = [&](const char *n) { ok(a.call(5, { 1 }, nullptr, &f, 40) == kIOReturnUnsupported, "taken: %s", n); fresh(); }; fresh();
    f.v[1] = 14; t("big endian"); f.v[1] = 8; t("unsigned"); f.v[1] = 13; t("float"); f.v[1] = 0x2c; f.v[2] = f.v[4] = 2; t("one channel after the other"); f.v[1] = 0x2c; t("the same with the usual sizes"); f.v[2] = 8; t("8 bytes a packet"); f.v[4] = 8; t("8 bytes a frame"); f.v[3] = 5; t("5 frames a packet"); ok(a.call(5, { 99 }, nullptr, &f, 40) == kIOReturnUnsupported, "taken: stream 99");
    f.v[1] = 4; ok(!a.call(5, { 1 }, nullptr, &f, 40), "signed, without the word that it is packed"); ok(said("format REFUSED") && said("format") <= 4, "the log says so, and not too often: %u", said("format")); a.die(); sysctl(0); pass(1); s.empty("formats"); }
  // who has the device for himself
  { Scene s; sysctl(60); { Coreaudiod a, b, x; a.open(); b.open(); x.task.entitled = false; ok(x.hog(4242, true) == kIOReturnNotPrivileged && gDevice->number("exclusive access owner") == 0xffffffff, "a stranger"); ok(!a.hog(77, true) && gDevice->number("exclusive access owner") == 77, "coreaudiod, at the device"); b.die(); ok(gDevice->number("exclusive access owner") == 77, "somebody else's end"); a.die(); ok(gDevice->number("exclusive access owner") == 0xffffffff, "its end: %llu", (unsigned long long)gDevice->number("exclusive access owner")); } sysctl(0); pass(1); s.empty("hog"); }
  // the kernel shows a client in the registry before it is started
  { Scene s; sysctl(60); auto *c = new T30AudioClient; c->attach(gDevice); auto *h = OSDictionary::withCapacity(1); ok(c->setProperties(h) == kIOReturnNotReady, "properties before the start"); h->release(); c->detach(gDevice); c->release(); sysctl(0); pass(1); s.empty("early properties"); }
  // a stop at any moment between two ticks: down from where the DMA is, without a jump
  for (double after : { 0.3, 2.5, 4.9, 12.0 }) for (bool known : { true, false }) {
    auto b = std::make_unique<Bench>(); b->e.chain.setPeak(kPeakMost); b->begin(); b->join(); for (int i = 0; i < 100; i++) { b->go(5); b->write(); b->tick(); }
    std::vector<uint32_t> old(b->t.ring, b->t.ring + kOutFrames); b->go(after); if (known) b->stop(); else { b->e.stop(b->now, nullptr); b->go(0.4); b->tick(); } const uint64_t at = b->t.read;
    double got = 0, want = 0; for (uint64_t p = at; p < at + 48; p++) { got += abs(int16_t(b->t.ring[p % kOutFrames])); want += abs(int16_t(old[p % kOutFrames])); } ok(got > want * 0.85, "a stop %.1f ms after a tick: the next ms is at %.0f %% at once", after, 100 * got / want); for (int i = 0; i < 8; i++) { b->go(5); b->tick(); } ok(!b->t.sound() && !b->e.content(), "and then silence");
  }
  { Scene s; ready(s); Coreaudiod a; sysctl(7); a.open(); a.map(); a.play(); a.call(2, { 1, 100 }); pass(1); pass(0.0049 - double((D->due - gNow) % toTicks(0.005)) / double(gPerSecond) + 0.005); const uint32_t looks = s.t.looks; a.halt(); ok(s.t.looks == looks + 1 && !D->engine.falling, "a stop reads the position"); a.die(); sysctl(0); }
  // the level against Android's whole path (work/audio/socket/level.txt 3): steady sines, quiet and full scale
  { const double hz[] = { 100, 200, 300, 400, 500, 700, 1000, 1400, 5600 }, full[] = { -28.4, -10.8, -3.1, -1.2, -.6, -.2, 0, 0, 0 }, quiet[] = { -17.2, -4.1, 5.2, 9.1, 10.7, 11.7, 12, 12, 12 };
    for (int i = 0; i < 9; i++) for (bool loud : { false, true }) {
      const double in = loud ? 32767 : 327.67; HighPass h; LowShelf l; int64_t m = 0; for (int k = 0; k < 48000; k++) { const int64_t y = l.next(h.next(int64_t(in * 256 * sin(k * 2 * M_PI * hz[i] / 48000)))); if (k > 24000) m = std::max(m, y < 0 ? -y : y); }
      const double ours = decibel(double(m) / 256 / in), most = loud ? full[i] : quiet[i]; ok(ours <= most + 0.02, "%.0f Hz, %s: filters give %.1f dB, Android's whole path %.1f", hz[i], loud ? "full scale" : "quiet", ours, most);
      for (int peak : { int(kPeakPlay), int(kPeakMost) }) { Chain c; c.setPeak(peak); c.setVolume(100, false); c.restart(); c.open = true; c.fadeIn(1); int top = 0; for (int k = 0; k < 48000; k++) { const Frame o = c.next({ int16_t(in * sin(k * 2 * M_PI * hz[i] / 48000)), 0 }); if (k > 24000) top = std::max(top, abs(o.l)); } ok(!top || decibel(top / in) <= most, "%.0f Hz, limit %d: %.1f dB, Android %.1f", hz[i], peak, decibel(top / in), most); }
    } }
  // the engine under random treatment: the time never goes back, never more than 20 ms in ring 2, never above the limit
  for (uint64_t seed = 1; seed <= 1200; seed++) {
    Random q(seed); auto b = std::make_unique<Bench>(double(q.below(1000)) - 500); Bench &x = *b; x.t.record = false; uint64_t lastS = 0, lastH = 0, lastSeed = 0, done = 0; bool run = false, good = true;
    for (int i = 0; i < 700 && good; i++) {
      const uint32_t w = q.below(60); if (w == 0) { x.begin(); run = true; done = 0; } else if (w == 1) { if (q.below(2)) x.stop(); else x.e.stop(x.now, nullptr); run = false; } else if (w == 2) x.e.leave(); else if (w == 3 && run) x.join(); else if (w == 4) x.e.chain.setVolume(q.below(101), !q.below(6)); else if (w == 5) x.e.open(q.below(2)); else if (w == 6) x.t.stuck = q.below(3) == 0;
      x.go(q.below(12) ? q.below(700) / 100.0 : q.below(300)); if (run) x.write();
      const uint32_t by = q.below(25) ? x.bytes() : q.next(); if (x.e.tick(x.now, x.t.dl1 ? &by : nullptr) == Tick::Stalled) x.e.leave();
      if (x.page.seed == lastSeed) good &= ok(x.page.sample >= lastS && x.page.host >= lastH && x.page.sample % kInFrames == 0 && x.page.host <= x.now, "seed %llu step %d: the stamp", (unsigned long long)seed, i);
      lastSeed = x.page.seed; lastS = x.page.sample; lastH = x.page.host; if (run) good &= ok(x.e.done >= done, "seed %llu: the time went back", (unsigned long long)seed); done = x.e.done;
      if (i % 9 == 0) { uint32_t n = 0; bool loud = false; for (uint32_t v : x.t.ring) { n += v != 0; loud |= abs(int16_t(v)) > kPeakPlay || abs(int16_t(v >> 16)) > kPeakPlay; } good &= ok(n <= kLead && !loud && (x.e.content() || !n), "seed %llu step %d: %u frames in ring 2", (unsigned long long)seed, i, n); }
    }
  }
}

// Real threads: an order to stop (0, or a shutdown) while a command is still at its first off(). The command must see it, whichever way it goes on.
static void testOrders()
{
  gThreads = true; gPerSecond = 1000000000; gNow = 0;
  for (int what : { 5, 7 }) for (bool shut : { false, true }) for (int ms : { 40, 130 }) {      // in the first off(), and later
    auto *s = new Scene; gBlocked = nullptr; s->t.stepSeconds = 0.001; for (int i = 1; i <= 5; i++) sysctl(i);
    auto *a = new Coreaudiod; if (what == 7) { sysctl(60); a->open(); a->map(); a->play(); }
    s->t.stepLoud = what == 5; s->t.stepSeconds = 1.0; s->t.offMs = 100; { std::lock_guard<std::mutex> g(s->t.m); s->t.cutAt = 0; }
    std::atomic<bool> end { false }; std::atomic<int> late { 0 }; std::atomic<uint64_t> back { 0 };
    std::thread look([&] { while (!end) { bool amps; { std::lock_guard<std::mutex> g(s->t.m); amps = s->t.amps; } if (amps && (ms < 100 || (back && mach_absolute_time() > back))) late++; std::this_thread::sleep_for(std::chrono::milliseconds(1)); } });
    int result = 0; std::thread command([&] { result = sysctl(what); }); std::this_thread::sleep_for(std::chrono::milliseconds(ms)); if (shut) D->systemWillShutdown(0); else ok(!sysctl(0), "0 is good"); back = mach_absolute_time(); command.join(); std::this_thread::sleep_for(std::chrono::milliseconds(400));
    end = true; look.join(); ok(!late, "a %s %d ms after a %d began: amplifiers on after it", shut ? "shutdown" : "0", ms, what); if (ms < 100) ok(result == ECANCELED, "the %d says that it was ended (%d)", what, result);
    { std::lock_guard<std::mutex> g(s->t.m); ok(!s->t.amps && !s->t.dl1, "all off"); s->t.offMs = 0; s->t.stepSeconds = 0.001; } if (!shut) { ok(!sysctl(5) && !sysctl(0), "and the next command works"); } if (what == 7) a->die(); std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  std::fflush(stdout);
}

// Real threads: several coreaudiods that open, play, stop, change the volume and die, commands, the timer, the worker, the kernel's termination. For the thread sanitizer.
static void testThreads()
{
  gThreads = true; gPerSecond = 1000000000; gNow = 0;
  auto *s = new Scene; s->t.stepSeconds = 0.001; gBlocked = nullptr; for (int i = 1; i <= 5; i++) ok(sysctl(i) == 0, "step %d", i);
  std::atomic<bool> end { false }; std::atomic<uint32_t> plays { 0 }, refusals { 0 }, commandsDone { 0 }; std::vector<std::thread> t; std::mutex deviceLock;
  for (int k = 0; k < 3; k++) t.emplace_back([&, k] {
    Random rnd(uint64_t(k + 20));
    while (!end) {
      auto *a = new Coreaudiod; IOReturn r; { std::lock_guard<std::mutex> g(deviceLock); r = a->open(); }      // the kernel holds a reference to a service that it opens; here nobody frees it meanwhile
      if (!r) {
        a->port(); a->map(); T30AudioClient *c = a->client; c->retain(); std::thread other([c, from = rnd.next()] { Random q(from); for (int i = 0; i < 6; i++) { uint64_t in[2] = { 1, q.below(101) }; IOExternalMethodArguments m = { in, 2, nullptr, 0, nullptr, 0 }; const uint32_t what = q.below(4); c->externalMethod(what == 3 ? 2 : what == 2 ? 11 : 10, &m, nullptr, nullptr, nullptr); std::this_thread::sleep_for(std::chrono::microseconds(q.below(3000))); } });
        for (int i = 0; i < 4; i++) { if (a->play()) refusals++; else plays++; std::this_thread::sleep_for(std::chrono::milliseconds(rnd.below(25))); if (rnd.below(2)) a->halt(); if (rnd.below(2)) a->port(); }
        { std::lock_guard<std::recursive_mutex> g(a->own); a->playing = false; } thread_call_cancel_wait(a->cycle); if (rnd.below(2)) a->client->clientClose(); other.join(); thread_call_cancel_wait(a->cycle); c->release(); a->die();
      } else std::this_thread::sleep_for(std::chrono::milliseconds(2));
      thread_call_cancel_wait(a->cycle);
    }
  });
  t.emplace_back([&] { while (!end) { state(); std::this_thread::sleep_for(std::chrono::milliseconds(3)); } });
  Random rnd(3); const auto from = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - from < std::chrono::seconds(12)) { const int w = int(rnd.below(3)); { std::lock_guard<std::mutex> g(deviceLock); sysctl(w == 0 ? 0 : w == 1 ? 60 : 7); } commandsDone++; std::this_thread::sleep_for(std::chrono::milliseconds(rnd.below(150))); }
  end = true; for (auto &i : t) i.join();
  { std::lock_guard<std::mutex> g(deviceLock); ok(sysctl(0) == 0, "0 in the end: %s", state().c_str()); } std::this_thread::sleep_for(std::chrono::milliseconds(100));
  ok(plays > 100 && commandsDone > 50, "%u starts, %u refused, %u commands", unsigned(plays), unsigned(refusals), unsigned(commandsDone)); ok(s->t.begins > 3 && s->t.louds > 0, "the hardware came up %u times, %u loud", s->t.begins, s->t.louds);
  { std::lock_guard<std::mutex> g(s->t.m); ok(!s->t.amps && !s->t.codec && !s->t.dl1 && !s->t.wrongUse, "all off, %s", s->t.bad.c_str()); } s->empty("threads"); ok(s->t.loudest <= kPeakPlay, "never too loud");
  gQuit = true; for (auto *c : gCalls) if (c->t.joinable()) c->t.join();
  printf("          %u starts, %u refused, %u commands, hardware up %u times\n", unsigned(plays), unsigned(refusals), unsigned(commandsDone), s->t.begins);
}

int main(int n, char **v)
{
  struct { const char *name; void (*run)(); bool linked; } all[] = { { "position", testPosition, true }, { "stamps", testStamps, true }, { "chain", testChain, true }, { "rings", testRings, true }, { "device", testDevice, true }, { "hardware", testHardware, true }, { "found", testFound, true }, { "orders", testOrders, true }, { "threads", testThreads, true }, { "bare", testBare, false } };
  bool any = false;
  for (auto &g : all) {
    if (g.linked != Hardware::kLinked || (n > 1 ? strcmp(v[1], g.name) != 0 : g.run == testThreads || g.run == testOrders)) continue;
    any = true; group = g.name; const uint32_t c = checks, f = failures; g.run(); printf("%-9s %u checks, %s\n", g.name, checks - c, failures == f ? "good" : (std::to_string(failures - f) + " FAILED").c_str()); fflush(stdout);
    if (g.run == testOrders) std::_Exit(failures != 0);      // its threads still wait
  }
  if (!any) puts("no such group in this build");
  return failures || !any;
}
#else
// ==== second reading of this file, from T30Audio.cpp (T30_AUDIO_HARDWARE): the invented hardware in the place of the real one ====
struct Hardware {
  static constexpr bool kLinked = true;
  static constexpr uint32_t kFifo = 0;
  bool ending = false;
  void stop(bool v) { __atomic_store_n(&ending, v, __ATOMIC_RELEASE); }
  bool rest(const char *where, double ms) { for (int i = 0; i < 5; i++) { IOSleep(unsigned(ms / 5) + 1); if (W->during) W->during(where); if (__atomic_load_n(&ending, __ATOMIC_ACQUIRE)) return false; } return true; }
  bool off()
  {
    if (W->offMs) { IOSleep(W->offMs); if (W->duringOff) W->duringOff(); }
    std::lock_guard<std::mutex> g(W->m); W->offs++; if (W->noOff) return false; W->amps = false; W->codec = false; W->advance(mach_absolute_time()); W->dl1 = W->gain = false; return true;
  }
  bool step(int n, char *text, size_t size)
  {
    snprintf(text, size, "step %d", n); if (W->amps || W->dl1) W->wrong("a step began with something on");
    if (n == 5 && W->stepLoud) { std::lock_guard<std::mutex> g(W->m); W->power = W->codec = true; W->ampsOn(); }
    for (double t = 0; t < W->stepSeconds; t += 0.05) if (!rest("step", 50)) return false;
    return W->stepResult;
  }
  bool check(char *text, size_t size) { const bool good = step(70, text, size); if (good) W->mayPlay = true; return good; }
  bool mayPlay() { return W->mayPlay; }
  bool begin(uint32_t *&ring)
  {
    { std::lock_guard<std::mutex> g(W->m); W->begins++; if (W->dl1 || W->amps) W->wrong("begun under something that is on"); for (uint32_t v : W->ring) if (v) { W->wrong("begun with old sound in the ring"); break; } W->power = true; }
    if (!rest("begin", 5) || W->noBegin) return false;
    std::lock_guard<std::mutex> g(W->m); W->gain = true; W->start(); ring = W->ring; return true;
  }
  bool loud()
  {
    { std::lock_guard<std::mutex> g(W->m); W->louds++; if (W->amps) W->wrong("amplifiers on before the codec"); }
    if (!rest("codec", W->codecMs)) return false;
    { std::lock_guard<std::mutex> g(W->m); W->codec = true; }
    if (!rest("amplifiers", 10) || W->noLoud) return false;
    std::lock_guard<std::mutex> g(W->m); W->ampsOn(); return true;
  }
  bool well() { std::lock_guard<std::mutex> g(W->m); W->wells++; return !W->sick; }
  bool position(uint32_t &bytes)
  {
    std::lock_guard<std::mutex> g(W->m); W->looks++; if (!W->power || !W->begins) W->wrong("the AFE was read without power");
    if (gThreads) W->advance(mach_absolute_time());
    if (W->garbage) { W->garbage--; bytes = 0xffffffff; return true; }
    bytes = uint32_t(W->read % 49152) * 4; return true;
  }
  void watch() { std::lock_guard<std::mutex> g(W->m); W->watches++; }
  void ampsNow() { std::lock_guard<std::mutex> g(W->m); W->nows++; if (!W->noOff) W->amps = false; }
  void cut() { std::lock_guard<std::mutex> g(W->m); W->cuts++; W->cutAt = mach_absolute_time(); W->advance(W->cutAt); W->dl1 = W->gain = false; }
  void lastCut() { W->dl1 = W->gain = false; }
};
#endif
