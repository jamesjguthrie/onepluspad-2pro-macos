// SPDX-License-Identifier: BSD-2-Clause-Patent
// The tablet's USB port as a serial port on the Mac (/dev/cu.usbmodem*), with the kernel's console text, from the start of the boot on (pstore-console=).
// Read it with tools/usb-log.sh. What it can not show: text from before the storage and IOKit run is sent later, and a panic's text not at all.
//   t30-usb=1   only show the clocks' state      t30-usb=2   switch the controller on and connect
//   t30-usb-fake=1   for QEMU, which has no such hardware: plain memory instead of the registers, so only the driver's frame is tested
//   t30-usb-shell=1  a second port, /dev/t30usb on the tablet, for userland/t30-shell.c: a root shell without a password for whoever holds the cable
//                    (with t30-usb-fake=1 the driver types a few commands itself and logs the answers)
// Register facts: the tablet's device tree (usb0@11200000, usb-phy@11f40000) and its Android modules musb_hdrc, phy-mtk-tphy, clk-mt6789, clk-mt6789-bus.
// Supplies, the Type-C controller and the PHY's fuse calibration are left as the bootloader has them.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <miscfs/devfs/devfs.h>
#include <stdarg.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/proc.h>
#include <sys/select.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include "MusbGadget.h"
#include "LogCursor.h"      // from the OnePlus project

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
}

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

private:
  using Gadget = t30usb::Gadget<T30Usb>;
  Area usb, phy, top, infra, pll, text;
  uint32_t textBytes;
  sm8750usb::LogCursor cursor;
  bool ready();
  void clocks(const char *when);
  void switchOn();
  void run();
  void pretend();
  void load();
  bool shell;
  static void thread(void *self, wait_result_t) { static_cast<T30Usb *>(self)->run(); }
};
OSDefineMetaClassAndStructors(T30Usb, IOService)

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
  // musb_platform_reset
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
  if (shell && number("t30-usb-fake", 0)) { g->end(); pretend(); return; }
  const uint64_t from = microseconds(); bool told = false, wasOpen = false;
  for (;;) {
    unsigned n = 0;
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
  thread_t t;
  if (kernel_thread_start(thread, this, &t) != KERN_SUCCESS) return false;
  thread_deallocate(t);
  return true;
}
