// SPDX-License-Identifier: BSD-2-Clause-Patent
// The tablet's USB port as a serial port on the Mac (/dev/cu.usbmodem*), with the kernel's console text, from the start of the boot on (pstore-console=).
// Read it with tools/usb-log.sh. What it can not show: text from before the storage and IOKit run is sent later, and a panic's text not at all.
//   t30-usb=1   only show the clocks' state      t30-usb=2   switch the controller on and connect
//   t30-usb-fake=1   for QEMU, which has no such hardware: plain memory instead of the registers, so only the driver's frame is tested
//   t30-usb-shell=1  a second port, /dev/t30usb on the tablet, for userland/t30-shell.c: a root shell without a password for whoever holds the cable
//                    (with t30-usb-fake=1 the driver types a few commands itself and logs the answers)
// Register facts: the tablet's device tree (usb0@11200000, usb-phy@11f40000) and its Android modules musb_hdrc, phy-mtk-tphy, clk-mt6789, clk-mt6789-bus.
// Supplies, the Type-C controller and the PHY's fuse calibration are left as the bootloader has them.
// The keyboard case (pogo pins) is only LOOKED AT by itself: kern.t30_dock and the "case" lines show its five pins (DockPins.h).
//   sysctl -w kern.t30_dock_run="..."   the one thing that switches: 5 V to the case or the keyboard probe, for a time (DockGlue.h, PogoDock.h; the steps: work/pogo/PLAN.md). Off at every start
//   ... "keyboard SECONDS": the case's keyboard and its trackpad, a mouse, are HID devices of macOS for that long (T30UsbHID, DockKeys.h), all but its keys for power and sleep. The cable's log and shell wait meanwhile
//   sysctl kern.t30_dock_wait   for the service of everyday use (root): waits until the case, the cable or the trial changes, and says how it is (DockGlue.h: waitLine())
//   t30-usb-fake=9   for QEMU: the made-up case in everyday use, with a look at the cable in between
//   t30-usb-fake=8   for QEMU: a made-up case (DockFake.h), two trials, then a restart in the middle of a third
//   t30-usb-fake=5, 6, 7   for QEMU: 5 V "on" in plain memory, then this driver's dock thread hangs, a restart, a panic: the log must show the cut each time
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <miscfs/devfs/devfs.h>
#include <stdarg.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/proc.h>
#include <sys/select.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include "MusbGadget.h"
#include "LogCursor.h"      // from the OnePlus project
#include "DockPins.h"
#include "DockGlue.h"
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/thread_call.h>

namespace {
uint32_t number(const char *name, uint32_t other) { uint32_t v; return PE_parse_boot_argn(name, &v, sizeof(v)) ? v : other; }
uint64_t microseconds() { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000; }
struct Area {
  IOMemoryMap *map = nullptr;
  bool fake(uint64_t bytes) { auto *b = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut, bytes, 4096); if (b) { bzero(b->getBytesNoCopy(), bytes); map = b->map(); } return map; }
  bool open(uint64_t at, uint64_t bytes)
  {
    IODeviceMemory *range = IODeviceMemory::withRange(at, bytes);
    map = range ? range->map(kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(range);
    return map;
  }
  template <class T> volatile T &at(uint32_t offset) { return *reinterpret_cast<volatile T *>(map->getVirtualAddress() + offset); }
  uint32_t read(uint32_t offset) { const uint32_t v = at<uint32_t>(offset); __asm__ volatile("dmb oshld" ::: "memory"); return v; }
  void write(uint32_t offset, uint32_t v) { __asm__ volatile("dsb sy" ::: "memory"); at<uint32_t>(offset) = v; __asm__ volatile("dsb sy" ::: "memory"); }
  void change(uint32_t offset, uint32_t clear, uint32_t set) { write(offset, (read(offset) & ~clear) | set); }
};
}

// ---- /dev/t30usb: the second port as a device file. After the OnePlus project's /dev/sm8750usb (Sm8750Dwc3.cpp, Copyright (c) 2026 Leo Zhang) ----

