// SPDX-License-Identifier: BSD-2-Clause-Patent AND GPL-2.0-only
// GPL-2.0-only: the I2C timing (acTiming, timing), a port of Linux's drivers/i2c/busses/i2c-mt65xx.c, Copyright (c) 2014 MediaTek Inc., Author: Xudong Chen. The rest: BSD-2-Clause-Patent.
// The tablet's battery and charger. The primary charger is the MT6375 (USB-C port controller, charger, ADC) at address 0x34 on I2C bus 5
// (device tree: i2c@11017000, mt6375@34, its chg node chg_name "primary_chg"); a second charger, an SC8989x at 0x6a on I2C bus 6, is
// switched by GPIO 48 and only read here. The battery gauge proper is in the MT6366 PMIC (mt6358-gauge, behind the PMIC wrapper): read
// with t30-battery-gauge (below) for the battery current both ways, a coulomb counter and the battery temperature; the charge itself is
// counted by that gauge and slowly pulled to what the voltage says on the cell's own 25 C curve from Android's device tree (T30BatteryCharge.h).
//   t30-battery=1   measure and report, change no charger setting: the chip ID, the charger's settings and state, the USB-C port's state,
//                   ADC one-shot conversions (battery voltage and charge current, input voltage and current, system voltage, die
//                   temperature); a T30BATT| line at start, on every change of state and every minute; the battery for macOS (below)
//   t30-battery=2   also manage the input current: when power is present, the input current limit (AICR) follows what the port offers
//                   (USB-C current advertisement Rp 1.5 A / 3 A, read from the port controller; the charger type the bootloader's BC1.2
//                   detection left: SDP 500 mA, CDP 1500 mA, dedicated 1650 mA = Android's lk_charger values), capped by
//                   t30-battery-max-ma (default 2000, never above 3000), and the charge current (ICHG) to 1500 mA when the input allows
//                   1500 mA or more, else 500 mA (t30-battery-ichg caps it, never above 2000). Watchdog and safety timer are never
//                   written; the charge voltage (CV) only with t30-battery-cv, termination only with t30-battery-te, charge enable only
//                   in Linux's raise-after-full step (t30-battery-cv); nothing is written while the charge voltage reads above 4400 mV
//                   or the charger reports a fault (except putting charge enable back on). BC1.2 detection is never started: it takes over D+/D-, which carry our USB log
//   t30-battery-ps=0     do not publish the battery for macOS (published by default, as upstream's AppleSmartBattery: an IOPMPowerSource with
//                        a pack and one bank, which macOS's powerd reads). Warning and critical levels are never set: a sleep that our
//                        port cannot do yet must not be started by an estimate
//   t30-battery-cv=N     (level 2, needs t30-battery-gauge=2) charge voltage N mV, never above 4400 (Android's battery_cv for this cell,
//                        dtbo fragment 40), only while the battery NTC reads inside Android's charging window: mtk_charger.c stops
//                        charging at >= max_charge_temp until < max_charge_temp_minus_x_degree, and below min_charge_temp until
//                        >= min_charge_temp_plus_x_degree; the tablet's DT: 50 / 47 C and 0 / 6 C, software JEITA off (Android logged
//                        "jeita:0"), so 4400 mV over the whole window. Outside it, or without a temperature, the voltage found at start
//                        is put back (4350 mV, the bootloader's, if that was already raised). Only VCHG bits 6:0 (F_CV); bit 7 (VREC) kept.
//                        Raising by less than 100 mV after the charge has ended (IC_STAT 7) as mt6375_chg_set_cv: charge enable (TOP1
//                        bit 0) off, CV, charge enable on (else the charger waits for the battery to fall below the old CV less VREC);
//                        charge enable is checked on every round after that and put back if it is still off
//   t30-battery-te=1     (level 2) termination as Android's (vboot DT mt6375 chg: te_en, ieoc 350 mA (dtbo fragment 34 too), vrec 100 mV;
//                        mtk_basic_charger.c only reports the charger's "done"): CHG_EOC TE on and IEOC 350 mA, VCHG bit 7 (VREC) to
//                        100 mV, so that the charge ends when the current at CV falls below 350 mA and starts again 100 mV below CV.
//                        Written only once the charge voltage is where t30-battery-cv wants it (with a temperature), else at once
//   t30-battery-ms=N     poll period (default 10000 ms)
//   t30-battery-khz=N    I2C bus 5 speed (default 400; the device tree says 1000, fast mode plus, which the timing code does not do)
//   t30-battery-led=0    leave the charge LED alone. By default (any level) the RGB LED of Android's gpio-leds (dtbo: red GPIO 45, green 44,
//                        blue 42, active high, off by default; Android's charging service drives it) shows red while charging, green
//                        when the charge has ended (IC_STAT 5..7, see measure()), off without input power or on a charger fault. Only through the GPIO block's
//                        set/clear registers (these three bits alone); if a pin is not in GPIO mode (mode 0) the LED is left alone
//   t30-battery-gauge=1  the fuel gauge, read only: the PMIC's ID, the gauge's registers as they stand and the AUXADC results the bootloader
//                        left, logged at start (GAUGE:) and with the minute lines (T30GAUGE|); nothing written
//   t30-battery-gauge=2  also latched reads and conversions, as Android's mt6358-gauge.c and mt635x-auxadc.c do every few seconds: writes go
//                        to two PMIC registers only, FGADC_CON1 (the read latch, bits 0 and 3) and AUXADC_RQST0 (one conversion request bit:
//                        0 battery voltage, 3 battery NTC, 11 VBIF28), and only after the read-only check passed (MT6366, latch idle);
//                        any other write is refused. Gives the battery current (+ charging, - discharging), its average, the coulomb
//                        counter, the battery voltage and the battery temperature; macOS's battery then gets Amperage and Temperature
//                        from here. The GPU driver's PMIC reads at its start go first (the wrapper has one software channel)
//   t30-battery-fake=1   (QEMU, no such hardware) no registers: made-up readings (charging from 40 %), to test the macOS side
//   t30-powerkey=N       the power button at the start: 0 (default) not read, 1 read and logged, 2 a short press asks for display sleep (= lock), a press in
//                        the dark wakes. sysctl kern.t30_powerkey changes it at any time (keyRun below, T30PowerKey.h). Needs the gauge's start check
// Register facts: the MT6375 drivers of a MT6789 Android kernel (OnePlusOSS android_kernel_oneplus_mt6789: mfd/mt6375.c for the
// addressing, power/supply/mt6375-charger.c for fields and ranges, iio/adc/mt6375-adc.c for the ADC) and the bootloader's
// (Gigaset-dev lk2 platform/mediatek/common/charger/mt6375_charger.c); TCPCI 2.0 for the port controller's CC_STATUS;
// clk-mt6789-i2c.c for the I2C clock gates (imp_iic_wrap_c at 0x1101b000: status 0xe00, i2c5 bit 1, i2c6 bit 2).
// Register addresses as Linux's regmap gives them: 0x1xx is the PMU part at I2C address 0x34 (register = low byte), 0x0xx the port
// controller at 0x4e. The bus code is T30Touch's (Linux's i2c-mt65xx timing, polled, FIFO, 8-bit data port writes).
// Gauge facts: the same Android kernel's power/supply/mt6358-gauge.c (registers, the read latch, the current/counter/average units),
// iio/adc/mt635x-auxadc.c and mt6366.dtsi (channels, request bits, ratios, averaging), mtk_battery.c (R_FG_VALUE and CAR_TUNE_VALUE are
// read x10) and soc/mediatek/mtk-pmic-wrap.c (mt6789_regs, ARB access); the tablet's dtbo fragment 11 (mtk_gauge: R_FG_VALUE 5,
// CAR_TUNE_VALUE 101, RBAT_PULL_UP_VOLT 2800) and its vboot DT (mt6358-gauge on the MT6366). The NTC: 10 kOhm (the table of Android's
// mtk_battery_table.h, the NCP15XH103 curve) under a 24 kOhm pull-up to VBIF28: three Android log points (468, 503, 531 mV of 2806-2808)
// give 45.7, 43.3, 41.3 C where Android logged 45, 42-43, 41 C.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/thread_call.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include "T30BatteryCharge.h"
#include "T30Rtc.h"
#include "T30Pmic.h"
#include "T30PowerKey.h"
#include "DockSupply.h"
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <kern/clock.h>
extern "C" void clock_set_calendar_microtime(clock_sec_t secs, clock_usec_t microsecs);      // osfmk/kern/clock.c; settimeofday uses it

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
  CHG_TMR = 0x127, CHG_EOC = 0x128, CHG_WDT = 0x12a, CHG_STAT = 0x134, BC12_FUNC = 0x150, BC12_STAT = 0x151, ADC_CFG1 = 0x1a4, ADC_CFG3 = 0x1a6,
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
uint8_t cvReg(uint32_t mv) { if (mv < 3900) mv = 3900; if (mv > 4400) mv = 4400; return static_cast<uint8_t>((mv - 3900) / 10); }      // never above 4400

