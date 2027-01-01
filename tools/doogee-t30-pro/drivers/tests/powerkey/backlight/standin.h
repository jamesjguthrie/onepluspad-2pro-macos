// SPDX-License-Identifier: BSD-2-Clause-Patent
// A stand-in for the kernel, as far as T30LightDriver.h and T30Battery's power-button part need it, with real threads. For test-driver.cpp and ../link/test.cpp.
#pragma once
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mach/mach_time.h>
#include <map>
#include <mutex>
#include <string>
#include <strings.h>
#include <thread>
using namespace std::chrono_literals;
static std::atomic<unsigned> wrong{0}, lines{0}; static std::mutex gLogLock; static std::string gLog;      // all of the log
#define CHECK(x) do { if (!(x)) { wrong++; printf("WRONG line %d: %s\n", __LINE__, #x); } } while (0)
// ---- the kernel's side
typedef int IOReturn; typedef uint32_t IOOptionBits; constexpr int kIOReturnSuccess = 0; enum { kIODirectionInOut, kIOMapAnywhere = 1, kIOMapInhibitCache = 2, THREAD_CALL_PRIORITY_KERNEL = 1, THREAD_CALL_OPTIONS_ONCE = 1, kIOPMPowerStateVersion1 = 1, kIOPMPowerOn = 2 };
static int kernel_task;
static thread_local int gHeld;      // locks this thread holds: a call from one driver into the other must come with none
struct IOLock { std::mutex m; std::condition_variable c; }; static IOLock *IOLockAlloc() { return new IOLock; } static void IOLockLock(IOLock *l) { l->m.lock(); gHeld++; } static void IOLockUnlock(IOLock *l) { gHeld--; l->m.unlock(); }
static void IOLog(const char *f, ...) { char b[512]; va_list a; va_start(a, f); const int n = vsnprintf(b, sizeof b, f, a); va_end(a); CHECK(n < 250); { std::lock_guard l(gLogLock); gLog += b; } if (lines++ < 12) fputs(b, stdout); }
static mach_timebase_info_data_t base() { mach_timebase_info_data_t b; mach_timebase_info(&b); return b; } static const auto kBase = base();
#ifndef FAST
#define FAST 50
#endif
static constexpr uint64_t kFast = FAST;        // the driver's clock runs so many times as fast
static uint64_t fast_time() { return mach_absolute_time() * kFast; }
#define mach_absolute_time fast_time
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = uint64_t(__uint128_t(t) * kBase.numer / kBase.denom); }
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *t) { *t = uint64_t(__uint128_t(ns) * kBase.denom / kBase.numer); }
typedef void *thread_call_param_t; typedef void (*thread_call_func_t)(void *, void *);
struct Call { thread_call_func_t f; void *me; std::mutex m; std::condition_variable c; uint64_t due = 0; }; typedef Call *thread_call_t;
static thread_call_t thread_call_allocate_with_options(thread_call_func_t f, void *me, int, int)
{
  auto *c = new Call; c->f = f; c->me = me;
  std::thread([c] { std::unique_lock l(c->m); for (;;) { if (c->due && fast_time() >= c->due) { c->due = 0; l.unlock(); c->f(c->me, nullptr); l.lock(); } else c->c.wait_for(l, 100us); } }).detach();
  return c;
}
static bool thread_call_enter_delayed(thread_call_t c, uint64_t due) { std::lock_guard l(c->m); c->due = due; c->c.notify_all(); return false; }
static bool thread_call_enter(thread_call_t c) { return thread_call_enter_delayed(c, 1); }
// The registers: pages of plain memory, the commit bit is not modelled here (test.cpp does). Atomic, as the panic path comes without a lock.
static uint32_t gPages[3][1024];
struct IOMemoryMap { void *at; uint64_t getVirtualAddress() { return uint64_t(at); } };
struct IOMemoryDescriptor { uint64_t at; static IOMemoryDescriptor *withPhysicalAddress(uint64_t a, uint64_t n, int) { CHECK(n == 0x1000); return new IOMemoryDescriptor{a}; }
  IOMemoryMap *createMappingInTask(int, int, int how) { CHECK(how == (kIOMapAnywhere | kIOMapInhibitCache)); const int i = at == 0x10000000 ? 0 : at == 0x10001000 ? 1 : at == 0x1100e000 ? 2 : -1; CHECK(i >= 0); return new IOMemoryMap{gPages[i]}; } void release() { delete this; } };
