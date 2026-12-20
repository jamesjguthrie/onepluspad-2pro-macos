// SPDX-License-Identifier: BSD-2-Clause-Patent
// The tablet's battery and charger. The primary charger is the MT6375 (USB-C port controller, charger, ADC) at address 0x34 on I2C bus 5
// (device tree: i2c@11017000, mt6375@34, its chg node chg_name "primary_chg"); a second charger, an SC8989x at 0x6a on I2C bus 6, is
// switched by GPIO 48 and only read here. The battery gauge proper is in the MT6366 PMIC (mt6358-gauge, behind the PMIC wrapper): not used
// yet, so the charge is estimated from the battery voltage with the cell's own 25 C curve from Android's device tree (T30BatteryOcv.h).
//   t30-battery=1   measure and report, change no charger setting: the chip ID, the charger's settings and state, the USB-C port's state,
//                   ADC one-shot conversions (battery voltage and charge current, input voltage and current, system voltage, die
//                   temperature); a T30BATT| line at start, on every change of state and every minute; the battery for macOS (below)
//   t30-battery=2   also manage the input current: when power is present, the input current limit (AICR) follows what the port offers
//                   (USB-C current advertisement Rp 1.5 A / 3 A, read from the port controller; the charger type the bootloader's BC1.2
//                   detection left: SDP 500 mA, CDP 1500 mA, dedicated 1650 mA = Android's lk_charger values), capped by
//                   t30-battery-max-ma (default 2000, never above 3000), and the charge current (ICHG) to 1500 mA when the input allows
//                   1500 mA or more, else 500 mA (t30-battery-ichg caps it, never above 2000). The charge voltage (CV), charge enable,
//                   watchdog and safety timer are never written; nothing is written while the charge voltage reads above 4400 mV or
//                   the charger reports a fault. BC1.2 detection is never started: it takes over D+/D-, which carry our USB log
//   t30-battery-ps=0     do not publish the battery for macOS (published by default, as upstream's AppleSmartBattery: an IOPMPowerSource with
//                        a pack and one bank, which macOS's powerd reads). Warning and critical levels are never set: a sleep that our
//                        port cannot do yet must not be started by an estimate
//   t30-battery-ms=N     poll period (default 10000 ms)
//   t30-battery-khz=N    I2C bus 5 speed (default 400; the device tree says 1000, fast mode plus, which the timing code does not do)
//   t30-battery-led=0    leave the charge LED alone. By default (any level) the RGB LED of Android's gpio-leds (dtbo: red GPIO 45, green 44,
//                        blue 42, active high, off by default; Android's charging service drives it) shows red while charging, green
//                        when the charger reports done, off without input power or on a charger fault. Only through the GPIO block's
//                        set/clear registers (these three bits alone); if a pin is not in GPIO mode (mode 0) the LED is left alone
//   t30-battery-fake=1   (QEMU, no such hardware) no registers: made-up readings (charging from 40 %), to test the macOS side
// Register facts: the MT6375 drivers of a MT6789 Android kernel (OnePlusOSS android_kernel_oneplus_mt6789: mfd/mt6375.c for the
// addressing, power/supply/mt6375-charger.c for fields and ranges, iio/adc/mt6375-adc.c for the ADC) and the bootloader's
// (Gigaset-dev lk2 platform/mediatek/common/charger/mt6375_charger.c); TCPCI 2.0 for the port controller's CC_STATUS;
// clk-mt6789-i2c.c for the I2C clock gates (imp_iic_wrap_c at 0x1101b000: status 0xe00, i2c5 bit 1, i2c6 bit 2).
// Register addresses as Linux's regmap gives them: 0x1xx is the PMU part at I2C address 0x34 (register = low byte), 0x0xx the port
// controller at 0x4e. The bus code is T30Touch's (Linux's i2c-mt65xx timing, polled, FIFO, 8-bit data port writes).
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include "T30BatteryOcv.h"

