// SPDX-License-Identifier: BSD-2-Clause-Patent
// As much of the kernel's side (IOKit, sysctl, clock) as T30Mali.cpp needs to run in a test on the host, for t30mali-host.cpp: one thread
// holds the gate, time is the test's own, "physical memory" is an array. All other headers in this folder lead here.
#pragma once
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <errno.h>
#include <new>
#include <string>
typedef int32_t IOReturn; typedef uint32_t UInt32; typedef uint32_t IOOptionBits; typedef uint64_t IOByteCount; typedef uint64_t IOPhysicalAddress;
typedef uint64_t AbsoluteTime; typedef struct FakeTask *task_t; typedef int boolean_t; typedef unsigned long vm_offset_t; typedef uint64_t IOVirtualAddress;
extern task_t kernel_task;
enum : IOReturn { kIOReturnSuccess = 0, kIOReturnError = int(0xe00002bc), kIOReturnNoMemory = int(0xe00002bd), kIOReturnNoResources = int(0xe00002be), kIOReturnBadArgument = int(0xe00002c2),
  kIOReturnUnsupported = int(0xe00002c7), kIOReturnNotOpen = int(0xe00002cd), kIOReturnBusy = int(0xe00002d5), kIOReturnTimeout = int(0xe00002d6), kIOReturnNotReady = int(0xe00002d8),
  kIOReturnNoSpace = int(0xe00002db), kIOReturnAborted = int(0xe00002eb), kIOReturnNotResponding = int(0xe00002ed), kIOReturnNotPermitted = int(0xe00002e2) };
enum { kIODirectionInOut = 3, kIOMemoryPhysicallyContiguous = 0x10, kIOMapWriteCombineCache = 0x400, kIOMapInhibitCache = 0x100, kIOMemoryPageable = 0x20, kIOMemoryMapperNone = 0x800,
  kIOMemoryPersistent = 0x10000, kIOMapAnywhere = 1 };
constexpr uint32_t kIOUCVariableStructureSize = 0xffffffff;
enum { THREAD_AWAKENED = 0, THREAD_TIMED_OUT = 1, THREAD_INTERRUPTED = 2, THREAD_UNINT = 0, THREAD_ABORTSAFE = 2 };
#define IOMin(a, b) ((a) < (b) ? (a) : (b))
#include <sys/cdefs.h>
void IOLog(const char *format, ...) __printflike(1, 2);
inline void *IOMalloc(size_t n) { void *p = malloc(n); if (p) memset(p, 0xa5, n); return p; }
inline void *IOMallocZero(size_t n) { return calloc(1, n); }
inline void IOFree(void *p, size_t) { free(p); }
void IODelay(unsigned us); void IOSleep(unsigned ms);
uint64_t mach_absolute_time();
inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
inline void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *t) { *t = ns; }
inline void nanoseconds_to_deadline(uint64_t ns, uint64_t *t) { *t = mach_absolute_time() + ns; }
boolean_t PE_parse_boot_argn(const char *name, void *to, int size);
struct IOLock { int held = 0; };
inline IOLock *IOLockAlloc() { return new IOLock; }
inline void IOLockLock(IOLock *l) { if (l->held++) { puts("lock taken twice"); abort(); } }
inline void IOLockUnlock(IOLock *l) { l->held--; }