namespace {
struct Ring {
  uint8_t *at; uint32_t size, head = 0, used = 0;
  uint32_t space() const { return size - used; }
  void put(const uint8_t *p, uint32_t n) { for (uint32_t i = 0; i < n; i++) at[(head + used + i) % size] = p[i]; used += n; }
  uint32_t get(uint8_t *p, uint32_t most) { const uint32_t n = used < most ? used : most; for (uint32_t i = 0; i < n; i++) p[i] = at[(head + i) % size]; head = (head + n) % size; used -= n; return n; }
};
uint8_t fromMacBytes[8192], toMacBytes[65536];
Ring fromMac = {fromMacBytes, sizeof(fromMacBytes)}, toMac = {toMacBytes, sizeof(toMacBytes)};
IOLock *pipeLock;
bool pipeOpen, macThere;      // a program has the file open; the Mac has the port open
struct selinfo readers, writers;      // only with pipeLock held: selwakeup() also takes the wait queue apart, which must not meet a selrecord()

int pipeOpenFile(dev_t, int, int, struct proc *)
{
  IOLockLock(pipeLock); const bool busy = pipeOpen; pipeOpen = true; IOLockUnlock(pipeLock);
  return busy ? EBUSY : 0;
}
int pipeCloseFile(dev_t, int, int, struct proc *)
{
  IOLockLock(pipeLock); pipeOpen = false; fromMac.used = 0; IOLockUnlock(pipeLock);
  return 0;
}
int pipeRead(dev_t, struct uio *uio, int flags)
{
  int error = 0; uint8_t part[512];
  IOLockLock(pipeLock);
  while (!fromMac.used && !error) error = flags & IO_NDELAY ? EWOULDBLOCK : msleep(&fromMac, IOLockGetMachLock(pipeLock), PZERO | PCATCH, "t30usb", nullptr);
  while (!error && uio_resid(uio) > 0 && fromMac.used) {
    const uint32_t n = fromMac.get(part, static_cast<uint32_t>(IOMin(uio_resid(uio), static_cast<user_ssize_t>(sizeof(part)))));
    IOLockUnlock(pipeLock); error = uiomove(reinterpret_cast<char *>(part), static_cast<int>(n), uio); IOLockLock(pipeLock);
  }
  IOLockUnlock(pipeLock);
  return error;
}
// What is written while the Mac has the port closed is dropped, so that no program waits for a Mac that is not there
int pipeWrite(dev_t, struct uio *uio, int flags)
{
  int error = 0; uint8_t part[512];
  while (!error && uio_resid(uio) > 0) {
    IOLockLock(pipeLock);
    while (macThere && !toMac.space() && !error) error = flags & IO_NDELAY ? EWOULDBLOCK : msleep(&toMac, IOLockGetMachLock(pipeLock), PZERO | PCATCH, "t30usb", nullptr);
    const uint32_t room = macThere ? toMac.space() : sizeof(part);
    IOLockUnlock(pipeLock);
    if (error) break;
    const uint32_t n = static_cast<uint32_t>(IOMin(uio_resid(uio), static_cast<user_ssize_t>(IOMin(room, static_cast<uint32_t>(sizeof(part))))));
    error = uiomove(reinterpret_cast<char *>(part), static_cast<int>(n), uio);      // one program writes at a time (only one has the file open), so the room stays
    IOLockLock(pipeLock); if (!error && macThere && toMac.space() >= n) toMac.put(part, n); IOLockUnlock(pipeLock);
  }
  return error;
}
int pipeSelect(dev_t, int which, void *list, struct proc *p)
{
  int ready = 0;
  IOLockLock(pipeLock);
  if (which == FREAD) { ready = static_cast<int>(fromMac.used); if (!ready) selrecord(p, &readers, list); }
  else if (which == FWRITE) { ready = macThere ? static_cast<int>(toMac.space()) : 1; if (!ready) selrecord(p, &writers, list); }
  IOLockUnlock(pipeLock);
  return ready;
}
int pipeControl(dev_t, u_long, caddr_t, int, struct proc *) { return ENOTTY; }
const struct cdevsw pipeFile = {pipeOpenFile, pipeCloseFile, pipeRead, pipeWrite, pipeControl, eno_stop, eno_reset, nullptr, pipeSelect, eno_mmap, eno_strat, eno_getc, eno_putc, 0};

void makePipe(void *, wait_result_t)
{
  if (OSDictionary *what = IOService::resourceMatching("IOBSD")) { if (IOService *bsd = IOService::waitForMatchingService(what)) bsd->release(); what->release(); }
  const int major = cdevsw_add(-1, &pipeFile);
  void *node = major >= 0 ? devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0600, "t30usb") : nullptr;
  IOLog("T30Usb: /dev/t30usb %s\n", node ? "created" : "NOT created");
}

// ---- Where the next start goes: the watchdog's non-reset register, as Android's kernel sets it (device tree: syscon-reboot-mode,
// offset 0x24, mask 0xf; 2 recovery, 3 bootloader). The bootloader reads it at the next start. sysctl -w kern.t30_restart_into=3; reboot
Area wdt;
const char *modeName(uint32_t v) { return v == 3 ? "fastboot" : v == 2 ? "recovery" : v == 0 ? "the normal start" : "?"; }
int restartInto(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  int v = static_cast<int>(wdt.read(0x24) & 0xf);
  const int error = sysctl_handle_int(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  if (v != 0 && v != 2 && v != 3) return EINVAL;
  wdt.change(0x24, 0xf, static_cast<uint32_t>(v));
  IOLog("T30Usb: the next start goes to %s (watchdog 0x24 now %#x)\n", modeName(static_cast<uint32_t>(v)), wdt.read(0x24));
  return 0;
}
// MANUAL: a driver adds it after startup; SYSCTL_PROC would make a permanent, read-only entry that only startup can add
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_restart_into, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, restartInto, "I", "next start: 0 normal, 2 recovery, 3 fastboot");

// ---- The keyboard case's pins, READ ONLY: GPIO 10 low = attached, 0 low = lid closed, 41 USB switch (0 USB-C, 1 pogo), 36 5 V, 34 enable ----
// At the start and afterwards only the GPIO block 0x10005000 is read, which T30Touch, T30Battery and T30Conn use too. The two pull blocks are read only after `sysctl -w kern.t30_dock=pulls`:
// that they need no clock is inferred from the device tree, not measured, and a wrong guess would stop the tablet there. The log says so first, and gives itself time to get out.
Area gpio, pullA, pullB;      // 0x10005000; 0x11ea0000 (pins 0 and 10), 0x11e20000 (34, 36, 41)
bool dockThere, pullsBusy;
t30usb::Steady dockSeen, lidSeen;      // written by the driver's thread alone; the sysctl shows the counts as they are
void dockText(char *to, size_t room, bool pulls)
{
  static constexpr uint8_t all[] = {t30usb::kDetect, t30usb::kLid, t30usb::kEnable, t30usb::kPower, t30usb::kSwitch};
  t30usb::PinWords w = t30usb::readPins([](uint32_t o) { return gpio.read(o); });
  if (pulls) t30usb::readPulls(w, [](uint32_t o) { return pullA.read(o); }, [](uint32_t o) { return pullB.read(o); });
  int n = snprintf(to, room, "case %s, lid %s, pins %s;", !t30usb::detectValid(w) ? "unknown" : t30usb::docked(w) ? "attached" : "off", t30usb::lidClosed(w) ? "closed" : "open", t30usb::atRest(w) ? "at rest" : "NOT AT REST");
  for (uint8_t number : all) {
    const t30usb::Pin p = t30usb::pin(w, number);
    if (n > 0 && static_cast<size_t>(n) < room) n += snprintf(to + n, room - static_cast<size_t>(n), " %u: mode %u %s out %u in %u%s%s%s;", number, p.mode, p.output ? "output" : "input", p.out, p.in,
                                                              pulls ? " pull " : "", !pulls ? "" : p.pullUp ? "up" : p.pullDown ? "" : "none", pulls && p.pullDown ? "down" : "");
  }
  if (n > 0 && static_cast<size_t>(n) < room) snprintf(to + n, room - static_cast<size_t>(n), " changes: case %u, lid %u", dockSeen.changes, lidSeen.changes);
}
int dockPulls()
{
  if (__atomic_exchange_n(&pullsBusy, true, __ATOMIC_ACQUIRE)) return EBUSY;
  IOLog("T30Usb: keyboard case: reading the pull blocks 0x11ea0000 and 0x11e20000 now, as asked. If nothing follows this line, one of them has no clock\n"); IOSleep(500);
  const bool fake = number("t30-usb-fake", 0) != 0;
  const bool there = (pullA.map || (fake ? pullA.fake(0x1000) : pullA.open(0x11ea0000, 0x1000))) && (pullB.map || (fake ? pullB.fake(0x1000) : pullB.open(0x11e20000, 0x1000)));
  if (there) { char line[400]; dockText(line, sizeof(line), true); IOLog("T30Usb: keyboard case with pulls: %s\n", line); } else IOLog("T30Usb: the pull blocks can not be mapped\n");
  __atomic_store_n(&pullsBusy, false, __ATOMIC_RELEASE);
  return there ? 0 : ENOMEM;
}
int dockShow(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  char line[400]; dockText(line, sizeof(line), false);
  const int error = sysctl_handle_string(oidp, line, sizeof(line), req);
  if (error || !req->newptr) return error;
  return strcmp(line, "pulls") ? EINVAL : dockPulls();
}
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_dock, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, dockShow, "A", "keyboard case: its pins, only looked at; pulls: log their pull resistors too");
void dockStart()
{
  dockThere = number("t30-usb-fake", 0) ? gpio.fake(0x1000) : gpio.open(0x10005000, 0x1000);
  if (!dockThere) { IOLog("T30Usb: the keyboard case's pins can not be mapped\n"); return; }      // the port works as ever
  char line[400]; dockText(line, sizeof(line), false); IOLog("T30Usb: keyboard case at the start: %s\n", line);
  sysctl_register_oid(&sysctl__kern_t30_dock);
}
// Every 10 ms, four reads: the case attached or taken off (52 ms steady, as Android waits), the lid opened or closed
void dockLook(uint64_t now)
{
  static uint64_t looked;
  if (!dockThere || now - looked < 10000) return;
  looked = now;
  t30usb::PinWords w = {}; w.dir0 = gpio.read(0x000); w.in0 = gpio.read(0x200); w.mode0 = gpio.read(0x300); w.mode10 = gpio.read(0x310);
  const bool first = !dockSeen.known, a = dockSeen.see(t30usb::docked(w), now, 52000), b = lidSeen.see(t30usb::lidClosed(w), now, 52000);
  if ((!a && !b) || dockSeen.changes + lidSeen.changes > 100) return;      // a loose contact must not fill the log
  char line[400]; dockText(line, sizeof(line), false);
  IOLog("T30Usb: %s: %s\n", first ? "keyboard case, first look" : a ? "KEYBOARD CASE CHANGED" : "lid changed", line);
}
// ---- end of the keyboard case's pins ----
}