static void OSSynchronizeIO() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
struct OSObject { virtual ~OSObject() {} void release() { delete this; } }; struct OSNumber : OSObject { unsigned long long v = 0; static OSNumber *withNumber(unsigned long long v, int) { auto *n = new OSNumber; n->v = v; return n; } };
struct OSSymbol { const char *s; bool isEqualTo(const char *o) const { return !strcmp(s, o); } };
struct IOPMPowerState { unsigned long a[12]; };
// The power plane and the panic list as far as they matter here: a shutdown reaches only a service that did all of PMinit, joinPMtree and registerPowerDriver in this order, a panic only one
// that had its priority set when it was registered. That the real kernel does it so was read in the working drivers (T30Ufs, T30Audio), not tried with this one.
struct IOPMrootDomain; static std::mutex gServicesLock; static std::map<std::string, struct IOService *> gServices;
struct IOService : OSObject { virtual bool start(IOService *) { return true; } virtual void systemWillShutdown(IOOptionBits) { down = true; }
  virtual IOReturn callPlatformFunction(const OSSymbol *, bool, void *, void *, void *, void *) { return -1; }
  IOReturn callPlatformFunction(const char *n, bool w, void *a, void *b, void *c, void *d) { CHECK(gHeld == 0); const OSSymbol s{n}; return callPlatformFunction(&s, w, a, b, c, d); }
  bool init() { return true; } bool attach(IOService *) { return true; } void detach(IOService *) {} void release() {} void retain() {} virtual const char *className() { return "IOService"; }
  void PMinit() { power = 1; } void PMstop() { power = 0; } void joinPMtree(IOService *child) { if (child->power == 1) child->power = 2; } static IOPMrootDomain *getPMRootDomain();
  int registerPowerDriver(IOService *me, IOPMPowerState *, int n) { if (me == this && n == 2 && power == 2) power = 3; return 0; }
  void setProperty(const char *n, OSNumber *v) { if (!strcmp(n, "IOPlatformPanicAction") && v->v > 0) panicList = true; }
  static struct OSDictionary *serviceMatching(const char *n); static IOService *copyMatchingService(OSDictionary *); virtual OSObject *copyProperty(const char *) { return nullptr; }
  void registerService() { listed = panicList; std::lock_guard l(gServicesLock); gServices[className()] = this; } int power = 0; bool down = false, panicList = false, listed = false; };