#define OSDeclareDefaultStructors(c) public: c() = default; virtual ~c() = default;
#define OSDefineMetaClassAndStructors(c, s)
#define OSDynamicCast(t, p) dynamic_cast<t *>(p)
#define OSSafeReleaseNULL(p) do { if (p) (p)->release(); (p) = nullptr; } while (0)
extern long gObjects;
struct OSObject {
  mutable int refs = 1;
  OSObject() { gObjects++; } virtual ~OSObject() { gObjects--; }
  static void *operator new(size_t n) { return calloc(1, n); }
  static void operator delete(void *p) { ::free(p); }
  virtual bool init() { return true; }
  virtual void free() { delete this; }
  void retain() const { refs++; }
  void release() const { if (refs < 1) { puts("released once too often"); abort(); } if (!--refs) const_cast<OSObject *>(this)->free(); }
};
struct OSString : OSObject { const char *s = ""; static OSString *withCStringNoCopy(const char *t) { OSString *o = new OSString; o->s = t; return o; } };
struct OSSymbol : OSObject { const char *s = ""; explicit OSSymbol(const char *t) : s(t) {} static const OSSymbol *withCString(const char *t) { return new OSSymbol(t); } bool isEqualTo(const char *t) const { return !strcmp(s, t); } const char *getCStringNoCopy() const { return s; } };
extern OSObject *const kOSBooleanFalse;
struct IOService : OSObject {
  IOService *provider = nullptr;
  virtual bool start(IOService *) { return true; }
  virtual IOReturn newUserClient(task_t, void *, UInt32, struct IOUserClient **) { return kIOReturnUnsupported; }
  virtual IOReturn callPlatformFunction(const OSSymbol *, bool, void *, void *, void *, void *) { return kIOReturnUnsupported; }
  virtual OSObject *getProperty(const char *) const { return nullptr; }
  virtual OSObject *copyProperty(const OSSymbol *) const { return nullptr; }
  virtual void systemWillShutdown(IOOptionBits) {}
  void PMinit(); void joinPMtree(IOService *); void PMstop(); IOReturn registerPowerDriver(IOService *, struct IOPMPowerState *, unsigned long);      // this line and the next: only declared, a test that needs them has them
  static struct OSDictionary *serviceMatching(const char *name); static IOService *waitForMatchingService(OSDictionary *, uint64_t ns);
  void setProperty(const char *, const char *) {} void setProperty(const char *, OSObject *) {}
  void registerService() {} bool attach(IOService *p) { provider = p; return true; } void detach(IOService *) {}
  IOService *getProvider() const { return provider; } bool isInactive() const { return false; } bool terminate() { return true; }
};
struct IOMemoryMap : OSObject { uint8_t *at = nullptr; IOVirtualAddress getVirtualAddress() const { return IOVirtualAddress(uintptr_t(at)); } };
uint64_t physicalOf(const void *p); void *hostOf(uint64_t pa); void *arenaTake(uint64_t bytes); void arenaGive(void *p, uint64_t bytes);
struct IOMemoryDescriptor : OSObject {
  uint8_t *at = nullptr; uint64_t bytes = 0; bool mine = false; int prepared = 0;
  static IOMemoryDescriptor *withAddressRange(uint64_t a, uint64_t n, IOOptionBits, task_t) { auto *m = new IOMemoryDescriptor; m->at = reinterpret_cast<uint8_t *>(uintptr_t(a)); m->bytes = n; return m; }
  void free() override { if (prepared) { printf("memory let go of while prepared\n"); abort(); } if (mine) arenaGive(at, bytes); OSObject::free(); }
  IOReturn prepare() { prepared++; return kIOReturnSuccess; } IOReturn complete() { if (--prepared < 0) { puts("completed once too often"); abort(); } return kIOReturnSuccess; }
  uint64_t getLength() const { return bytes; }
  IOPhysicalAddress getPhysicalSegment(IOByteCount off, IOByteCount *len, IOOptionBits = 0) { if (off >= bytes) return 0; if (len) *len = bytes - off; return physicalOf(at + off); }
  IOMemoryMap *createMappingInTask(task_t, uint64_t, IOOptionBits, uint64_t off = 0, uint64_t = 0) { auto *m = new IOMemoryMap; m->at = at + off; return m; }
  IOMemoryMap *map(IOOptionBits) { return createMappingInTask(nullptr, 0, 0); }
  uint64_t readBytes(uint64_t off, void *to, uint64_t n) { memcpy(to, at + off, n); return n; }
};
struct IOBufferMemoryDescriptor : IOMemoryDescriptor {
  static IOBufferMemoryDescriptor *inTaskWithOptions(task_t, IOOptionBits, uint64_t n, uint64_t) { auto *m = new IOBufferMemoryDescriptor; m->bytes = n; m->at = static_cast<uint8_t *>(arenaTake(n)); m->mine = true; return m; }
  static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(task_t t, IOOptionBits o, uint64_t n, uint64_t) { return inTaskWithOptions(t, o, n, 0); }
  void *getBytesNoCopy() { return at; }
};
inline bool (*gMayMap)(uint64_t pa, uint64_t bytes, IOOptionBits how) = nullptr;      // a test's word on each map() of device memory
struct IODeviceMemory : IOMemoryDescriptor {
  uint64_t pa = 0;
  static IODeviceMemory *withRange(uint64_t pa, uint64_t n) { auto *m = new IODeviceMemory; m->at = static_cast<uint8_t *>(hostOf(pa)); m->bytes = n; m->pa = pa; return m; }
  IOMemoryMap *map(IOOptionBits how) { return gMayMap && !gMayMap(pa, bytes, how) ? nullptr : IOMemoryDescriptor::map(how); }
};