// ---- the case's keyboard or mouse as macOS sees it. One for each interface and trial; macOS may keep it for a while after that, so it has its own copy of everything ----

class T30Usb;
class T30UsbHID : public IOHIDDevice {
  OSDeclareDefaultStructors(T30UsbHID)
public:
  static inline uint32_t living = 0;
  using IOHIDDevice::setReport;
  bool set(T30Usb *usb, uint32_t trial, unsigned place, const t30usb::Interface &f)      // before attach()
  {
    __atomic_add_fetch(&living, 1, __ATOMIC_RELAXED); counted = true; owner = usb; session = trial; index = place;
    vendor = f.device.vendor; product = f.device.product; release_ = f.device.release; country = f.country; interval = f.interval; usage = f.report.fields ? f.report.field[0].application : 0; keyboard = f.report.has(t30usb::kKeyboard);
    lights = t30usb::lightReport(f.report, lightId, lightBytes);
    descriptor = IOBufferMemoryDescriptor::withBytes(f.descriptor, f.descriptorBytes, kIODirectionNone); report = IOBufferMemoryDescriptor::withCapacity(t30usb::kReportMost + 1, kIODirectionNone);
    return descriptor && report;
  }
  void free() override
  {
    OSSafeReleaseNULL(report); OSSafeReleaseNULL(descriptor);
    if (counted) IOLog("T30Usb: hid: a device is gone, %u left\n", __atomic_sub_fetch(&living, 1, __ATOMIC_RELAXED));
    IOHIDDevice::free();
  }
  IOReturn newReportDescriptor(IOMemoryDescriptor **to) const override { descriptor->retain(); *to = descriptor; return kIOReturnSuccess; }
  OSString *newTransportString() const override { return OSString::withCString("USB"); }
  OSString *newManufacturerString() const override { return OSString::withCString("Doogee"); }      // our names: the case is not asked for its own
  OSString *newProductString() const override { return OSString::withCString(keyboard ? "T30 case keyboard" : "T30 case trackpad"); }
  OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(vendor, 32); }
  OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(product, 32); }
  OSNumber *newVersionNumber() const override { return OSNumber::withNumber(release_, 32); }
  OSNumber *newCountryCodeNumber() const override { return OSNumber::withNumber(country, 32); }
  OSNumber *newLocationIDNumber() const override { return OSNumber::withNumber(0x11200000, 32); }      // the controller
  OSNumber *newReportIntervalNumber() const override { return OSNumber::withNumber(interval * 1000u, 32); }
  OSNumber *newPrimaryUsagePageNumber() const override { return OSNumber::withNumber(usage >> 16, 32); }
  OSNumber *newPrimaryUsageNumber() const override { return OSNumber::withNumber(usage & 0xffff, 32); }
  bool send(const uint8_t *bytes, unsigned n) { report->setLength(n); return report->writeBytes(0, bytes, n) == n && handleReport(report, kIOHIDReportTypeInput) == kIOReturnSuccess; }
  void done() { OSSafeReleaseNULL(report); }      // from take(), on the courier's thread, which alone calls send(): nobody else ever has `report`. The descriptor stays: macOS may still ask for it
  IOReturn setReport(IOMemoryDescriptor *from, IOHIDReportType type, IOOptionBits options) override;
private:
  T30Usb *owner; IOBufferMemoryDescriptor *descriptor, *report; uint32_t session, usage; unsigned index, lightBytes; uint16_t vendor, product, release_; uint8_t country, interval, lightId; bool keyboard, lights, counted;      // all 0 at first (IOKit)
};
OSDefineMetaClassAndStructors(T30UsbHID, IOHIDDevice)