struct Sample {
  bool ok = false, power = false, charging = false, done = false, fault = false, powerKnown = false, ccKnown = false;
  uint8_t icStat = 0, port = 0, rp = 0, top1 = 0;      // rp: 0 none or unknown, 1 default, 2 1.5 A, 3 3.0 A
  uint32_t vbat = 0, ibat = 0, vbus = 0, ibus = 0, vsys = 0, aicr = 0, ichg = 0, cv = 0, mivr = 0;
  int32_t die = 0;
};

// ---- MT6366 fuel gauge facts (mt6358-gauge.c, mt635x-auxadc.c; PMIC register addresses) ----
enum : uint16_t {
  PMIC_HWCID = 0x008, PMIC_SWCID = 0x00a, FG_CON0 = 0xd08, FG_CON1 = 0xd0a, FG_RST_CON0 = 0xd12, FG_CAR0 = 0xd14, FG_CAR1 = 0xd16,
  FG_IAVG0 = 0xd30, FG_IAVG1 = 0xd32, FG_NTER0 = 0xd3c, FG_NTER1 = 0xd3e, FG_CUR = 0xd8a, FG_CIC2 = 0xd90, FG_OFFSET = 0xd92,
  FG_SYSINFO = 0xd9a, BATON_MON0 = 0xe0a, AUX_BATADC = 0x1088, AUX_BATTEMP = 0x108e, AUX_VBIF = 0x109e, AUX_RQST0 = 0x1108,
  LDO_VBIF28 = 0x1d9e,
};
constexpr uint16_t kLatchRead = 1u << 0, kLatchClear = 1u << 3, kLatched = 1u << 15;      // FGADC_CON1: SW_READ_PRE, SW_CLEAR, LATCHDATA_ST
constexpr int64_t kRfg = 50, kCarTune = 1010;      // dtbo fragment 11: R_FG_VALUE 5, CAR_TUNE_VALUE 101, x10 as mtk_battery.c reads them
// The 10 kOhm NTC, ohms at -40..+90 C in 5 C steps (Android's mtk_battery_table.h); its pull-up is 24 kOhm to VBIF28 (see the top).
constexpr int32_t kNtcFirstC = -40, kNtcStepC = 5;
constexpr uint32_t kNtc[] = {195652, 148171, 113347, 87559, 68237, 53650, 42506, 33892, 27219, 22021, 17926, 14674, 12081, 10000,
                             8315, 6948, 5834, 4917, 4161, 3535, 3014, 2586, 2228, 1925, 1669, 1452, 1268};
constexpr unsigned kNtcRows = sizeof(kNtc) / sizeof(kNtc[0]);
bool ntcTenths(uint32_t ohms, int32_t *tenths)      // linear between table points in ohms, as mtk_battery.c's adc_battemp
{
  if (ohms > kNtc[0] || ohms < kNtc[kNtcRows - 1]) return false;
  unsigned i = 1;
  while (i < kNtcRows - 1 && kNtc[i] > ohms) i++;
  const uint32_t hi = kNtc[i - 1], lo = kNtc[i];
  *tenths = (kNtcFirstC + kNtcStepC * int32_t(i - 1)) * 10 + int32_t(uint64_t(hi - ohms) * kNtcStepC * 10 / (hi - lo));
  return true;
}
// Gauge units at the reference 10 mOhm sense resistor (DEFAULT_R_FG 100), then x100/R_FG and xCAR_TUNE/1000 as mt6358-gauge.c does:
// current 381.47 uA a step (FG_CURRENT_OUT, 16-bit signed), average 190.735 uA (FG_IAVG, 28-bit signed), counter 190.735 uAs (FG_CAR,
// 32-bit signed; Linux drops the low 11 bits). Linux's sign handling is off by one step; plain two's complement here.
int64_t gaugeScale(int64_t atTenMilliOhm) { return atTenMilliOhm * 100 / kRfg * kCarTune / 1000; }