namespace {
uint32_t number(const char *name, uint32_t other) { uint32_t v; return PE_parse_boot_argn(name, &v, sizeof(v)) ? v : other; }
uint64_t microseconds() { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000; }
__attribute__((format(printf, 1, 2))) void note(const char *format, ...)
{
  char line[300]; va_list list; va_start(list, format); vsnprintf(line, sizeof(line), format, list); va_end(list);
  IOLog("T30Battery: %s\n", line);
}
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

// ---- I2C timing: T30Touch's port of Linux's i2c-mt65xx (timing_adjust + ltiming_adjust), unchanged ----
struct Timing { uint32_t div, htiming, ltiming, ext, sda; };
struct Spec { uint32_t low, suSta, hdDat, suDat; };
constexpr Spec standardMode = {4700 + 1000 / 3, 4700 + 1000 / 3, 3450 - 1000 / 3, 250 + 1000 / 3}, fastMode = {1300 + 300 / 3, 600 + 300 / 3, 900 - 300 / 3, 100 + 300 / 3};
uint32_t up(uint64_t a, uint64_t b) { return static_cast<uint32_t>((a + b - 1) / b); }
bool acTiming(Timing &t, uint32_t clk, uint32_t speed, uint32_t step, uint32_t sample)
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
bool timing(Timing &t, uint32_t parent, uint32_t speed)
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

// ---- MT6375 facts ----
constexpr uint8_t kPmu = 0x34, kTcpc = 0x4e, kSc8989x = 0x6a;
enum : uint16_t {
  DEV_INFO = 0x100, CHG_TOP1 = 0x120, CHG_TOP2 = 0x121, CHG_AICR = 0x122, CHG_MIVR = 0x123, CHG_VCHG = 0x125, CHG_ICHG = 0x126,
  CHG_TMR = 0x127, CHG_EOC = 0x128, CHG_WDT = 0x12a, CHG_STAT = 0x134, BC12_STAT = 0x151, ADC_CFG1 = 0x1a4, ADC_CFG3 = 0x1a6,
  ADC_CH1RPTH = 0x1aa, CHG_STAT0 = 0x1e0, CHG_STAT1 = 0x1e1, CHRDET_STAT = 0x1e4,
  TCPC_VID = 0x000, TCPC_ROLE = 0x01a, TCPC_CC = 0x01d, TCPC_POWER = 0x01e,
};
enum Adc : uint8_t { CHGVIN = 1, VSYS = 3, VBAT = 4, IBUS = 5, IBAT = 6, TEMPJC = 8 };
const char *const kIcStat[16] = {"sleep", "vbus ready", "trickle", "pre-charge", "fast", "end of charge", "background", "done", "FAULT",
                                 "9", "10", "11", "12", "13", "14", "OTG"};
const char *const kPort[16] = {"no info", "1", "2", "3", "4", "5", "6", "7", "Apple 10W", "Samsung", "Apple 5W", "Apple 12W", "unknown TA",
                               "SDP", "CDP", "DCP"};
uint32_t aicrMa(uint8_t r) { r &= 0x7f; return r < 2 ? 100 : 100 + 25 * (r - 2u); }      // F_IAICR: 100..3225, step 25, offset 2
uint8_t aicrReg(uint32_t ma) { if (ma < 100) ma = 100; if (ma > 3225) ma = 3225; return static_cast<uint8_t>((ma - 100) / 25 + 2); }
uint32_t ichgMa(uint8_t r) { r &= 0x3f; return r < 6 ? 300 : 300 + 50 * (r - 6u); }       // F_CC: 300..3150, step 50, offset 6
uint8_t ichgReg(uint32_t ma) { if (ma < 300) ma = 300; if (ma > 3150) ma = 3150; return static_cast<uint8_t>((ma - 300) / 50 + 6); }
uint32_t cvMv(uint8_t r) { return 3900 + 10 * (r & 0x7fu); }                                 // F_CV: 3900..4710, step 10
uint32_t mivrMv(uint8_t r) { return 3900 + 100 * (r & 0x7fu); }                              // F_VMIVR: 3900..13400, step 100

struct Sample {
  bool ok = false, power = false, charging = false, done = false, fault = false, powerKnown = false, ccKnown = false;
  uint8_t icStat = 0, port = 0, rp = 0, top1 = 0;      // rp: 0 none or unknown, 1 default, 2 1.5 A, 3 3.0 A
  uint32_t vbat = 0, ibat = 0, vbus = 0, ibus = 0, vsys = 0, aicr = 0, ichg = 0, cv = 0, mivr = 0;
  int32_t die = 0;
};

uint32_t socFromOcv(uint32_t ocvMv, uint32_t *rMilliOhm)      // percent, from the 25 C curve; also the cell resistance there
{
  using namespace t30battery;
  const uint32_t v = ocvMv * 10, qmax = kOcv25[kOcvRows - 1].dod;
  uint32_t dod;
  if (v >= kOcv25[0].ocv) { dod = 0; *rMilliOhm = kOcv25[0].r / 10; }
  else if (v <= kOcv25[kOcvRows - 1].ocv) { dod = qmax; *rMilliOhm = kOcv25[kOcvRows - 1].r / 10; }
  else {
    unsigned i = 1;
    while (i < kOcvRows - 1 && kOcv25[i].ocv > v) i++;
    const OcvRow &a = kOcv25[i - 1], &b = kOcv25[i];
    const uint32_t span = a.ocv - b.ocv;
    dod = span ? a.dod + static_cast<uint32_t>(uint64_t(b.dod - a.dod) * (a.ocv - v) / span) : b.dod;
    *rMilliOhm = b.r / 10;
  }
  return (qmax - dod) * 100 / qmax;
}
}

