// SPDX-License-Identifier: BSD-2-Clause-Patent AND GPL-2.0-only
// GPL-2.0-only: the I2C timing (acTiming, timing), a port of Linux's drivers/i2c/busses/i2c-mt65xx.c, Copyright (c) 2014 MediaTek Inc., Author: Xudong Chen. The rest: BSD-2-Clause-Patent.
// The tablet's touch screen: a FocalTech controller at address 0x38 on I2C bus 0 (Android binds fts_ts at i2c 0-0038).
//   t30-touch=1   only show the state the bootloader left: I2C clocks, the pins, the I2C controller and the external interrupt controller
//   t30-touch=2   also set up I2C bus 0 (100 kHz, polled, no DMA), read the controller's chip ID, then log touches as T30TOUCH| lines (polled)
//   t30-touch=3   the same, woken by the controller's interrupt: GPIO 9 = external interrupt 9, falling edge (the line only pulses low, a few
//                 ms per report: polling every 10 ms saw it low about 14 times a second while touching), through the GIC's INTID 276
//                 (shared by all external interrupt pins; the others stay masked). Coordinates are logged as on the screen in portrait,
//                 camera at the top, 0,0 top left: the controller's are reversed in both axes (tablet, 2026-12-19)
// External interrupts: Linux's mtk-eint.c (sens set = level, pol clear = low, dom_en routes the pin to the application CPUs).
//   t30-touch-fake=1 (QEMU, no such hardware) no registers at all: start the HID device and send a made-up stroke, to test that path
//   t30-touch-fake=2 the same stroke every 20 s for 10 minutes (for hidd and hidutil in userland)
//   t30-touch-fake=3 25 strokes without a pause, 2,525 changes: every one must reach macOS, also after the log has stopped
//   t30-touch-hid=1  also an HID touch screen (T30TouchHID, an IOHIDDevice): a multi-touch digitizer report for each change, which Apple's
//                    IOHIDEventDriver turns into digitizer events (personality in T30Touch.json, under IOHIDFamily, which holds that class: nothing of Apple's matches a touch screen)
//   t30-touch-hid=2  instead an absolute pointer (generic desktop mouse, X/Y 0..32767 over the desktop, button 1): the first finger moves
//                    the pointer and holds the button while down, so a tap clicks and a drag drags, in the login window as anywhere
//                    (macOS takes digitizer touch screens only with a matching display UUID; a pointer is taken everywhere)
//   t30-touch-pace=N  N > 0: a finger's moves go to macOS once a refresh of the panel, N us after it (T30TouchPace.h; default 12000); 0: every reading.
//                    Also kern.t30_touch_pace; kern.t30_touch_counts tells what went and what a newer reading replaced. Off with t30-touch-fake unless given
//   t30-touch-scroll=1  (default, with =2) two fingers scroll what is under them, with a run-out after a flick; the first finger's press waits up to 60 ms for a second
//                    (T30TouchScroll.h). 0: the pointer as before, with its old report descriptor. At run time (only if it was 1 at the start):
//                    kern.t30_touch_scroll          0 = every report as before; takes effect when no finger is down
//                    kern.t30_touch_scroll_points   width of the desktop in points (default 1280; 960 with the picture unit enlarging, 1920 at 1920x1200 points)
//                    kern.t30_touch_scroll_speed    per cent, 100 = the content stays under the fingers
//                    kern.t30_touch_scroll_flip     1 = up and down the other way round, 2 = left and right, 3 = both
//                    kern.t30_touch_scroll_run      the run-out: ms in which the speed falls to 1/e (default 500), 0 = none
//                    kern.t30_touch_scroll_hold     ms the press waits (default 60); 0 = none
//                    kern.t30_touch_scroll_stop     points a second: a tap that stops a faster run-out does not click (default 500); 0 = every tap clicks
//                    kern.t30_touch_scroll_right    1 = a tap of two fingers of one hand is a right click (landed within 30 ms and 40 mm)
//                    kern.t30_touch_scroll_behind   us: each refresh gets the fingers' place this long before it, for even steps (default 9000), 0 = the newest
//                    kern.t30_touch_scroll_counts   what happened so far
//                    kern.t30_touch_scroll_play=N   as if touched, in the middle of the screen (Scene below), to test without a finger
//   t30-touch-fake=4 (QEMU) every scene of kPlays, checked against the events Apple's driver makes of the reports; =5 the same every 20 s for 10 minutes
//   t30-touch-rotate=90|270|0  the desktop's rotation for =2 (NativeGopDisplay's t30-rotate; default 90): 90 = desktop x along the
//                    portrait screen's y, desktop y = 1599 - portrait x (the panel's top edge on the left of the landscape picture)
// Bus timing: Linux's i2c-mt65xx.c (mtk_i2c_set_speed, _calculate_speed, _check_ac_timing, _init_hw for timing_adjust + ltiming_adjust).
// Register facts: the tablet's device tree (i2c@11e00000, apirq@1000b000, pinctrl@10005000, the overlay's focaltech@38: reset GPIO 152,
// interrupt GPIO 9 falling edge) and its Android modules i2c-mt65xx (mt6983_compat, mt_i2c_regs_v2), clk-mt6789-i2c, pinctrl-mt6789, focaltech.
// Reading a block whose clock is off can stop the bus on some chips: the I2C controller is only read when both of its clocks are on.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <sys/sysctl.h>
#include "T30TouchPace.h"
#include "T30TouchScroll.h"

// GIC SPIs, from the kernel's ArmCpu (the OnePlus project): weak, so that a kernel without it leaves the driver polling
extern "C" __attribute__((weak)) IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context, uint32_t *readback, uint64_t *router);
extern "C" __attribute__((weak)) uint64_t armcpu_spi_count(uint32_t intid);

namespace {
constexpr uint32_t kIntid = 276, kPin = 1u << 9;      // apirq@1000b000: SPI 244; EINT 9 in bank 0
constexpr unsigned kWidth = 1600, kHeight = 2560, kWidthTenthMm = 1480, kHeightTenthMm = 2370;      // 11 inches, 16:25.6
constexpr unsigned kContacts = 10, kReportBytes = 2 + 6 * kContacts;      // report ID, 10 x { flags, id, x, y }, contact count
uint32_t number(const char *name, uint32_t other) { uint32_t v; return PE_parse_boot_argn(name, &v, sizeof(v)) ? v : other; }
uint64_t microseconds() { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000; }
uint32_t gTouchPace;      // us after a refresh; 0 = every reading goes to macOS
uint32_t gTouchScroll;      // two fingers scroll
t30touch::Tune gTune;
struct Area {
  IOMemoryMap *map = nullptr;
  bool open(uint64_t at, uint64_t bytes)
  {
    IODeviceMemory *range = IODeviceMemory::withRange(at, bytes);
    map = range ? range->map(kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(range);
    return map;
  }
  uint32_t read(uint32_t offset)
  {
    const uint32_t v = *reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress() + offset);
    __asm__ volatile("dmb oshld" ::: "memory");
    return v;
  }
  void write(uint32_t offset, uint32_t v) { __asm__ volatile("dsb sy" ::: "memory"); *reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress() + offset) = v; __asm__ volatile("dsb sy" ::: "memory"); }
};