class T30Usb : public IOService {
  OSDeclareDefaultStructors(T30Usb)
public:
  bool start(IOService *provider) override;
  // for MusbGadget.h
  uint8_t rd8(uint32_t a) { const uint8_t v = usb.at<uint8_t>(a); __asm__ volatile("dmb oshld" ::: "memory"); return v; }
  uint16_t rd16(uint32_t a) { const uint16_t v = usb.at<uint16_t>(a); __asm__ volatile("dmb oshld" ::: "memory"); return v; }
  uint32_t rd32(uint32_t a) { return usb.read(a); }
  void wr8(uint32_t a, uint32_t v) { __asm__ volatile("dmb oshst" ::: "memory"); usb.at<uint8_t>(a) = static_cast<uint8_t>(v); }
  void wr16(uint32_t a, uint32_t v) { __asm__ volatile("dmb oshst" ::: "memory"); usb.at<uint16_t>(a) = static_cast<uint16_t>(v); }
  void wr32(uint32_t a, uint32_t v) { __asm__ volatile("dmb oshst" ::: "memory"); usb.at<uint32_t>(a) = v; }
  __attribute__((format(printf, 2, 3))) void note(const char *format, ...)
  {
    char line[200]; va_list list; va_start(list, format); vsnprintf(line, sizeof(line), format, list); va_end(list);
    IOLog("T30Usb: %s\n", line);
  }
  unsigned next(unsigned port, uint8_t *to, unsigned most);
  bool room(unsigned port) { if (!port) return true; IOLockLock(pipeLock); const bool yes = fromMac.space() >= 512; IOLockUnlock(pipeLock); return yes; }
  void received(unsigned port, const uint8_t *from, unsigned bytes);
  void opened(unsigned port, bool now);
  // for DockGlue.h
  uint64_t now() { return microseconds(); }
  void sleep(unsigned ms) { IOSleep(ms); }
  void spin(unsigned us) { IODelay(us); }
  bool fake() { return number("t30-usb-fake", 0) != 0; }
  uint32_t gpio(uint32_t offset) { return ::gpio.read(offset); }
  void gpioWrite(uint32_t offset, uint32_t v);
  uint32_t phyRead() { return phy.read(0x36c); }
  void phyChange(uint32_t clear, uint32_t set) { phy.change(0x36c, clear, set); }
  bool reset();
  bool ready();
  void gadget(bool on) { if (!usbGadget || pretending) return; if (on) usbGadget->begin(); else usbGadget->end(); }      // begin() forgets all of the Mac's settings
  t30usb::Desk *desk();
  bool timer();
  void vnote(const char *format, va_list list) { char line[256]; vsnprintf(line, sizeof(line), format, list); IOLog("T30Usb: %s\n", line); }
  t30usb::Host<t30usb::DockGlue<T30Usb>> *make(t30usb::DockGlue<T30Usb> &glue) { return new t30usb::Host<t30usb::DockGlue<T30Usb>>(glue); }
  bool madeUp() { return number("t30-usb-fake", 0) >= 8; }
  void asked(uint32_t &setups, uint32_t &resets) { if (usbGadget) { setups = usbGadget->count.setups; resets = usbGadget->count.resets; } else setups = resets = 0; }
  void wake() { IOLockLock(waitLock); IOLockWakeup(waitLock, &waitLock, false); IOLockUnlock(waitLock); }      // held by the waiting ones only for a look at one number
  // for DockKeys.h
  t30usb::Keys<T30Usb> *courier();
  bool publish(uint32_t session, unsigned i, const t30usb::Interface &f);
  bool hand(unsigned i, const uint8_t *bytes, unsigned n) { return hid[i]->send(bytes, n); }
  void take(unsigned i) { hid[i]->terminate(); hid[i]->done(); OSSafeReleaseNULL(hid[i]); }      // not kIOServiceSynchronous: who still has it open gives it back in his own time
  unsigned living() { return __atomic_load_n(&T30UsbHID::living, __ATOMIC_RELAXED); }
  void powerKey() { if (t30usb::Desk *d = __atomic_load_n(&board, __ATOMIC_ACQUIRE)) __atomic_add_fetch(&d->powerKeys, 1, __ATOMIC_RELEASE); }
  void light(uint32_t session, unsigned i, const uint8_t *bytes, unsigned n) { keys->light(session, i, bytes, n); }
  void systemWillShutdown(IOOptionBits specifier) override { if (dock) dock->shutdown(); IOService::systemWillShutdown(specifier); }
  IOReturn setPowerState(unsigned long, IOService *) override { return kIOPMAckImplied; }
  IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4) override;

private:
  using Gadget = t30usb::Gadget<T30Usb>;
  Area usb, phy, top, infra, pll, text;
  uint32_t textBytes;
  sm8750usb::LogCursor cursor;
  Gadget *usbGadget = nullptr; bool pretending = false;
  t30usb::DockGlue<T30Usb> *dock = nullptr; thread_call_t ticker = nullptr;
  t30usb::Keys<T30Usb> *keys = nullptr; T30UsbHID *hid[t30usb::kPipes] = {};      // hid: the courier's alone
  t30usb::Desk *board = nullptr;      // T30Battery's, once desk() has found it
  IOLock *waitLock = nullptr;      // kern.t30_dock_wait
  void dockCommands();
  void tickAgain() { uint64_t at; clock_interval_to_deadline(t30usb::kTickMs, kMillisecondScale, &at); thread_call_enter_delayed(ticker, at); }
  friend int dockRun(struct sysctl_oid *, void *, int, struct sysctl_req *);
  friend int dockWait(struct sysctl_oid *, void *, int, struct sysctl_req *);
  void clocks(const char *when);
  void switchOn();
  void run();
  void pretend();
  void load();
  bool shell;
  static void thread(void *self, wait_result_t) { static_cast<T30Usb *>(self)->run(); }
};
OSDefineMetaClassAndStructors(T30Usb, IOService)

// ---- 5 V and the keyboard probe, only on command: DockGlue.h does it, here is what it needs of the kernel ----