// ---- the battery for macOS: upstream's shape (drivers/soc/power/PowerSource.cpp), with our few readings ----
class AppleSmartBatteryPack : public IOService { OSDeclareDefaultStructors(AppleSmartBatteryPack) };
OSDefineMetaClassAndStructors(AppleSmartBatteryPack, IOService)
class AppleSmartBatteryBank : public IOService { OSDeclareDefaultStructors(AppleSmartBatteryBank) };
OSDefineMetaClassAndStructors(AppleSmartBatteryBank, IOService)

class AppleSmartBattery : public IOPMPowerSource {
  OSDeclareDefaultStructors(AppleSmartBattery)
  AppleSmartBatteryPack *pack = nullptr;
  AppleSmartBatteryBank *bank = nullptr;
  void property(const char *name, OSObject *value)
  {
    const OSSymbol *key = OSSymbol::withCString(name);
    if (key && value) setPSProperty(key, value);
    OSSafeReleaseNULL(key);
  }
  void numberProperty(const char *name, int64_t value)
  {
    OSNumber *n = OSNumber::withNumber(static_cast<uint64_t>(value), 32);
    property(name, n); OSSafeReleaseNULL(n);
  }
  static void put(OSDictionary *d, const char *name, int64_t value, int bits = 32)
  {
    OSNumber *n = OSNumber::withNumber(static_cast<uint64_t>(value), bits);
    if (n) { d->setObject(name, n); n->release(); }
  }
public:
  void free() override { OSSafeReleaseNULL(bank); OSSafeReleaseNULL(pack); IOPMPowerSource::free(); }
  bool makePack()
  {
    pack = OSTypeAlloc(AppleSmartBatteryPack); bank = OSTypeAlloc(AppleSmartBatteryBank);
    if (!pack || !pack->init() || !bank || !bank->init()) return false;
    pack->setProperty("ID", 0ull, 32); pack->setProperty("BankCount", 1ull, 32); bank->setProperty("ID", 0ull, 32);
    return bank->attach(pack) && pack->attach(this);
  }
  void registerPack() { pack->registerService(kIOServiceSynchronous); bank->registerService(kIOServiceSynchronous); }
  void apply(const Sample &s, uint32_t percent, uint32_t designMah)
  {
    setBatteryInstalled(true);
    setExternalConnected(s.power);
    setExternalChargeCapable(s.power && !s.fault);
    setIsCharging(s.charging);
    setAtWarnLevel(false); setAtCriticalLevel(false);      // never: see the top of the file
    setCurrentCapacity(percent); setMaxCapacity(100);
    setVoltage(s.vbat);
    const int amperage = s.charging ? static_cast<int>(s.ibat) : 0;      // the charger's ADC sees only charge current; the drain is unknown
    setAmperage(amperage);
    setTimeRemaining(0xffff);
    numberProperty("InstantAmperage", amperage);
    numberProperty("Temperature", 2500);      // 25.00 C: no battery temperature yet (the NTC is read through the PMIC)
    numberProperty("DesignCapacity", designMah);
    numberProperty("AppleRawCurrentCapacity", designMah * percent / 100);
    numberProperty("AppleRawMaxCapacity", designMah);
    numberProperty("NominalChargeCapacity", designMah);
    numberProperty("AvgTimeToFull", 0xffff); numberProperty("AvgTimeToEmpty", 0xffff);
    property("FullyCharged", s.done ? kOSBooleanTrue : kOSBooleanFalse);
    property("AppleRawExternalConnected", s.power ? kOSBooleanTrue : kOSBooleanFalse);
    property("built-in", kOSBooleanTrue);
    property("TelemetryValid", kOSBooleanTrue);
    if (OSString *name = OSString::withCString("T30 battery (MT6375 charger, voltage estimate)")) { property("DeviceName", name); name->release(); }
    if (OSString *maker = OSString::withCString("Doogee")) { property("Manufacturer", maker); maker->release(); }
    if (OSDictionary *details = OSDictionary::withCapacity(8)) {      // the adapter, as far as the charger knows it
      if (s.power) {
        const uint32_t family = s.rp >= 2 ? kIOPSFamilyCodeUSBCTypeC : s.port == 13 ? kIOPSFamilyCodeUSBHost :
                                s.port == 14 ? kIOPSFamilyCodeUSBChargingPortDownstream : s.port >= 8 ? kIOPSFamilyCodeUSBChargingPortDedicated :
                                kIOPSFamilyCodeUSBHost;
        put(details, kIOPMPSAdapterDetailsFamilyKey, family);
        put(details, kIOPMPSAdapterDetailsVoltage, s.vbus);
        put(details, kIOPMPSAdapterDetailsAmperageKey, s.aicr);
        put(details, kIOPMPSAdapterDetailsWattsKey, (s.vbus * s.aicr + 500000) / 1000000);
        put(details, kIOPMPSAdapterDetailsIDKey, 0);
        details->setObject("IsWireless", kOSBooleanFalse);
      }
      property(kIOPMPSAdapterDetailsKey, details);
      details->release();
    }
    if (OSDictionary *data = OSDictionary::withCapacity(12)) {
      put(data, "Voltage", s.vbat); put(data, "StateOfCharge", percent); put(data, "DesignCapacity", designMah);
      put(data, "FullChargeCapacity", designMah); put(data, "MaxCapacity", designMah); put(data, "RemainingCapacity", designMah * percent / 100);
      put(data, "NominalChargeCapacity", designMah); put(data, "AppleRawCurrentCapacity", designMah * percent / 100);
      put(data, "AppleRawMaxCapacity", designMah); put(data, "InstantAmperage", amperage, 64); put(data, "AverageCurrent", amperage, 64);
      put(data, "Temperature", 2500, 64); put(data, "FullyCharged", s.done ? 1 : 0);
      property("BatteryData", data);
      if (pack) { pack->setProperty("BatteryData", data); bank->setProperty("BatteryData", data); }
      data->release();
    }
    clock_sec_t sec; clock_usec_t usec;
    clock_get_calendar_microtime(&sec, &usec);
    if (sec > 0) numberProperty("UpdateTime", sec);
  }
};
OSDefineMetaClassAndStructors(AppleSmartBattery, IOPMPowerSource)

