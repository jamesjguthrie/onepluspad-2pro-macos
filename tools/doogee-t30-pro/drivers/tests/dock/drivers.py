#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# drivers.py [patch]   runs the case's part of T30Usb.cpp and T30Battery.cpp, cut out of the files, with a made-up kernel on one thread: IOSleep() passes the time and lets the driver's thread and the
# timer run. What it can not show: that the real kernel calls the hooks, and anything about the registers behind Area
import pathlib, re, subprocess, sys, tempfile
here = pathlib.Path(__file__).resolve().parent; top = here.parent
patch = pathlib.Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else None
def bad(why): print('DRIVERTEST: FAILED,', why); raise SystemExit(1)
def cut(text, a, b):
    if text.count(a) != 1 or b not in text.split(a)[1]: bad('not found: ' + a)
    return a + text.split(a)[1].split(b)[0]
STUB = r'''
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "PLACE/DockGlue.h"
#define CHECK(x) do { if (!(x)) { printf("DRIVERTEST: FAILED, line %d: %s\n%s", __LINE__, #x, said.c_str()); exit(1); } } while (0)
static std::string said; static uint64_t clockUs = 5000000; static std::function<void()> other, always; static bool inside; static uint32_t fakeArg;
static uint64_t microseconds() { return clockUs; }
static void IODelay(unsigned us) { clockUs += us; }
static void IOSleep(unsigned ms) { for (unsigned i = 0; i < ms; i++) { clockUs += 1000; if (always) always(); if (!inside && other) { inside = true; other(); inside = false; } } }
__attribute__((format(printf, 1, 2))) static void IOLog(const char *f, ...) { char l[800]; va_list a; va_start(a, f); vsnprintf(l, sizeof l, f, a); va_end(a); said += l; }
static bool root = true; static int kauth_cred_get() { return 0; } static bool kauth_cred_issuser(int) { return root; }
static bool has(const char *t) { return said.find(t) != std::string::npos; }
'''
BATTERY = STUB + r'''
static void note(const char *f, ...) { char l[300]; va_list a; va_start(a, f); vsnprintf(l, sizeof l, f, a); va_end(a); said += l; said += "\n"; }
struct T30Battery { uint8_t reg[0x200] = {}; bool fake = false; unsigned reads = 0, writes = 0; uint8_t channel = 0;      // no other bus: reading the second charger does not compile
  int read(uint16_t r, uint8_t *to, unsigned n) { reads++; if (r >= 0x1aa && r < 0x1ba) { const unsigned c = (r - 0x1aau) / 2 + 1, v = c == 4 ? 3200 : c == 1 ? 800 : 400; CHECK(c == channel); to[0] = uint8_t(v >> 8); to[1] = uint8_t(v); return 0; } for (unsigned i = 0; i < n; i++) to[i] = reg[r + i]; return 0; }
  int write(uint16_t r, uint8_t v) { writes++; if (r == 0x1a6) channel = v >> 4; else { CHECK(r == 0x150); reg[r] = v; } return 0; }
MEMBERS
};
REST
int main() {
  T30Battery b; b.reg[0x1a4] = 0x80; b.reg[0x150] = 0xa0; b.reg[0x1e0] = 1; t30usb::Supply s = {}; uint64_t t = clockUs;
  b.dockRest(10000, 57, true); CHECK(clockUs - t >= 10000000 && clockUs - t < 10100000 && !b.reads && !b.writes && said.empty() && !b.dockDesk.look(s));      // not asked: only the time passes
  b.dockDesk.fast = 1; unsigned looks = 0; uint64_t last = 0; other = [&] { if (b.dockDesk.look(s) && s.at != last) { last = s.at; looks++; } }; b.dockRest(10000, 57, true); CHECK(looks >= 80 && looks <= 125 && s.known && s.power && s.mv == 5000 && s.battery == 57);
  b.dockRest(500, 57, false); CHECK(b.dockDesk.look(s) && s.known && s.failed && clockUs - s.at < 200000); b.dockDesk.wish = 2; b.dockRest(200, 57, true); CHECK(b.dockDesk.answer == 5 && b.reg[0x150] == 0x20 && has("BC1.2 detection off: done")); b.dockDesk.wish = 5; b.dockRest(200, 57, true); CHECK(b.dockDesk.answer == 11 && b.reg[0x150] == 0xa0);
  b.fake = true; const unsigned n = b.reads + b.writes; b.dockDesk.wish = 6; b.dockRest(200, 57, true); CHECK(b.dockDesk.answer == 13 && b.dockDesk.look(s) && s.known && s.mv == 5000 && b.reads + b.writes == n); }
'''
USB = STUB + r'''
#define override
#define SYSCTL_OID_MANUAL(parent, nbr, name, kind, a, b, handler, fmt, text) static sysctl_oid sysctl_##parent##_##name; static const char *const help_##name = text
struct Area { std::map<uint32_t, uint32_t> r; std::vector<std::pair<uint32_t, uint32_t>> w; bool chip = false; uint32_t read(uint32_t o) { return r[o]; }
  void write(uint32_t o, uint32_t v) { w.push_back({o, v}); if (!chip) { r[o] = v; return; } CHECK(o == 0x114 || o == 0x118); CHECK(v && !(v & ~0x214u)); if (o == 0x114) r[0x110] |= v; else r[0x110] &= ~v; r[0x210] = r[0x110]; }
  void change(uint32_t o, uint32_t clear, uint32_t set) { r[o] = (r[o] & ~clear) | set; } } static gpio;
struct sysctl_oid {}; struct sysctl_req { const char *newptr; std::string out; size_t newlen = 0; void *oldptr = nullptr; size_t size = 0; };
static int SYSCTL_IN(sysctl_req *r, void *to, size_t n) { CHECK(n <= r->newlen); memcpy(to, r->newptr, n); return 0; } static int SYSCTL_OUT(sysctl_req *r, const void *p, size_t n) { r->size += n; if (p) { CHECK(r->oldptr); r->out.assign(static_cast<const char *>(p), n - 1); } return 0; }
struct IOLock { bool held = false; unsigned wakes = 0; }; static IOLock *IOLockAlloc() { return new IOLock; } static void IOLockLock(IOLock *l) { CHECK(!l->held); l->held = true; } static void IOLockUnlock(IOLock *l) { CHECK(l->held); l->held = false; } static void IOLockWakeup(IOLock *l, void *e, bool) { CHECK(l->held && e); l->wakes++; }
enum { THREAD_ABORTSAFE, THREAD_AWAKENED, THREAD_TIMED_OUT, THREAD_INTERRUPTED }; static bool aSignal; static int IOLockSleepDeadline(IOLock *l, void *, uint64_t until, int); static unsigned registered; static void sysctl_register_oid(sysctl_oid *) { registered++; }
static int sysctl_handle_string(sysctl_oid *, char *s, size_t n, sysctl_req *r) { r->out = s; if (r->newptr) { if (strlen(r->newptr) >= n) return EINVAL; strcpy(s, r->newptr); } return 0; }
typedef int IOReturn; typedef unsigned IOOptionBits; enum { kIOReturnSuccess = 0, kIOReturnError = 1, kIOPMAckImplied = 0, kIOPMPowerOn = 2, kIOPMPowerStateVersion1 = 1 }; struct IOPMPowerState { unsigned long a[12]; };
struct OSSymbol { std::string s; static const OSSymbol *withCString(const char *c) { return new OSSymbol{c}; } bool isEqualTo(const char *c) const { return s == c; } }; struct OSNumber { uint64_t v; static OSNumber *withNumber(unsigned long long v, unsigned) { return new OSNumber{v}; } }; struct OSDictionary { std::string s; };
template <class T> static void drop(T *&x) { if constexpr (requires { x->release(); }) { if (x) x->release(); } else delete x; x = nullptr; }
#define OSSafeReleaseNULL(x) drop(x)
static bool noPower, noPanics; static unsigned superShutdowns, superCalls, joins, published; static t30usb::Desk theDesk; static bool deskThere = true;
struct IOService { virtual ~IOService() {} virtual void systemWillShutdown(IOOptionBits) { superShutdowns++; } virtual IOReturn setPowerState(unsigned long, IOService *) { return 9; }
  virtual IOReturn callPlatformFunction(const OSSymbol *, bool, void *, void *, void *, void *) { superCalls++; return kIOReturnError; }
  void PMinit() {} void joinPMtree(IOService *) { joins++; } IOReturn registerPowerDriver(IOService *, IOPMPowerState *, unsigned long n) { CHECK(n == 2 && joins); return noPower ? kIOReturnError : kIOReturnSuccess; }
  bool setProperty(const char *n, OSNumber *v) { CHECK(!strcmp(n, "IOPlatformPanicAction") && v->v == 1000 && !published); return !noPanics; } void registerService() { published++; } };
// IOHIDFamily, made up: counts, holds its own reference while attached, and `opened` keeps a device alive after its end like a program that still has it open
typedef int IOHIDReportType; enum { kIOHIDReportTypeInput, kIOHIDReportTypeOutput, kIOHIDReportTypeFeature, kIODirectionNone = 0, kIOReturnUnsupported = 77 };
struct IOMemoryDescriptor { int refs = 1; std::vector<uint8_t> b; size_t length = 0; static inline int alive; IOMemoryDescriptor() { alive++; } virtual ~IOMemoryDescriptor() { alive--; } void retain() { refs++; } void release() { if (!--refs) delete this; } size_t getLength() { return length; } void setLength(size_t n) { CHECK(n <= b.size()); length = n; }
  size_t readBytes(size_t at, void *to, size_t n) { CHECK(at + n <= length); memcpy(to, b.data() + at, n); return n; } size_t writeBytes(size_t at, const void *from, size_t n) { CHECK(at + n <= length); memcpy(b.data() + at, from, n); return n; } };
struct IOBufferMemoryDescriptor : IOMemoryDescriptor { static IOBufferMemoryDescriptor *withBytes(const void *p, size_t n, int) { auto *d = withCapacity(n, 0); memcpy(d->b.data(), p, n); d->length = n; return d; } static IOBufferMemoryDescriptor *withCapacity(size_t n, int) { auto *d = new IOBufferMemoryDescriptor; d->b.resize(n); return d; } };
struct OSString { std::string s; static OSString *withCString(const char *c) { return new OSString{c}; } };
static bool noStart; static int hidAlive; static std::vector<std::string> shownAs; static std::vector<std::vector<uint8_t>> handed; struct IOHIDDevice; static std::vector<IOHIDDevice *> openByMac; static bool macOpens, onlyKeyboard;
void *operator new(size_t n, int) { void *p = ::operator new(n); memset(p, 0, n); return p; }      // as IOKit: all 0
struct IOHIDDevice { int refs = 1; bool attached = false, started = false, ended = false; IOHIDDevice() { hidAlive++; } virtual ~IOHIDDevice() { hidAlive--; } void release() { if (!--refs) free(); } virtual void free() { delete this; } bool init() { return true; } bool attach(IOService *) { attached = true; refs++; return true; } void detach(IOService *) { CHECK(attached); attached = false; release(); }
  virtual IOReturn newReportDescriptor(IOMemoryDescriptor **) const = 0; virtual OSString *newTransportString() const = 0, *newManufacturerString() const = 0, *newProductString() const = 0; virtual OSNumber *newVendorIDNumber() const = 0, *newProductIDNumber() const = 0, *newVersionNumber() const = 0, *newCountryCodeNumber() const = 0, *newLocationIDNumber() const = 0, *newReportIntervalNumber() const = 0, *newPrimaryUsagePageNumber() const = 0, *newPrimaryUsageNumber() const = 0;
  virtual IOReturn setReport(IOMemoryDescriptor *, IOHIDReportType, IOOptionBits) { return kIOReturnUnsupported; }
  bool start(IOService *) { if (noStart) return false; IOMemoryDescriptor *d = nullptr; CHECK(!newReportDescriptor(&d)); OSString *t = newTransportString(), *p = newProductString(), *m = newManufacturerString(); OSNumber *n[] = {newVendorIDNumber(), newProductIDNumber(), newVersionNumber(), newCountryCodeNumber(), newReportIntervalNumber(), newPrimaryUsagePageNumber(), newPrimaryUsageNumber(), newLocationIDNumber()};
    char l[200]; snprintf(l, sizeof l, "%s %s, %zu bytes", t->s.c_str(), p->s.c_str(), d->getLength()); std::string s = l; for (OSNumber *&x : n) { s += " " + std::to_string(x->v); delete x; } delete t; delete p; delete m; d->release(); shownAs.push_back(s); started = true; if (macOpens && !(onlyKeyboard && shownAs.back().find("trackpad") != std::string::npos)) { refs++; openByMac.push_back(this); } return true; }
  IOReturn handleReport(IOMemoryDescriptor *r, IOHIDReportType t) { CHECK(started && !ended && t == kIOHIDReportTypeInput); handed.push_back({r->b.begin(), r->b.begin() + long(r->length)}); return kIOReturnSuccess; }
  bool terminate(IOOptionBits o = 0) { CHECK(started && !ended && !o); ended = true; detach(nullptr); return true; } };
#define OSDeclareDefaultStructors(x)
#define OSDefineMetaClassAndStructors(x, y)
#define OSTypeAlloc(x) (new (0) x)
typedef void *thread_t; typedef int wait_result_t; enum { KERN_SUCCESS }; static void (*courierRuns)(void *, wait_result_t); static void *courierOf; static int kernel_thread_start(void (*f)(void *, wait_result_t), void *me, thread_t *) { courierRuns = f; courierOf = me; return KERN_SUCCESS; } static void thread_deallocate(thread_t) {}
struct Battery : IOService { IOReturn callPlatformFunction(const OSSymbol *n, bool, void *p1, void *, void *, void *) { if (!deskThere || !n->isEqualTo(kT30DockDesk)) return kIOReturnError; *static_cast<t30usb::Desk **>(p1) = &theDesk; return kIOReturnSuccess; } };
static OSDictionary *serviceMatching(const char *n) { return new OSDictionary{n}; } static IOService *copyMatchingService(OSDictionary *d) { return d->s == "T30Battery" ? new Battery : nullptr; } static IOService *getPMRootDomain() { static IOService root; return &root; }
typedef void *thread_call_param_t; struct Call { void (*f)(void *, void *); void *a; uint64_t at; }; typedef Call *thread_call_t; static thread_call_t theCall; static bool noCall; enum { THREAD_CALL_PRIORITY_HIGH, kMillisecondScale = 1000 };
static thread_call_t thread_call_allocate_with_priority(void (*f)(void *, void *), void *a, int) { return noCall ? nullptr : theCall = new Call{f, a, 0}; } static void clock_interval_to_deadline(uint64_t n, uint64_t scale, uint64_t *at) { *at = clockUs + n * scale; } static void thread_call_enter_delayed(thread_call_t c, uint64_t at) { c->at = at; }
static uint32_t number(const char *, uint32_t v) { return fakeArg ? fakeArg : v; }
static int IOLockSleepDeadline(IOLock *l, void *, uint64_t until, int) { CHECK(l->held); const unsigned n = l->wakes; l->held = false; while (clockUs < until && l->wakes == n && !aSignal) IOSleep(1); l->held = true; return aSignal ? THREAD_INTERRUPTED : l->wakes != n ? THREAD_AWAKENED : THREAD_TIMED_OUT; }
HIDCLASS
struct Gadget { struct { uint32_t setups, resets; } count = {}; unsigned begins = 0, ends = 0; void begin() { begins++; } void end() { ends++; } }; static bool dockThere = true;
struct T30Usb : IOService {
  std::map<uint32_t, uint32_t> usb; uint8_t rd8(uint32_t a) { return uint8_t(usb[a]); } uint16_t rd16(uint32_t a) { return uint16_t(usb[a]); } uint32_t rd32(uint32_t a) { return usb[a]; } void wr8(uint32_t, uint32_t) {} void wr16(uint32_t, uint32_t) {} void wr32(uint32_t, uint32_t) {}
  __attribute__((format(printf, 2, 3))) void note(const char *f, ...) { va_list a; va_start(a, f); vnote(f, a); va_end(a); }
PORT
  Area phy; Gadget *usbGadget = nullptr; bool pretending = false;
OWN
};
bool T30Usb::reset() { return true; } bool T30Usb::ready() { return true; }
#define printf(...) IOLog(__VA_ARGS__)
BLOCK
#undef printf
static int ask(const char *c, std::string *out = nullptr) { sysctl_req r = {c, ""}; const int e = dockRun(nullptr, nullptr, 0, &r); if (out) *out = r.out; return e; }
static int waitFor(const char *w, std::string *out, bool read = true) { sysctl_req r = {w, ""}; r.newlen = w ? strlen(w) : 0; char b[300]; if (read) r.oldptr = b; const int e = dockWait(nullptr, nullptr, 0, &r); if (out) *out = r.out; if (!read && !w) CHECK(r.size == 256 || e); return e; }
static unsigned numberIn(const std::string &s, const char *k) { const size_t at = s.find(k); CHECK(at != std::string::npos); return unsigned(atoi(s.c_str() + at + strlen(k))); }
static unsigned mv, battery = 80; static void around(T30Usb &u) { if (theDesk.fast && clockUs % 100000 < 1000) { t30usb::Supply s = {}; s.known = true; s.power = mv > 1000; s.mv = mv; s.battery = uint8_t(battery); s.at = clockUs; theDesk.put(s); } if (theCall && theCall->at && clockUs >= theCall->at) { theCall->at = 0; theCall->f(theCall->a, nullptr); CHECK(theCall->at == clockUs + 250000); } u.dock->run(); if (courierRuns) u.keys->step(); }      // the courier's loop has no end: its step instead
int main() {
  for (int how = 0; how < 3; how++) { dockThere = how; noPower = how == 1; noPanics = how == 2; joins = published = 0; T30Usb u; u.dockCommands(); CHECK(!registered && !dockOwner && gpio.w.empty()); }      // a hook is missing: no command
  noPanics = noPower = false; joins = published = 0; T30Usb u; gpio.r[0x010] = 0x3ff7fc; gpio.r[0x110] = gpio.r[0x210] = 0x1020e0; gpio.r[0x200] = ~(1u << 10); gpio.chip = true; u.dockCommands(); CHECK(registered == 2 && dockOwner == &u && gpio.w.empty() && published == 1);
  other = [&] { around(u); }; Gadget g; u.usbGadget = &g; const OSSymbol panic{"IOPlatformPanicAction"}, else_{"else"};
  { T30Usb e; joins = published = 0; e.dockCommands(); dockOwner = &u; CHECK(!e.callPlatformFunction(&panic, false, nullptr, nullptr, nullptr, nullptr) && gpio.w.empty() && !superCalls && e.dock->dock.wasCut() && !u.dock->dock.wasCut()); }      // a panic before the first command: the mark alone
  CHECK(u.callPlatformFunction(&else_, false, nullptr, nullptr, nullptr, nullptr) && u.callPlatformFunction(nullptr, false, nullptr, nullptr, nullptr, nullptr) && superCalls == 2 && gpio.w.empty());
  std::string out; CHECK(!ask(nullptr, &out) && out.find("state: cable") == 0); IOSleep(1000); CHECK(gpio.w.empty() && !theCall && !theDesk.fast); CHECK(ask("nonsense") == EINVAL && ask("hang") == EINVAL && !ask("stop") && !theCall);
  mv = 5000; CHECK(ask("power 5") == EPERM && theCall && has("there is voltage at USB-C") && has("readings there, second timer started")); CHECK(ask("power-cable 5") == EPERM && !ask("passed-before") && gpio.w.empty());
  CHECK(!ask("power-cable 60")); IOSleep(100); using P = std::pair<uint32_t, uint32_t>; CHECK(gpio.w.size() == 2 && gpio.w[0] == P(0x114, 0x10) && gpio.w[1] == P(0x114, 0x4) && !ask(nullptr, &out) && out.find("state: on; trial: 5 V only, with the cable") == 0); CHECK(ask("power-cable 5") == EPERM);
  CHECK(!ask("stop")); IOSleep(200); CHECK(gpio.r[0x110] == 0x1020e0 && has("back to the cable: told to"));
  { auto keep = other; other = nullptr; const size_t n = gpio.w.size(); CHECK(ask("power-cable 5") == ETIMEDOUT); other = keep; IOSleep(3000); CHECK(gpio.w.size() == n); }      // the driver's thread does not answer: taken back
  CHECK(!ask("power-cable 60")); IOSleep(100); u.gadget(false); u.gadget(true); u.pretending = true; u.gadget(false); CHECK(g.begins == 1 && g.ends == 1); u.phyChange(0x12, 0x2d); CHECK(u.phyRead() == 0x2d); u.pretending = false;
  CHECK(gpio.r[0x110] & 0x14); u.systemWillShutdown(0); CHECK(superShutdowns == 1 && !(gpio.r[0x110] & 0x214) && has("shutdown: cut")); CHECK(ask("power-cable 5") == EPERM);
  { T30Usb v; joins = published = 0; mv = 0; said.clear(); v.dockCommands(); other = [&] { around(v); }; CHECK(!ask("power 60")); IOSleep(1500); CHECK(gpio.r[0x110] & 0x14); const size_t n = gpio.w.size(); CHECK(!v.callPlatformFunction(&panic, false, nullptr, nullptr, nullptr, nullptr)); CHECK(!(gpio.r[0x110] & 0x214) && gpio.w.size() == n + 1 && gpio.w.back() == P(0x118, 0x214) && has("panic: the 5 V was on and is cut")); }
  { noCall = true; T30Usb v; CHECK(!v.timer()); deskThere = false; CHECK(!v.desk()); deskThere = true; CHECK(v.desk() == &theDesk); }
  { fakeArg = 5; gpio = Area(); T30Usb v; joins = published = 0; v.dockCommands(); gpio.r[0x110] = 0x1020e0; gpio.w.clear(); v.gpioWrite(0x114, 0x10); CHECK(gpio.r[0x110] == 0x1020f0 && gpio.r[0x210] == 0x1020f0); v.gpioWrite(0x118, 0x214); CHECK(gpio.r[0x110] == 0x1020e0 && gpio.r[0x210] == 0x1020e0); for (auto &x : gpio.w) CHECK(x.first == 0x110 || x.first == 0x210); }
  CHECK(strstr(help_t30_dock_run, "stop"));
  // image C: the made-up case, three trials; in the second macOS keeps the devices open, in the third they do not start
  { theCall = nullptr; noCall = false; fakeArg = 8; gpio = Area(); gpio.r[0x110] = gpio.r[0x210] = 0x1020e0; mv = 5000; said.clear(); T30Usb v; joins = published = 0; theDesk.wish = theDesk.answer = 0; Gadget k; v.usbGadget = &k; v.dockCommands(); CHECK(v.madeUp()); const int base = IOMemoryDescriptor::alive;
    always = [] { if (theDesk.wish != theDesk.answer >> 1) theDesk.answer = theDesk.wish << 1 | 1; }; other = [&] { around(v); }; CHECK(!ask("passed-before") && !courierRuns && !ask("keyboard 6") && courierRuns && courierOf == &v); IOSleep(4500);
    CHECK(shownAs.size() == 2 && shownAs[0] == "USB T30 case keyboard, 63 bytes 9610 30 1 0 10000 1 6 287309824" && shownAs[1] == "USB T30 case trackpad, 202 bytes 9610 30 1 0 10000 1 2 287309824"); CHECK(handed.size() == 15 && hidAlive == 2 && v.living() == 2);
    for (auto &r : handed) if (r[0] == 2 && r.size() == 2) CHECK(!(r[1] & 7)); CHECK(handed[12] == std::vector<uint8_t>({3, 0, 0})); CHECK(theDesk.powerKeys == 2 && has("hid: key 0xc0032") && !has("hid: key 0x7"));
    { IOBufferMemoryDescriptor *l = IOBufferMemoryDescriptor::withCapacity(1, 0), *two = IOBufferMemoryDescriptor::withCapacity(2, 0); l->setLength(1); two->setLength(2); l->b[0] = 2; T30UsbHID *h = v.hid[0]; CHECK(!h->setReport(l, kIOHIDReportTypeOutput, 0)); IOSleep(3); CHECK(ask(nullptr, &out) == 0);
      CHECK(h->setReport(l, kIOHIDReportTypeFeature, 0) && h->setReport(l, kIOHIDReportTypeOutput, 1) && h->setReport(two, kIOHIDReportTypeOutput, 0) && h->setReport(nullptr, kIOHIDReportTypeOutput, 0) && v.hid[1]->setReport(l, kIOHIDReportTypeOutput, 0) && v.hid[1]->setReport(l, kIOHIDReportTypeOutput, 8) && v.hid[1]->setReport(l, kIOHIDReportTypeFeature, 5)); IOSleep(3); l->release(); two->release(); }
    IOSleep(3500); CHECK(!hidAlive && !v.living() && !v.hid[0] && !v.hid[1] && has("its lights were set 1 times") && has("a device is gone, 0 left") && has("the time is up") && IOMemoryDescriptor::alive == base); CHECK(handed.size() > 15 && handed[15] == std::vector<uint8_t>(8) && !(gpio.r[0x110] & 0x214));
    macOpens = true; CHECK(!ask("keyboard 60")); IOSleep(4500); CHECK(hidAlive == 2); CHECK(!ask("stop")); IOSleep(1500); CHECK(hidAlive == 2 && v.living() == 2 && !v.hid[0] && has("back to the cable: told to")); CHECK(IOMemoryDescriptor::alive == base + 2); macOpens = false; for (auto *d : openByMac) { IOMemoryDescriptor *m = nullptr; CHECK(!d->newReportDescriptor(&m) && m->getLength() > 60); m->release(); d->release(); } openByMac.clear(); CHECK(!hidAlive && !v.living() && IOMemoryDescriptor::alive == base);
    // image E: 20 trials of one start, macOS keeps the keyboard of each: every one has both devices, a leftover has its descriptor alone and gets no report
    onlyKeyboard = true; for (unsigned t = 1; t <= 20; t++) { handed.clear(); macOpens = true; CHECK(!ask("keyboard 60")); IOSleep(4500); CHECK(hidAlive == int(t) + 1 && v.living() == t + 1 && v.hid[0] && v.hid[1] && handed.size() == 15); CHECK(!ask("stop")); IOSleep(1500); macOpens = false; CHECK(hidAlive == int(t) && v.living() == t && IOMemoryDescriptor::alive == base + int(t)); }
    CHECK(!ask(nullptr, &out) && out.find("devices 20;") != std::string::npos && !has("is NOT given")); for (auto *d : openByMac) d->release(); openByMac.clear(); CHECK(!hidAlive && !v.living() && IOMemoryDescriptor::alive == base); onlyKeyboard = false;
    noStart = true; CHECK(!ask("keyboard")); IOSleep(3000); CHECK(!hidAlive && has("DID NOT TAKE")); v.systemWillShutdown(0); CHECK(!(gpio.r[0x110] & 0x214) && IOMemoryDescriptor::alive == base); }
  // kern.t30_dock_wait, and everyday use with a look in between: the same two devices
  { theCall = nullptr; courierRuns = nullptr; fakeArg = 8; noStart = false; gpio = Area(); gpio.r[0x110] = gpio.r[0x210] = 0x1020e0; mv = 0; battery = 3; said.clear(); handed.clear(); T30Usb v; joins = published = 0; theDesk = t30usb::Desk(); Gadget k; v.usbGadget = &k; v.dockCommands(); other = [&] { around(v); }; const int base = IOMemoryDescriptor::alive;
    root = false; CHECK(waitFor("0 0", &out) == EPERM && waitFor(nullptr, &out) == EPERM && waitFor(nullptr, nullptr, false) == EPERM); root = true; CHECK(!theDesk.watch);
    for (const char *bad : {"", "1", "1 ", "a 1", "1 60001", "4294967296 1", "1 1 1", "1  1", " 1 1", "-1 5", "11111111111111111111111 1", "1 000000000000000000000000000000000000000"}) CHECK(waitFor(bad, &out) == EINVAL); CHECK(!waitFor(nullptr, nullptr, false));
    const size_t pins = gpio.w.size(); uint64_t t = clockUs; CHECK(!waitFor("0 5000", &out) && clockUs == t && out.find("v1 seq=1 case=0 cable=unknown plug=0 setups=0 resets=0 port=cable left-ms=0 quiet-ms=") == 0 && out.find(" proved=0 cut=0 last=none fails=0 backfeed=0") != std::string::npos);
    CHECK(!waitFor("1 5000", &out) && clockUs - t < 400000 && numberIn(out, "case=") == 1 && !theCall && theDesk.watch && gpio.w.size() == pins);      // nobody asked for it: watching begins with the driver
    unsigned n = numberIn(out, "seq="); t = clockUs; CHECK(!waitFor((std::to_string(n) + " 700").c_str(), &out) && clockUs - t >= 700000 && clockUs - t < 710000 && numberIn(out, "seq=") == n);      // nothing happened: the whole time
    CHECK(!waitFor((std::to_string(n) + " 300").c_str(), nullptr, false)); t = clockUs; CHECK(!waitFor(nullptr, &out) && clockUs - t >= 300000); t = clockUs; CHECK(!waitFor(nullptr, &out) && clockUs == t);      // as sysctl(8): the write counts for one read
    aSignal = true; CHECK(waitFor((std::to_string(n) + " 700").c_str(), &out) == EINTR); aSignal = false; CHECK(!v.waitLock->held);
    k.count.setups = 7; k.count.resets = 2; { t30usb::Line l; l.cc = 3; l.power = true; l.at = clockUs; theDesk.line = l.word(); } CHECK(!waitFor((std::to_string(n) + " 700").c_str(), &out) && out.find("cable=1 plug=1 setups=7 resets=2 port=cable") != std::string::npos);      // in since before the first look: all counts
    CHECK(!ask("passed-before") && ask("keyboard 5") == EPERM && !ask("everyday 60")); IOSleep(4500); CHECK(hidAlive == 2 && handed.size() == 15 && !waitFor(nullptr, &out) && out.find("port=case") != std::string::npos && numberIn(out, "left-ms=") > 50000 && !has("dock: during")); { const size_t at = said.size(); CHECK(!ask("renew 90") && said.size() == at); } CHECK(!waitFor(nullptr, &out) && numberIn(out, "left-ms=") > 89000);
    T30UsbHID *const first = v.hid[0]; CHECK(!ask("look 10")); IOSleep(100); CHECK(!(gpio.r[0x110] & 0x214) && hidAlive == 2 && v.hid[0] == first && handed.size() > 15 && handed[15] == std::vector<uint8_t>(8)); CHECK(!waitFor(nullptr, &out) && out.find("setups=0 resets=0 port=looking left-ms=9") != std::string::npos);
    k.count.setups++; CHECK(!waitFor((std::to_string(numberIn(out, "seq=")) + " 700").c_str(), &out) && out.find("setups=1 resets=0 port=looking") != std::string::npos); CHECK(!ask("everyday 60")); handed.clear(); IOSleep(4500); CHECK(hidAlive == 2 && v.hid[0] == first && handed.size() == 15); CHECK(!ask("stop")); IOSleep(200); CHECK(!hidAlive && IOMemoryDescriptor::alive == base); battery = 80; } }
'''
with tempfile.TemporaryDirectory() as w:
    w = pathlib.Path(w); p = subprocess.run(['cp', '-R', patch / 'drivers', w / 'drivers'] if patch and patch.is_dir() else [here / 'tree.sh', w, *([patch] if patch else [])], capture_output=True, text=True)      # a folder: mutants.py's
    if p.returncode: bad('it does not apply: ' + p.stdout + p.stderr)
    u, b = (w / 'drivers/T30Usb.cpp').read_text(), (w / 'drivers/T30Battery.cpp').read_text()
    if 'IOSleep(period)' in b or b.count('dockRest(period, p, true);') != 1 or b.count('dockRest(period, p, !failures);') != 1: bad('the two rests between the rounds')
    n = b.split('void T30Battery::keyRun()')[1].split('\nvoid T30Battery::')[0]; a = 'desk.lend(__atomic_load_n(&dockDesk.powerKeys, __ATOMIC_ACQUIRE), '
    if n.count(a) != 2 or a + 'false); }' not in n.split('IOLockUnlock(keyLock);')[1] or not (n.index('IOLockLock(keyLock);\n    ' + a + 'key.ready());') < n.index('reg = desk.reading(')): bad('the case\'s power key in keyRun()')
    battery = BATTERY.replace('MEMBERS', cut(b, '  struct DockBus {', '  bool gaugeRead(')).replace('REST', cut(b, 'void T30Battery::dockRest(', 'bool T30Battery::measure('))
    usb = USB.replace('HIDCLASS', cut(u, '// ---- the case\'s keyboard or mouse as macOS sees it.', 'class T30Usb : public IOService {')).replace('PORT', cut(u, '  // for DockGlue.h\n', '\nprivate:\n')).replace('OWN', cut(u, '  t30usb::DockGlue<T30Usb> *dock = nullptr;', '  void clocks(')).replace('BLOCK', cut(u, '// ---- 5 V and the keyboard probe', "// ---- the console's text"))
    keyrun = (here / 'keyrun.cpp').read_text().replace('THE_REAL_ONE', cut(b, 'void T30Battery::keyRun()', '\nvoid T30Battery::run()'))
    for name, text in (('battery', battery), ('usb', usb), ('keyrun', keyrun)): (w / (name + '.cpp')).write_text(text.replace('PLACE', str(w / 'drivers')))
    build = {n: subprocess.Popen(['clang++', '-std=c++20', '-O1', '-w', '-fsanitize=undefined,address', '-fno-sanitize-recover=all', '-o', w / n, w / (n + '.cpp')], stderr=subprocess.PIPE, text=True) for n in ('battery', 'usb', 'keyrun')}
    for n, c in build.items():
        e = c.communicate()[1]
        if c.returncode: bad(f'the {n} part does not compile here: {e[:2500]}')
    for n in build:
        r = subprocess.run([w / n], capture_output=True, text=True)
        if r.returncode: print(n, r.stdout[:3000] + r.stderr[:1500]); bad(n)
print('DRIVERTEST: PASSED')
