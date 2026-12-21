// SPDX-License-Identifier: BSD-2-Clause-Patent
// The CPUs' clock as the hardware reports it. Nothing happens without t30-cpufreq=1, and that alone only reads. It logs:
//  (1) MediaTek's cpufreq-hw performance domains (Android's DT: performance-controller@0011bc00, "mediatek,cpufreq-hw";
//      domain 0 = 0x11bc10 = the six Cortex-A55 (cpu0-5), domain 1 = 0x11bd30 = the two Cortex-A76 (cpu6-7), 0x120 bytes each, in
//      the MCUPM's shared SRAM). Layout as Linux's drivers/cpufreq/mediatek-cpufreq-hw.c: frequency table at 0x00 (32 entries,
//      MHz in bits 11:0, it ends where a value repeats), 0x84 enable, 0x88 the level asked for (an index into the table),
//      0x8c hardware state (bit 0: cpufreq-hw on), 0x110 latency. The MCUPM firmware (mcupm@0c540000) sets PLL and voltage for the
//      level asked for; under Android, Linux asks. Here nobody does, so what the bootloader asked for last stays.
//  (2) the PLL block that Android's DT names cpu_pll (mcusys_pll1u_top@1000c000, the same block as apmixedsys, which T30Gpu reads
//      for MFGPLL at 0x268): its words 0x200..0x3ff raw, and each word pair that looks like an enabled MediaTek PLL (CON0 bit 0 on,
//      CON1 = posdiv in 26:24, 22-bit pcw with 14 fraction bits, bit 31 ignored) decoded as 26 MHz * pcw / 2^14 >> posdiv. Which PLL is which is
//      not known here: the measured clocks (rootdisk/tests/t30-cpufreq.c) tell.
// The values are also kept as properties of this service (ioreg -c T30Cpufreq -l).
// t30-cpufreq-top=MASK (bit d = domain d; 2 = the A76 pair, user's OK 2026-12-21) WRITES, as Linux's mediatek-cpufreq-hw does at
// init and for its top level: 0x84 = 1 (enable), up to 300 ms for hardware state bit 0, then 0x88 = 0 (level 0, the table's top);
// the MCUPM then sets PLL and voltage. If bit 0 does not come on, the enable is put back and no level is asked for. The domains
// are logged before and after; nothing watches the temperature (no thermal driver yet).
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSNumber.h>
#include <pexpert/pexpert.h>

namespace {
uint32_t number(const char *name, uint32_t other) { uint32_t v; return PE_parse_boot_argn(name, &v, sizeof(v)) ? v : other; }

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
  void write(uint32_t offset, uint32_t v)
  {
    __asm__ volatile("dmb oshst" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress() + offset) = v;
    __asm__ volatile("dmb osh" ::: "memory");
  }
  void close() { OSSafeReleaseNULL(map); }
};

constexpr uint64_t kCsram = 0x11b000;            // page of the performance domains (0x11bc10 + 0x120 and 0x11bd30 + 0x120)
constexpr uint32_t kDomain[2] = { 0xc10, 0xd30 };
constexpr uint64_t kPll = 0x1000c000;
constexpr uint32_t kLutEntries = 32;
}

class T30Cpufreq : public IOService {
  OSDeclareDefaultStructors(T30Cpufreq)
public:
  bool start(IOService *provider) override;
private:
  void note(const char *format, ...) __printflike(2, 3);
  void domain(Area &csram, unsigned d);
  bool top(Area &csram, unsigned d);
  void plls(Area &pll);
};

OSDefineMetaClassAndStructors(T30Cpufreq, IOService)

void T30Cpufreq::note(const char *format, ...)
{
  char line[400];
  va_list a; va_start(a, format); vsnprintf(line, sizeof(line), format, a); va_end(a);
  IOLog("T30Cpufreq: %s\n", line);
}