// ---- the driver ----
class T30Battery : public IOService {
  OSDeclareDefaultStructors(T30Battery)
public:
  bool start(IOService *provider) override;
private:
  Area top, infra, wrap, gpio, i2c5, i2c6;
  Area *bus = nullptr;
  uint8_t level = 0;
  bool fake = false, cvWarned = false, ledOk = false;
  uint8_t ledShown = 0xff;      // 0 off, 1 red, 2 green
  AppleSmartBattery *battery = nullptr;
  uint32_t socSmooth = 0;      // percent x 16
  Sample last;
  uint64_t lastLine = 0;
  unsigned writes = 0, i2cErrors = 0, tcpcMisses = 0;
  uint16_t failReg = 0; int failRc = 0;
  static void thread(void *self, wait_result_t) { static_cast<T30Battery *>(self)->run(); }
  void run();
  bool setUp(Area &a, const char *name);
  int transfer(uint8_t address, const uint8_t *out, unsigned outBytes, uint8_t *in, unsigned inBytes);
  int read(uint16_t reg, uint8_t *in, unsigned bytes = 1) { const uint8_t r = uint8_t(reg); return transfer(reg >> 8 ? kPmu : kTcpc, &r, 1, in, bytes); }
  int write(uint16_t reg, uint8_t v) { const uint8_t b[2] = {uint8_t(reg), v}; writes++; return transfer(reg >> 8 ? kPmu : kTcpc, b, 2, nullptr, 0); }
  uint8_t byte(uint16_t reg) { uint8_t v = 0; const int rc = read(reg, &v); if (rc) { i2cErrors++; failReg = reg; failRc = rc; } return v; }
  bool adc(Adc channel, uint32_t *raw);
  bool measure(Sample &s);
  void manage(const Sample &s);
  void fakeSample(Sample &s, unsigned round);
  void publish(const Sample &s, uint32_t percent);
  uint32_t estimate(const Sample &s);
  void line(const char *why, const Sample &s, uint32_t percent);
  void secondary();
  void ledSetUp();
  void led(const Sample &s);
};
OSDefineMetaClassAndStructors(T30Battery, IOService)

bool T30Battery::setUp(Area &a, const char *name)      // mtk_i2c_init_hw without DMA, as T30Touch::setUp
{
  const uint32_t sel = top.read(0xb0) >> 8 & 3, parent = sel == 2 ? 124800000 : sel == 1 ? 68250000 : 26000000;
  const uint32_t khz = number("t30-battery-khz", 400) > 400 ? 400 : number("t30-battery-khz", 400);
  Timing t = {};
  if (!timing(t, parent, khz * 1000)) { note("BATTEST: FAILED, no %s timing for %u kHz from %u Hz", name, khz, parent); return false; }
  a.write(0x24, 0); a.write(0x0c, a.read(0x0c));
  a.write(0x50, 1); IODelay(50);
  a.write(0x34, 3);
  a.write(0x48, t.div); a.write(0x90, 0); a.write(0x3c, t.sda); a.write(0x20, t.htiming); a.write(0x30, 0); a.write(0x2c, t.ltiming);
  a.write(0x28, t.ext); a.write(0x10, 0x28); a.write(0x1c, 2); a.write(0x08, 0);
  note("%s set up for %u kHz from %u Hz: div %u, htiming %#x, ltiming %#x, ext %#x", name, khz, parent, t.div, t.htiming, t.ltiming, t.ext);
  return true;
}