struct GaugeSample {
  bool ok = false, avgValid = false, adcOk = false, tempOk = false;
  uint16_t cur = 0, iavgHi = 0, iavgLo = 0, rawVbat = 0, rawNtc = 0, rawVbif = 0;
  uint32_t car = 0;
  int32_t ua = 0, avgUa = 0, temp = 0;      // uA (+ into the battery), 0.1 C
  int64_t uah = 0;                          // the coulomb counter, uAh
  uint32_t vbat = 0, ntc = 0, vbif = 0, ohms = 0;      // mV, mV, mV, NTC ohms
};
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
  void apply(const Sample &s, const GaugeSample &g, uint32_t percent, uint32_t designMah)
  {
    setBatteryInstalled(true);
    setExternalConnected(s.power);
    setExternalChargeCapable(s.power && !s.fault);
    setIsCharging(s.charging);
    setAtWarnLevel(false); setAtCriticalLevel(false);      // never: see the top of the file
    setCurrentCapacity(percent); setMaxCapacity(100);
    setVoltage(s.vbat);
    // The gauge sees the battery current both ways (- discharging, as macOS wants it); without it only the charger's charge current.
    const int instant = g.ok ? g.ua / 1000 : s.charging ? static_cast<int>(s.ibat) : 0;
    const int amperage = g.ok && g.avgValid ? g.avgUa / 1000 : instant;
    const int temperature = g.tempOk ? g.temp * 10 : 2500;      // 0.01 C; 25.00 C when the NTC is not read
    setAmperage(amperage);
    setTimeRemaining(0xffff);
    numberProperty("InstantAmperage", instant);
    numberProperty("Temperature", temperature);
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
      put(data, "AppleRawMaxCapacity", designMah); put(data, "InstantAmperage", instant, 64); put(data, "AverageCurrent", amperage, 64);
      put(data, "Temperature", temperature, 64); put(data, "FullyCharged", s.done ? 1 : 0);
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
class T30Battery;
void offerClock(T30Battery *);
int clockSwitch(struct sysctl_oid *, void *, int, struct sysctl_req *);
int keySwitch(struct sysctl_oid *, void *, int, struct sysctl_req *);
int keyWaitSwitch(struct sysctl_oid *, void *, int, struct sysctl_req *);
int keyStateSwitch(struct sysctl_oid *, void *, int, struct sysctl_req *);
class T30Battery : public IOService {
  OSDeclareDefaultStructors(T30Battery)
public:
  bool start(IOService *provider) override;
  IOReturn callPlatformFunction(const OSSymbol *name, bool waitForFunction, void *p1, void *p2, void *p3, void *p4) override;      // T30Pmic.h
private:
  Area top, infra, wrap, gpio, i2c5, i2c6, pwrap;
  Area *bus = nullptr;
  uint8_t level = 0, gaugeLevel = 0;      // gaugeLevel: t30-battery-gauge, lowered to 1 (read only) when a check or a write fails
  bool gaugeOk = false, gpuStarted = false;      // gpuStarted: T30Gpu's reads at its start, which take no lock, are over
  GaugeSample gauge;
  unsigned pmicErrors = 0, pmicWrites = 0, gaugeFailures = 0;
  int64_t lastHour = 0;
  uint32_t cvTarget = 0, cvBack = 0;      // t30-battery-cv, and the voltage put back outside the window (set at the first reading)
  uint8_t cvHeat = 0;                     // 0 inside Android's window, 1 hot (>= 50 C until < 47 C), 2 cold (< 0 C until >= 6 C)
  const char *cvWhy = nullptr;            // the last reason logged for the voltage, so that a reason is logged once
  bool teWanted = false, teDone = false;  // t30-battery-te; termination written and read back
  unsigned teTries = 0;
  bool chgEnOff = false;                  // we turned charge enable off (raise after full) and have not seen it on again
  bool fake = false, cvWarned = false, ledOk = false;
  uint8_t ledShown = 0xff;      // 0 off, 1 red, 2 green
  AppleSmartBattery *battery = nullptr;
  t30battery::Charge charge;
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
  void termination(const Sample &s);
  void fakeSample(Sample &s, unsigned round);
  void publish(const Sample &s, uint32_t percent);
  uint32_t estimate(const Sample &s);
  void line(const char *why, const Sample &s, uint32_t percent);
  void secondary();
  void ledSetUp();
  void led(const Sample &s);
  int32_t pmicRead(uint16_t adr);
  bool pmicWrite(uint16_t adr, uint16_t v);
  bool pmicIdle();
  bool auxadc(unsigned channel, uint16_t out, unsigned bits, unsigned averages, uint16_t *raw);
  void gaugeStart();
  void gaugeFirst();
  void clock(bool first);      // the power chip's real-time clock
  int setClock(int64_t seconds);
  bool clockWrite(uint16_t adr, uint16_t v);
  bool pmicPut(uint16_t adr, uint16_t v);
  friend int clockSwitch(struct sysctl_oid *, void *, int, struct sysctl_req *);
  IOLock *pmicLock = nullptr;      // the wrapper's one channel: this driver's loop, the clock command and the radio's driver (T30Pmic.h)
  uint32_t clockLevel = 0;         // t30-rtc: 0 only read and log, 1 macOS's clock starts from the chip, 2 also the command kern.t30_rtc
  uint16_t fakeClock[8] = { 5, 30, 11, 23, 0, 12, 58, 0 };      // t30-battery-fake: 2026-12-23 11:30:05
  int64_t chipSeconds = 0; uint64_t chipAt = 0;
  int64_t startSeconds = 0; uint64_t startAt = 0;      // the first reading, for startClock
  void startClock();
  // the power button (T30PowerKey.h). keyLock guards all of these; it is never held together with pmicLock
  friend int keySwitch(struct sysctl_oid *, void *, int, struct sysctl_req *);
  friend int keyWaitSwitch(struct sysctl_oid *, void *, int, struct sysctl_req *);
  friend int keyStateSwitch(struct sysctl_oid *, void *, int, struct sysctl_req *);
  t30powerkey::Core key;
  t30powerkey::Desk desk;      // the switch and the request for the helper
  IOLock *keyLock = nullptr;
  thread_call_t keyWaker = nullptr;      // asks macOS to wake the display, on a thread of its own: if macOS hangs there, the button is still read
  void keyStart();
  void keyRun();
  // The keyboard case (DockSupply.h): readings and the BC1.2 bit for T30Usb, only while it asks. All of it on this driver's own thread, which alone uses the charger's bus
  struct DockBus {
    T30Battery &o;
    int read(uint16_t reg, uint8_t *to, unsigned bytes) { return o.read(reg, to, bytes); }
    int write(uint16_t reg, uint8_t v) { return o.write(reg, v); }
    void wait(unsigned us) { if (us < 1000) IODelay(us); else IOSleep(us / 1000 + 1); }
    uint64_t now() { return microseconds(); }
    bool fake() { return o.fake; }
    __attribute__((format(printf, 2, 3))) void note(const char *format, ...) { char line[120]; va_list list; va_start(list, format); vsnprintf(line, sizeof(line), format, list); va_end(list); ::note("%s", line); }
  } dockBus = {*this};
  t30usb::Charger<DockBus> dockCharger{dockBus};
  t30usb::Desk dockDesk;
  void dockRest(uint32_t ms, uint32_t percent, bool good);
  bool gaugeRead(GaugeSample &g);
  void gaugeLine(const char *why, const GaugeSample &g);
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

// Instead of IOSleep(ms) between two rounds. The second charger is not read here: its bus, i2c6, is T30Audio's since the start
void T30Battery::dockRest(uint32_t ms, uint32_t percent, bool good)
{
  for (const uint64_t until = microseconds() + ms * 1000ull; microseconds() < until; IOSleep(80)) dockCharger.serve(dockDesk, static_cast<uint8_t>(percent), good);      // with the 15 ms of a reading about every 100 ms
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
  // IC_STAT (mt6375-charger.c): 2 trickle, 3 pre-charge, 4 fast = charging; 5 end of charge, 6 background, 7 done = the charge has
  // ended at the charge voltage. The bootloader leaves termination off (CHG_EOC 0x20: TE 0, IEOC 150 mA), so the charger never gets to
  // 7: it stays at 5 or 6 and tops the battery up at CV (seen 2026-12-21: hours at 5 with 30 mA). Linux reports 5 and 6 as charging
  // and lets Android's charger service decide "full"; here 5 and 6 count as charged (LED green, FullyCharged, not charging).
  s.charging = s.power && s.icStat >= 2 && s.icStat <= 4;
  s.done = s.power && s.icStat >= 5 && s.icStat <= 7; s.fault = s.icStat == 8;
  s.ok = true;
  return true;
}

void T30Battery::fakeSample(Sample &s, unsigned round)      // QEMU: charging from about 40 % at 1 A on a 1.5 A USB-C port
{
  s = Sample();
  s.ok = s.power = s.charging = true; s.icStat = 4; s.port = 13; s.rp = 2; s.aicr = 1500; s.ichg = 1500; s.cv = 4350; s.mivr = 4500;
  s.vbat = 3800 + (round * 5 > 500 ? 500 : round * 5); s.ibat = 1000; s.vbus = 5000; s.ibus = 1200; s.vsys = s.vbat + 100; s.die = 35;
}

uint32_t T30Battery::estimate(const Sample &s)      // T30BatteryCharge.h. After gaugeRead() in the same round
{
  t30battery::Reading r;
  const bool live = gauge.ok && gaugeLevel >= 2;      // read only, the gauge's registers stand still at their last latched values: then the charger's readings count
  r.gauge = live; r.at = microseconds();
  // The gauge's own voltage reading belongs to its current; the charger's are for the time before the gauge runs, or without it. Its charge current is too low (about half, 1 Jan 2027).
  if (live) { r.mv = int32_t(gauge.adcOk ? gauge.vbat : s.vbat); r.ua = gauge.ua; r.uah = gauge.uah; }
  else { r.mv = int32_t(s.vbat); r.ua = s.charging ? int64_t(s.ibat) * 1000 : 0; }
  // Only a charge that ended at Android's own charge voltage for this battery (dtbo fragment 40: battery_cv 4400000 uV) is the
  // curve's 100 %; ended at the bootloader's 4350 mV the cell is at about 97 %, and the voltage estimate says so.
  r.full = s.done && s.cv >= 4400;
  charge.step(r);
  return charge.percent();
}

void T30Battery::line(const char *why, const Sample &s, uint32_t percent)
{
  static const char *const rp[4] = {"none", "default", "1.5A", "3.0A"};
  note("T30BATT| %s: battery %u mV, charge %u mA, about %u %%; input %s %u mV %u mA, port %s, USB-C %s; charger %s, AICR %u mA, ICHG %u mA, "
       "CV %u mV, MIVR %u mV, TOP1 %#x; system %u mV, die %d C", why, s.vbat, s.ibat, percent, s.power ? "on" : "off", s.vbus, s.ibus,
       kPort[s.port], rp[s.rp], kIcStat[s.icStat], s.aicr, s.ichg, s.cv, s.mivr, s.top1, s.vsys, s.die);
  lastLine = microseconds();
}

void T30Battery::manage(const Sample &s)      // level 2: input current limit, charge current; charge voltage and termination when asked
{
  if (chgEnOff) {      // charge enable back on after a raise after full, whatever else is going on
    const uint8_t top1 = byte(CHG_TOP1);
    if (top1 & 1) chgEnOff = false;
    else { const int rc = write(CHG_TOP1, uint8_t(top1 | 1)); note("BATMANAGE: charge enable was still off: TOP1 %#x -> %#x, rc %d", top1, top1 | 1, rc); }
  }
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
  if (!cvTarget || !cvBack || cvTarget <= cvBack) { termination(s); return; }
  // The charge voltage: cvTarget only inside Android's temperature window (see t30-battery-cv at the top), cvBack otherwise.
  const char *why;
  if (!gauge.ok || !gauge.tempOk) { why = "no battery temperature"; cvHeat = 0; }
  else {
    if (gauge.temp >= 500) cvHeat = 1; else if (cvHeat == 1 && gauge.temp < 470) cvHeat = 0;
    if (gauge.temp < 0) cvHeat = 2; else if (cvHeat == 2 && gauge.temp >= 60) cvHeat = 0;
    why = cvHeat == 1 ? "battery 50 C or more (back below 47 C)" : cvHeat == 2 ? "battery below 0 C (back at 6 C)" : "battery inside 0..50 C";
  }
  const uint32_t want = !gauge.tempOk || cvHeat ? cvBack : cvTarget;
  if (cvMv(cvReg(want)) == s.cv) {
    if (why != cvWhy) note("BATMANAGE: charge voltage stays %u mV (%s)", s.cv, why);
    cvWhy = why;
    if (gauge.tempOk) termination(s);      // settled with a temperature: termination may go on now
    return;
  }
  const uint8_t old = byte(CHG_VCHG), v = uint8_t((old & 0x80) | cvReg(want));
  int rc = -9;      // -9: the register changed under us, written next time
  const bool restart = cvMv(v) > s.cv && cvMv(v) < s.cv + 100 && s.icStat == 7 && (s.top1 & 1);      // mt6375_chg_set_cv's case
  uint8_t top1 = 0;
  if (cvMv(old) == s.cv) {
    if (restart && (top1 = byte(CHG_TOP1)) == s.top1) {
      const int off = write(CHG_TOP1, uint8_t(top1 & ~1));
      if (!off) chgEnOff = true;
      rc = write(CHG_VCHG, v);
      if (!off && !write(CHG_TOP1, uint8_t(top1 | 1)) && (byte(CHG_TOP1) & 1)) chgEnOff = false;      // else the next round puts it back
    } else if (!restart) rc = write(CHG_VCHG, v);
  }
  const int32_t at = gauge.temp < 0 ? -gauge.temp : gauge.temp;
  note("BATMANAGE: charge voltage %u -> %u mV (%s, %s%d.%d C): VCHG %#x -> %#x, rc %d%s", s.cv, cvMv(v), why, gauge.temp < 0 ? "-" : "", at / 10,
       at % 10, old, v, rc, restart ? (chgEnOff ? "; charge enable NOT back on yet" : "; charge restarted (charge enable off and on)") : "");
  cvWhy = why;
}

// Termination as Android's (see t30-battery-te at the top): CHG_EOC = TE on, IEOC 350 mA (bits 7:4 = 6), bits 3:2 as found, EOC_RST (bit 0)
// never set; VCHG bit 7 (VREC) 0 = 100 mV, its CV bits as found. Only when the readings agree with what was read a moment before.
void T30Battery::termination(const Sample &s)
{
  if (!teWanted) return;
  if (teDone) {      // still as written? (a charger reset would lose it)
    uint8_t e = 0;
    if (read(CHG_EOC, &e) || (e & 0xf2) == 0x62) return;
    note("BATMANAGE: termination lost (CHG_EOC %#x): written again", e);
    teDone = false;
  }
  const uint8_t eoc = byte(CHG_EOC), wantEoc = uint8_t((eoc & 0x0c) | 6u << 4 | 1u << 1), vchg = byte(CHG_VCHG);
  if (cvMv(vchg) != s.cv) return;      // a failed read or a change: next round
  int rcEoc = 0, rcVrec = 0;
  if (eoc != wantEoc) rcEoc = write(CHG_EOC, wantEoc);
  if (vchg & 0x80) rcVrec = write(CHG_VCHG, uint8_t(vchg & 0x7f));
  const uint8_t eocNow = byte(CHG_EOC), vchgNow = byte(CHG_VCHG);
  teDone = (eocNow & 0xf2) == 0x62 && !(vchgNow & 0x80);
  if (!teDone && ++teTries > 1 && teTries % 60) return;      // a failure: logged the first time and every 60th
  note("BATMANAGE: termination as Android: CHG_EOC %#x -> %#x (TE on, IEOC 350 mA), VCHG %#x -> %#x (VREC 100 mV), rc %d %d; %s (charger %s, CV %u mV)",
       eoc, eocNow, vchg, vchgNow, rcEoc, rcVrec, teDone ? "on" : "NOT confirmed, again next round", kIcStat[s.icStat & 0xf], s.cv);
}

void T30Battery::publish(const Sample &s, uint32_t percent)
{
  if (!number("t30-battery-ps", 1)) return;
  const uint32_t design = t30battery::kOcv25[t30battery::kOcvRows - 1].dod / 10;      // 7722 mAh at 25 C
  if (!battery) {
    AppleSmartBattery *b = OSTypeAlloc(AppleSmartBattery);
    if (!b || !b->init() || !b->makePack() || !b->attach(this)) { OSSafeReleaseNULL(b); note("battery for macOS: NOT made"); return; }
    b->apply(s, gauge, percent, design);
    b->registerPack();
    b->updateStatus();
    b->registerService();
    battery = b;
    note("battery for macOS published (AppleSmartBattery, IOPMPowerSource, design %u mAh)", design);
    return;
  }
  battery->apply(s, gauge, percent, design);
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
  note("charge LED: %s (power-ready %u, CC %s rp %u, charger %s)", want == 1 ? "red (charging)" : want == 2 ? "green (charge ended)" : "off", s.power,
       s.ccKnown ? "read" : "not answering", s.rp, kIcStat[s.icStat & 0xf]);
  ledShown = want;
}

// ---- the fuel gauge, through the PMIC wrapper. MT6789's is an ARB wrapper with one software channel (mtk-pmic-wrap.c, mt6789_regs):
// 0x880 command (the address; bit 29 = write), 0x884 write data, 0x894 read data, 0x8a4 valid-clear, 0x8a8 state (FSM in bits 3:1:
// 0 idle, 6 read data waiting for valid-clear; bit 15 once the bootloader has set the wrapper up). T30Gpu reads the same way. ----
bool T30Battery::pmicIdle()
{
  for (int t = 0; (pwrap.read(0x8a8) >> 1 & 7) != 0; t++) {
    if (t > 1000) { if ((pwrap.read(0x8a8) >> 1 & 7) == 6) pwrap.write(0x8a4, 1); pmicErrors++; return false; }
    IODelay(10);
  }
  return true;
}

int32_t T30Battery::pmicRead(uint16_t adr)      // pwrap_read16; -1 on time out
{
  if (!pmicIdle()) return -1;
  pwrap.write(0x880, adr);
  for (int t = 0; (pwrap.read(0x8a8) >> 1 & 7) != 6; t++) { if (t > 1000) { pmicErrors++; return -1; } IODelay(10); }
  const int32_t v = int32_t(pwrap.read(0x894) & 0xffff);
  pwrap.write(0x8a4, 1);
  return v;
}

// pwrap_write16, for two registers and these values only: the gauge's read latch (FGADC_CON1 = SW_READ_PRE or SW_CLEAR or neither, with
// the status bit as read back, as mt6358-gauge.c writes it) and one AUXADC conversion request. Anything else is refused and ends the writes.
bool T30Battery::pmicWrite(uint16_t adr, uint16_t v)
{
  const uint16_t c = uint16_t(v & ~kLatched);
  const bool allowed = gaugeLevel >= 2 && ((adr == FG_CON1 && (c == 0 || c == kLatchRead || c == kLatchClear)) ||
                                           (adr == AUX_RQST0 && (v == 1u << 0 || v == 1u << 3 || v == 1u << 11)));
  if (!allowed) { note("GAUGE: write %#x to PMIC %#x refused: read only from now", v, adr); gaugeLevel = 1; return false; }
  return pmicPut(adr, v);
}

// The clock: its seven time registers (at most 7 bits each) and the word that makes the chip take them over, nothing else.
bool T30Battery::clockWrite(uint16_t adr, uint16_t v)
{
  const bool time = adr >= kT30RtcSecond && adr <= kT30RtcSecond + 12 && !(adr & 1) && v < 0x80;
  if (clockLevel < 2 || !(time || (adr == kT30RtcTake && v == 1))) { note("CLOCK: write %#x to %#x refused", v, adr); return false; }
  if (fake) { if (time) fakeClock[(adr - kT30RtcSecond) / 2] = v; return true; }
  return pmicPut(adr, v);
}

bool T30Battery::pmicPut(uint16_t adr, uint16_t v)
{
  if (!pmicIdle()) return false;
  pwrap.write(0x884, v);
  pwrap.write(0x880, 1u << 29 | adr);
  pmicWrites++;
  return pmicIdle();
}

// For T30Conn and T30Audio. gaugeOk: the wrapper is set up and the chip is an MT6366. gaugeLevel does not matter: other registers, other lists, and switching a supply OFF must always work.
IOReturn T30Battery::callPlatformFunction(const OSSymbol *name, bool waitForFunction, void *p1, void *p2, void *p3, void *p4)
{
  const bool asks = name && name->isEqualTo(kT30PmicRead), puts = name && name->isEqualTo(kT30PmicWrite);
  // For T30Audio: one register of the codec, with its own list. No line in the log for each: a start of the speakers is over 200 of them. The waits between them
  // are the caller's and lie outside the lock, so the gauge and the radio are held up by one register at a time.
  const bool hears = name && name->isEqualTo(kT30PmicSoundRead), tunes = name && name->isEqualTo(kT30PmicSoundUpdate);
  if (hears || tunes) {
    const uintptr_t at = reinterpret_cast<uintptr_t>(p1), mask = tunes ? reinterpret_cast<uintptr_t>(p2) : 0, value = tunes ? reinterpret_cast<uintptr_t>(p3) : 0;
    if (at > 0xffff || mask > 0xffff || value > 0xffff || (hears ? !p2 || !t30pmic::soundMayRead(uint32_t(at)) : !t30pmic::soundMayUpdate(uint32_t(at), uint32_t(mask), uint32_t(value)))) {
      static uint32_t refused = 0;
      if (__atomic_fetch_add(&refused, 1, __ATOMIC_RELAXED) < 8) note("PMIC: for the speakers: %s %#lx (mask %#lx, value %#lx) REFUSED", hears ? "read of" : "change of", at, mask, value);
      return kIOReturnNotPermitted;
    }
    if (!pmicLock) return kIOReturnNotReady;
    IOReturn done = kIOReturnNotReady;
    IOLockLock(pmicLock);
    if (gaugeOk && gpuStarted) {
      const int32_t is = tunes && t30pmic::soundWritesPlain(uint32_t(at), uint32_t(mask)) ? 0 : pmicRead(uint16_t(at));
      if (hears) *static_cast<int32_t *>(p2) = is;
      if (is < 0) done = kIOReturnTimeout;      // nothing is written: -1 would switch on every bit outside the mask
      else if (hears) done = kIOReturnSuccess;
      else done = pmicPut(uint16_t(at), uint16_t((uint32_t(is) & ~uint32_t(mask)) | uint32_t(value))) ? kIOReturnSuccess : kIOReturnTimeout;
    }
    IOLockUnlock(pmicLock);
    return done;
  }
  if (name && name->isEqualTo(kT30DockDesk) && p1) { *static_cast<t30usb::Desk **>(p1) = &dockDesk; return kIOReturnSuccess; }
  if (!asks && !puts) return IOService::callPlatformFunction(name, waitForFunction, p1, p2, p3, p4);
  const uintptr_t a = reinterpret_cast<uintptr_t>(p1), v = reinterpret_cast<uintptr_t>(p2);
  if (a > 0xffff || !t30pmic::radioMayRead(uint32_t(a)) || (asks && !p2) || (puts && v > 0xffff)) { note("PMIC: for the radio: %s %#lx REFUSED", puts ? "write to" : "read of", a); return kIOReturnNotPermitted; }
  if (!pmicLock) return kIOReturnNotReady;
  IOReturn r = kIOReturnNotReady;
  IOLockLock(pmicLock);
  if (gaugeOk && gpuStarted) {
    if (asks) {
      const int32_t is = pmicRead(uint16_t(a));
      *static_cast<int32_t *>(p2) = is;
      r = is < 0 ? kIOReturnTimeout : kIOReturnSuccess;
    } else if (!t30pmic::radioMayWrite(uint32_t(a), uint32_t(v), a == 0x1e28 ? pmicRead(uint16_t(a)) : 0)) r = kIOReturnNotPermitted;
    else r = pmicPut(uint16_t(a), uint16_t(v)) ? kIOReturnSuccess : kIOReturnTimeout;
  }
  IOLockUnlock(pmicLock);
  if (puts) note("PMIC: for the radio: %#lx to %#lx: %s", v, a, r == kIOReturnSuccess ? "written" : r == kIOReturnNotPermitted ? "REFUSED" : r == kIOReturnNotReady ? "not ready" : "FAILED");
  return r;
}

bool T30Battery::auxadc(unsigned channel, uint16_t out, unsigned bits, unsigned averages, uint16_t *raw)      // get_auxadc_out (mt635x-auxadc.c)
{
  if (!pmicWrite(AUX_RQST0, uint16_t(1u << channel))) return false;
  IODelay(averages * 10);
  for (unsigned t = 0; t <= 320; t++) {      // every 100 us, 32 ms at most
    const int32_t v = pmicRead(out);
    if (v < 0) return false;
    if (v & 0x8000) { *raw = uint16_t(v & ((1 << bits) - 1)); return true; }
    IODelay(100);
  }
  return false;
}

bool T30Battery::gaugeRead(GaugeSample &g)
{
  g = GaugeSample();
  if (!gaugeOk) return false;
  int32_t cur = -1, car0 = -1, car1 = -1, iavg0 = -1, iavg1 = -1;
  bool latched = false;
  if (gaugeLevel >= 2 && pmicWrite(FG_CON1, kLatchRead)) {      // pre_gauge_update
    int32_t c = -1;
    for (int t = 0; t < 1000; t++) { c = pmicRead(FG_CON1); if (c < 0 || c & kLatched) break; IODelay(5); }
    latched = c >= 0 && (c & kLatched);
  }
  if (gaugeLevel < 2 || latched) {
    cur = pmicRead(FG_CUR); car0 = pmicRead(FG_CAR0); car1 = pmicRead(FG_CAR1); iavg0 = pmicRead(FG_IAVG0); iavg1 = pmicRead(FG_IAVG1);
  }
  if (gaugeLevel >= 2) {      // post_gauge_update, also after a latch that did not come
    int32_t c = pmicRead(FG_CON1);
    if (c >= 0 && pmicWrite(FG_CON1, uint16_t((c & ~(kLatchRead | kLatchClear)) | kLatchClear))) {
      for (int t = 0; t < 1000; t++) { c = pmicRead(FG_CON1); if (c < 0 || !(c & kLatched)) break; IODelay(5); }
      c = pmicRead(FG_CON1);
      if (c >= 0) pmicWrite(FG_CON1, uint16_t(c & ~kLatchClear));
    }
  }
  if (cur < 0 || car0 < 0 || car1 < 0 || iavg0 < 0 || iavg1 < 0) return false;
  g.cur = uint16_t(cur); g.car = uint32_t(car1) << 16 | uint32_t(car0); g.iavgHi = uint16_t(iavg1); g.iavgLo = uint16_t(iavg0);
  g.ua = int32_t(gaugeScale(int64_t(int16_t(g.cur)) * 381470) / 1000);                // nA -> uA
  g.uah = gaugeScale(int64_t(int32_t(g.car)) * 190735 / 3600) / 1000;                  // nAs -> nAh -> uAh
  int32_t iavg = int32_t((uint32_t(g.iavgHi) & 0xfff) << 16 | g.iavgLo);
  if (iavg & (1 << 27)) iavg -= 1 << 28;
  g.avgValid = g.iavgHi & 0x8000;
  g.avgUa = int32_t(gaugeScale(int64_t(iavg) * 190735) / 1000);
  if (gaugeLevel >= 2) {      // battery voltage (15 bits, x3), the NTC and VBIF28 (12 bits, x2), of 1800 mV; averaging as mt6366.dtsi
    uint16_t a = 0, n = 0, b = 0;
    if (auxadc(0, AUX_BATADC, 15, 128, &a) && auxadc(3, AUX_BATTEMP, 12, 8, &n) && auxadc(11, AUX_VBIF, 12, 8, &b)) {
      g.adcOk = true; g.rawVbat = a; g.rawNtc = n; g.rawVbif = b;
      g.vbat = a * 3u * 1800 / 32768; g.ntc = n * 2u * 1800 / 4096; g.vbif = b * 2u * 1800 / 4096;
      if (g.vbif >= 2600 && g.vbif <= 3000 && n > 0 && n + 20u < b) {      // VBIF28 on, NTC neither shorted nor open
        g.ohms = uint32_t(24000ull * n / (b - n));
        g.tempOk = ntcTenths(g.ohms, &g.temp);
      }
    }
  }
  g.ok = true;
  return true;
}

namespace {
const char *milli(char *b, size_t n, int64_t micro)      // micro units as "+1234.5" (milli units, one decimal)
{
  const int64_t tenths = (micro < 0 ? micro - 50 : micro + 50) / 100, a = tenths < 0 ? -tenths : tenths;
  snprintf(b, n, "%c%lld.%lld", tenths < 0 ? '-' : '+', static_cast<long long>(a / 10), static_cast<long long>(a % 10));
  return b;
}
}

void T30Battery::gaugeLine(const char *why, const GaugeSample &g)
{
  char i[16], a[16], q[20], t[12];
  const int32_t at = g.temp < 0 ? -g.temp : g.temp; const uint32_t v = uint32_t(charge.byVoltage * 1000 / t30battery::kFullUah);
  if (g.tempOk) snprintf(t, sizeof(t), "%s%d.%d", g.temp < 0 ? "-" : "", at / 10, at % 10); else snprintf(t, sizeof(t), "?");
  note("T30GAUGE| %s: current %s mA, average %s mA%s, counter %s mAh; charge %u.%u %%, by voltage %u.%u %%; battery %u mV, NTC %u of %u mV = %s C; raw CUR %#x CAR %#x IAVG %#x:%04x "
       "ADC %#x %#x %#x", why, milli(i, sizeof(i), g.ua), milli(a, sizeof(a), g.avgUa), g.avgValid ? "" : " (not valid)", milli(q, sizeof(q), g.uah),
       charge.tenths() / 10, charge.tenths() % 10, v / 10, v % 10, g.vbat, g.ntc, g.vbif, t, g.cur, g.car, g.iavgHi, g.iavgLo, g.rawVbat, g.rawNtc, g.rawVbif);
}

// kern.t30_rtc (root only, with t30-rtc=2): the power chip's time in seconds since 1970, UTC; writing it sets the chip, not macOS's clock.
int T30Battery::setClock(int64_t seconds)
{
  IOLockLock(pmicLock);
  T30RtcTime t = {};
  const int rc = t30RtcSet([this](uint16_t adr) { return fake ? int32_t(adr == kT30RtcControl ? 0 : fakeClock[(adr - kT30RtcSecond) / 2 & 7]) : pmicRead(adr); },
                           [this](uint16_t adr, uint16_t v) { return clockWrite(adr, v); }, [](uint32_t us) { IOSleep(us / 1000 ? us / 1000 : 1); }, seconds, t);
  if (!rc) { chipSeconds = t.unixSeconds; chipAt = microseconds(); }
  IOLockUnlock(pmicLock);
  static const char *const why[] = { "SET", "NOT set, the wrapper failed", "NOT set, no time from 2026 to 2095", "NOT set, the chip stayed busy", "the chip kept another time" };
  note("CLOCK: %lld s: %s; it now says %04u-%02u-%02u %02u:%02u:%02u", seconds, why[rc], t.year, t.month, t.day, t.hour, t.minute, t.second);
  return rc;
}

T30Battery *clockOwner;
int clockSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  T30Battery *b = clockOwner;
  int64_t v = b->chipAt ? b->chipSeconds + int64_t((microseconds() - b->chipAt) / 1000000) : 0;
  const int error = sysctl_handle_quad(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  if (b->clockLevel < 2) return EPERM;
  static constexpr int answer[] = { 0, EIO, EINVAL, EBUSY, EIO };
  return answer[b->setClock(v)];
}
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_rtc, CTLTYPE_QUAD | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, clockSwitch, "Q", "the power chip's clock, seconds since 1970 UTC");
void offerClock(T30Battery *b) { if (clockOwner || !number("t30-rtc", 0)) return; clockOwner = b; sysctl_register_oid(&sysctl__kern_t30_rtc); }

void T30Battery::gaugeStart()
{
  if (!gaugeLevel) return;
  if (OSDictionary *m = IOService::serviceMatching("T30Gpu")) {      // T30Gpu reads the PMIC at its start, on the same software channel
    IOService *gpu = IOService::waitForMatchingService(m, 60000000000ull);
    gpuStarted = gpu != nullptr;
    note("GAUGE: %s", gpu ? "T30Gpu has started (its PMIC reads are done)" : "no T30Gpu after 60 s: going on");
    OSSafeReleaseNULL(gpu);
    m->release();
  }
  IOLockLock(pmicLock);
  gaugeFirst();
  IOLockUnlock(pmicLock);
  keyStart();
}

void T30Battery::gaugeFirst()      // with pmicLock held
{
  const uint32_t st = pwrap.read(0x8a8);
  if (!(st & 0x8000)) { note("GAUGE: PMIC wrapper not set up by the bootloader (0x8A8 %#x): no gauge", st); gaugeLevel = 0; return; }
  const int32_t sw = pmicRead(PMIC_SWCID), hw = pmicRead(PMIC_HWCID), con0 = pmicRead(FG_CON0), con1 = pmicRead(FG_CON1), rst = pmicRead(FG_RST_CON0),
                car0 = pmicRead(FG_CAR0), car1 = pmicRead(FG_CAR1), cur = pmicRead(FG_CUR), cic2 = pmicRead(FG_CIC2), iavg0 = pmicRead(FG_IAVG0),
                iavg1 = pmicRead(FG_IAVG1), nter0 = pmicRead(FG_NTER0), nter1 = pmicRead(FG_NTER1), offset = pmicRead(FG_OFFSET),
                info = pmicRead(FG_SYSINFO), baton = pmicRead(BATON_MON0), ldo = pmicRead(LDO_VBIF28), a0 = pmicRead(AUX_BATADC),
                a3 = pmicRead(AUX_BATTEMP), a11 = pmicRead(AUX_VBIF), rq = pmicRead(AUX_RQST0);
  note("GAUGE: PMIC SWCID %#x HWCID %#x; FGADC CON0 %#x CON1 %#x RST_CON0 %#x; CAR %#x:%04x CUR %#x CIC2 %#x IAVG %#x:%04x NTER %#x:%04x", sw, hw,
       con0, con1, rst, car1, car0, cur, cic2, iavg1, iavg0, nter1, nter0);
  note("GAUGE: OFFSET %#x SYSTEM_INFO %#x BATON_MON0 %#x LDO_VBIF28 %#x; AUXADC as left: BATADC %#x BAT_TEMP %#x VBIF %#x (bit 15 = done), "
       "RQST0 %#x; wrapper errors %u", offset, info, baton, ldo, a0, a3, a11, rq, pmicErrors);
  if (a0 >= 0 && a3 >= 0 && a11 >= 0)
    note("GAUGE: as left: battery %u mV, NTC %u of %u mV", (a0 & 0x7fff) * 3u * 1800 / 32768, (a3 & 0xfff) * 2u * 1800 / 4096, (a11 & 0xfff) * 2u * 1800 / 4096);
  if (sw < 0 || (sw >> 8 & 0xff) != 0x66) { note("GAUGETEST: FAILED, not an MT6366 (SWCID %#x): no gauge", sw); gaugeLevel = 0; return; }
  if (const int32_t on = pmicRead(0x14a0), now = pmicRead(0x149e), chosen = pmicRead(0x14aa); on >= 0 && now >= 0 && chosen >= 0) {      // VCORE (mt6358-regulator): only read; T30Mdp asks for it
    const uint32_t mv = 500 + uint32_t(now & 0x7f) * 625 / 100;
    note("CORE: %s, %u mV (state %#x, chosen %#x)", on & 1 ? "on" : "off?", mv, now, chosen);
    if (on & 1) setProperty("core-millivolts", mv, 32);
  }
  gaugeOk = true;
  clock(true);
  offerClock(this);
  if (gaugeLevel >= 2) {
    const char *why = con1 < 0 ? "FGADC_CON1 not read" : (con1 & ~(kLatched | kLatchRead | kLatchClear)) ? "FGADC_CON1 has other bits set" : nullptr;
    if (why) { note("GAUGE: no writes (%s): read only", why); gaugeLevel = 1; }
  }
  note("GAUGE: %s", gaugeLevel >= 2 ? "latched reads and conversions (t30-battery-gauge=2)" : "read only (t30-battery-gauge=1)");
  GaugeSample g;
  if (!gaugeRead(g)) { note("GAUGETEST: FAILED, gauge not read (%u wrapper errors, %u writes)", pmicErrors, pmicWrites); return; }
  gauge = g;
  gaugeLine("start", g);
  char i[16];
  note("GAUGETEST: PASSED, current %s mA, battery %u mV, temperature %s (%u PMIC writes, %u wrapper errors)", milli(i, sizeof(i), g.ua), g.vbat,
       g.tempOk ? "read" : "not read", pmicWrites, pmicErrors);
}

// The time of the MT6366's clock as properties rtc-time and rtc-seconds (ioreg -c T30Battery), logged at the start and once an hour. With
// t30-rtc=1 or 2 macOS's clock starts from it (startClock). A chip
// that lost its power says 2010: then macOS stays as it is.
void T30Battery::clock(bool first)
{
  T30RtcTime t = {};
  const int rc = t30RtcRead([this](uint16_t adr) { return fake ? int32_t(fakeClock[(adr - kT30RtcSecond) / 2 & 7]) : pmicRead(adr); }, t);
  if (rc) { if (first) note("CLOCK: not read (%s); raw %#x %#x %#x %#x %#x %#x %#x", rc == 1 ? "wrapper" : "no date", t.raw[0], t.raw[1], t.raw[2], t.raw[3], t.raw[4], t.raw[5], t.raw[6]); return; }
  char s[40]; snprintf(s, sizeof(s), "%04u-%02u-%02u %02u:%02u:%02u", t.year, t.month, t.day, t.hour, t.minute, t.second);
  setProperty("rtc-time", s); setProperty("rtc-seconds", uint64_t(t.unixSeconds), 64);
  chipSeconds = t.unixSeconds; chipAt = microseconds();
  if (first && clockLevel) {
    startSeconds = chipSeconds; startAt = chipAt;
    thread_t c;
    retain();
    if (kernel_thread_start([](void *me, wait_result_t) { static_cast<T30Battery *>(me)->startClock(); static_cast<T30Battery *>(me)->release(); thread_terminate(current_thread()); }, this, &c) == KERN_SUCCESS) thread_deallocate(c);
    else { release(); note("CLOCK: no thread, macOS's clock left alone"); }
  }
  if (!first && t.unixSeconds / 3600 == lastHour) return;
  lastHour = t.unixSeconds / 3600;
  note("CLOCK: the power chip says %s (%lld s since 1970), %llu s after macOS's start; raw %#x %#x %#x %#x %#x %#x %#x", s, t.unixSeconds, microseconds() / 1000000,
       t.raw[0], t.raw[1], t.raw[2], t.raw[3], t.raw[4], t.raw[5], t.raw[6]);
}

// Sets macOS's calendar from what clock() read. The kernel sets it once itself, to 1970 (bsd_init -> IOKitInitializeTime ->
// clock_initialize_calendar: this platform has no clock), and that undoes whatever was set before. The resource IOBSD is published by the same
// thread after that (bsd_autoconf) and before the disk is mounted and launchd starts: so wait for it. Its own thread: charging must not wait.
void T30Battery::startClock()
{
  OSDictionary *match = IOService::resourceMatching("IOBSD");
  IOService *bsd = match ? IOService::waitForMatchingService(match, 120000000000ull) : nullptr;
  OSSafeReleaseNULL(match);
  if (!bsd) { note("CLOCK: IOBSD never came, macOS's clock left alone"); return; }
  bsd->release();
  clock_sec_t now; clock_usec_t us;
  clock_get_calendar_microtime(&now, &us);
  const bool chip = startSeconds >= kT30RtcFrom && startSeconds < kT30RtcTo, macOS = int64_t(now) >= kT30RtcFrom;
  if (chip && !macOS) {
    const uint64_t t = microseconds() - startAt + 500000;      // the chip gives whole seconds: half a second is the middle
    clock_set_calendar_microtime(clock_sec_t(startSeconds + int64_t(t / 1000000)), clock_usec_t(t % 1000000));
  }
  clock_get_calendar_microtime(&now, &us);
  const uint64_t up = microseconds();
  note("CLOCK: %s; macOS now has %lld s, %llu.%03llu s after its start (chip read at %llu.%03llu s)", chip ? macOS ? "macOS already has a time, left alone" : "macOS's clock set from the power chip" : "the power chip's clock was never set (sysctl -w kern.t30_rtc=SECONDS sets it): macOS's clock left alone",
       int64_t(now), up / 1000000, up / 1000 % 1000, startAt / 1000000, startAt / 1000 % 1000);
}

// ---- the power button ----
// Only READ in the power chip: 0x28 (its debounced level), and once at the start the button's other registers for the log. 0x14c (the forced restart after a long hold) is
// never written; no write goes to the chip from here at all. (As with every read, the wrapper in front of the chip gets a command and a clear.)
// This asks for DISPLAY sleep only, never for system sleep. The kernel has no call for display sleep, so a helper does it (userland/t30powerkey): it sits in
// kern.t30_powerkey_wait and runs `pmset displaysleepnow`. Without the helper a short press does nothing. Waking needs no helper.
T30Battery *keyOwner;
int keySwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  T30Battery *b = keyOwner;
  int v = int(__atomic_load_n(&b->desk.mode, __ATOMIC_RELAXED));
  const int error = sysctl_handle_int(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  if (v < 0 || v > 3) return EINVAL;
  IOLockLock(b->keyLock);
  const bool done = b->desk.set(v);
  IOLockWakeup(b->keyLock, &b->desk.mode, false);
  IOLockUnlock(b->keyLock);
  note("POWERKEY: kern.t30_powerkey=%d%s", v, done ? "" : ": refused, it is off");
  return done ? 0 : EAGAIN;
}

// Waits up to 60 s for something to do: 1 display sleep, 2 wake the display, 0 nothing came. For the helper alone, because an answer goes to one caller and coming back means
// "my command has ended": root only, a second caller gets EBUSY, and CTLFLAG_MASKED keeps it out of `sysctl -a`, which would sit here.
int keyWaitSwitch(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
  T30Battery *b = keyOwner;
  if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
  int what = 0, error = 0;
  if (!req->oldptr) return SYSCTL_OUT(req, nullptr, sizeof(what));      // sysctl(8) asks for the size first
  if (req->oldlen < sizeof(what)) return ENOMEM;
  uint64_t until;
  clock_interval_to_deadline(60, kSecondScale, &until);
  IOLockLock(b->keyLock);
  if (!b->desk.enter(microseconds() / 1000)) { IOLockUnlock(b->keyLock); return EBUSY; }
  while (!(what = b->desk.take(microseconds() / 1000))) {
    const int r = IOLockSleepDeadline(b->keyLock, &b->desk.ask, until, THREAD_ABORTSAFE);
    if (r == THREAD_TIMED_OUT) break;
    if (r != THREAD_AWAKENED) { error = EINTR; break; }
  }
  b->desk.leave();
  IOLockUnlock(b->keyLock);
  return error ? error : SYSCTL_OUT(req, &what, sizeof(what));
}

int keyStateSwitch(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
  T30Battery *b = keyOwner;
  char s[384];
  IOLockLock(b->keyLock);
  const t30powerkey::Desk &d = b->desk;
  const t30powerkey::Core &k = b->key;      // counts read while the thread may change them: each is one word
  snprintf(s, sizeof(s), "v1 mode=%u button=%s presses=%u sleep=%u wake=%u wake-again=%u long=%u ignored=%u relit=%u gaps=%u held-ms=%u helper=%u sleeping=%u taken=%u stale=%u cancelled=%u outages=%u errors=%u case=%u", d.mode,
           !d.mode ? "off" : k.broken() ? "not-readable" : !k.ready() ? "not-ready" : k.down() ? "down" : "up", k.presses, k.sleeps, k.wakes, k.wakesAgain, k.longs, k.ignored, k.relit, k.gaps, k.heldMs,
           unsigned(d.waiting), unsigned(d.sleeping(microseconds() / 1000)), d.taken, d.stale, d.cancelled, k.outages, b->pmicErrors, d.lent);
  IOLockUnlock(b->keyLock);
  return SYSCTL_OUT(req, s, strlen(s) + 1);
}
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_powerkey, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, keySwitch, "I", "power button: 0 not read, 1 only logged, 2 display sleep and wake; 3 makes up one short press");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_powerkey_wait, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_MASKED, nullptr, 0, keyWaitSwitch, "I", "power button, for the helper: waits up to 60 s; 1 display sleep, 2 wake, 0 nothing");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_powerkey_state, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, keyStateSwitch, "A", "power button: state and counts since the start");