// Linux's I2C timing for a controller with timing_adjust and ltiming_adjust (mt8186_compat; the tablet's mt6983_compat has both too)
struct Timing { uint32_t div, htiming, ltiming, ext, sda; };
struct Spec { uint32_t low, suSta, hdDat, suDat; };
constexpr Spec standardMode = {4700 + 1000 / 3, 4700 + 1000 / 3, 3450 - 1000 / 3, 250 + 1000 / 3}, fastMode = {1300 + 300 / 3, 600 + 300 / 3, 900 - 300 / 3, 100 + 300 / 3};
uint32_t up(uint64_t a, uint64_t b) { return static_cast<uint32_t>((a + b - 1) / b); }
bool acTiming(Timing &t, uint32_t clk, uint32_t speed, uint32_t step, uint32_t sample)      // mtk_i2c_check_ac_timing, below fast mode plus
{
  const Spec &spec = speed <= 100000 ? standardMode : fastMode;
  const uint32_t sampleNs = static_cast<uint32_t>(1000000000ull * (sample + 1) / clk), clkNs = 1000000000u / clk;
  const uint32_t suSta = up(spec.suSta, clkNs);
  if (suSta > 0x100) return false;
  uint32_t low = up(spec.low, sampleNs), high;
  if (2 * step > low && low < 64) { if (low > step) high = 2 * step - low; else high = low = step; } else return false;
  uint32_t sdaMax = spec.hdDat / sampleNs, sdaMin = up(spec.suDat, sampleNs);
  if (sdaMax > low) sdaMax = 0;
  if (sdaMin < low) sdaMin = 0;
  if (sdaMin > sdaMax) return false;
  t.htiming = sample << 8 | high; t.ltiming = sample << 6 | low; t.ext = suSta << 8 | 1; t.sda = 1u << 12 | (sdaMax + sdaMin) / 2;
  return true;
}
bool timing(Timing &t, uint32_t parent, uint32_t speed)      // mtk_i2c_set_speed and mtk_i2c_calculate_speed
{
  for (uint32_t div = 1; div <= 32; div++) {
    const uint32_t clk = parent / div, opt = up(clk >> 1, speed); t.div = div - 1;
    uint32_t best = 8 * 64, bestSample = 0, bestStep = 0; bool found = false; int restrict = 0;
    for (uint32_t sample = 1; sample <= 8; sample++) {
      restrict = sample == 1 ? (t.div == 0 ? 0 : 1) : (t.div == 0 ? -1 : t.div == 1 ? 0 : 1);
      const uint32_t step = up(static_cast<uint32_t>(static_cast<int>(opt) + restrict), sample), mul = step * sample;
      if (step > 64 || mul >= best) continue;
      Timing c = t;
      if (!acTiming(c, clk, speed, step - 1, sample - 1)) continue;
      t = c; best = mul; bestSample = sample; bestStep = step; found = true;
      if (static_cast<int>(best) == static_cast<int>(opt) + restrict) break;
    }
    if (!found || clk / (2 * (bestSample * bestStep - restrict)) > speed) continue;
    return true;
  }
  return false;
}
__attribute__((format(printf, 1, 2))) void note(const char *format, ...)
{
  char line[240]; va_list list; va_start(list, format); vsnprintf(line, sizeof(line), format, list); va_end(list);
  IOLog("T30Touch: %s\n", line);
}
}

// ---- the touch screen as an HID device ----

class T30TouchHID : public IOHIDDevice {
  OSDeclareDefaultStructors(T30TouchHID)
public:
  bool handleStart(IOService *provider) override
  {
    if (!IOHIDDevice::handleStart(provider)) return false;
    report = IOBufferMemoryDescriptor::withCapacity(kReportBytes, kIODirectionNone);
    return report;
  }
  void free() override { OSSafeReleaseNULL(report); IOHIDDevice::free(); }
  IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override;
  OSString *newTransportString() const override { return OSString::withCString("I2C"); }
  OSString *newManufacturerString() const override { return OSString::withCString("FocalTech"); }
  OSString *newProductString() const override { return OSString::withCString("T30 touch screen (FT8201AB)"); }
  OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(0x2808, 32); }      // FocalTech's USB vendor ID
  OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(0x8203, 32); }
  OSNumber *newLocationIDNumber() const override { return OSNumber::withNumber(0x11e00038, 32); }      // i2c0, address 0x38
  OSNumber *newPrimaryUsagePageNumber() const override { return OSNumber::withNumber(pointer ? uint32_t(kHIDPage_GenericDesktop) : uint32_t(kHIDPage_Digitizer), 32); }
  OSNumber *newPrimaryUsageNumber() const override { return OSNumber::withNumber(pointer ? uint32_t(kHIDUsage_GD_Mouse) : uint32_t(kHIDUsage_Dig_TouchScreen), 32); }
  IOReturn send(const uint8_t *bytes, unsigned bytesCount = kReportBytes)
  {
    report->setLength(bytesCount); report->writeBytes(0, bytes, bytesCount);
    return handleReport(report, kIOHIDReportTypeInput);
  }
  bool pointer = false;      // t30-touch-hid=2: an absolute pointer instead of the touch screen
  bool wheel = false;      // with a wheel and a second button
private:
  IOBufferMemoryDescriptor *report = nullptr;
};
// Report 2 (t30-touch-hid=2): buttons (bit 0), then X and Y, 16 bits each, absolute, 0..32767 over the whole desktop.
static const uint8_t kPointerDescriptor[] = {
  0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x85, 0x02,      // generic desktop, mouse, application collection, report 2
  0x09, 0x01, 0xa1, 0x00,                              // pointer, physical collection
  0x05, 0x09, 0x19, 0x01, 0x29, 0x01, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02,      // button 1
  0x75, 0x07, 0x95, 0x01, 0x81, 0x03,                  // padding
  0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x00, 0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02, 0x81, 0x02,      // X, Y absolute
  0xc0, 0xc0};
constexpr unsigned kPointerReportBytes = 6;
// The same with a second button (bit 1 of report 2), and report 3: wheel, then AC Pan, 16 bits each, relative. The personality's HIDScrollResolutionX/Y/Z (96) and
// HIDScrollAccelCurves (one straight line) make one count one point: over 18 the resolution means "to the pixel", and a gain of exactly 1 would be left out by Apple's
// filter, which then takes the raw count = 10 points (hence 65529 of 65536).
static const uint8_t kPointerWheelDescriptor[] = {
  0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x85, 0x02,
  0x09, 0x01, 0xa1, 0x00,
  0x05, 0x09, 0x19, 0x01, 0x29, 0x02, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02,      // buttons 1 and 2
  0x75, 0x06, 0x95, 0x01, 0x81, 0x03,                  // padding
  0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x00, 0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02, 0x81, 0x02,      // X, Y absolute
  0x85, 0x03, 0x05, 0x01, 0x09, 0x38, 0x16, 0x01, 0x80, 0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x01, 0x81, 0x06,      // report 3: wheel, relative
  0x05, 0x0c, 0x0a, 0x38, 0x02, 0x81, 0x06,            // consumer page, AC Pan
  0xc0, 0xc0};
constexpr unsigned kScrollReportBytes = 5;
OSDefineMetaClassAndStructors(T30TouchHID, IOHIDDevice)

// Report 1: for each of 10 contacts { tip switch, in range, 6 bits padding; contact identifier; x; y } (x, y 16 bits, screen pixels,
// physical size in 0.1 mm), then the contact count. As a Windows precision touch screen, without its feature reports.
IOReturn T30TouchHID::newReportDescriptor(IOMemoryDescriptor **descriptor) const
{
  if (pointer) {
    IOBufferMemoryDescriptor *m = wheel ? IOBufferMemoryDescriptor::withBytes(kPointerWheelDescriptor, sizeof(kPointerWheelDescriptor), kIODirectionNone)
                                        : IOBufferMemoryDescriptor::withBytes(kPointerDescriptor, sizeof(kPointerDescriptor), kIODirectionNone);
    if (!m) return kIOReturnNoMemory;
    *descriptor = m;
    return kIOReturnSuccess;
  }
  uint8_t d[1024]; unsigned n = 0; bool full = false;      // 741 bytes for 10 contacts (512 was too small: a panic in QEMU, 2026-12-19)
#define put(...) do { const uint8_t bytes_[] = {__VA_ARGS__}; if (n + sizeof(bytes_) > sizeof(d)) full = true; else { memcpy(d + n, bytes_, sizeof(bytes_)); n += sizeof(bytes_); } } while (0)
  put(0x05, 0x0d, 0x09, 0x04, 0xa1, 0x01, 0x85, 0x01);      // digitizer, touch screen, application collection, report 1
  for (unsigned i = 0; i < kContacts; i++) {
    put(0x05, 0x0d, 0x09, 0x22, 0xa1, 0x02);      // finger, logical collection
    put(0x15, 0x00, 0x25, 0x01, 0x35, 0x00, 0x45, 0x00, 0x65, 0x00, 0x55, 0x00, 0x75, 0x01, 0x95, 0x01);
    put(0x09, 0x42, 0x81, 0x02, 0x09, 0x32, 0x81, 0x02, 0x75, 0x06, 0x81, 0x03);      // tip switch, in range, padding
    put(0x09, 0x51, 0x25, static_cast<uint8_t>(kContacts - 1), 0x75, 0x08, 0x81, 0x02);      // contact identifier
    put(0x05, 0x01, 0x75, 0x10, 0x55, 0x0e, 0x65, 0x11);      // generic desktop, 16 bits, 10^-2 cm
    put(0x09, 0x30, 0x26, (kWidth - 1) & 0xff, (kWidth - 1) >> 8, 0x46, kWidthTenthMm & 0xff, kWidthTenthMm >> 8, 0x81, 0x02);
    put(0x09, 0x31, 0x26, (kHeight - 1) & 0xff, (kHeight - 1) >> 8, 0x46, kHeightTenthMm & 0xff, kHeightTenthMm >> 8, 0x81, 0x02);
    put(0xc0);
  }
  put(0x05, 0x0d, 0x09, 0x54, 0x15, 0x00, 0x25, static_cast<uint8_t>(kContacts), 0x35, 0x00, 0x45, 0x00, 0x65, 0x00, 0x55, 0x00, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02, 0xc0);      // contact count
#undef put
  if (full) return kIOReturnNoSpace;
  IOBufferMemoryDescriptor *m = IOBufferMemoryDescriptor::withBytes(d, n, kIODirectionNone);
  if (!m) return kIOReturnNoMemory;
  *descriptor = m;
  return kIOReturnSuccess;
}