namespace { T30Usb *dockOwner; }
int dockRun(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  using Given = t30usb::DockGlue<T30Usb>::Given;
  char line[640]; dockOwner->dock->state(line, sizeof(line));
  const int error = sysctl_handle_string(oidp, line, sizeof(line), req);
  if (error || !req->newptr) return error;
  if (strncmp(line, "renew", 5)) dockOwner->note("dock: asked for: %.40s", line);      // that one comes three times a minute
  const Given g = dockOwner->dock->command(line);
  return g == Given::Done ? 0 : g == Given::Unknown ? EINVAL : g == Given::Busy ? EBUSY : g == Given::Refused ? EPERM : ETIMEDOUT;      // EPERM: the state says why
}
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_dock_run, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, dockRun, "A", "keyboard case: power SECONDS [WAIT], power-cable SECONDS [WAIT], keyboard [SECONDS [WAIT]], passed-before, stop; for the service: everyday SECONDS, renew SECONDS, look SECONDS");

// Written: "SEQ MS", the last number seen and the longest wait. Read: waits until the number is another one or the time is over, then one line. Both in one call, or a write for the next read (sysctl(8)); a read without one does not wait.
// Root only, and CTLFLAG_MASKED keeps it out of `sysctl -a`. Several may wait
int dockWait(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
  if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
  T30Usb *const u = dockOwner; static uint32_t keptSeq, keptMs; static bool kept;      // with waitLock held
  uint32_t seq = 0, ms = 0; char line[256];
  if (req->newptr) {
    char t[32] = {}; if (req->newlen >= sizeof(t)) return EINVAL;
    if (const int error = SYSCTL_IN(req, t, req->newlen)) return error;
    if (!t30usb::parseWait(t, seq, ms)) return EINVAL;
  }
  if (!req->oldptr) {      // a write alone, or sysctl(8) asks for the size
    if (req->newptr) { IOLockLock(u->waitLock); keptSeq = seq; keptMs = ms; kept = true; IOLockUnlock(u->waitLock); return 0; }
    return SYSCTL_OUT(req, nullptr, sizeof(line));
  }
  int error = 0; IOLockLock(u->waitLock);
  if (!req->newptr && kept) { seq = keptSeq; ms = keptMs; kept = false; }
  uint64_t until; clock_interval_to_deadline(ms, kMillisecondScale, &until);
  while (ms && u->dock->sequence() == seq) {
    const int r = IOLockSleepDeadline(u->waitLock, &u->waitLock, until, THREAD_ABORTSAFE);
    if (r == THREAD_TIMED_OUT) break;
    if (r != THREAD_AWAKENED) { error = EINTR; break; }
  }
  IOLockUnlock(u->waitLock); if (error) return error;
  u->dock->waitLine(line, sizeof(line)); return SYSCTL_OUT(req, line, strlen(line) + 1);
}
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_dock_wait, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_MASKED, nullptr, 0, dockWait, "A", "keyboard case, for the service: write \"SEQ MS\", then a read waits for a change");

void T30Usb::gpioWrite(uint32_t offset, uint32_t v)      // 0x114 sets, 0x118 clears. Area::write: dsb sy before and after
{
  if (!fake()) { ::gpio.write(offset, v); return; }
  const uint32_t out = offset == 0x114 ? ::gpio.read(0x110) | v : ::gpio.read(0x110) & ~v; ::gpio.write(0x110, out); ::gpio.write(0x210, out);      // what the chip does by itself
}
t30usb::Desk *T30Usb::desk()
{
  t30usb::Desk *d = nullptr; OSDictionary *m = serviceMatching("T30Battery"); IOService *s = m ? copyMatchingService(m) : nullptr; OSSafeReleaseNULL(m);
  const OSSymbol *name = OSSymbol::withCString(kT30DockDesk);
  if (s && name && s->callPlatformFunction(name, false, &d, nullptr, nullptr, nullptr) != kIOReturnSuccess) d = nullptr;
  OSSafeReleaseNULL(name); if (!d) OSSafeReleaseNULL(s);      // with a desk it is kept for good
  __atomic_store_n(&board, d, __ATOMIC_RELEASE); return d;
}
bool T30Usb::timer()      // once, at the first command; it then goes on until the next start
{
  ticker = thread_call_allocate_with_priority([](thread_call_param_t me, thread_call_param_t) { T30Usb *u = static_cast<T30Usb *>(me); u->dock->tick(); u->tickAgain(); }, this, THREAD_CALL_PRIORITY_HIGH);
  if (ticker) tickAgain();
  return ticker;
}
t30usb::Keys<T30Usb> *T30Usb::courier()      // once, at the first keyboard command; it then goes on until the next start
{
  if (!keys) keys = new t30usb::Keys<T30Usb>(*this);
  thread_t t = nullptr; if (!keys || kernel_thread_start([](void *me, wait_result_t) { for (;;) IOSleep(static_cast<T30Usb *>(me)->keys->step() ? 1 : 20); }, this, &t) != KERN_SUCCESS) return nullptr;
  thread_deallocate(t); return keys;
}
bool T30Usb::publish(uint32_t session, unsigned i, const t30usb::Interface &f)
{
  T30UsbHID *d = OSTypeAlloc(T30UsbHID);
  if (!d || !d->init() || !d->set(this, session, i, f) || !d->attach(this)) { OSSafeReleaseNULL(d); return false; }
  if (!d->start(this)) { d->detach(this); d->release(); return false; }
  hid[i] = d; return true;
}
// Only the lights. It must not wait (DockKeys.h, light()). The case's own reports 5, 6 and 8 are its maker's: nobody writes them
IOReturn T30UsbHID::setReport(IOMemoryDescriptor *from, IOHIDReportType type, IOOptionBits options)
{
  uint8_t b[2] = {};
  if (type != kIOHIDReportTypeOutput || !lights || (options & 0xff) != lightId || !from || from->getLength() != lightBytes) return kIOReturnUnsupported;
  if (from->readBytes(0, b, lightBytes) != lightBytes) return kIOReturnError;
  owner->light(session, index, b, lightBytes); return kIOReturnSuccess;
}
IOReturn T30Usb::callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4)
{
  if (!name || !name->isEqualTo("IOPlatformPanicAction")) return IOService::callPlatformFunction(name, wait, p1, p2, p3, p4);      // as T30Ufs
  if (dock && dock->panicked()) printf("T30Usb: dock: panic: the 5 V was on and is cut, output word %#x\n", ::gpio.read(0x110));      // after the write
  return kIOReturnSuccess;
}
void T30Usb::dockCommands()      // no commands without the cut at a shutdown and at a panic
{
  if (!dockThere) return;
  if (fake()) { ::gpio.write(0x010, 0x3ff7fc); ::gpio.write(0x200, ~(1u << 10)); }      // the pins as on the tablet, the case attached
  if (!(waitLock = IOLockAlloc()) || !(dock = new t30usb::DockGlue<T30Usb>(*this))) return;
  static IOPMPowerState states[2] = { { kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },      // into the power plane, so that systemWillShutdown comes (as T30Ufs)
                                      { kIOPMPowerStateVersion1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 } };
  PMinit();
  if (IOService *root = getPMRootDomain()) root->joinPMtree(this);
  const bool power = registerPowerDriver(this, states, 2) == kIOReturnSuccess;
  OSNumber *priority = OSNumber::withNumber(1000ULL, 32); const bool panics = priority && setProperty("IOPlatformPanicAction", priority); OSSafeReleaseNULL(priority);
  registerService();      // this puts the panic action in its list
  if (!power || !panics) { note("dock: no commands: no word of a shutdown or a panic"); return; }
  dock->watch();      // not only when the service asks: DockPlug.h says why. Two registers of the charger once a second, and no setting is changed; while CC does not answer whole readings, which choose the channel to measure (0x1a6) as T30Battery itself does
  dockOwner = this; sysctl_register_oid(&sysctl__kern_t30_dock_run); sysctl_register_oid(&sysctl__kern_t30_dock_wait);
}