int T30Battery::transfer(uint8_t address, const uint8_t *out, unsigned outBytes, uint8_t *in, unsigned inBytes)      // 0, -1 NACK, -2 bus lost, -3 time out
{
  Area &a = *bus;
  if (outBytes > 16 || inBytes > 16 || !outBytes) return -4;
  a.write(0x10, 0x28 | (inBytes ? 0x12 : 0));
  a.write(0x94, address << 1);
  a.write(0x0c, 0x1f); a.write(0x38, 1);
  a.write(0x14, outBytes); a.write(0x44, inBytes); a.write(0x18, inBytes ? 2 : 1);
  for (unsigned i = 0; i < outBytes; i++) { __asm__ volatile("dsb sy" ::: "memory"); *reinterpret_cast<volatile uint8_t *>(a.map->getVirtualAddress()) = out[i]; }
  __asm__ volatile("dsb sy" ::: "memory");
  a.write(0x24, 1);
  uint32_t stat = 0; const uint64_t until = microseconds() + 20000;
  while (!((stat = a.read(0x0c)) & 0xf) && microseconds() < until) IODelay(5);
  a.write(0x0c, stat & 0x1f);
  if (stat & 6) return -1;
  if (stat & 8) return -2;
  if (!(stat & 1)) { a.write(0x50, 1); IODelay(50); return -3; }
  for (unsigned i = 0; i < inBytes; i++) { in[i] = *reinterpret_cast<volatile uint8_t *>(a.map->getVirtualAddress()); __asm__ volatile("dmb oshld" ::: "memory"); }
  return 0;
}

bool T30Battery::adc(Adc channel, uint32_t *raw)      // mt6375_adc_read_channel: one-shot select, 4.4 ms, wait for it to clear, big-endian report
{
  if (write(ADC_CFG3, uint8_t(channel << 4))) return false;
  IODelay(4400);
  uint8_t cfg = 0xf0;
  for (int i = 0; i < 10 && (cfg & 0xf0); i++) { if (read(ADC_CFG3, &cfg)) return false; if (cfg & 0xf0) IODelay(100); }
  uint8_t b[2];
  if (read(uint16_t(ADC_CH1RPTH + (channel - 1) * 2), b, 2)) return false;
  *raw = uint32_t(b[0]) << 8 | b[1];
  return true;
}

bool T30Battery::measure(Sample &s)
{
  s = Sample();
  const unsigned errorsBefore = i2cErrors;
  s.top1 = byte(CHG_TOP1);
  s.icStat = byte(CHG_STAT) & 0xf; s.port = byte(BC12_STAT) & 0xf;
  s.aicr = aicrMa(byte(CHG_AICR)); s.ichg = ichgMa(byte(CHG_ICHG)); s.cv = cvMv(byte(CHG_VCHG)); s.mivr = mivrMv(byte(CHG_MIVR));
  { uint8_t st0 = 0; const int rc = read(CHG_STAT0, &st0);
    if (rc) { i2cErrors++; failReg = CHG_STAT0; failRc = rc; } else { s.power = st0 & 1; s.powerKnown = true; } }
  // The port controller (0x4e) may stop answering when nothing is attached (low-power idle): its CC state is then unknown (rp 0), and
  // that is not a failed reading; the LED and the battery must still follow the charger's own power-ready bit.
  uint8_t cc = 0;
  if (read(TCPC_CC, &cc)) tcpcMisses++;
  else {
    s.ccKnown = true;
    if (cc >> 4 & 1 && !(cc >> 5 & 1)) { const uint8_t c1 = cc & 3, c2 = cc >> 2 & 3; s.rp = c1 > c2 ? c1 : c2; }      // Rd presented (sink), not looking
  }
  if (i2cErrors != errorsBefore) return false;
  uint32_t raw = 0;
  if (adc(VBAT, &raw)) s.vbat = raw * 1250 / 1000; else return false;
  if (adc(IBAT, &raw)) s.ibat = raw * 2500 / 1000;
  if (adc(CHGVIN, &raw)) s.vbus = raw * 6250 / 1000;
  if (adc(IBUS, &raw)) s.ibus = raw * 2500 / 1000;
  if (adc(VSYS, &raw)) s.vsys = raw * 1250 / 1000;
  if (adc(TEMPJC, &raw)) s.die = int32_t(raw) - 56;
  s.charging = s.power && s.icStat >= 2 && s.icStat <= 6;
  s.done = s.icStat == 7; s.fault = s.icStat == 8;
  s.ok = true;
  return true;
}