class T30Touch : public IOService {
  OSDeclareDefaultStructors(T30Touch)
public:
  bool start(IOService *provider) override;
  IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *a, void *b, void *c, void *d) override;
  int counts(char *out, size_t bytes) const
  {
    return snprintf(out, bytes, "pace %u us, clock %s, moves sent %u, replaced by a newer one %u, changes at once %u", gTouchPace, refresh ? "panel" : "none", moves, replaced, atOnce);
  }
  int scrollCounts(char *out, size_t bytes) const
  {
    const auto &c = gesture.counts;
    return snprintf(out, bytes, "%s; presses %u, two fingers %u (the second %u ms after the first, at most %u; %u after the press; %u ignored in a drag), scrolls %u, reports %u, wheel %lld, pan %lld, "
                    "run-outs %u (%u stopped by a finger, %u taps for that), right clicks %u, clicks of two hands %u, moves %u, replaced %u, lifts found by looking %u", gestures ? "on" : "off", c.presses, c.pairs, c.lastGap, c.longestGap,
                    c.late, c.ignored, c.scrolls, c.reports, c.wheel, c.pan, c.runs, c.stopped, c.swallowed, c.rightClicks, c.twoHands, c.moves, c.replaced, foundUp);
  }
  bool canScroll() const { return hid && hid->wheel; }
  void wantPlay(uint32_t scene) { __atomic_store_n(&playWanted, scene, __ATOMIC_RELEASE); thread_wakeup(&pending); }
private:
  Area top, infra, wrap, gpio, i2c, eint;
  static void thread(void *self, wait_result_t) { static_cast<T30Touch *>(self)->run(); }
  void run();
  void pin(unsigned n, const char *what);
  bool setUp();
  int transfer(const uint8_t *out, unsigned outBytes, uint8_t *in, unsigned inBytes);      // 0, or -1 no answer (NACK), -2 lost the bus, -3 time out (watch(): -5 no sense)
  int readRegister(uint8_t reg, uint8_t *in, unsigned bytes) { return transfer(&reg, 1, in, bytes); }
  void reset();
  void watch();
  uint32_t addressAt = 0x94, width = 8;      // width: how the data port is read, 8, 16 or 32 bits
  bool irqOn = false;
  T30TouchHID *hid = nullptr;
  struct Contact { bool on; uint16_t x, y; } contacts[kContacts] = {};
  uint32_t rotate = 90;
  uint16_t lastX = 0, lastY = 0;
  unsigned reports = 0;
  void startHID();
  void pretend();
  void tree(IOService *at, int depth);
  void sendHID(const uint8_t *b, unsigned count);
  void take(const uint8_t *b, unsigned count);
  // Moves paced to the panel's refresh; all of it on the thread of watch(), only the clock comes from the display driver
  void pass(const uint8_t *b, unsigned count);
  void sendHeld();
  uint64_t moveDue();
  t30touch::Pace pace;
  const uint64_t *refresh = nullptr;
  uint64_t refreshPeriod = 17036;
  bool held = false;
  unsigned heldCount = 0, moves = 0, replaced = 0, atOnce = 0;
  static constexpr unsigned kReadAlways = 2;      // places read with each report; more only if more fingers are down
  static constexpr unsigned kBlock = 61, kLogLines = 2000;      // registers 0x02.. : status, then 6 bytes per point; changes told in the log
  uint8_t last[kBlock] = {}, heldBytes[kBlock] = {};
  unsigned reads = 0, lines = 0, wereDown = 0;
  uint64_t since = 0;
  uint32_t pending = 0, irqs = 0, strays = 0;
  static void interrupt(void *self);
  bool attachInterrupt();
  // Two fingers scroll (T30TouchScroll.h); as above, all on one thread. `gestures`: they are read that way; changes with gTouchScroll once no finger is down
  static constexpr uint32_t kSilent = 100000;      // a finger that is down is reported every 9 ms, moving or not: after this long its "up" was lost
  bool gestures = false;
  t30touch::Gesture gesture{kHeight};
  uint64_t readAt = 0;
  unsigned foundUp = 0;
  uint32_t playWanted = 0;
  bool choose();
  void understand(const uint8_t *b, unsigned count);
  void gestureTick();
  uint64_t gestureNext() const;
  t30touch::Refresh panel() const;
  struct Out { T30Touch *touch; void pointer(uint8_t buttons, uint32_t x, uint32_t y); void scroll(int32_t wheel, int32_t pan); };
  void play(uint32_t scene);
  void step(const uint8_t *b, unsigned count);
  void judge(unsigned rounds);
  void addSwitches();
};
OSDefineMetaClassAndStructors(T30Touch, IOService)

namespace {
T30Touch *gTouch;
int paceSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  int v = static_cast<int>(gTouchPace); const int error = sysctl_handle_int(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  if (v < 0 || v >= 16000) return EINVAL;
  __atomic_store_n(&gTouchPace, static_cast<uint32_t>(v), __ATOMIC_RELAXED);
  return 0;
}
int countsSwitch(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
  char line[200]; const int n = gTouch ? gTouch->counts(line, sizeof(line)) : 0;
  return SYSCTL_OUT(req, line, n > 0 ? static_cast<size_t>(n) + 1 : 0);
}
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_touch_pace, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, paceSwitch, "I", "touch: a finger's moves once a refresh, this many us after it; 0: every reading");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_touch_counts, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, countsSwitch, "A", "touch: moves sent and replaced");

// As if touched: fingers `apart` pixels around the middle of the desktop go `x`, `y` in `steps` readings (9 ms each), rest for `rest` readings and lift
struct Scene { uint8_t fingers, steps, rest; int16_t x, y; };
constexpr Scene kPlays[] = {
  {2, 60, 12, 0, -600}, {2, 60, 12, 0, 600}, {2, 60, 12, -600, 0}, {2, 60, 12, 600, 0},      // 1-4: two fingers up, down, left, right, 600 pixels, at rest before they lift
  {2, 14, 0, 0, -420}, {2, 14, 0, 0, 420},      // 5, 6: a flick up, down
  {1, 8, 0, 0, 0}, {2, 5, 0, 0, 0}, {1, 40, 4, 400, 0}};      // 7: a tap; 8: a tap of two fingers; 9: a drag to the right
constexpr uint32_t kSceneCount = sizeof(kPlays) / sizeof(kPlays[0]);

struct Knob { uint32_t *value, least, most; };
constexpr uint32_t kStopMost = 20000, kSpeedLeast = 10, kSpeedMost = 1000, kPointsLeast = 320, kPointsMost = 5120, kRunMost = 5000, kHoldMost = 500, kBehindMost = 50000;
const Knob kScrollKnob = {&gTouchScroll, 0, 1}, kSpeedKnob = {&gTune.speed, kSpeedLeast, kSpeedMost}, kPointsKnob = {&gTune.points, kPointsLeast, kPointsMost}, kFlipKnob = {&gTune.flip, 0, 3},
           kRunKnob = {&gTune.runOutMs, 0, kRunMost}, kHoldKnob = {&gTune.holdMs, 0, kHoldMost}, kRightKnob = {&gTune.rightClick, 0, 1}, kBehindKnob = {&gTune.behindUs, 0, kBehindMost}, kStopKnob = {&gTune.stopFast, 0, kStopMost};