struct IOEventSource : OSObject {};
struct IOWorkLoop : OSObject { static IOWorkLoop *workLoop() { return new IOWorkLoop; } int addEventSource(IOEventSource *) { return 0; } };
struct IOCommandGate : IOEventSource {
  typedef IOReturn (*Action)(OSObject *, void *, void *, void *, void *);
  OSObject *owner = nullptr;
  static IOCommandGate *commandGate(OSObject *o) { auto *g = new IOCommandGate; g->owner = o; return g; }
  IOReturn runAction(Action a, void *x = nullptr, void * = nullptr, void * = nullptr, void * = nullptr);
  IOReturn commandSleep(void *event, AbsoluteTime until, UInt32 how); void commandWakeup(void *event, bool one = false);
};
struct IOInterruptEventSource : IOEventSource {
  typedef void (*Action)(OSObject *, IOInterruptEventSource *, int);
  OSObject *owner = nullptr; Action action = nullptr;
  static IOInterruptEventSource *interruptEventSource(OSObject *o, Action a, IOService *, int) { auto *s = new IOInterruptEventSource; s->owner = o; s->action = a; return s; }
  void interruptOccurred(void *, IOService *, int);
};
struct IOTimerEventSource : IOEventSource {
  typedef void (*Action)(OSObject *, IOTimerEventSource *);
  OSObject *owner = nullptr; Action action = nullptr; uint64_t due = 0;
  static IOTimerEventSource *timerEventSource(OSObject *o, Action a) { auto *s = new IOTimerEventSource; s->owner = o; s->action = a; return s; }
  void setTimeoutMS(uint32_t ms) { due = mach_absolute_time() + uint64_t(ms) * 1000000; }
};
struct IOExternalMethodArguments { uint32_t selector; const void *structureInput; uint32_t structureInputSize; IOMemoryDescriptor *structureInputDescriptor; void *structureOutput; uint32_t structureOutputSize; };
struct IOExternalMethodDispatch { IOReturn (*function)(OSObject *, void *, IOExternalMethodArguments *); uint32_t a, b, c, d; };
struct IOUserClient : IOService {
  virtual bool initWithTask(task_t, void *, UInt32) { return init(); }
  virtual IOReturn clientClose() { return 0; } virtual IOReturn clientDied() { return 0; }
  virtual IOReturn clientMemoryForType(UInt32, IOOptionBits *, IOMemoryDescriptor **) { return kIOReturnUnsupported; }
  virtual IOReturn externalMethod(uint32_t s, IOExternalMethodArguments *a, IOExternalMethodDispatch *d, OSObject *t, void *r) { a->selector = s; return d ? d->function(t, r, a) : kIOReturnUnsupported; }
};
struct Credential {}; inline Credential *kauth_cred_get() { return nullptr; } inline int gUid = 88; inline int kauth_cred_getuid(Credential *) { return gUid; }

// sysctl: a request is a value to set (or none) and a place for what comes out
struct sysctl_req { const void *newptr = nullptr; std::string in, out; };
typedef int (*SysctlHandler)(struct sysctl_oid *, void *, int, struct sysctl_req *);
struct sysctl_oid { const char *name; SysctlHandler handler; bool registered = false; };
#define OID_AUTO 0
#define CTLTYPE_INT 0
#define CTLTYPE_QUAD 0
#define CTLTYPE_STRING 0
#define CTLTYPE_OPAQUE 0
#define CTLFLAG_RW 0
#define CTLFLAG_RD 0
#define CTLFLAG_LOCKED 0
#define SYSCTL_OID_MANUAL(parent, nbr, nm, kind, a1, a2, handler, fmt, descr) static sysctl_oid sysctl_##parent##_##nm = {#nm, handler}
#define SYSCTL_OUT(req, p, n) ((req)->out.append(static_cast<const char *>(static_cast<const void *>(p)), size_t(n)), 0)
void sysctl_register_oid(sysctl_oid *o);
template <typename T> int sysctlNumber(T *v, sysctl_req *r) { r->out = std::to_string(*v); if (r->newptr) *v = T(strtoull(r->in.c_str(), nullptr, 0)); return 0; }
inline int sysctl_handle_int(sysctl_oid *, int *v, int, sysctl_req *r) { return sysctlNumber(v, r); }
inline int sysctl_handle_quad(sysctl_oid *, uint64_t *v, int, sysctl_req *r) { return sysctlNumber(v, r); }
inline int sysctl_handle_string(sysctl_oid *, char *t, size_t n, sysctl_req *r) { r->out = t; if (r->newptr) snprintf(t, n, "%s", r->in.c_str()); return 0; }

