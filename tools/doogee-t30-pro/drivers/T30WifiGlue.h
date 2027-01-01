// SPDX-License-Identifier: BSD-2-Clause-Patent
// The radio driver's way to the rest of macOS, included by T30Conn.cpp only: a network interface (en1: the port that reserves the unit, the IOEthernetController on
// it), the control socket for the four messages of WPA2 (the contract of Sm8750WifiNet.h, so upstream's supplicant runs unchanged), and the queue of frames to send.
// Nothing of it exists before the first good command 5 or 9. No name, address or key goes into the log.
// Locks: `gate` (here) is only held for copies, never while something else is called but a wakeup. The radio itself is the owner thread's alone.
#ifndef T30_WIFI_GLUE_H
#define T30_WIFI_GLUE_H
#include <IOKit/IOWorkLoop.h>
#include <kern/thread.h>
#include <net/kpi_interface.h>
#include <net/if.h>
#include <sys/kern_control.h>
#include <sys/kpi_mbuf.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-anon-enum-enum-conversion"
#define __PRIVATE_SPI__
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IONetworkMedium.h>
#pragma clang diagnostic pop
#include "Sm8750WifiNet.h"
#include "T30WifiMenu.h"

namespace t30glue {
constexpr uint32_t kSlots = 256, kSlotBytes = 1520, kOrders = 16;
struct Slot { uint32_t n; uint8_t data[kSlotBytes - 4]; };
struct Order { uint32_t n; uint8_t data[SM8750_WIFI_8021X_MSG_MAX]; };
struct Glue {
  IOLock *gate = nullptr;
  Slot *slot = nullptr; uint32_t slotHead = 0, slotTail = 0;           // written behind head, read at tail
  Order *order = nullptr; uint32_t orderHead = 0, orderTail = 0;
  bool up = false, serving = false, asked = false; uint32_t unit = 0; kern_ctl_ref control = nullptr;
  uint64_t dropped = 0;
};
static Glue glue;
// For T30WifiMenu.h. The lock is made in T30Conn::start, before anything can ask.
struct MenuSys {
  IOLock *gate = nullptr;
  void lock() { IOLockLock(gate); }
  void unlock() { IOLockUnlock(gate); }
  uint64_t now() { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000; }
  void sleep(uint32_t ms) { IOSleep(ms); }
};
static MenuSys menuSys;
static t30menu::Menu<MenuSys> menu { menuSys };
static void wipe(void *p, size_t n) { volatile uint8_t *v = static_cast<uint8_t *>(p); while (n--) *v++ = 0; }

static void dropOrders() { while (glue.orderTail != glue.orderHead) { wipe(&glue.order[glue.orderTail], sizeof(Order)); glue.orderTail = (glue.orderTail + 1) % kOrders; } }      // under the gate; there may be keys in them
static void listenTo(bool on) { IOLockLock(glue.gate); glue.serving = on; if (!on) dropOrders(); IOLockUnlock(glue.gate); }      // whether anybody takes the supplicant's messages
static errno_t portConnect(kern_ctl_ref, struct sockaddr_ctl *who, void **info)
{
  IOLockLock(glue.gate);
  const bool busy = glue.unit != 0 || !who;
  if (!busy) { glue.unit = who->sc_unit; glue.asked = true; }
  IOLockUnlock(glue.gate);
  if (info) *info = nullptr;
  return busy ? EBUSY : 0;
}
static errno_t portGone(kern_ctl_ref, u_int32_t unit, void *)
{
  IOLockLock(glue.gate);
  if (glue.unit == unit) { glue.unit = 0; dropOrders(); }
  IOLockUnlock(glue.gate);
  return 0;
}
static errno_t portSend(kern_ctl_ref, u_int32_t unit, void *, mbuf_t m, int)
{
  size_t n = 0;
  for (mbuf_t at = m; at; at = mbuf_next(at)) n += mbuf_len(at);
  errno_t error = 0;
  IOLockLock(glue.gate);
  const uint32_t next = (glue.orderHead + 1) % kOrders;
  if (unit != glue.unit || n < sizeof(sm8750_wifi_8021x_hdr) || n > SM8750_WIFI_8021X_MSG_MAX) error = EINVAL;
  else if (!glue.serving) error = ENOTCONN;
  else if (next == glue.orderTail) error = ENOBUFS;
  else if (mbuf_copydata(m, 0, n, glue.order[glue.orderHead].data)) error = EINVAL;
  else { glue.order[glue.orderHead].n = uint32_t(n); glue.orderHead = next; IOLockWakeup(glue.gate, &glue, true); }
  IOLockUnlock(glue.gate);
  mbuf_freem(m);
  return error;
}
// To the supplicant. False: nobody there, or its queue is full.
static bool tellPort(uint16_t type, uint32_t seq, const void *a, uint32_t n, const void *b, uint32_t m)
{
  static uint8_t line[SM8750_WIFI_8021X_MSG_MAX];                      // only the owner thread and commands, under the driver's lock
  const uint32_t all = uint32_t(sizeof(sm8750_wifi_8021x_hdr)) + n + m;
  if (all > sizeof(line) || !glue.control) return false;
  IOLockLock(glue.gate); const uint32_t unit = glue.unit; IOLockUnlock(glue.gate);
  if (!unit) return false;
  const sm8750_wifi_8021x_hdr h = { type, uint16_t(all), seq };
  memcpy(line, &h, sizeof(h)); memcpy(line + sizeof(h), a, n); if (m) memcpy(line + sizeof(h) + n, b, m);
  const bool good = ctl_enqueuedata(glue.control, unit, line, all, CTL_DATA_EOR) == 0;
  if (type == SM8750_WIFI_8021X_PROFILE) wipe(line, all);             // there is a password in it
  return good;
}
static t30wlan::Room *room() { static t30wlan::Room *r; if (!r) r = static_cast<t30wlan::Room *>(IOMallocZeroData(sizeof(t30wlan::Room))); return r; }      // kept
static bool openPort()      // once, for good
{
  if (glue.control) return true;
  if (!glue.gate) glue.gate = IOLockAlloc();
  if (!glue.slot) glue.slot = static_cast<Slot *>(IOMallocZeroData(kSlots * sizeof(Slot)));
  if (!glue.order) glue.order = static_cast<Order *>(IOMallocZeroData(kOrders * sizeof(Order)));
  if (!glue.gate || !glue.slot || !glue.order) return false;
  kern_ctl_reg r; bzero(&r, sizeof(r));
  strlcpy(r.ctl_name, SM8750_WIFI_8021X_CONTROL, sizeof(r.ctl_name));
  r.ctl_flags = CTL_FLAG_PRIVILEGED; r.ctl_recvsize = 64 * 1024; r.ctl_sendsize = 16 * 1024;
  r.ctl_connect = portConnect; r.ctl_disconnect = portGone; r.ctl_send = portSend;
  return ctl_register(&r, &glue.control) == 0;
}
// The owner thread's wait: until something is to be sent or ordered, or the time is over.
// full: the radio takes no more frames, so one that waits here is no reason to wake up
static void rest(uint32_t us, bool full)
{
  uint64_t when; clock_interval_to_deadline(us, NSEC_PER_USEC, &when);
  IOLockLock(glue.gate);
  if ((full || glue.slotTail == glue.slotHead) && glue.orderTail == glue.orderHead && !glue.asked) IOLockSleepDeadline(glue.gate, &glue, when, THREAD_UNINT);
  IOLockUnlock(glue.gate);
}
static const Slot *nextSlot() { IOLockLock(glue.gate); const Slot *s = glue.slotTail == glue.slotHead ? nullptr : &glue.slot[glue.slotTail]; IOLockUnlock(glue.gate); return s; }
static void slotDone() { IOLockLock(glue.gate); glue.slotTail = (glue.slotTail + 1) % kSlots; IOLockUnlock(glue.gate); }
static bool nextOrder(Order &o)
{
  IOLockLock(glue.gate);
  const bool there = glue.orderTail != glue.orderHead;
  if (there) { Order &from = glue.order[glue.orderTail]; memcpy(&o, &from, sizeof(o)); wipe(&from, sizeof(from)); glue.orderTail = (glue.orderTail + 1) % kOrders; }
  IOLockUnlock(glue.gate);
  return there;
}
static bool linkAsked() { IOLockLock(glue.gate); const bool a = glue.asked; glue.asked = false; IOLockUnlock(glue.gate); return a; }
static uint32_t queueFrame(mbuf_t m)      // from any thread; does not keep m
{
  const size_t n = mbuf_pkthdr_len(m); uint32_t error = 0;
  IOLockLock(glue.gate);
  const uint32_t next = (glue.slotHead + 1) % kSlots;
  if (!glue.up) error = ENETDOWN;
  else if (n < 14 || n > 1514) error = EMSGSIZE;
  else if (next == glue.slotTail) { glue.dropped++; error = ENOBUFS; }
  else if (mbuf_copydata(m, 0, n, glue.slot[glue.slotHead].data)) error = EINVAL;
  else { const bool first = glue.slotHead == glue.slotTail; glue.slot[glue.slotHead].n = uint32_t(n); glue.slotHead = next; if (first) IOLockWakeup(glue.gate, &glue, true); }
  IOLockUnlock(glue.gate);
  return error;
}
static void setUp(bool up) { IOLockLock(glue.gate); glue.up = up; if (!up) glue.slotTail = glue.slotHead; IOLockUnlock(glue.gate); }
}  // namespace t30glue