int knobSwitch(struct sysctl_oid *oidp, void *arg, int, struct sysctl_req *req)
{
  const Knob &k = *static_cast<const Knob *>(arg);
  int v = static_cast<int>(__atomic_load_n(k.value, __ATOMIC_RELAXED)); const int error = sysctl_handle_int(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  if (!gTouch || !gTouch->canScroll()) return ENXIO;      // started with t30-touch-scroll=0: no wheel in the descriptor
  if (v < static_cast<int>(k.least) || v > static_cast<int>(k.most)) return EINVAL;
  __atomic_store_n(k.value, static_cast<uint32_t>(v), __ATOMIC_RELAXED);
  return 0;
}
int scrollCountsSwitch(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
  char line[560]; const int n = gTouch ? gTouch->scrollCounts(line, sizeof(line)) : 0;
  return SYSCTL_OUT(req, line, n > 0 ? strlen(line) + 1 : 0);
}
int playSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  int v = 0; const int error = sysctl_handle_int(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  if (!gTouch || !gTouch->canScroll()) return ENXIO;
  if (v < 1 || v > static_cast<int>(kSceneCount)) return EINVAL;
  gTouch->wantPlay(static_cast<uint32_t>(v));
  return 0;
}
#define KNOB(name, knob, text) SYSCTL_OID_MANUAL(_kern, OID_AUTO, name, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, const_cast<Knob *>(&knob), 0, knobSwitch, "I", text)
KNOB(t30_touch_scroll, kScrollKnob, "touch: two fingers scroll; 0: the pointer as before");
KNOB(t30_touch_scroll_speed, kSpeedKnob, "touch: scrolling, per cent of the fingers' way");
KNOB(t30_touch_scroll_points, kPointsKnob, "touch: scrolling, width of the desktop in points");
KNOB(t30_touch_scroll_flip, kFlipKnob, "touch: scrolling the other way round, 1 up and down, 2 left and right");
KNOB(t30_touch_scroll_run, kRunKnob, "touch: run-out of a flick, ms to 1/e of the speed; 0: none");
KNOB(t30_touch_scroll_hold, kHoldKnob, "touch: ms the first finger's press waits for a second finger");
KNOB(t30_touch_scroll_stop, kStopKnob, "touch: a tap that stops a faster run-out (points a second) does not click; 0: every tap clicks");
KNOB(t30_touch_scroll_right, kRightKnob, "touch: a tap of two fingers is a right click");
KNOB(t30_touch_scroll_behind, kBehindKnob, "touch: us before the refresh whose place is sent, for even steps");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_touch_scroll_counts, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, scrollCountsSwitch, "A", "touch: what the fingers did");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_touch_scroll_play, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, playSwitch, "I", "touch: play a made-up stroke");
struct sysctl_oid *const kScrollOids[] = {&sysctl__kern_t30_touch_scroll, &sysctl__kern_t30_touch_scroll_speed, &sysctl__kern_t30_touch_scroll_points, &sysctl__kern_t30_touch_scroll_flip, &sysctl__kern_t30_touch_scroll_run,
                                          &sysctl__kern_t30_touch_scroll_hold, &sysctl__kern_t30_touch_scroll_stop, &sysctl__kern_t30_touch_scroll_right, &sysctl__kern_t30_touch_scroll_behind, &sysctl__kern_t30_touch_scroll_counts, &sysctl__kern_t30_touch_scroll_play};
}

void T30Touch::pin(unsigned n, const char *what)      // MediaTek GPIO v2: mode 4 bits per pin from 0x300, direction / out / in 1 bit per pin from 0x000 / 0x100 / 0x200
{
  const uint32_t mode = gpio.read(0x300 + n / 8 * 0x10) >> (n % 8 * 4) & 0xf, bit = 1u << (n % 32), at = n / 32 * 0x10;
  note("GPIO %u (%s): mode %u, %s, out %u, in %u", n, what, mode, gpio.read(at) & bit ? "output" : "input", !!(gpio.read(0x100 + at) & bit),
       !!(gpio.read(0x200 + at) & bit));
}

void T30Touch::run()
{
  const uint32_t sel = top.read(0xb0), pseudo = infra.read(0x90), dma = infra.read(0xd8);
  note("clocks: i2c_sel %#x (source %u, %s), infra i2c %s (%#x), infra ap_dma %s (%#x)", sel, sel >> 8 & 3, sel >> 15 & 1 ? "gated" : "on",
       pseudo >> 11 & 1 ? "gated" : "on", pseudo, dma >> 31 & 1 ? "gated" : "on", dma);
  pin(9, "touch interrupt"); pin(130, "SCL0"); pin(131, "SDA0"); pin(152, "touch reset"); pin(50, "gt9xx power, unused");
  note("external interrupts 0-31: status %#x, mask %#x, edge %#x, polarity %#x, AP domain %#x, raw %#x", eint.read(0x0), eint.read(0x80),
       eint.read(0x140), eint.read(0x300), eint.read(0x400), eint.read(0xa00));
  if (pseudo >> 11 & 1) { note("TOUCHTEST: the infra I2C clock is gated: the I2C blocks are not read"); return; }
  const uint32_t gate = wrap.read(0xe00);
  note("I2C wrapper gate %#x: i2c0 %s", gate, gate & 1 ? "gated" : "on");
  if (gate & 1) { note("TOUCHTEST: i2c0's clock is gated: its registers are not read"); return; }
  static const struct { uint32_t at; const char *name; } regs[] = {
    {0x08, "INTR_MASK"}, {0x0c, "INTR_STAT"}, {0x10, "CONTROL"}, {0x14, "TRANSFER_LEN"}, {0x18, "TRANSAC_LEN"}, {0x1c, "DELAY_LEN"},
    {0x20, "TIMING"}, {0x28, "EXT_CONF"}, {0x2c, "LTIMING"}, {0x30, "HS"}, {0x34, "IO_CONFIG"}, {0x44, "TRANSFER_LEN_AUX"}, {0x48, "CLOCK_DIV"},
    {0x94, "SLAVE_ADDR1"}, {0xe4, "DEBUGSTAT"}, {0xf4, "FIFO_STAT"}, {0xf8, "FIFO_THRESH"}};      // never 0x000: reading the data port takes a byte
  char line[240]; int n = 0;
  for (auto &r : regs) n += snprintf(line + n, sizeof(line) - n, "%s %#x ", r.name, i2c.read(r.at) & 0xffff);
  note("i2c0: %s", line);
  if (number("t30-touch", 0) < 2) { note("TOUCHTEST: state read (t30-touch=1 reads only)"); return; }
  if (!setUp()) return;
  uint8_t hi = 0, lo = 0, fw = 0; int rc = -1;
  for (int attempt = 0; attempt < 4 && rc; attempt++) {
    if (attempt == 1) { addressAt = 0x04; note("no answer with the address in 0x94: trying 0x04"); }
    if (attempt == 2) { addressAt = 0x94; note("no answer: resetting the touch controller"); reset(); }
    if (attempt == 3) addressAt = 0x04;
    const uint64_t t0 = microseconds();
    rc = readRegister(0xa3, &hi, 1);
    note("read of 0xa3 (address in %#x): %d after %llu us, interrupt status now %#x, debug %#x", addressAt, rc, microseconds() - t0, i2c.read(0x0c) & 0xffff, i2c.read(0xe4) & 0xffff);
  }
  if (rc) { note("TOUCHTEST: FAILED, the touch controller does not answer"); return; }
  static const uint32_t widths[] = {8, 16, 32};
  for (uint32_t w : widths) {      // which width gives data
    width = w; uint8_t b[4] = {}; const int r = readRegister(0xa3, b, 4);
    note("read of 0xa3..0xa6 with %u-bit reads: %d, %02x %02x %02x %02x, FIFO status after %#x", w, r, b[0], b[1], b[2], b[3], i2c.read(0xf4) & 0xffff);
    if (!r && (b[0] || b[1] || b[2] || b[3])) break;
  }
  readRegister(0x9f, &lo, 1); readRegister(0xa6, &fw, 1); readRegister(0xa3, &hi, 1);
  const uint64_t t0 = microseconds(); uint8_t b[13];
  for (int i = 0; i < 10; i++) readRegister(0x02, b, sizeof(b));
  note("TOUCHTEST: PASSED, chip %#x, firmware %#x; ten 13-byte reads took %llu us (the bus clock follows from that)", hi << 8 | lo, fw, microseconds() - t0);
  watch();
}

bool T30Touch::setUp()      // mtk_i2c_init_hw without DMA; the pins and clocks are as the bootloader left them (t30-touch=1)
{
  const uint32_t sel = top.read(0xb0) >> 8 & 3, parent = sel == 2 ? 124800000 : sel == 1 ? 68250000 : 26000000;      // univpll_d5_d4, mainpll_d4_d8, 26 MHz
  Timing t = {};
  if (!timing(t, parent, number("t30-touch-khz", 100) * 1000)) { note("TOUCHTEST: FAILED, no timing for %u Hz", parent); return false; }
  i2c.write(0x24, 0); i2c.write(0x0c, i2c.read(0x0c));
  i2c.write(0x50, 1); IODelay(50);      // soft reset
  i2c.write(0x34, 3);      // open drain
  i2c.write(0x48, t.div); i2c.write(0x90, 0); i2c.write(0x3c, t.sda); i2c.write(0x20, t.htiming); i2c.write(0x30, 0); i2c.write(0x2c, t.ltiming);
  i2c.write(0x28, t.ext); i2c.write(0x10, 0x28); i2c.write(0x1c, 2); i2c.write(0x08, 0);
  note("i2c0 set up for %u kHz from %u Hz: clock div %u, htiming %#x, ltiming %#x, ext %#x, sda %#x", number("t30-touch-khz", 100), parent, t.div,
       t.htiming, t.ltiming, t.ext, t.sda);
  return true;
}

