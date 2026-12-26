// SPDX-License-Identifier: BSD-2-Clause-Patent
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

// GIC SPIs, from the kernel's ArmCpu (the OnePlus project): weak, so that a kernel without it leaves the driver polling
extern "C" __attribute__((weak)) IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context, uint32_t *readback, uint64_t *router);
extern "C" __attribute__((weak)) uint64_t armcpu_spi_count(uint32_t intid);

namespace {
constexpr uint32_t kIntid = 276, kPin = 1u << 9;      // apirq@1000b000: SPI 244; EINT 9 in bank 0
constexpr unsigned kWidth = 1600, kHeight = 2560, kWidthTenthMm = 1480, kHeightTenthMm = 2370;      // 11 inches, 16:25.6
constexpr unsigned kContacts = 10, kReportBytes = 2 + 6 * kContacts;      // report ID, 10 x { flags, id, x, y }, contact count
uint32_t number(const char *name, uint32_t other) { uint32_t v; return PE_parse_boot_argn(name, &v, sizeof(v)) ? v : other; }
uint64_t microseconds() { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000; }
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
OSDefineMetaClassAndStructors(T30TouchHID, IOHIDDevice)

// Report 1: for each of 10 contacts { tip switch, in range, 6 bits padding; contact identifier; x; y } (x, y 16 bits, screen pixels,
// physical size in 0.1 mm), then the contact count. As a Windows precision touch screen, without its feature reports.
IOReturn T30TouchHID::newReportDescriptor(IOMemoryDescriptor **descriptor) const
{
  if (pointer) {
    IOBufferMemoryDescriptor *m = IOBufferMemoryDescriptor::withBytes(kPointerDescriptor, sizeof(kPointerDescriptor), kIODirectionNone);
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
private:
  Area top, infra, wrap, gpio, i2c, eint;
  static void thread(void *self, wait_result_t) { static_cast<T30Touch *>(self)->run(); }
  void run();
  void pin(unsigned n, const char *what);
  bool setUp();
  int transfer(const uint8_t *out, unsigned outBytes, uint8_t *in, unsigned inBytes);      // 0, or -1 no answer (NACK), -2 lost the bus, -3 time out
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
  static constexpr unsigned kBlock = 61, kLogLines = 2000;      // registers 0x02.. : status, then 6 bytes per point; changes told in the log
  uint8_t last[kBlock] = {};
  unsigned reads = 0, lines = 0, wereDown = 0;
  uint64_t since = 0;
  uint32_t pending = 0, irqs = 0, strays = 0;
  static void interrupt(void *self);
  bool attachInterrupt();
};
OSDefineMetaClassAndStructors(T30Touch, IOService)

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
  unsigned errors = 0, lows = 0, told = 0; since = microseconds(); uint64_t shown = since;
  note("TOUCHTEST: watching (%s); touch the screen", irqOn ? "interrupt" : "polling");
  for (;;) {
    if (irqOn) {
      if (strays <= 1000) eint.write(0x100, kPin);      // unmask; a pulse while masked is lost, the next report brings the next one
      uint64_t deadline; clock_interval_to_deadline(5, kSecondScale, &deadline);      // only so that the counts below are shown
      if (assert_wait_deadline(&pending, THREAD_UNINT, deadline) == THREAD_WAITING) {
        if (__atomic_load_n(&pending, __ATOMIC_ACQUIRE)) thread_wakeup(&pending);
        thread_block(THREAD_CONTINUE_NULL);
      }
    } else IOSleep(10);
    const bool woken = irqOn && __atomic_exchange_n(&pending, 0, __ATOMIC_ACQ_REL);
    const unsigned now = irqOn ? irqs : lows;
    if (microseconds() - shown > 5000000 && now != told) {
      shown = microseconds(); told = now;
      if (irqOn) note("interrupts %u (GIC count %llu), others on the line %u, reads %u", irqs, armcpu_spi_count(kIntid), strays, reads);
      else note("interrupt line low in %u samples so far, %u reads", lows, reads);
    }
    if (irqOn ? !woken : gpio.read(0x200) >> 9 & 1) continue;      // nothing new
    lows++;
    uint8_t b[kBlock] = {};
    int rc = readRegister(0x02, b, 13);
    const unsigned count = b[0] & 0xf;
    if (!rc && count > 2 && count <= 10) for (unsigned at = 13; at < 1 + 6 * count && !rc; at += 16) rc = readRegister(static_cast<uint8_t>(0x02 + at), b + at, at + 16 > 61 ? 61 - at : 16);
    reads++;
    if (rc) { if (errors++ < 20) note("touch read failed: %d", rc); continue; }
    take(b, count);
  }
}

// One reading of the chip. Each change goes to macOS; only the log ends after kLogLines (a limit in front of sendHID() lost the "up" of a
// drag and froze the pointer, 2026-12-26).
void T30Touch::take(const uint8_t *b, unsigned count)
{
  if (!memcmp(b, last, sizeof(last))) return;
  memcpy(last, b, sizeof(last));
  if (hid) sendHID(b, count);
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

void T30Touch::startHID()
{
  hid = OSTypeAlloc(T30TouchHID);
  if (!hid || !hid->init() || !hid->attach(this)) { note("HID: no device"); OSSafeReleaseNULL(hid); return; }
  hid->pointer = number("t30-touch-hid", 0) == 2;
  rotate = number("t30-touch-rotate", 90);
  hid->setProperty(kIOHIDBuiltInKey, kOSBooleanTrue);
  if (!hid->start(this)) { note("HID: the device did not start"); hid->detach(this); OSSafeReleaseNULL(hid); return; }
  note("HID: %s device started", hid->pointer ? "absolute pointer" : "touch screen");
}

// One report per change: the contacts the controller lists (down or moving: tip on; up: tip off, once), at screen coordinates
void T30Touch::sendHID(const uint8_t *b, unsigned count)
{
  bool seen[kContacts] = {}; uint8_t r[kReportBytes] = {1}; unsigned n = 0;
  for (unsigned i = 0; i < (count ? count : kContacts) && i < kContacts; i++) {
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

void T30Touch::pretend()
{
  startHID();
  if (!hid) { note("TOUCHTEST: FAILED, no HID device"); return; }
  IOSleep(3000); note("HID: below the device:"); tree(hid, 1);
  uint8_t b[kBlock]; since = microseconds();
  const unsigned mode = number("t30-touch-fake", 0), strokes = mode >= 3 ? 25 : mode == 2 ? 30 : 1;
  for (unsigned stroke = 0; stroke < strokes; stroke++, IOSleep(mode == 2 && stroke < strokes ? 20000 : 0))
  for (unsigned step = 0; step <= 100; step++) {      // one finger from 100,200 down to 1100,2200 in the controller's coordinates, then up
    memset(b, 0xff, sizeof(b));
    const unsigned x = kWidth - 1 - (100 + step * 10), y = kHeight - 1 - (200 + step * 20), event = step == 0 ? 0 : step == 100 ? 1 : 2;
    b[0] = step == 100 ? 0 : 1; b[1] = static_cast<uint8_t>(event << 6 | x >> 8); b[2] = x & 0xff; b[3] = static_cast<uint8_t>(0 << 4 | y >> 8); b[4] = y & 0xff;
    reads++; take(b, b[0]);
    IOSleep(10);
  }
  const bool whole = reports == strokes * 101 && !contacts[0].on;
  note("TOUCHTEST: %s, %u of %u HID reports sent in %u strokes, the finger is %s", whole ? "PASSED" : "FAILED", reports, strokes * 101, strokes, contacts[0].on ? "still down" : "up");
  IOSleep(2000); note("HID: below the device afterwards:"); tree(hid, 1);
}

bool T30Touch::start(IOService *provider)
{
  if (number("t30-touch-fake", 0)) {
    if (!IOService::start(provider)) return false;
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
  return true;
}