struct OSDictionary : OSObject { std::string name; }; struct OSBoolean : OSObject { bool v = false; bool isTrue() const { return v; } };
#define OSSafeReleaseNULL(p) do { if (p) (p)->release(); (p) = nullptr; } while (0)
#define OSDynamicCast(c, p) dynamic_cast<c *>(p)
inline OSDictionary *IOService::serviceMatching(const char *n) { auto *d = new OSDictionary; d->name = n; return d; }
inline IOService *IOService::copyMatchingService(OSDictionary *d) { CHECK(gHeld == 0); std::lock_guard l(gServicesLock); const auto i = gServices.find(d->name); return i == gServices.end() ? nullptr : i->second; }
struct IOPMrootDomain : IOService { std::function<void()> wake; void requestUserActive(IOService *who, const char *) { CHECK(who && gHeld == 0); if (wake) wake(); } };
inline IOPMrootDomain *IOService::getPMRootDomain() { static IOPMrootDomain r; return &r; }
static void kernelShutdown(IOService *s, IOOptionBits why) { if (s->power == 3) s->systemWillShutdown(why); }
static void kernelPanic(IOService *s) { const OSSymbol n{"IOPlatformPanicAction"}; if (s->listed) s->callPlatformFunction(&n, false, nullptr, nullptr, nullptr, nullptr); }
constexpr int kIOReturnNotReady = -2;
#define OSDeclareDefaultStructors(c) public: const char *className() override { return #c; } private:
#define OSDefineMetaClassAndStructors(c, s)
struct sysctl_req { int *newptr; int in; int out; char text[512]; void *oldptr = this; size_t oldlen = 512; }; struct sysctl_oid; struct sysctl_oid_list {}; static sysctl_oid_list sysctl__machdep_children;
struct sysctl_oid { sysctl_oid_list *oid_parent; int oid_number, oid_kind; const char *oid_name; int (*oid_handler)(sysctl_oid *, void *, int, sysctl_req *); const char *oid_fmt, *oid_descr; int oid_version; };
enum { OID_AUTO = -1, CTLTYPE_INT = 2, CTLTYPE_STRING = 3, CTLFLAG_RW = 0x10, CTLFLAG_RD = 0x20, CTLFLAG_LOCKED = 0x40, CTLFLAG_OID2 = 0x80, SYSCTL_OID_VERSION = 1 };
static std::map<std::string, sysctl_oid *> gOids; static void sysctl_register_oid(sysctl_oid *o) { gOids[o->oid_name] = o; }
static int sysctl_handle_int(sysctl_oid *, int *v, int, sysctl_req *r) { r->out = *v; if (r->newptr) *v = *r->newptr; return 0; }
static int copyOut(sysctl_req *r, const void *p, size_t n) { if (!p) return 0; if (n > sizeof r->text) return EFAULT; memcpy(r->text, p, n); return 0; }
#define SYSCTL_OUT(r, p, n) copyOut(r, p, n)
// ---- what only T30Battery needs
typedef int wait_result_t; typedef void (*thread_continue_t)(void *, wait_result_t); enum { THREAD_UNINT = 0, THREAD_ABORTSAFE = 2, THREAD_AWAKENED = 0, THREAD_TIMED_OUT = 1, kSecondScale = 1000000000, CTLFLAG_MASKED = 0x100 };
static int kernel_thread_start(thread_continue_t f, void *me, thread_t *t) { *t = 0; std::thread(f, me, 0).detach(); return KERN_SUCCESS; } static void thread_deallocate(thread_t) {}
static void IOSleep(unsigned ms) { CHECK(gHeld == 0); std::this_thread::sleep_for(std::chrono::microseconds(uint64_t(ms) * 1000 / kFast)); }
static int IOLockSleep(IOLock *l, void *, int) { std::unique_lock u(l->m, std::adopt_lock); l->c.wait_for(u, 1ms); u.release(); return THREAD_AWAKENED; }      // may come back for nothing, as the real one
static int IOLockSleepDeadline(IOLock *l, void *, uint64_t until, int) { IOLockSleep(l, nullptr, 0); return fast_time() >= until ? THREAD_TIMED_OUT : THREAD_AWAKENED; }
static void IOLockWakeup(IOLock *l, void *, bool) { l->c.notify_all(); }
static uint64_t microseconds() { uint64_t ns; absolutetime_to_nanoseconds(fast_time(), &ns); return ns / 1000; }
static void clock_interval_to_deadline(unsigned n, unsigned long long scale, uint64_t *until) { nanoseconds_to_absolutetime(n * scale, until); *until += fast_time(); }
static int kauth_cred_get() { return 0; } static bool kauth_cred_issuser(int) { return true; }
#define SYSCTL_OID_MANUAL(parent, nbr, name, kind, a1, a2, handler, fmt, descr) static struct sysctl_oid sysctl_##parent##_##name = { nullptr, nbr, int(kind), #name, handler, fmt, descr, 1 }