void T30Battery::fakeSample(Sample &s, unsigned round)      // QEMU: charging from about 40 % at 1 A on a 1.5 A USB-C port
{
  s = Sample();
  s.ok = s.power = s.charging = true; s.icStat = 4; s.port = 13; s.rp = 2; s.aicr = 1500; s.ichg = 1500; s.cv = 4350; s.mivr = 4500;
  s.vbat = 3800 + (round * 5 > 500 ? 500 : round * 5); s.ibat = 1000; s.vbus = 5000; s.ibus = 1200; s.vsys = s.vbat + 100; s.die = 35;
}

uint32_t T30Battery::estimate(const Sample &s)      // open-circuit voltage = terminal voltage less the charge current's drop in the cell
{
  uint32_t r = 0; socFromOcv(s.vbat, &r);
  const uint32_t drop = s.charging ? s.ibat * r / 1000 : 0, ocv = s.vbat > drop ? s.vbat - drop : 0;
  const uint32_t now = socFromOcv(ocv, &r) * 16;
  socSmooth = socSmooth ? (socSmooth * 3 + now) / 4 : now;
  if (s.done) socSmooth = 100 * 16;
  return (socSmooth + 8) / 16;
}

void T30Battery::line(const char *why, const Sample &s, uint32_t percent)
{
  static const char *const rp[4] = {"none", "default", "1.5A", "3.0A"};
  note("T30BATT| %s: battery %u mV, charge %u mA, about %u %%; input %s %u mV %u mA, port %s, USB-C %s; charger %s, AICR %u mA, ICHG %u mA, "
       "CV %u mV, MIVR %u mV, TOP1 %#x; system %u mV, die %d C", why, s.vbat, s.ibat, percent, s.power ? "on" : "off", s.vbus, s.ibus,
       kPort[s.port], rp[s.rp], kIcStat[s.icStat], s.aicr, s.ichg, s.cv, s.mivr, s.top1, s.vsys, s.die);
  lastLine = microseconds();
}

void T30Battery::manage(const Sample &s)      // level 2: the input current limit and the charge current, nothing else
{
  if (!s.power || s.fault) return;
  if (s.cv > 4400) { if (!cvWarned) note("BATMANAGE: charge voltage %u mV is above 4400 mV: nothing is written", s.cv); cvWarned = true; return; }
  uint32_t port = s.port == 13 ? 500 : s.port == 14 ? 1500 : s.port >= 8 ? 1650 : 500;
  const uint32_t rp = s.rp == 3 ? 3000 : s.rp == 2 ? 1500 : 0;
  uint32_t cap = number("t30-battery-max-ma", 2000); if (cap > 3000) cap = 3000; if (cap < 100) cap = 100;
  uint32_t aicr = port > rp ? port : rp; if (aicr > cap) aicr = cap;
  uint32_t ichgCap = number("t30-battery-ichg", 1500); if (ichgCap > 2000) ichgCap = 2000;
  uint32_t ichg = aicr >= 1500 ? 1500 : 500; if (ichg > ichgCap) ichg = ichgCap;
  if (aicrMa(aicrReg(aicr)) != s.aicr) {
    const uint8_t old = byte(CHG_AICR), v = uint8_t((old & 0x80) | aicrReg(aicr));
    const int rc = write(CHG_AICR, v);
    note("BATMANAGE: input limit %u -> %u mA (port %s %u mA, USB-C %u mA, cap %u mA): AICR %#x -> %#x, rc %d", s.aicr, aicrMa(v), kPort[s.port], port, rp,
         cap, old, v, rc);
  }
  if (ichgMa(ichgReg(ichg)) != s.ichg) {
    const uint8_t old = byte(CHG_ICHG), v = uint8_t((old & 0xc0) | ichgReg(ichg));
    const int rc = write(CHG_ICHG, v);
    note("BATMANAGE: charge current %u -> %u mA: ICHG %#x -> %#x, rc %d", s.ichg, ichgMa(v), old, v, rc);
  }
}

void T30Battery::publish(const Sample &s, uint32_t percent)
{
  if (!number("t30-battery-ps", 1)) return;
  const uint32_t design = t30battery::kOcv25[t30battery::kOcvRows - 1].dod / 10;      // 7722 mAh at 25 C
  if (!battery) {
    AppleSmartBattery *b = OSTypeAlloc(AppleSmartBattery);
    if (!b || !b->init() || !b->makePack() || !b->attach(this)) { OSSafeReleaseNULL(b); note("battery for macOS: NOT made"); return; }
    b->apply(s, percent, design);
    b->registerPack();
    b->updateStatus();
    b->registerService();
    battery = b;
    note("battery for macOS published (AppleSmartBattery, IOPMPowerSource, design %u mAh)", design);
    return;
  }
  battery->apply(s, percent, design);
  battery->updateStatus();
}