int T30Touch::transfer(const uint8_t *out, unsigned outBytes, uint8_t *in, unsigned inBytes)      // polled, through the 16-byte FIFO
{
  if (outBytes > 16 || inBytes > 16 || !outBytes) return -4;
  i2c.write(0x10, 0x28 | (inBytes ? 0x12 : 0));      // ACKERR_DET_EN | CLK_EXT_EN, write-then-read: DIR_CHANGE | RS
  i2c.write(addressAt, 0x38 << 1);
  i2c.write(0x0c, 0x1f); i2c.write(0x38, 1);      // status, FIFO
  i2c.write(0x14, outBytes); i2c.write(0x44, inBytes); i2c.write(0x18, inBytes ? 2 : 1);
  for (unsigned i = 0; i < outBytes; i++) {      // one byte at a time: a 32-bit store puts four bytes into the FIFO (tablet, 2026-12-19)
    __asm__ volatile("dsb sy" ::: "memory"); *reinterpret_cast<volatile uint8_t *>(i2c.map->getVirtualAddress()) = out[i];
  }
  __asm__ volatile("dsb sy" ::: "memory");
  i2c.write(0x24, 1);
  uint32_t stat = 0; const uint64_t until = microseconds() + 20000;
  while (!((stat = i2c.read(0x0c)) & 0xf) && microseconds() < until) IODelay(5);
  i2c.write(0x0c, stat & 0x1f);
  if (stat & 6) return -1;
  if (stat & 8) return -2;
  if (!(stat & 1)) { i2c.write(0x50, 1); IODelay(50); return -3; }
  const uintptr_t port = i2c.map->getVirtualAddress();
  for (unsigned i = 0; i < inBytes; i++) {
    in[i] = static_cast<uint8_t>(width == 8 ? *reinterpret_cast<volatile uint8_t *>(port) : width == 16 ? *reinterpret_cast<volatile uint16_t *>(port) : *reinterpret_cast<volatile uint32_t *>(port));
    __asm__ volatile("dmb oshld" ::: "memory");
  }
  return 0;
}

void T30Touch::reset()      // the reset line, GPIO 152: low, then high, then the controller's firmware starts (focaltech.ko waits up to 1 s)
{
  gpio.write(0x148, 1u << 24); IOSleep(10); gpio.write(0x144, 1u << 24); IOSleep(300);
}

// Primary interrupt context, before the GIC's end of interrupt: only mask our pin (until the thread has read the points), clear
// its latch and wake the thread, which reads and unmasks. No lock, no I2C here.
void T30Touch::interrupt(void *self)
{
  T30Touch *t = static_cast<T30Touch *>(self);
  const uint32_t status = t->eint.read(0x0);
  if (!(status & kPin)) {      // not ours: clear it, so that the line can not keep firing; too many, and all pins are masked for good
    t->eint.write(0x40, status); t->strays = t->strays + 1;
    if (t->strays > 1000) { t->eint.write(0xc0, 0xffffffff); t->eint.write(0x40, 0xffffffff); }
    return;
  }
  t->eint.write(0xc0, kPin); t->eint.write(0x40, kPin);      // mask, ack
  t->irqs = t->irqs + 1;
  __atomic_store_n(&t->pending, 1, __ATOMIC_RELEASE);
  thread_wakeup(&t->pending);
}

bool T30Touch::attachInterrupt()
{
  if (!armcpu_spi_attach || !armcpu_spi_count) { note("the kernel has no armcpu_spi_attach: polling"); return false; }
  eint.write(0xc0, kPin);      // masked while it is set up
  eint.write(0x380, kPin); eint.write(0x1c0, kPin);      // falling, edge
  eint.write(0x400, eint.read(0x400) | kPin);      // to the application CPUs
  eint.write(0x40, kPin);
  uint32_t readback = 0; uint64_t router = 0;
  const IOReturn rc = armcpu_spi_attach(kIntid, false, interrupt, this, &readback, &router);
  if (rc != kIOReturnSuccess) { note("interrupt %u not attached (%#x): polling", kIntid, rc); return false; }
  eint.write(0x100, kPin);      // unmask
  note("interrupt %u attached (readback %#x, route %#llx); external interrupts: mask %#x, level %#x, polarity %#x, AP domain %#x", kIntid, readback, router,
       eint.read(0x80), eint.read(0x140), eint.read(0x300), eint.read(0x400));
  return true;
}

void T30Touch::watch()      // logs each change of the points; woken by the interrupt (t30-touch=3) or polling every 10 ms
{
  irqOn = number("t30-touch", 0) >= 3 && attachInterrupt();
  if (number("t30-touch-hid", 0)) startHID();
  unsigned errors = 0, again = 0, lows = 0, told = 0; since = microseconds(); uint64_t shown = since;
  note("TOUCHTEST: watching (%s); touch the screen", irqOn ? "interrupt" : "polling");
  for (;;) {
    if (irqOn) {
      const uint64_t due = held ? moveDue() : 0, now = held ? microseconds() : 0;
      if (held && now >= due) sendHeld();
      gestureTick();
      if (strays <= 1000) eint.write(0x100, kPin);      // unmask; a pulse while masked is lost, the next report brings the next one
      uint64_t deadline; clock_interval_to_deadline(5, kSecondScale, &deadline);      // only so that the counts below are shown
      if (held) clock_interval_to_deadline(static_cast<uint32_t>(due - now), kMicrosecondScale, &deadline);
      if (const uint64_t at = gestureNext()) { const uint64_t from = microseconds(); clock_interval_to_deadline(static_cast<uint32_t>(at > from ? at - from : 1), kMicrosecondScale, &deadline); }
      if (assert_wait_deadline(&pending, THREAD_UNINT, deadline) == THREAD_WAITING) {
        if (__atomic_load_n(&pending, __ATOMIC_ACQUIRE)) thread_wakeup(&pending);
        thread_block(THREAD_CONTINUE_NULL);
      }
    } else { IOSleep(10); if (held && microseconds() >= moveDue()) sendHeld(); gestureTick(); }
    if (const uint32_t scene = __atomic_exchange_n(&playWanted, 0, __ATOMIC_ACQ_REL)) play(scene);
    const bool woken = irqOn && __atomic_exchange_n(&pending, 0, __ATOMIC_ACQ_REL);
    const unsigned now = irqOn ? irqs : lows;
    if (microseconds() - shown > 5000000 && now != told) {
      shown = microseconds(); told = now;
      if (irqOn) note("interrupts %u (GIC count %llu), others on the line %u, reads %u", irqs, armcpu_spi_count(kIntid), strays, reads);
      else note("interrupt line low in %u samples so far, %u reads", lows, reads);
    }
    const bool silent = gestures && gesture.fingers() && microseconds() >= readAt + kSilent;
    if ((irqOn ? !woken : gpio.read(0x200) >> 9 & 1) && !silent) continue;      // nothing new
    lows++;
    uint8_t b[kBlock] = {};
    int rc = readRegister(0x02, b, 1 + 6 * kReadAlways);
    const unsigned count = b[0] & 0xf;
    if (count > kContacts && !rc) rc = -5;      // no such number: a disturbed reading (all ones say 15). Only two places were read, the zeros behind them would put finger 0 down in a corner
    if (!rc && count > 2) for (unsigned at = 13; at < 1 + 6 * count && !rc; at += 16) rc = readRegister(static_cast<uint8_t>(0x02 + at), b + at, at + 16 > 61 ? 61 - at : 16);
    reads++;
    if (rc) {      // again: after the last report of a touch no further interrupt comes, and the finger would stay down
      if (errors++ < 20) note("touch read failed: %d", rc);
      if (irqOn && again++ < 5) { IOSleep(2); __atomic_store_n(&pending, 1, __ATOMIC_RELEASE); }
      if (silent) { memset(b, 0xff, sizeof(b)); b[0] = 0; foundUp++; take(b, 0); }      // neither a report nor an answer: nothing may stay down
      continue;
    }
    again = 0;
    if (gestures) { foundUp += silent && !count; readAt = microseconds(); }
    take(b, count);
  }
}