#include "T30WifiFront.h"
#ifndef T30_HOST_TEST      // the test (drivers/tests/iokit/T30WifiGlue.h) has its own interface
#include "wifi80211/T30WifiEthernet.h"      // en1 as a Wi-Fi interface, if kern.t30_wifi_menu says so; else, and if it can not start, T30WifiNet
// What a Mac's device tree gives for its Wi-Fi: built in, unit 1 (en0 stays T30Net's), the address.
class T30WifiPort : public IOService { OSDeclareDefaultStructors(T30WifiPort) };
OSDefineMetaClassAndStructors(T30WifiPort, IOService)

class T30WifiNet;
static T30WifiNet *wifiNet;      // set once, kept

class T30WifiNet : public IOEthernetController {
  OSDeclareDefaultStructors(T30WifiNet)
  IOWorkLoop *loop = nullptr; IOEthernetInterface *interface = nullptr; IOEthernetAddress address = {}; IONetworkMedium *medium = nullptr; uint32_t queued = 0;
protected:
  bool createWorkLoop() override { loop = IOWorkLoop::workLoop(); return loop != nullptr; }
  void free() override { OSSafeReleaseNULL(loop); IOEthernetController::free(); }
public:
  IOWorkLoop *getWorkLoop() const override { return loop; }
  bool start(IOService *provider) override;
  IOReturn getHardwareAddress(IOEthernetAddress *a) override { *a = address; return kIOReturnSuccess; }
  IOReturn enable(IONetworkInterface *) override { return kIOReturnSuccess; }
  IOReturn disable(IONetworkInterface *) override { return kIOReturnSuccess; }
  UInt32 getFeatures() const override { return kIONetworkFeatureNoBSDWait; }
  UInt32 outputPacket(mbuf_t m, void *) override { const uint32_t error = t30glue::queueFrame(m); freePacket(m); return error; }
  IOReturn setPromiscuousMode(bool) override { return kIOReturnSuccess; }
  IOReturn setMulticastMode(bool) override { return kIOReturnSuccess; }
  IOReturn setMulticastList(IOEthernetAddress *, UInt32) override { return kIOReturnSuccess; }
  void input(const uint8_t *p, uint32_t n)
  {
    mbuf_t m = allocatePacket(n);
    if (!m) return;
    if (mbuf_copyback(m, 0, n, p, MBUF_DONTWAIT)) { freePacket(m); return; }
    interface->inputPacket(m, n, IONetworkInterface::kInputOptionQueuePacket); queued++;
  }
  void flush() { if (queued) { queued = 0; interface->flushInputQueue(); } }
  void link(bool up)
  {
    setLinkStatus(up ? kIONetworkLinkValid | kIONetworkLinkActive : kIONetworkLinkValid, medium, up ? 72000000 : 0);
    if (ifnet_t i = interface->getIfnet()) ifnet_set_flags(i, up ? IFF_RUNNING : 0, IFF_RUNNING);
  }
};
OSDefineMetaClassAndStructors(T30WifiNet, IOEthernetController)