void T30Battery::secondary()      // the SC8989x on bus 6: only whether it is there and what its enable pin says
{
  const uint32_t g = gpio.read(0x300 + 48 / 8 * 0x10) >> (48 % 8 * 4) & 0xf, bit = 1u << (48 % 32), at = 48 / 32 * 0x10;
  note("SC8989x enable pin, GPIO 48: mode %u, %s, out %u, in %u", g, gpio.read(at) & bit ? "output" : "input", !!(gpio.read(0x100 + at) & bit),
       !!(gpio.read(0x200 + at) & bit));
  if (wrap.read(0xe00) >> 2 & 1) { note("i2c6's clock is gated: the SC8989x is not read"); return; }
  if (!setUp(i2c6, "i2c6")) return;
  Area *was = bus; bus = &i2c6;
  uint8_t id = 0, st = 0, fault = 0; const uint8_t r14 = 0x14, r0b = 0x0b, r0c = 0x0c;
  const int rc = transfer(kSc8989x, &r14, 1, &id, 1);
  if (!rc) { transfer(kSc8989x, &r0b, 1, &st, 1); transfer(kSc8989x, &r0c, 1, &fault, 1); }
  bus = was;
  note("SC8989x at i2c6 0x6a: %s; part register 0x14 %#x, status 0x0b %#x, fault 0x0c %#x", rc ? "no answer" : "answers", id, st, fault);
}

// The charge LED: Android's gpio-leds (dtbo fragment 36). MediaTek GPIO block at 0x10005000: direction 0x000, output 0x100, input
// 0x200 (32 pins per 0x10, set at +4, clear at +8), mode 0x300 (4 bits a pin, 8 pins per 0x10).
namespace { constexpr unsigned kLedRed = 45, kLedGreen = 44, kLedBlue = 42; constexpr uint32_t kLedBank = 0x10; }
void T30Battery::ledSetUp()
{
  if (!number("t30-battery-led", 1)) return;
  if (fake) { ledOk = true; note("charge LED: fake, colours logged only"); return; }
  const unsigned pins[3] = {kLedRed, kLedGreen, kLedBlue};
  bool gpioMode = true;
  for (unsigned pin : pins) {
    const uint32_t mode = gpio.read(0x300 + pin / 8 * 0x10) >> (pin % 8 * 4) & 0xf, bit = 1u << (pin % 32), at = pin / 32 * 0x10;
    note("charge LED pin GPIO %u: mode %u, %s, out %u", pin, mode, gpio.read(at) & bit ? "output" : "input", !!(gpio.read(0x100 + at) & bit));
    gpioMode = gpioMode && mode == 0;
  }
  if (!gpioMode) { note("charge LED: a pin is not in GPIO mode: left alone"); return; }
  const uint32_t all = 1u << (kLedRed % 32) | 1u << (kLedGreen % 32) | 1u << (kLedBlue % 32);
  gpio.write(0x100 + kLedBank + 8, all);      // output low first, then output direction
  gpio.write(kLedBank + 4, all);
  ledOk = true;
  note("charge LED: GPIO 45/44/42 outputs, off");
}

void T30Battery::led(const Sample &s)
{
  if (!ledOk) return;
  // Unplugging is seen at once on CC (the source's Rp goes away), while the charger's power-ready bit lags about a minute on the tablet
  // (the input voltage decays slowly). So the LED takes "no Rp on either CC line" as unplugged when the port controller answered. Every
  // USB-C source, and every legacy cable to USB-C, presents Rp; only the LED uses this, never the charger settings or macOS's battery.
  const bool attached = s.power && !(s.ccKnown && s.rp == 0);
  const uint8_t want = s.fault || !attached ? 0 : s.done ? 2 : s.charging ? 1 : 0;
  if (want == ledShown) return;
  if (!fake) {
    const uint32_t red = 1u << (kLedRed % 32), green = 1u << (kLedGreen % 32), blue = 1u << (kLedBlue % 32);
    const uint32_t on = want == 1 ? red : want == 2 ? green : 0;
    gpio.write(0x100 + kLedBank + 8, (red | green | blue) & ~on);
    if (on) gpio.write(0x100 + kLedBank + 4, on);
  }
  note("charge LED: %s (power-ready %u, CC %s rp %u, charger %s)", want == 1 ? "red (charging)" : want == 2 ? "green (done)" : "off", s.power,
       s.ccKnown ? "read" : "not answering", s.rp, kIcStat[s.icStat & 0xf]);
  ledShown = want;
}