// One reading of the chip. Each change goes to macOS; only the log ends after kLogLines (a limit in front of sendHID() lost the "up" of a
// drag and froze the pointer, 2026-12-26).
void T30Touch::take(const uint8_t *b, unsigned count)
{
  if (!memcmp(b, last, sizeof(last))) return;
  memcpy(last, b, sizeof(last));
  if (hid) { if (choose()) understand(b, count); else pass(b, count); }
  if (lines >= kLogLines) return;
  lines++;
  if (number("t30-touch-raw", 0)) {      // the bytes from register 0, to find the layout
    uint8_t r[16] = {}; const int rr = readRegister(0x00, r, 16);
    IOLog("T30TOUCH| raw %d: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x | from 2: %02x %02x %02x %02x %02x %02x %02x\n", rr, r[0], r[1], r[2], r[3], r[4], r[5],
          r[6], r[7], r[8], r[9], r[10], r[11], r[12], r[13], r[14], r[15], b[0], b[1], b[2], b[3], b[4], b[5], b[6]);
  }
  char line[240]; int n = snprintf(line, sizeof(line), "%u point%s:", count, count == 1 ? "" : "s");
  const unsigned slots = count ? count : wereDown;      // with 0 points the slots still say which fingers went up
  for (unsigned i = 0; i < slots && i < 10 && n < 200; i++) {
    const uint8_t *p = b + 1 + 6 * i;
    if ((p[2] >> 4) > 9) break;
    static const char *const event[] = {"down", "up", "move", "none"};
    const unsigned x = (p[0] & 0xf) << 8 | p[1], y = (p[2] & 0xf) << 8 | p[3];
    n += snprintf(line + n, sizeof(line) - n, " [%u %s %u,%u w%u a%u]", p[2] >> 4, event[p[0] >> 6], x < kWidth ? kWidth - 1 - x : 0, y < kHeight ? kHeight - 1 - y : 0,
                  p[4], p[5] >> 4);
  }
  wereDown = count;
  IOLog("T30TOUCH| %s (read %u, %llu ms)\n", line, reads, (microseconds() - since) / 1000);
  if (lines == kLogLines) note("%u changes told, the log stops here; the touches go on", lines);
}

uint64_t T30Touch::moveDue()
{
  const uint64_t *const at = __atomic_load_n(&refresh, __ATOMIC_ACQUIRE); const uint64_t ticks = at ? __atomic_load_n(at, __ATOMIC_ACQUIRE) : 0;
  uint64_t ns = 0; if (ticks) absolutetime_to_nanoseconds(ticks, &ns);
  return pace.due(ns / 1000, refreshPeriod, __atomic_load_n(&gTouchPace, __ATOMIC_RELAXED));
}

void T30Touch::sendHeld() { held = false; pace.sent = microseconds(); moves++; sendHID(heldBytes, heldCount); }

// A reading in which the same fingers only moved may wait for its time and is replaced by a newer one; everything else goes at once, the
// waiting place before it (a lifted finger's report carries the last place sent).
void T30Touch::pass(const uint8_t *b, unsigned count)
{
  unsigned down = 0, moved = 0;
  for (unsigned id = 0; id < kContacts; id++) down += contacts[id].on;
  for (unsigned i = 0; i < count && i < kContacts; i++) { const uint8_t *p = b + 1 + 6 * i; moved += p[0] >> 6 == 2 && (p[2] >> 4) < kContacts && contacts[p[2] >> 4].on; }
  if (__atomic_load_n(&gTouchPace, __ATOMIC_RELAXED) && count && moved == count && down == count) {
    replaced += held; memcpy(heldBytes, b, sizeof(heldBytes)); heldCount = count; held = true;
    if (microseconds() >= moveDue()) sendHeld();
    return;
  }
  if (held) sendHeld();
  pace.sent = 0; atOnce++; sendHID(b, count);
}

// ---- two fingers scroll: T30TouchScroll.h decides, this feeds it and sends what it says ----

bool T30Touch::choose()      // changes over only while nothing is down or on its way
{
  const bool want = hid->wheel && __atomic_load_n(&gTouchScroll, __ATOMIC_RELAXED);
  if (want == gestures) return gestures;
  if (gestures) { gesture.stopRun(); if (gesture.idle()) gestures = false; }
  else {
    bool down = held;
    for (const Contact &c : contacts) down |= c.on;
    gestures = !down;
  }
  return gestures;
}

t30touch::Refresh T30Touch::panel() const
{
  const uint64_t *const at = __atomic_load_n(&refresh, __ATOMIC_ACQUIRE); const uint64_t ticks = at ? __atomic_load_n(at, __ATOMIC_ACQUIRE) : 0;
  uint64_t ns = 0; if (ticks) absolutetime_to_nanoseconds(ticks, &ns);
  return {ns / 1000, refreshPeriod, __atomic_load_n(&gTouchPace, __ATOMIC_RELAXED)};
}

void T30Touch::gestureTick() { if (gestures) { Out out{this}; const t30touch::Tune tune = gTune; gesture.tick(microseconds(), tune, panel(), out); if (!gesture.fingers()) choose(); } }

uint64_t T30Touch::gestureNext() const      // when the thread has to look again; 0: only when the chip reports
{
  if (!gestures) return 0;
  const t30touch::Tune tune = gTune; const uint64_t at = gesture.next(tune, panel()), look = gesture.fingers() ? readAt + kSilent : 0;
  return at && look ? (at < look ? at : look) : at + look;
}

// A changed reading as places on the desktop. Only the fingers that are listed are down; with 0 points nobody is, whatever the places say.
void T30Touch::understand(const uint8_t *b, unsigned count)
{
  t30touch::Points p; uint16_t seen = 0;
  for (unsigned i = 0; i < count && i < kContacts; i++) {
    const uint8_t *c = b + 1 + 6 * i; const unsigned id = c[2] >> 4, event = c[0] >> 6;
    if (id >= kContacts || event == 3 || seen >> id & 1) continue;
    seen = static_cast<uint16_t>(seen | 1u << id);
    if (event == 1) continue;
    const unsigned rawX = (c[0] & 0xf) << 8 | c[1], rawY = (c[2] & 0xf) << 8 | c[3];
    const uint32_t x = rawX < kWidth ? kWidth - 1 - rawX : 0, y = rawY < kHeight ? kHeight - 1 - rawY : 0;      // portrait, as in sendHID()
    p.down = static_cast<uint16_t>(p.down | 1u << id); if (event == 0) p.fresh = static_cast<uint16_t>(p.fresh | 1u << id);
    p.x[id] = static_cast<uint16_t>(rotate == 90 ? y : rotate == 270 ? kHeight - 1 - y : x); p.y[id] = static_cast<uint16_t>(rotate == 90 ? kWidth - 1 - x : rotate == 270 ? x : y);
  }
  Out out{this}; const t30touch::Tune tune = gTune;
  readAt = microseconds(); gesture.reading(p, readAt, tune, panel(), out);
}

void T30Touch::Out::pointer(uint8_t buttons, uint32_t x, uint32_t y)
{
  T30Touch &t = *touch; const bool turned = t.rotate == 90 || t.rotate == 270;
  t.lastX = static_cast<uint16_t>(x * 32767 / ((turned ? kHeight : kWidth) - 1)); t.lastY = static_cast<uint16_t>(y * 32767 / ((turned ? kWidth : kHeight) - 1));
  const uint8_t m[kPointerReportBytes] = {2, buttons, static_cast<uint8_t>(t.lastX & 0xff), static_cast<uint8_t>(t.lastX >> 8), static_cast<uint8_t>(t.lastY & 0xff), static_cast<uint8_t>(t.lastY >> 8)};
  const IOReturn rc = t.hid->send(m, sizeof(m));
  if (++t.reports <= 5 || rc) note("HID: pointer report %u: buttons %u at %u,%u of 32767: %#x", t.reports, buttons, t.lastX, t.lastY, rc);
}

void T30Touch::Out::scroll(int32_t wheel, int32_t pan)
{
  const uint8_t m[kScrollReportBytes] = {3, static_cast<uint8_t>(wheel & 0xff), static_cast<uint8_t>(wheel >> 8 & 0xff), static_cast<uint8_t>(pan & 0xff), static_cast<uint8_t>(pan >> 8 & 0xff)};
  const IOReturn rc = touch->hid->send(m, sizeof(m));
  if (touch->gesture.counts.reports <= 5 || rc) note("HID: scroll report %u: wheel %d, pan %d: %#x", touch->gesture.counts.reports, wheel, pan, rc);
}

void T30Touch::step(const uint8_t *b, unsigned count)      // one made-up reading, then 9 ms
{
  reads++; readAt = microseconds(); take(b, count);
  for (const uint64_t until = microseconds() + 9000; microseconds() < until; IOSleep(1)) { if (held && microseconds() >= moveDue()) sendHeld(); gestureTick(); }
}