// ---- the console's text ----

unsigned T30Usb::next(unsigned port, uint8_t *to, unsigned most)
{
  if (port) {
    IOLockLock(pipeLock); const bool full = !toMac.space(); const uint32_t n = toMac.get(to, most);
    if (n) selwakeup(&writers);
    IOLockUnlock(pipeLock);
    if (n && full) wakeup(&toMac);
    return n;
  }
  if (!textBytes) return 0;
  cursor.sync(text.read(4), microseconds());
  const uint32_t can = cursor.readable(), n = can < most ? can : most;
  for (uint32_t i = 0; i < n; i++) { const uint32_t x = 12 + cursor.index(cursor.sent + i); to[i] = static_cast<uint8_t>(text.at<uint32_t>(x & ~3u) >> 8 * (x & 3)); }
  cursor.consume(n);
  return n;
}
void T30Usb::opened(unsigned port, bool now)
{
  if (!port) { if (now) cursor.open(true); else cursor.close(512); return; }      // opened again: go on, and repeat the last packet, which may not have arrived
  IOLockLock(pipeLock); macThere = now; if (!now) toMac.used = 0; selwakeup(&writers); IOLockUnlock(pipeLock);
  wakeup(&toMac);
}
void T30Usb::received(unsigned port, const uint8_t *from, unsigned bytes)
{
  if (!port) return;      // nobody reads what the Mac sends to the log's port
  IOLockLock(pipeLock); if (pipeOpen) fromMac.put(from, bytes); selwakeup(&readers); IOLockUnlock(pipeLock);
  wakeup(&fromMac);
}

// t30-usb-fake=3, for QEMU: load. `cat` on a raw terminal gives back every byte; in every other MiB the next piece waits for the last one to come back, so that the relay program goes to sleep in select() for each
void T30Usb::load()
{
  static const char start[] = "stty raw -echo; exec cat\n"; static uint8_t out[512]; uint8_t in[64];
  const unsigned total = number("t30-usb-load", 4) << 20; unsigned sent = 0, back = 0, wrong = 0, idle = 0, seed = 1;
  const auto pattern = [](unsigned i) { return static_cast<uint8_t>(i * 7 + (i >> 8) * 13); };
  received(1, reinterpret_cast<const uint8_t *>(start), sizeof(start) - 1); IOSleep(5000); while (next(1, out, sizeof(out))) {}
  IOLog("T30LOAD: begin, %u bytes\n", total);
  while (back < total && idle < 32000) {
    bool did = false;
    if (sent < total && sent - back < (sent >> 20 & 1 ? 2048u : 1u) && room(1)) {
      seed = seed * 1103515245 + 12345; unsigned n = 1 + (seed >> 16) % (sent >> 20 & 1 ? sizeof(in) : 4); if (n > total - sent) n = total - sent;
      for (unsigned i = 0; i < n; i++) in[i] = pattern(sent + i);
      received(1, in, n); sent += n; did = true;
    }
    const unsigned got = next(1, out, sizeof(out));
    for (unsigned i = 0; i < got; i++) wrong += out[i] != pattern(back + i);
    if (got) { if ((back ^ (back + got)) >> 20) IOLog("T30LOAD: %u MiB\n", (back + got) >> 20); back += got; did = true; }
    if (did) idle = 0; else if (++idle > 2000) IOSleep(1); else IODelay(5);
  }
  IOLog("T30LOAD: %s, sent %u, back %u, wrong %u\n", back == total && !wrong ? "PASSED" : "FAILED", sent, back, wrong); IOLog("T30LOAD: end\n");
}

