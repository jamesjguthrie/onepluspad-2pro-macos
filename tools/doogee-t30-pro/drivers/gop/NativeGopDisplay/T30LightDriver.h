// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30: the panel's light goes off with the display and comes back after the first new picture (T30Light.h decides). Included once, by NativeGopDisplay.cpp,
// which knows both events. Nothing is mapped or read before the switch is set for the first time.
//   sysctl machdep.t30_light          0 (at each start) nothing   1 look: registers read and logged   2 work   3 one trial: dark for 2 s, then back
//   sysctl machdep.t30_light_state    what it does and the last reading
// The timer is a thread call: it does not need the display's work loop. So once the display-on event is there, a hung GPU or WindowServer can not keep the light off.
// The event itself comes from macOS. If that hangs while the display is off, the power button is the way to light: T30Battery calls kT30LightPress here.
// It looks this service up by its class name, whenever it comes; it holds none of its locks then, and this one holds its lock only for the registers and the timer.
#ifndef T30_LIGHT_DRIVER_H
#define T30_LIGHT_DRIVER_H
#include "T30Light.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOService.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/thread_call.h>
#include <sys/errno.h>
#include <sys/sysctl.h>

static constexpr const char *kT30LightPress = "t30-light-press";      // callPlatformFunction, no parameters; the same word stands in T30Battery.cpp

struct T30LightIo {
    volatile uint32_t *page[3] = {};           // topckgen, infracfg, the PWM: uncached, kept for good
    bool open()
    {
        static const uint32_t at[3] = {t30light::kMux & ~0xfffu, t30light::kGate & ~0xfffu, t30light::kPwm};
        for (unsigned i = 0; i < 3; i++) {
            if (page[i]) continue;
            IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(at[i], 0x1000, kIODirectionInOut);
            IOMemoryMap *map = md ? md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
            if (md) md->release();
            if (!map) return false;
            page[i] = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
        }
        return true;
    }
    volatile uint32_t *word(uint32_t a) const { return page[a >= t30light::kPwm ? 2 : a >= (t30light::kGate & ~0xfffu) ? 1 : 0] + (a & 0xfff) / 4; }
    uint32_t read(uint32_t a) const { return *word(a); }
    void write(uint32_t a, uint32_t v) const { *word(a) = v; OSSynchronizeIO(); }
};

class T30Light : public IOService {
    OSDeclareDefaultStructors(T30Light)
public:
    bool start(IOService *provider) override;
    void systemWillShutdown(IOOptionBits specifier) override;
    IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4) override;
    using IOService::callPlatformFunction;
    void display(bool on) { IOLockLock(lock); light.setDisplay(on, now()); go(); }
    uint32_t epoch() const { return light.epoch(); }
    void picture(uint32_t began)               // each new picture; between two display-ons only this one comparison
    {
        if (!light.waiting()) return;
        IOLockLock(lock);
        if (light.picture(began, now())) go(); else IOLockUnlock(lock);
    }
    int set(int mode);
    int get() { IOLockLock(lock); const int m = light.mode; IOLockUnlock(lock); return m; }
    void text(char *to, size_t size);
private:
    t30light::Light<T30LightIo> light;         // under lock
    IOLock *lock = nullptr;
    thread_call_t timer = nullptr;
    static uint64_t now() { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns + 1; }
    void go();
};
OSDefineMetaClassAndStructors(T30Light, IOService)
static T30Light *gT30Light = nullptr;          // set once, kept for good

// With the lock held, which it gives back: do what is due, set the timer, then log.
void T30Light::go()
{
    t30light::Say say;
    const uint64_t t = now(), next = light.step(t, &say);
    if (next) {
        uint64_t wait = 0;
        nanoseconds_to_absolutetime(next > t ? next - t : 0, &wait);
        thread_call_enter_delayed(timer, mach_absolute_time() + wait);
    }
    const t30light::Words w = light.block.words;
    const uint64_t waited = light.waitedNs / t30light::kMs;
    IOLockUnlock(lock);
    if (say != t30light::Say::Nothing)
        IOLog("T30Light: %s (on %#x duty %#x divider %#x, clock %#x %#x; last wake %llu ms)\n", t30light::kSay[unsigned(say)], w.on, w.duty, w.divider, w.mux, w.gate, waited);
}

int T30Light::set(int mode)
{
    if (mode < 0 || mode > 3) return EINVAL;
    IOLockLock(lock);
    if (mode && !light.block.io.open()) { IOLockUnlock(lock); return ENOMEM; }
    const auto answer = light.setMode(mode, now());
    const t30light::Words w = light.block.words;
    const uint32_t found = light.block.found;
    go();
    IOLog("T30Light: %d asked: %s; found at the start %#x, now on %#x commit %#x divider %#x duty %#x, clock %#x %#x\n", mode,
          answer == light.Done ? "yes" : answer == light.Busy ? "not now" : "REFUSED, the clock is off or the PWM is not as the bootloader leaves it",
          found, w.on, w.commit, w.divider, w.duty, w.mux, w.gate);
    return answer == light.Done ? 0 : answer == light.Busy ? EBUSY : ENXIO;
}