void T30Battery::keyStart()      // after the gauge's check, or with the made-up battery
{
  if (keyOwner) return;
  if (!fake && !(gaugeOk && gpuStarted)) { note("POWERKEY: not offered, the power chip was not checked"); return; }
  if (!(keyLock = IOLockAlloc())) return;
  keyWaker = thread_call_allocate_with_options([](thread_call_param_t me, thread_call_param_t) {
    if (IOPMrootDomain *root = IOService::getPMRootDomain()) root->requestUserActive(static_cast<T30Battery *>(me), "power button");      // powerd declares the user active and the display comes on
  }, this, THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
  if (!keyWaker) return;
  desk.mode = number("t30-powerkey", 0) > 2 ? 0 : number("t30-powerkey", 0);
  keyOwner = this;
  thread_t t;
  retain();
  if (kernel_thread_start([](void *me, wait_result_t) { static_cast<T30Battery *>(me)->keyRun(); }, this, &t) != KERN_SUCCESS) { release(); note("POWERKEY: no thread"); return; }
  thread_deallocate(t);
  sysctl_register_oid(&sysctl__kern_t30_powerkey); sysctl_register_oid(&sysctl__kern_t30_powerkey_wait); sysctl_register_oid(&sysctl__kern_t30_powerkey_state);
}

void T30Battery::keyRun()
{
  using namespace t30powerkey;
  if (!fake) {
    IOLockLock(pmicLock);
    const int32_t now = pmicRead(kLevelRegister), restart = pmicRead(0x14c), enable = pmicRead(0x910), mask = pmicRead(0x916), latched = pmicRead(0x91c);
    IOLockUnlock(pmicLock);
    IOLockLock(keyLock); const uint32_t mode = desk.mode; IOLockUnlock(keyLock);
    note("POWERKEY: level %#x (bit 1 clear = pressed), forced restart %#x (bit 9 = on), interrupts enabled %#x masked %#x latched %#x; mode %u", now, restart, enable, mask, latched, mode);
  }
  IOService *display = nullptr, *light = nullptr;
  uint64_t lookAt = 0;
  for (;;) {
    IOLockLock(keyLock);
    if (!desk.mode) { key.reset(); while (!desk.mode) IOLockSleep(keyLock, &desk.mode, THREAD_UNINT); desk.lend(__atomic_load_n(&dockDesk.powerKeys, __ATOMIC_ACQUIRE), false); }      // what the case's key did meanwhile is forgotten
    const uint32_t mode = desk.mode;
    IOLockUnlock(keyLock);

    int32_t reg = int32_t(kPressedMask);
    if (!fake) { IOLockLock(pmicLock); reg = pmicRead(kLevelRegister); IOLockUnlock(pmicLock); }
    const uint64_t ms = microseconds() / 1000;
    if ((!display || !light) && ms >= lookAt) {      // they come later than this driver, and then stay; an image without T30Light works as well
      lookAt = ms + 1000;
      const auto find = [](const char *name) { OSDictionary *m = IOService::serviceMatching(name); IOService *s = m ? IOService::copyMatchingService(m) : nullptr; OSSafeReleaseNULL(m); return s; };
      if (!display) display = find("NativeGopDisplay");
      if (!light) light = find("T30Light");
    }
    Display lit = Display::Unknown;
    if (display) {
      OSObject *p = display->copyProperty("sm8750-display-power");
      if (OSBoolean *b = OSDynamicCast(OSBoolean, p)) lit = b->isTrue() ? Display::On : Display::Off;
      OSSafeReleaseNULL(p);
    }

    IOLockLock(keyLock);
    desk.lend(__atomic_load_n(&dockDesk.powerKeys, __ATOMIC_ACQUIRE), key.ready());      // the keyboard case's power key (DockSupply.h)
    reg = desk.reading(reg, key.ready());
    const Act act = key.sample(ms, t30powerkey::level(reg), lit, desk.sleeping(ms));
    const bool wake = desk.after(act, ms, lit);
    if (desk.ask) IOLockWakeup(keyLock, &desk.ask, true);
    IOLockUnlock(keyLock);
    if (wake) {      // no lock is held here. The panel first: that needs nothing of macOS, so it works even if macOS hangs (T30Light.h: press; it does nothing unless machdep.t30_light is 2)
      if (light) light->callPlatformFunction("t30-light-press", false, nullptr, nullptr, nullptr, nullptr);
      thread_call_enter(keyWaker);
    }
    const char *what = nullptr;
    switch (key.said) {
      case Said::Short: what = "short press: display sleep"; break;
      case Said::Long: what = "long press: nothing"; break;
      case Said::WakePress: what = lit == Display::Off ? "pressed in the dark: wake" : "pressed, display state not known: wake"; break;
      case Said::Repeated: what = "pressed again too soon: nothing"; break;
      case Said::DarkMeanwhile: what = "display went off meanwhile: nothing"; break;
      case Said::LateSleep: what = "an older display sleep came after the wake press: lit again"; break;
      case Said::Stuck: what = "reads as pressed for 30 s: read only four times a second until it is released"; break;
      case Said::Failing: what = "20 readings failed in a row: read only every 2 s until the chip answers again"; break;
      case Said::Working: what = "the chip answers again"; break;
      default: break;
    }
    if (act == Act::WakeAgain && !what) what = "still dark after 1 s: the helper is asked to wake it";
    const bool outage = key.said == Said::Failing || key.said == Said::Working;
    if (what && (outage ? key.outages <= 20 || key.outages % 50 == 0 : key.presses <= 200 || key.presses % 50 == 0)) note("POWERKEY: %s%s (press %u, the last one that ended took %u ms)", mode < 2 ? "only logged: " : "", what, key.presses, key.heldMs);
    IOSleep(key.pause());
  }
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
      if (!round) { line("start", s, p); note("BATTEST: PASSED (fake)"); ledSetUp(); clock(true); offerClock(this); if (clockLevel >= 2) { setClock(1800000000); clock(false); } keyStart(); }
      else if (microseconds() - lastLine > 60000000) line("minute", s, p);
      led(s);
      publish(s, p);
      dockRest(period, p, true);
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
  // Only read and logged, never written: does the charger's own detection (F_BC12_EN, bit 7; Android's cust_set_bc12_en) still have a claim on D+/D-?
  uint8_t detects = 0; unsigned detectsLines = 0; const int detectsRc = read(BC12_FUNC, &detects);
  note("BC1.2: enable register 0x150 is %#x, detection %s, rc %d", detects, detectsRc ? "UNKNOWN" : detects >> 7 ? "ENABLED" : "off", detectsRc);
  const uint8_t cfg1 = byte(ADC_CFG1);
  if (!(cfg1 & 0x80)) { const int w = write(ADC_CFG1, cfg1 | 0x80); note("ADC was off: switched on (as Linux's mt6375_adc_reset), rc %d", w); }
  secondary();
  bus = &i2c5;
  if (!measure(s)) { note("BATTEST: FAILED, readings incomplete (%u I2C errors)", i2cErrors); return; }
  uint32_t p = estimate(s);
  line("start", s, p);
  note("BATTEST: PASSED, MT6375 read, battery %u mV", s.vbat);
  cvBack = s.cv >= 4400 ? 4350 : s.cv;      // a voltage already raised (by an earlier start) goes back to the bootloader's 4350
  if (level >= 2 && cvTarget) note("charge voltage: %u mV found; %u mV inside Android's 0..50 C window (battery NTC through the gauge), %u mV outside",
                                   s.cv, cvTarget, cvBack);
  if (level >= 2) { manage(s); measure(s); p = estimate(s); line("after manage", s, p); }
  ledSetUp();
  led(s);
  publish(s, p);
  last = s;
  gaugeStart();
  for (unsigned failures = 0;;) {
    dockRest(period, p, !failures);
    if (!measure(s)) {
      if (s.powerKnown) led(s);      // the power-ready bit was read: the LED need not wait for the rest
      if (++failures == 1 || failures % 60 == 0)
        note("readings failed %u times (%u I2C errors, last register %#x rc %d; port controller misses %u; power %s)", failures, i2cErrors,
             failReg, failRc, tcpcMisses, s.powerKnown ? (s.power ? "on" : "off") : "unknown");
      continue;
    }
    failures = 0;
    if (uint8_t v = 0; !read(BC12_FUNC, &v) && v != detects) { if (detectsLines++ < 100) note("BC1.2: enable register 0x150 %#x -> %#x, detection %s", detects, v, v >> 7 ? "ENABLED" : "off"); detects = v; }
    IOLockLock(pmicLock);
    if (gaugeOk) clock(false);
    const bool gaugeRight = !gaugeOk || gaugeRead(gauge);
    IOLockUnlock(pmicLock);
    if (!gaugeRight && (++gaugeFailures == 1 || gaugeFailures % 60 == 0))      // before manage(): it needs the temperature
      note("GAUGE: reading failed %u times (%u wrapper errors)", gaugeFailures, pmicErrors);
    if (level >= 2) manage(s);
    p = estimate(s);
    const bool changed = s.power != last.power || s.icStat != last.icStat || s.port != last.port || s.rp != last.rp || s.aicr != last.aicr ||
                         s.ichg != last.ichg;
    led(s);
    const char *why = changed ? "change" : microseconds() - lastLine > 60000000 ? "minute" : nullptr;
    if (why) { line(why, s, p); if (gauge.ok) gaugeLine(why, gauge); }
    publish(s, p);
    last = s;
  }
}

bool T30Battery::start(IOService *provider)
{
  fake = number("t30-battery-fake", 0);
  level = uint8_t(number("t30-battery", 0));
  gaugeLevel = fake ? 0 : uint8_t(number("t30-battery-gauge", 0) > 2 ? 2 : number("t30-battery-gauge", 0));
  cvTarget = number("t30-battery-cv", 0) > 4400 ? 4400 : number("t30-battery-cv", 0);
  teWanted = number("t30-battery-te", 0) == 1;
  if (cvTarget && cvTarget < 4000) cvTarget = 0;
  clockLevel = number("t30-rtc", 0);
  if ((!fake && !level) || !IOService::start(provider)) return false;
  pmicLock = IOLockAlloc();
  if (!pmicLock) return false;
  if (gaugeLevel && !pwrap.open(0x10026000, 0x1000)) { note("GAUGE: cannot map the PMIC wrapper: no gauge"); gaugeLevel = 0; }
  if (!fake && (!top.open(0x10000000, 0x1000) || !infra.open(0x10001000, 0x1000) || !wrap.open(0x1101b000, 0x1000) || !gpio.open(0x10005000, 0x1000) ||
                !i2c5.open(0x11017000, 0x1000) || !i2c6.open(0x1101a000, 0x1000))) { note("no memory"); return false; }
  registerService();
  thread_t t;
  if (kernel_thread_start(thread, this, &t) != KERN_SUCCESS) return false;
  thread_deallocate(t);
  return true;
}