void T30Touch::play(uint32_t scene)      // the chip's own readings wait meanwhile
{
  if (!hid || scene < 1 || scene > kSceneCount || (gestures && gesture.fingers())) return;
  const Scene &s = kPlays[scene - 1]; uint8_t b[kBlock]; const bool turned = rotate == 90 || rotate == 270;
  const int across = turned ? kHeight : kWidth, high = turned ? kWidth : kHeight;
  const auto put = [&](unsigned finger, unsigned event, int x, int y) {      // from the desktop back to the controller
    const int px = rotate == 90 ? int(kWidth) - 1 - y : rotate == 270 ? y : x, py = rotate == 90 ? x : rotate == 270 ? int(kHeight) - 1 - x : y, rx = int(kWidth) - 1 - px, ry = int(kHeight) - 1 - py;
    uint8_t *c = b + 1 + 6 * finger;
    c[0] = static_cast<uint8_t>(event << 6 | rx >> 8); c[1] = rx & 0xff; c[2] = static_cast<uint8_t>(finger << 4 | ry >> 8); c[3] = ry & 0xff; c[4] = 30; c[5] = 0x20;
  };
  const int beginX = across / 2 - s.x / 2, beginY = high / 2 - s.y / 2;
  const int late = s.fingers == 2 ? 2 : 0;      // the second finger comes 18 ms after the first, as on the tablet; then they move
  for (int i = 0; i <= late + s.steps + s.rest; i++) {
    const int k = i < late ? 0 : i - late < s.steps ? i - late : s.steps, x = beginX + s.x * k / s.steps, y = beginY + s.y * k / s.steps;
    memset(b, 0xff, sizeof(b));
    const unsigned n = late && i >= late ? 2 : 1;
    b[0] = static_cast<uint8_t>(n);
    for (unsigned f = 0; f < n; f++) put(f, i == (f ? late : 0) ? 0 : 2, x + (s.fingers == 2 ? (f ? 130 : -130) : 0), y);
    step(b, n);
  }
  memset(b, 0xff, sizeof(b)); b[0] = 0; for (unsigned f = 0; f < s.fingers; f++) put(f, 1, beginX + s.x, beginY + s.y);
  step(b, 0);
  for (unsigned ms = 0; ms < 6000 && gestures && !gesture.idle(); ms++) { IOSleep(1); gestureTick(); }      // the run-out, and the button of a tap
  note("played scene %u: wheel %lld, pan %lld so far", scene, gesture.counts.wheel, gesture.counts.pan);
}

IOReturn T30Touch::callPlatformFunction(const OSSymbol *name, bool wait, void *a, void *b, void *c, void *d)
{
  if (!name || !name->isEqualTo(t30touch::kClockFunction)) return IOService::callPlatformFunction(name, wait, a, b, c, d);
  const auto *const clock = static_cast<const t30touch::Clock *>(a);
  if (!clock || !clock->lastRefresh || clock->periodNs < 4000000 || clock->periodNs > 100000000) return kIOReturnBadArgument;
  refreshPeriod = clock->periodNs / 1000; __atomic_store_n(&refresh, clock->lastRefresh, __ATOMIC_RELEASE);      // the display driver is never unloaded
  note("moves go by the panel's refresh (%llu us), %u us after it", refreshPeriod, gTouchPace);
  return kIOReturnSuccess;
}

void T30Touch::startHID()
{
  hid = OSTypeAlloc(T30TouchHID);
  if (!hid || !hid->init() || !hid->attach(this)) { note("HID: no device"); OSSafeReleaseNULL(hid); return; }
  hid->pointer = number("t30-touch-hid", 0) == 2;
  rotate = number("t30-touch-rotate", 90);
  hid->wheel = hid->pointer && gTouchScroll;
  gesture = t30touch::Gesture(rotate == 90 || rotate == 270 ? kHeight : kWidth);
  hid->setProperty(kIOHIDBuiltInKey, kOSBooleanTrue);
  if (!hid->start(this)) { note("HID: the device did not start"); hid->detach(this); OSSafeReleaseNULL(hid); return; }
  note("HID: %s device started%s", hid->pointer ? "absolute pointer" : "touch screen", hid->wheel ? ", two fingers scroll" : "");
}

// One report per change: the contacts the controller lists (down or moving: tip on; up: tip off, once), at screen coordinates
void T30Touch::sendHID(const uint8_t *b, unsigned count)
{
  bool seen[kContacts] = {}; uint8_t r[kReportBytes] = {1}; unsigned n = 0;
  // With no finger left only the first two places were read (watch()); the zeros behind them would be finger 0 put down in a corner, which
  // nothing lifts again. The fingers not listed are lifted below.
  for (unsigned i = 0; i < (count ? count : kReadAlways) && i < kContacts; i++) {
    const uint8_t *p = b + 1 + 6 * i; const unsigned id = p[2] >> 4, event = p[0] >> 6;
    if (id >= kContacts || event == 3 || seen[id]) continue;
    const unsigned x = (p[0] & 0xf) << 8 | p[1], y = (p[2] & 0xf) << 8 | p[3];
    if (event == 1 && !contacts[id].on) continue;      // an old "up" in a slot
    seen[id] = true;
    contacts[id] = {event != 1, static_cast<uint16_t>(x < kWidth ? kWidth - 1 - x : 0), static_cast<uint16_t>(y < kHeight ? kHeight - 1 - y : 0)};
  }
  for (unsigned id = 0; id < kContacts; id++) {
    if (!seen[id] && contacts[id].on) contacts[id].on = false, seen[id] = true;      // gone without its "up": up now, where it was
    if (!seen[id]) continue;
    uint8_t *e = r + 1 + 6 * n++;
    e[0] = contacts[id].on ? 3 : 0; e[1] = static_cast<uint8_t>(id);
    e[2] = contacts[id].x & 0xff; e[3] = contacts[id].x >> 8; e[4] = contacts[id].y & 0xff; e[5] = contacts[id].y >> 8;
  }
  if (!n) return;
  if (hid->pointer) {      // the first finger down (lowest id) is the pointer; the button is down while any finger is
    int lead = -1;
    for (unsigned id = 0; id < kContacts; id++) if (contacts[id].on) { lead = int(id); break; }
    const bool down = lead >= 0;
    if (down) {
      const uint32_t x = contacts[lead].x, y = contacts[lead].y;      // portrait screen pixels, 0,0 top left
      uint32_t dx, dy, dw, dh;
      if (rotate == 90) { dx = y; dy = kWidth - 1 - x; dw = kHeight; dh = kWidth; }
      else if (rotate == 270) { dx = kHeight - 1 - y; dy = x; dw = kHeight; dh = kWidth; }
      else { dx = x; dy = y; dw = kWidth; dh = kHeight; }
      lastX = static_cast<uint16_t>(dx * 32767 / (dw - 1)); lastY = static_cast<uint16_t>(dy * 32767 / (dh - 1));
    }
    const uint8_t m[kPointerReportBytes] = {2, static_cast<uint8_t>(down ? 1 : 0), static_cast<uint8_t>(lastX & 0xff),
                                            static_cast<uint8_t>(lastX >> 8), static_cast<uint8_t>(lastY & 0xff), static_cast<uint8_t>(lastY >> 8)};
    const IOReturn rc = hid->send(m, sizeof(m));
    if (++reports <= 5 || rc) note("HID: pointer report %u: %s at %u,%u of 32767: %#x", reports, down ? "down" : "up", lastX, lastY, rc);
    return;
  }
  r[kReportBytes - 1] = static_cast<uint8_t>(n);
  const IOReturn rc = hid->send(r);
  if (++reports <= 3 || rc) note("HID: report %u (%u contacts): %#x", reports, n, rc);
}

void T30Touch::tree(IOService *at, int depth)      // what attached below the HID device
{
  if (depth > 4) return;
  OSIterator *i = at->getChildIterator(gIOServicePlane);
  if (!i) return;
  while (OSObject *o = i->getNextObject()) {
    IOService *c = OSDynamicCast(IOService, o);
    if (!c) continue;
    note("HID: %*s%s (%s)", depth * 2, "", c->getMetaClass()->getClassName(), c->getName());
    tree(c, depth + 1);
  }
  i->release();
}

// Apple's event driver tells a kernel client of every event it makes: IOHIDEventService::open(client, options, context, action) and IOHIDEvent, by their
// symbols because the SDK has no header for the event. Only for judge(); weak, so that a kernel without them only fails that test.
extern "C" __attribute__((weak)) bool hidOpen(IOService *service, IOService *client, IOOptionBits options, void *context, void (*action)(OSObject *, OSObject *, void *, OSObject *, IOOptionBits)) __asm__("__ZN17IOHIDEventService4openEP9IOServicejPvPFvP8OSObjectS4_S2_S4_jE");
extern "C" __attribute__((weak)) uint32_t hidType(OSObject *event) __asm__("__ZN10IOHIDEvent7getTypeEv");
extern "C" __attribute__((weak)) int32_t hidFixed(OSObject *event, uint32_t field, IOOptionBits options) __asm__("__ZN10IOHIDEvent13getFixedValueEjj");
extern "C" __attribute__((weak)) int32_t hidInteger(OSObject *event, uint32_t field, IOOptionBits options) __asm__("__ZN10IOHIDEvent15getIntegerValueEjj");