// For QEMU: types like a Mac would, and logs what comes back
void T30Usb::pretend()
{
  static const char *const typed[] = {"id\n", "echo $((6*7)) `uname -m`\n", "tty; stty size\n", "cat\n", "\003", "echo after-ctrl-c\n", "i=0; while [ $i -lt 3000 ]; do echo line-$i; i=$((i+1)); done | tail -1\n",
                                      "sleep 77 &\n", "jobs\n", "kill %1\n", "exit\n", "echo new-shell $$\n", "bash /usr/local/t30/shelltest.sh\n", "ioreg -r -l -w 0 -c com_apple_driver_FairPlayIOKit | head -20; echo fp-entries $(ioreg -r -c com_apple_driver_FairPlayIOKit | grep -c FairPlay)\n", "sysctl kern.t30_restart_into; sysctl -w kern.t30_restart_into=3; sysctl -w kern.t30_restart_into=0; sysctl -w kern.t30_restart_into=7\n", "until [ -e /var/run/t30logd.done ]; do sleep 1; done; echo t30shell-$((1+1))\n", "reboot\n"};      // the last one only with t30-usb-fake=2; =4 panics instead, while files are being written (test of the disk after a panic)
  static const char panicking[] = "mkdir -p /var/db/t30panic; i=0; while [ $i -lt 300 ]; do echo t30-$i > /var/db/t30panic/f.$i; i=$((i+1)); done; "
                                  "(n=0; while :; do cat /bin/bash > /var/db/t30panic/big.$((n%4)); sync; n=$((n+1)); done &); sleep 4; echo T30PANIC-NOW; sysctl -w debug.panic_test=4\n";
  for (bool there = false; !there; IOSleep(200)) { IOLockLock(pipeLock); there = pipeOpen; IOLockUnlock(pipeLock); }
  opened(1, true); if (number("t30-usb-fake", 0) == 3) { IOSleep(5000); load(); return; }
  IOSleep(15000);      // until the shell has started: Ctrl-C also drops what was typed before
  uint8_t out[512]; char line[200]; unsigned n = 0;
  for (const char *t : typed) {
    if (t[0] == 'r' && number("t30-usb-fake", 0) < 2) break;
    if (t[0] == 'r' && number("t30-usb-fake", 0) == 4) t = panicking;
    if (t[0] == 'r' && number("t30-usb-fake", 0) >= 5) {
      static const char *const ends[] = {"sysctl -w kern.t30_dock_run=hang; sleep 6; sysctl kern.t30_dock\n", "reboot\n", "sysctl -w debug.panic_test=4\n"};
      static const char trials[] = "sysctl -w kern.t30_dock_run=passed-before; for n in 1 2; do sysctl -w kern.t30_dock_run='keyboard 12'; sleep 7; ioreg -r -c T30UsbHID -l -w 0 | grep -E '<class|\"(Product|CountryCode|PrimaryUsage|Transport)\"'; "
                                 "sysctl kern.t30_dock_run; sleep 10; echo trial-$n-left $(ioreg -c T30UsbHID | grep -c '<class T30UsbHID'); done; sysctl -w kern.t30_dock_run='keyboard 600'; sleep 6; sysctl kern.t30_dock_run\n";
      static const char on[] = "sysctl kern.t30_dock_run; sysctl -w kern.t30_dock_run=passed-before; sysctl -w kern.t30_dock_run='power-cable 60'; sleep 3; sysctl kern.t30_dock; sysctl kern.t30_dock_run\n";
      static const char everyday[] = "W=kern.t30_dock_wait; R=kern.t30_dock_run; ids() { ioreg -c T30UsbHID -w 0 | grep -o 'T30UsbHID.*id 0x[0-9a-f]*'; }; sysctl -n $W; sleep 2; sysctl -n $W; sysctl -w $R=passed-before; sysctl -w $R='everyday 20'; sleep 6; sysctl -n $W; ids; "
                                   "sysctl -w $R='renew 30'; sysctl -n $W; sysctl -w $R='look 10'; sysctl -n $W; ids; sleep 2; sysctl -w $R='everyday 15'; sleep 5; sysctl -n $W; ids; sysctl -w $R='look 3'; sleep 5; sysctl -n $W; echo after-look $(ioreg -c T30UsbHID | grep -c '<class T30UsbHID'); "
                                   "N=$(sysctl -n $W | sed 's/v1 seq=//; s/ .*//'); (sleep 3; sysctl -w $R='everyday 5') & date +%s; sysctl -w $W=\"$N 20000\"; date +%s; sleep 8; sysctl -n $W; sysctl $R\n";
      if (madeUp()) { const bool daily = number("t30-usb-fake", 0) == 9; received(1, reinterpret_cast<const uint8_t *>(daily ? everyday : trials), static_cast<unsigned>(strlen(daily ? everyday : trials))); IOSleep(90000); }
      else { received(1, reinterpret_cast<const uint8_t *>(on), sizeof(on) - 1); IOSleep(15000); }
      t = ends[madeUp() ? 1 : number("t30-usb-fake", 0) < 7 ? number("t30-usb-fake", 0) - 5 : 2];
    }
    received(1, reinterpret_cast<const uint8_t *>(t), static_cast<unsigned>(strlen(t)));
    const bool exiting = !strcmp(t, "exit\n");      // what is typed before the new shell's banner goes with the old shell
    bool result = t[0] != 'b' && t[0] != 'u' && !exiting;      // the long tests and exit: wait for their last line, for at most 5 minutes without any output
    for (unsigned quiet = 0; quiet < (result ? 20u : 3000u);) {
      const unsigned got = next(1, out, sizeof(out));
      if (!got) { quiet++; IOSleep(100); continue; }
      quiet = 0;
      for (unsigned i = 0; i < got; i++) { if (out[i] == '\n' || n == sizeof(line) - 1) { line[n] = 0; IOLog("T30SHELL| %s\n", line); result |= !strncmp(line, "SHELLTEST: PASSED", 17) || !strncmp(line, "SHELLTEST: FAILED", 17) || !strncmp(line, "t30shell-2", 10) || (exiting && strnstr(line, "starts a new shell", sizeof(line))); n = 0; } else if (out[i] >= ' ' && out[i] < 127) line[n++] = static_cast<char>(out[i]); }
    }
  }
}

// ---- switching on ----

void T30Usb::clocks(const char *when)
{
  const uint32_t mux = top.read(0xa0), gate = infra.read(0xac), con = pll.read(0x3c4), power = pll.read(0x3cc);
  note("%s: selector %u %s, gate %s, PLL %s (%#x %#x %#x %#x)", when, mux >> 24 & 3, mux >> 31 ? "off" : "on", gate >> 1 & 1 ? "off" : "on",
       (power & 7) == 5 ? "on" : "off", mux, gate, con, power);
}

void T30Usb::switchOn()
{
  if ((pll.read(0x3cc) & 7) != 5) {      // on already on the tablet: bit 23 of 0x3c4 reads 0 there, and writing 0x3c4 cleared its bit 31 (2026-12-17)
           // as mtk_pll_prepare: power, isolation off, enable, reset off
    pll.change(0x3cc, 0, 1); IODelay(2); pll.change(0x3cc, 2, 0); IODelay(2); pll.change(0x3cc, 0, 4); IODelay(20); pll.change(0x3c4, 0, 1u << 23);
  }
  if (top.read(0xa0) >> 31) { top.write(0xa8, 1u << 31); top.write(0x8, 1); IODelay(10); }
  infra.write(0xa8, 1u << 1);
  IOSleep(10);
  clocks("now");
}