void T30Cpufreq::domain(Area &csram, unsigned d)
{
  const uint32_t base = kDomain[d];
  uint32_t mhz[kLutEntries], raw[kLutEntries], n = 0;
  for (uint32_t i = 0; i < kLutEntries; i++) {
    raw[i] = csram.read(base + i * 4);
    const uint32_t f = raw[i] & 0xfff;
    if (i && f == mhz[i - 1]) break;
    mhz[n++] = f;
  }
  const uint32_t enable = csram.read(base + 0x84), level = csram.read(base + 0x88), hw = csram.read(base + 0x8c),
                 latency = csram.read(base + 0x110);
  char table[kLutEntries * 6 + 1] = "";
  for (uint32_t i = 0, at = 0; i < n && at < sizeof(table); i++)
    at += static_cast<uint32_t>(snprintf(table + at, sizeof(table) - at, " %u", mhz[i]));
  note("domain %u (%s, at %#llx): %u levels, MHz:%s", d, d ? "Cortex-A76, cpu6-7" : "Cortex-A55, cpu0-5", kCsram + base, n, table);
  note("domain %u: raw first entries %#x %#x %#x %#x, last %#x", d, raw[0], raw[1], raw[2], raw[3], n ? raw[n - 1] : 0);
  note("domain %u: enable %#x, level asked %u (%s%u MHz), hardware state %#x (cpufreq-hw %s), latency %u", d, enable, level,
       level < n ? "" : "outside the table, ", level < n ? mhz[level] : 0, hw, hw & 1 ? "on" : "off", latency);

  char key[32];
  if (OSArray *a = OSArray::withCapacity(n)) {
    for (uint32_t i = 0; i < n; i++) if (OSNumber *v = OSNumber::withNumber(mhz[i], 32)) { a->setObject(v); v->release(); }
    snprintf(key, sizeof(key), "domain%u-table-mhz", d); setProperty(key, a); a->release();
  }
  snprintf(key, sizeof(key), "domain%u-level", d); setProperty(key, level, 32);
  snprintf(key, sizeof(key), "domain%u-level-mhz", d); setProperty(key, level < n ? mhz[level] : 0, 32);
  snprintf(key, sizeof(key), "domain%u-enable", d); setProperty(key, enable, 32);
  snprintf(key, sizeof(key), "domain%u-hw-state", d); setProperty(key, hw, 32);
}

bool T30Cpufreq::top(Area &csram, unsigned d)
{
  const uint32_t base = kDomain[d], enable = csram.read(base + 0x84), level = csram.read(base + 0x88);
  csram.write(base + 0x84, 1);
  uint32_t hw = 0, ms = 0;
  for (; ms <= 300; ms++) { hw = csram.read(base + 0x8c); if (hw & 1) break; IOSleep(1); }
  if (!(hw & 1)) {
    csram.write(base + 0x84, enable);
    note("domain %u: top level NOT asked: hardware state %#x, bit 0 did not come on in 300 ms; enable put back to %#x", d, hw, enable);
    return false;
  }
  csram.write(base + 0x88, 0);
  IOSleep(10);
  note("domain %u: top level asked: enable %#x -> 1 (hardware state %#x after %u ms), level %u -> 0; 10 ms later enable %#x, level %u, "
       "hardware state %#x", d, enable, hw, ms, level, csram.read(base + 0x84), csram.read(base + 0x88), csram.read(base + 0x8c));
  return true;
}

void T30Cpufreq::plls(Area &pll)
{
  for (uint32_t row = 0x200; row < 0x400; row += 0x20) {
    uint32_t w[8];
    for (uint32_t i = 0; i < 8; i++) w[i] = pll.read(row + i * 4);
    note("PLL block %#x: %08x %08x %08x %08x %08x %08x %08x %08x", row, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
  }
  char found[360] = "";
  uint32_t at = 0;
  for (uint32_t off = 0x200; off < 0x3fc; off += 4) {
    const uint32_t con0 = pll.read(off), con1 = pll.read(off + 4), posdiv = con1 >> 24 & 7, pcw = con1 & 0x3fffff;
    if (!(con0 & 1) || (con1 & 0x78c00000) || posdiv > 4 || pcw < (1u << 14)) continue;      // not an enabled PLL's CON0 + CON1
    const uint32_t mhz = static_cast<uint32_t>((26ull * pcw >> 14) >> posdiv);
    if (mhz < 100 || mhz > 4000 || at >= sizeof(found)) continue;
    at += static_cast<uint32_t>(snprintf(found + at, sizeof(found) - at, " %#x=%u", off, mhz));
  }
  note("PLL block: enabled-looking PLLs (CON0 offset = MHz):%s", found);
}

bool T30Cpufreq::start(IOService *provider)
{
  if (!number("t30-cpufreq", 0) || !IOService::start(provider)) return false;
  const uint32_t topMask = number("t30-cpufreq-top", 0);
  Area csram, pll;
  if (csram.open(kCsram, 0x1000)) {
    domain(csram, 0);
    domain(csram, 1);
    bool changed = false;
    for (unsigned d = 0; d < 2; d++) if (topMask & (1u << d)) changed |= top(csram, d);
    if (changed) { domain(csram, 0); domain(csram, 1); }      // the state after, also in the properties
    csram.close();
  } else note("cannot map the performance domains");
  if (pll.open(kPll, 0x1000)) { plls(pll); pll.close(); } else note("cannot map the PLL block");
  note("done (%s)", topMask & 3 ? "top level asked, see above" : "read only");
  registerService();
  return true;
}