// For t30connshell-host.cpp: the registry, the power plane, a lock that is only tried. What is only declared here is the test's.
struct OSDictionary : OSObject { const char *name = ""; };
struct OSData : OSObject { std::string bytes; unsigned getLength() const { return unsigned(bytes.size()); } const void *getBytesNoCopy() const { return bytes.data(); } };
struct IORegistryPlane; extern const IORegistryPlane *gIODTPlane;
struct IORegistryEntry : OSObject { OSObject *copyProperty(const char *name) const; static IORegistryEntry *fromPath(const char *path, const IORegistryPlane *); };
struct IOPMPowerState { unsigned long version, capabilityFlags, outputPowerCharacter, inputPowerRequirement, staticPower, stateOrder, powerToAttain, timeToAttain, settleUpTime, timeToLower, settleDownTime, powerDomainBudget; };
enum { kIOPMPowerStateVersion1 = 1, kIOPMPowerOn = 2 };
IOService *getPMRootDomain();
inline bool IOLockTryLock(IOLock *l) { if (l->held) return false; l->held++; return true; }
inline void *IOMallocZeroData(size_t n) { return calloc(1, n); }
inline void IOFreeData(void *p, size_t) { free(p); }
// A call that comes later on a thread of the kernel (kern/thread_call.h). Here the time is mach_absolute_time() above, so the test's own, and nothing runs by itself: the test calls
// ringThreadCall(). As in the kernel: entered again while it waits, it only gets the new time; while it runs it does not wait any more and may be entered again.
#ifndef NSEC_PER_SEC
#define NSEC_PER_SEC 1000000000ull
#endif
typedef void *thread_call_param_t; typedef void (*thread_call_func_t)(thread_call_param_t, thread_call_param_t);
enum thread_call_priority_t { THREAD_CALL_PRIORITY_HIGH = 0, THREAD_CALL_PRIORITY_KERNEL = 1, THREAD_CALL_PRIORITY_USER = 2, THREAD_CALL_PRIORITY_LOW = 3, THREAD_CALL_PRIORITY_KERNEL_HIGH = 4 };      // as in the kernel's header
struct thread_call { thread_call_func_t what; thread_call_param_t with; bool waits; uint64_t due; uint32_t entered; thread_call_priority_t priority; }; typedef thread_call *thread_call_t;
inline bool gNoThreadCall = false;
inline thread_call_t thread_call_allocate_with_priority(thread_call_func_t what, thread_call_param_t with, thread_call_priority_t p) { return gNoThreadCall ? nullptr : new thread_call { what, with, false, 0, 0, p }; }
inline thread_call_t thread_call_allocate(thread_call_func_t what, thread_call_param_t with) { return thread_call_allocate_with_priority(what, with, THREAD_CALL_PRIORITY_HIGH); }      // so it is there: thread_call_allocate() gives the highest
inline thread_local void (*tBeforeEnter)() = nullptr;      // what somebody else does just before the next entering of this thread; once
inline boolean_t thread_call_enter_delayed(thread_call_t c, uint64_t due) { if (auto f = tBeforeEnter) { tBeforeEnter = nullptr; f(); } const bool waited = c->waits; c->waits = true; c->due = due; c->entered++; return waited; }
inline void clock_interval_to_deadline(uint32_t n, uint32_t unit, uint64_t *to) { *to = mach_absolute_time() + uint64_t(n) * unit; }
inline bool ringThreadCall(thread_call_t c) { if (!c->waits || mach_absolute_time() < c->due) return false; c->waits = false; c->what(c->with, nullptr); return true; }