namespace {
struct Heard { unsigned pointers, scrolls, others, left, right; uint32_t buttons, lastOther; int64_t x, y; } gHeard;      // x, y in 1/65536
void hear(OSObject *, OSObject *, void *, OSObject *event, IOOptionBits)
{
  constexpr uint32_t kScroll = 6, kPointer = 17; const uint32_t type = hidType(event); Heard &h = gHeard;
  if (type == kScroll) { h.scrolls++; h.x += hidFixed(event, kScroll << 16, 0); h.y += hidFixed(event, kScroll << 16 | 1, 0); }
  else if (type == kPointer) { const uint32_t now = static_cast<uint32_t>(hidInteger(event, kPointer << 16 | 3, 0)), fresh = now & ~h.buttons; h.pointers++; h.left += fresh & 1; h.right += fresh >> 1 & 1; h.buttons = now; }
  else { h.others++; h.lastOther = type; }
}
IOService *eventDriver(IOService *at)      // retained
{
  OSIterator *i = at->getChildIterator(gIOServicePlane); IOService *found = nullptr;
  while (OSObject *o = i && !found ? i->getNextObject() : nullptr) {
    IOService *c = OSDynamicCast(IOService, o); if (!c) continue;
    if (!strcmp(c->getMetaClass()->getClassName(), "IOHIDEventDriver")) { c->retain(); found = c; } else found = eventDriver(c);
  }
  OSSafeReleaseNULL(i); return found;
}
}

void T30Touch::judge(unsigned rounds)      // t30-touch-fake=4, 5: every scene, against the events Apple's driver makes of it
{
  IOService *driver = eventDriver(hid);
  if (!hid->wheel || !driver || !hidOpen || !hidType || !hidFixed || !hidInteger || !hidOpen(driver, this, 0, nullptr, hear)) { note("TOUCHTEST: scrolling FAILED, no event driver to listen to (%s)", driver ? "open" : "none"); return; }
  static const char *const keys[] = {"HIDScrollResolution", "HIDScrollResolutionX", "HIDScrollResolutionY", "HIDScrollResolutionZ", "HIDScrollAccelCurves", "HIDScrollAccelerationType", "HIDPointerButtonCount", "HIDPointerAccelerationType"};
  for (const char *key : keys) {
    OSObject *value = driver->copyProperty(key); OSSerialize *text = value ? OSSerialize::withCapacity(512) : nullptr;
    if (text && value->serialize(text)) note("HID: %s = %s", key, text->text()); else note("HID: %s: none", key);
    OSSafeReleaseNULL(text); OSSafeReleaseNULL(value);
  }
  unsigned bad = 0, played = 0;
  for (unsigned round = 0; round < rounds; round++, IOSleep(round < rounds ? 20000 : 0)) for (uint32_t scene = 1; scene <= kSceneCount; scene++) {
    const Scene &s = kPlays[scene - 1]; const auto before = gesture.counts; const unsigned reported = reports; gHeard = {}; const uint64_t began = microseconds();
    play(scene);
    const auto &c = gesture.counts; const Heard h = gHeard; const int64_t wheel = c.wheel - before.wheel, pan = c.pan - before.pan;
    const int64_t wayX = int64_t(s.x) * gTune.points / kHeight, wayY = int64_t(s.y) * gTune.points / kHeight;      // in points, the desktop lying
    const unsigned sent = reports - reported;      // Apple's driver makes no event of a move to the same place
    const bool same = h.scrolls == c.reports - before.reports && h.pointers <= sent && h.pointers + (c.moves - before.moves) >= sent && h.y == wheel * 65536 && h.x == -pan * 65536 && !h.others && !h.buttons, flick = scene == 5 || scene == 6;
    bool good = same;
    if (s.fingers == 1) good &= h.left == 1 && !h.right && !h.scrolls;
    else if (!s.x && !s.y) good &= !h.left && h.right == 1 && !h.scrolls;
    else if (flick) good &= !h.left && !h.right && c.runs == before.runs + 1 && !pan && (s.y < 0 ? wheel > -wayY : wheel < -wayY);
    else good &= !h.left && !h.right && c.runs == before.runs && wheel == -wayY && pan == wayX;
    played++; bad += !good;
    note("scene %u %s: %llu ms, sent wheel %lld pan %lld in %u reports, %u pointer reports; Apple's driver made %u scroll events (x %lld y %lld), %u pointer events, %u others (type %u), presses %u left %u right, buttons at the end %#x", scene,
         good ? "good" : "WRONG", (microseconds() - began) / 1000, wheel, pan, c.reports - before.reports, sent, h.scrolls, h.x / 65536, h.y / 65536, h.pointers, h.others, h.lastOther, h.left, h.right, h.buttons);
  }
  driver->close(this); driver->release();
  char line[560]; scrollCounts(line, sizeof(line)); note("%s", line);
  note("TOUCHTEST: scrolling %s, %u of %u scenes good", bad ? "FAILED" : "PASSED", played - bad, played);
}

void T30Touch::pretend()
{
  startHID();
  if (!hid) { note("TOUCHTEST: FAILED, no HID device"); return; }
  IOSleep(3000); note("HID: below the device:"); tree(hid, 1);
  uint8_t b[kBlock]; since = microseconds();
  if (number("t30-touch-fake", 0) >= 4) { judge(number("t30-touch-fake", 0) == 5 ? 30 : 1); return; }
  const unsigned mode = number("t30-touch-fake", 0), strokes = mode >= 3 ? 25 : mode == 2 ? 30 : 1;
  for (unsigned stroke = 0; stroke < strokes; stroke++, IOSleep(mode == 2 && stroke < strokes ? 20000 : 0))
  for (unsigned step = 0; step <= 100; step++) {      // one finger from 100,200 down to 1100,2200 in the controller's coordinates, then up
    memset(b, 0xff, sizeof(b));
    const unsigned x = kWidth - 1 - (100 + step * 10), y = kHeight - 1 - (200 + step * 20), event = step == 0 ? 0 : step == 100 ? 1 : 2;
    b[0] = step == 100 ? 0 : 1; b[1] = static_cast<uint8_t>(event << 6 | x >> 8); b[2] = x & 0xff; b[3] = static_cast<uint8_t>(0 << 4 | y >> 8); b[4] = y & 0xff;
    reads++; take(b, b[0]);
    for (unsigned i = 0; i < 10; i++) { IOSleep(1); if (held && microseconds() >= moveDue()) sendHeld(); }
  }
  if (gTouchPace) note("paced: %u moves sent, %u replaced by a newer one, %u changes at once", moves, replaced, atOnce);
  const bool whole = reports + replaced == strokes * 101 && !contacts[0].on && !held;
  note("TOUCHTEST: %s, %u of %u HID reports sent in %u strokes, the finger is %s", whole ? "PASSED" : "FAILED", reports, strokes * 101, strokes, contacts[0].on ? "still down" : "up");
  IOSleep(2000); note("HID: below the device afterwards:"); tree(hid, 1);
}

void T30Touch::addSwitches()
{
  gTouch = this; sysctl_register_oid(&sysctl__kern_t30_touch_pace); sysctl_register_oid(&sysctl__kern_t30_touch_counts);
  for (struct sysctl_oid *oid : kScrollOids) sysctl_register_oid(oid);
}

bool T30Touch::start(IOService *provider)
{
  const uint32_t fake = number("t30-touch-fake", 0); const bool alone = fake >= 1 && fake <= 3;      // the made-up strokes of one finger, as they were
  gTouchScroll = number("t30-touch-scroll", !alone) != 0;
  gTouchPace = number("t30-touch-pace", alone ? 0 : t30touch::kPhase); if (gTouchPace >= 16000) gTouchPace = t30touch::kPhase;
  if (fake) {
    if (!IOService::start(provider)) return false;
    if (!alone) addSwitches();
    thread_t t;
    if (kernel_thread_start([](void *self, wait_result_t) { static_cast<T30Touch *>(self)->pretend(); }, this, &t) != KERN_SUCCESS) return false;
    thread_deallocate(t);
    return true;
  }
  if (!number("t30-touch", 0) || !IOService::start(provider)) return false;
  if (!top.open(0x10000000, 0x1000) || !infra.open(0x10001000, 0x1000) || !wrap.open(0x11e02000, 0x1000) || !gpio.open(0x10005000, 0x1000) ||
      !i2c.open(0x11e00000, 0x1000) || !eint.open(0x1000b000, 0x1000)) { note("no memory"); return false; }
  thread_t t;
  if (kernel_thread_start(thread, this, &t) != KERN_SUCCESS) return false;
  thread_deallocate(t);
  addSwitches();
  registerService();      // the display driver looks for it, to hand over the refresh clock
  return true;
}