void T30Battery::run()
{
  const uint32_t period = number("t30-battery-ms", 10000) < 1000 ? 1000 : number("t30-battery-ms", 10000);
  Sample s;
  if (fake) {
    note("fake readings (t30-battery-fake=1), no registers");
    for (unsigned round = 0;; round++) {
      fakeSample(s, round);
      const uint32_t p = estimate(s);
      if (!round) { line("start", s, p); note("BATTEST: PASSED (fake)"); ledSetUp(); }
      else if (microseconds() - lastLine > 60000000) line("minute", s, p);
      led(s);
      publish(s, p);
      IOSleep(period);
    }
  }
  const uint32_t sel = top.read(0xb0), pseudo = infra.read(0x90), gate = wrap.read(0xe00);
  note("clocks: i2c_sel %#x, infra i2c %s, imp_iic_wrap_c gates %#x (i2c5 %s, i2c6 %s)", sel, pseudo >> 11 & 1 ? "gated" : "on", gate,
       gate >> 1 & 1 ? "gated" : "on", gate >> 2 & 1 ? "gated" : "on");
  if (pseudo >> 11 & 1 || gate >> 1 & 1) { note("BATTEST: FAILED, i2c5's clock is gated: nothing is read"); return; }
  if (!setUp(i2c5, "i2c5")) return;
  bus = &i2c5;
  uint8_t id = 0; const int rc = read(DEV_INFO, &id);
  if (rc || (id & 0xf0) != 0x70) { note("BATTEST: FAILED, MT6375 at i2c5 0x34: rc %d, DEV_INFO %#x (vendor 0x70 expected)", rc, id); return; }
  uint8_t tv[2] = {}; read(TCPC_VID, tv, 2);
  note("MT6375 revision %u; port controller vendor %#x; TOP2 %#x, TMR %#x, EOC %#x, WDT %#x, STAT1 %#x, CHRDET %#x, ROLE %#x, POWER %#x, ADC_CFG1 %#x",
       id & 0xf, tv[1] << 8 | tv[0], byte(CHG_TOP2), byte(CHG_TMR), byte(CHG_EOC), byte(CHG_WDT), byte(CHG_STAT1), byte(CHRDET_STAT),
       byte(TCPC_ROLE), byte(TCPC_POWER), byte(ADC_CFG1));
  const uint8_t cfg1 = byte(ADC_CFG1);
  if (!(cfg1 & 0x80)) { const int w = write(ADC_CFG1, cfg1 | 0x80); note("ADC was off: switched on (as Linux's mt6375_adc_reset), rc %d", w); }
  secondary();
  bus = &i2c5;
  if (!measure(s)) { note("BATTEST: FAILED, readings incomplete (%u I2C errors)", i2cErrors); return; }
  uint32_t p = estimate(s);
  line("start", s, p);
  note("BATTEST: PASSED, MT6375 read, battery %u mV", s.vbat);
  if (level >= 2) { manage(s); measure(s); p = estimate(s); line("after manage", s, p); }
  ledSetUp();
  led(s);
  publish(s, p);
  last = s;
  for (unsigned failures = 0;;) {
    IOSleep(period);
    if (!measure(s)) {
      if (s.powerKnown) led(s);      // the power-ready bit was read: the LED need not wait for the rest
      if (++failures == 1 || failures % 60 == 0)
        note("readings failed %u times (%u I2C errors, last register %#x rc %d; port controller misses %u; power %s)", failures, i2cErrors,
             failReg, failRc, tcpcMisses, s.powerKnown ? (s.power ? "on" : "off") : "unknown");
      continue;
    }
    failures = 0;
    if (level >= 2) manage(s);
    p = estimate(s);
    const bool changed = s.power != last.power || s.icStat != last.icStat || s.port != last.port || s.rp != last.rp || s.aicr != last.aicr ||
                         s.ichg != last.ichg;
    led(s);
    if (changed) line("change", s, p);
    else if (microseconds() - lastLine > 60000000) line("minute", s, p);
    publish(s, p);
    last = s;
  }
}

bool T30Battery::start(IOService *provider)
{
  fake = number("t30-battery-fake", 0);
  level = uint8_t(number("t30-battery", 0));
  if ((!fake && !level) || !IOService::start(provider)) return false;
  if (!fake && (!top.open(0x10000000, 0x1000) || !infra.open(0x10001000, 0x1000) || !wrap.open(0x1101b000, 0x1000) || !gpio.open(0x10005000, 0x1000) ||
                !i2c5.open(0x11017000, 0x1000) || !i2c6.open(0x1101a000, 0x1000))) { note("no memory"); return false; }
  registerService();
  thread_t t;
  if (kernel_thread_start(thread, this, &t) != KERN_SUCCESS) return false;
  thread_deallocate(t);
  return true;
}