void T30Light::text(char *to, size_t size)
{
    IOLockLock(lock);
    const t30light::Words w = light.block.words;
    snprintf(to, size, "mode %d, display %s, light %s%s; dark %u lit %u (%u without a picture), failures %u, button %u (%u without macOS), last wake %llu ms; found %#x, put back %#x; "
             "last reading: on %#x commit %#x divider %#x duty %#x, clock %#x %#x", light.mode, light.display ? "on" : "off", light.block.dark() ? "DARK" : "on",
             light.stopped ? " for good" : "", light.darkened, light.lit, light.late, light.failures, light.presses, light.unanswered, light.waitedNs / t30light::kMs, light.block.found, light.block.back,
             w.on, w.commit, w.divider, w.duty, w.mux, w.gate);
    IOLockUnlock(lock);
}

static struct sysctl_oid gT30LightOid, gT30LightStateOid;
static int t30LightSysctl(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
    int value = gT30Light->get();
    const int err = sysctl_handle_int(oidp, &value, 0, req);
    return err || !req->newptr ? err : gT30Light->set(value);
}
static int t30LightStateSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
    if (req->newptr) return EPERM;
    char line[400];
    gT30Light->text(line, sizeof line);
    return SYSCTL_OUT(req, line, strlen(line) + 1);
}

bool T30Light::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;
    lock = IOLockAlloc();
    timer = thread_call_allocate_with_options([](thread_call_param_t me, thread_call_param_t) {
        T30Light *self = static_cast<T30Light *>(me);
        IOLockLock(self->lock);
        self->go();
    }, this, THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
    if (!lock || !timer) return false;
    // Into the power plane, so that systemWillShutdown comes, and on the panic list: both as T30Audio and T30Ufs.
    static IOPMPowerState states[2] = {{kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
                                       {kIOPMPowerStateVersion1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0}};
    PMinit();
    if (IOService *root = getPMRootDomain()) root->joinPMtree(this);
    if (registerPowerDriver(this, states, 2) != kIOReturnSuccess) { PMstop(); return false; }
    if (OSNumber *priority = OSNumber::withNumber(1000ULL, 32)) { setProperty("IOPlatformPanicAction", priority); priority->release(); }
    registerService();
    return true;
}

IOReturn T30Light::callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4)
{
    if (name && name->isEqualTo("IOPlatformPanicAction")) { light.block.last(); return kIOReturnSuccess; }
    if (name && name->isEqualTo(kT30LightPress)) {
        IOLockLock(lock);
        if (light.press(now())) { go(); return kIOReturnSuccess; }
        IOLockUnlock(lock);
        return kIOReturnNotReady;              // switched off, or the display is on: nothing to do
    }
    return IOService::callPlatformFunction(name, wait, p1, p2, p3, p4);
}

void T30Light::systemWillShutdown(IOOptionBits specifier)
{
    IOLockLock(lock);
    light.stop();
    go();
    IOLockLock(lock);
    const t30light::Words w = light.block.words;
    const bool dark = light.block.dark(), used = light.block.found;
    IOLockUnlock(lock);
    IOLog("T30Light: shutdown or restart: %s (last reading: on %#x duty %#x)\n", dark ? "NOT lit" : used ? "the light is on" : "the light was never touched", w.on, w.duty);
    IOService::systemWillShutdown(specifier);
}

// What NativeGopDisplay calls. Without the service (it did not start) all of it does nothing.
static T30Light *t30Light() { return __atomic_load_n(&gT30Light, __ATOMIC_ACQUIRE); }
static void t30LightStart(IOService *display)
{
    if (t30Light()) return;
    T30Light *l = new T30Light;
    if (!l) return;
    if (!l->init() || !l->attach(display)) { l->release(); return; }
    if (!l->start(display)) { l->detach(display); IOLog("T30Light: did not start; the light stays as it is\n"); return; }      // not released: PMinit may know it
    __atomic_store_n(&gT30Light, l, __ATOMIC_RELEASE);
    const auto oid = [](struct sysctl_oid &o, const char *name, unsigned kind, const char *format, int (*handler)(struct sysctl_oid *, void *, int, struct sysctl_req *), const char *what) {
        bzero(&o, sizeof o);
        o.oid_parent = &sysctl__machdep_children;
        o.oid_number = OID_AUTO;
        o.oid_kind = int(kind | CTLFLAG_LOCKED | CTLFLAG_OID2);
        o.oid_name = name;
        o.oid_handler = handler;
        o.oid_fmt = format;
        o.oid_descr = what;
        o.oid_version = SYSCTL_OID_VERSION;
        sysctl_register_oid(&o);
    };
    oid(gT30LightOid, "t30_light", CTLTYPE_INT | CTLFLAG_RW, "I", t30LightSysctl, "the panel's light with the display off: 0 left on, 1 look and log, 2 off, 3 one trial of 2 s");
    oid(gT30LightStateOid, "t30_light_state", CTLTYPE_STRING | CTLFLAG_RD, "A", t30LightStateSysctl, "what the light does and the last reading of its registers");
}
static void t30LightDisplay(bool on) { if (T30Light *l = t30Light()) l->display(on); }
static uint32_t t30LightEpoch() { T30Light *l = t30Light(); return l ? l->epoch() : 0; }
static void t30LightPicture(uint32_t began) { if (T30Light *l = t30Light()) l->picture(began); }
#endif