bool T30Usb::ready()
{
  note("PHY: %#x %#x %#x %#x %#x", phy.read(0x300), phy.read(0x314), phy.read(0x318), phy.read(0x368), phy.read(0x36c));
  // u2_phy_instance_init and _power_on of phy-mtk-tphy, then set_usb_phy_mode(device) of musb_hdrc: the session and VBUS are said to be there
  constexpr uint32_t A0 = 0x300, A5 = 0x314, A6 = 0x318, A8 = 0x320, D0 = 0x368, D1 = 0x36c;
  phy.change(D0, 0x04040010, 0x10); phy.change(D1, 1u << 16, 0); phy.change(A0, 0, 0x20); phy.change(A5, 0x800, 0); phy.change(A8, 0x300, 0); phy.change(A6, 0x80000f, 2);
  phy.change(D0, 0, 1u << 18); phy.change(D0, 8, 0); phy.change(D0, 0, 8); IODelay(30); phy.change(D0, 1u << 18, 0); phy.change(D0, 8, 0);
  phy.change(D0, 1u << 26, 0); phy.change(D1, 1u << 16, 0); phy.change(A8, 0x300, 0); phy.change(D0, ~0xff41c30bu, 0);
  phy.change(A6, 0x800000, 0); phy.change(A6, 0, 0x100000); phy.change(A6, 3u << 30, 1u << 30); IODelay(800);
  phy.change(D1, 0x10, 0); phy.change(D1, 0, 0x2f); phy.change(D1, 0, 0x3f00); IOSleep(10);
  note("PHY: %#x %#x %#x %#x %#x", phy.read(0x300), phy.read(0x314), phy.read(0x318), phy.read(0x368), phy.read(0x36c));
  note("controller: version %#x, power %#x, device control %#x", rd16(t30usb::HWVERS), rd8(t30usb::POWER), rd8(t30usb::DEVCTL));
  return reset();
}

bool T30Usb::reset()      // musb_platform_reset, for both roles
{
  for (uint32_t i = 0; i < 8; i++) wr16(0x204 + 16 * i, 0);      // no DMA
  wr16(0x74, rd16(0x74) | 3); IOSleep(1);
  wr8(0x74, (rd8(0x74) & 0x3f) | 0x80);
  wr32(0xa4, 0);      // no interrupts to the CPUs, this driver looks itself
  wr8(t30usb::INDEX, 5);
  const bool answers = rd8(t30usb::INDEX) == 5;
  wr8(t30usb::INDEX, 0);
  note("after the reset: version %#x, power %#x, %s", rd16(t30usb::HWVERS), rd8(t30usb::POWER), answers ? "registers answer" : "REGISTERS DO NOT ANSWER");
  return answers;
}

void T30Usb::run()
{
  clocks("as the bootloader left it");
  if (number("t30-usb", 0) < 2) return;
  switchOn();
  if (!ready()) { note("USBTEST: FAILED, not connected"); return; }
  Gadget *g = new Gadget(*this, shell ? 2 : 1);
  if (!g) return;
  g->begin();
  note("connected, waiting for the Mac");
  usbGadget = g;
  if (shell && fake()) {
    g->end(); pretending = true; thread_t t = nullptr;
    if (dock && kernel_thread_start([](void *me, wait_result_t) { for (;; IOSleep(1)) static_cast<T30Usb *>(me)->dock->run(); }, this, &t) == KERN_SUCCESS) thread_deallocate(t);
    pretend(); return;
  }
  const uint64_t from = microseconds(); bool told = false, wasOpen = false;
  for (;;) {
    unsigned n = 0;
    dockLook(microseconds());
    if (dock && dock->run()) { IOSleep(1); continue; }      // the keyboard has the controller
    while (n < 64 && g->poll()) n++;
    if (g->open(0) && !wasOpen) { wasOpen = true; note("USBTEST: PASSED, the Mac has opened the log after %llu ms", (microseconds() - from) / 1000); }
    if (!told && !g->configured && microseconds() - from > 15000000) {
      told = true;
      note("no Mac after 15 s: %u resets, %u requests, %u refused, %u suspends; power %#x, device control %#x, PHY %#x %#x", g->count.resets, g->count.setups, g->count.stalls,
           g->count.suspends, rd8(t30usb::POWER), rd8(t30usb::DEVCTL), phy.read(0x368), phy.read(0x36c));
    }
    IOSleep(1);
  }
}

bool T30Usb::start(IOService *provider)
{
  if (!number("t30-usb", 0) || !IOService::start(provider)) return false;
  pipeLock = IOLockAlloc(); shell = number("t30-usb-shell", 0) != 0;
  if (!pipeLock) return false;
  thread_t maker;
  if (shell && kernel_thread_start(makePipe, nullptr, &maker) == KERN_SUCCESS) thread_deallocate(maker);
  uint64_t at = 0, bytes = 0;
  PE_parse_boot_argn("pstore-console", &at, sizeof(at)); PE_parse_boot_argn("pstore-console-size", &bytes, sizeof(bytes));
  if (at && bytes >= 65536 && bytes <= 16 << 20 && text.open(at, bytes)) { textBytes = static_cast<uint32_t>(bytes) - 12; cursor.init(textBytes, text.read(4), text.read(8), microseconds()); }
  else note("no console text to send (pstore-console=)");
  if (number("t30-usb-fake", 0)) { Area *all[] = {&usb, &phy, &top, &infra, &pll, &wdt}; for (Area *a : all) if (!a->fake(0x1000)) return false; }
  else if (!usb.open(0x11200000, 0x1000) || !phy.open(0x11f40000, 0x1000) || !top.open(0x10000000, 0x1000) || !infra.open(0x10001000, 0x1000) || !pll.open(0x1000c000, 0x1000) ||
           !wdt.open(0x10007000, 0x1000)) { note("no memory"); return false; }
  IOLog("T30Usb: watchdog 0x24 is %#x at the start\n", wdt.read(0x24));      // what the bootloader left there
  sysctl_register_oid(&sysctl__kern_t30_restart_into);
  dockStart();
  dockCommands();
  thread_t t;
  if (kernel_thread_start(thread, this, &t) != KERN_SUCCESS) return false;
  thread_deallocate(t);
  return true;
}