bool T30WifiNet::start(IOService *provider)
{
  OSData *a = OSDynamicCast(OSData, provider->getProperty("local-mac-address"));
  if (wifiNet || !a || a->getLength() != sizeof(address.bytes)) return false;
  memcpy(address.bytes, a->getBytesNoCopy(), sizeof(address.bytes));
  if (!IOEthernetController::start(provider)) return false;
  OSDictionary *media = OSDictionary::withCapacity(1);
  medium = IONetworkMedium::medium(IOMediumType(kIOMediumEthernetAuto) | IOMediumType(kIOMediumOptionFullDuplex), 0);
  const bool good = media && medium && IONetworkMedium::addMedium(media, medium) && publishMediumDictionary(media);
  OSSafeReleaseNULL(media);
  if (!good) { say("the interface has no medium"); return false; }
  setSelectedMedium(medium);
  setLinkStatus(kIONetworkLinkValid, medium, 0);
  if (!attachInterface(reinterpret_cast<IONetworkInterface **>(&interface), false)) { say("the interface can not be attached"); return false; }
  interface->registerService();
  retain();
  __atomic_store_n(&wifiNet, this, __ATOMIC_RELEASE);
  say("network interface published, no link yet");
  return true;
}

namespace t30glue {
static T30WifiNet *net() { return __atomic_load_n(&wifiNet, __ATOMIC_ACQUIRE); }
static void netInput(const uint8_t *p, uint32_t n) { const FrontUse f; if (f.good) front.client.input(front.client.ctx, p, n, 0); else if (T30WifiNet *i = net()) i->input(p, n); }
static void netFlush() { const FrontUse f; if (f.good) front.client.flush(front.client.ctx); else if (T30WifiNet *i = net()) i->flush(); }
static void netLink(bool up)
{
  setUp(up);
  const FrontUse f;
  if (f.good) front.client.link(front.client.ctx, up ? SM8750_WIFI_LINK_DATA : SM8750_WIFI_LINK_DOWN, frontOwn, up ? 72 : 0);
  else if (T30WifiNet *i = net()) i->link(up);
}
// Once: the port with the tablet's own address, on which macOS then starts T30WifiNet.
static bool publish(IOService *owner, const uint8_t *mac)
{
  static bool done;
  if (done) return true;
  T30WifiPort *port = new T30WifiPort;
  if (!port || !port->init()) { OSSafeReleaseNULL(port); return false; }
  const uint32_t unit = 1;
  OSData *b = OSData::withCapacity(0), *u = OSData::withBytes(&unit, sizeof(unit)), *a = OSData::withBytes(mac, 6);
  if (b) port->setProperty("built-in", b);
  if (u) port->setProperty("network-interface-unit-en", u);
  if (a) port->setProperty("local-mac-address", a);
  memcpy(frontOwn, mac, sizeof(frontOwn));
  if (menu.modeNow() != t30menu::kPlain) port->setProperty("t30-wifi-menu", kOSBooleanTrue);
  OSSafeReleaseNULL(b); OSSafeReleaseNULL(u); OSSafeReleaseNULL(a);
  if (!port->attach(owner)) { port->release(); return false; }
  if (!port->start(owner)) { port->detach(owner); port->release(); return false; }
  menu.isPublished();                                                  // from here on it stays what it is
  port->registerService();
  return done = true;                                                  // kept for good
}
}  // namespace t30glue
#endif
namespace t30glue {
static bool startThread(void (*run)(void *, wait_result_t), void *me)
{
  thread_t t;
  if (kernel_thread_start(run, me, &t) != KERN_SUCCESS) return false;
  thread_deallocate(t);
  return true;
}
static void endThread() { thread_terminate(current_thread()); }
}  // namespace t30glue
#endif
