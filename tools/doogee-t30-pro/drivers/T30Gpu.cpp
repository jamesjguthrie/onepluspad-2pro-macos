// SPDX-License-Identifier: BSD-2-Clause-Patent
// The tablet's GPU, a Mali-G57 MC2 at 0x13000000 (Android's DT: mali@13000000, "arm,mali-valhall"). First step: READ ONLY.
// How the bootloader leaves the GPU's power and clocks, from registers of always-on blocks (MediaTek's gpufreq_mt6789 and
// mtk-scpsys-mt6789, kernel-5.10). Nothing is written. The GPU's own registers and MFGCFG are read only with t30-gpu=2, and only when
// SPM says all four MFG power domains are on and the infra bus protection in front of MFG1 is released: on MediaTek an access to a
// block that is off or behind active bus protection can stall the bus until the watchdog restarts the tablet.
//   t30-gpu=1  always-on registers only        t30-gpu=2  also MFGCFG and the GPU's ID registers, if powered (else says why not)
//   t30-gpu=3  POWER UP (user's OK, 2026-12-19): read the PMIC (MT6366, through the ARB pmic wrapper at 0x10026000, MediaTek's
//              mtk-pmic-wrap.c pwrap_mt6789); go on only if VGPU and VSRAM_GPU are already on, 600 <= VGPU <= 950 mV and
//              VGPU <= VSRAM <= VGPU + 200 mV: the PMIC is never written. Then gpufreq_mt6789's order: MFG0, MFG1 (+ bus protection
//              release), MFG2, MFG3, each checked with a timeout and undone on failure; the clock stays on mfg_ref (mainpll_d6, no PLL
//              change); MFGCFG bg3d ungated; then the ID registers as with 2.
//   t30-gpu=4  as 3, then the GPU's own first steps as Linux panfrost does them (panfrost_gpu.c soft_reset, power_on): interrupts
//              masked, SOFT_RESET until RESET_COMPLETED, then L2, shader cores and tiler powered on, each waited for with a time
//              limit; only the GPU's own registers are written. Nothing is undone: the GPU stays on, idle.
//   t30-gpu=5  as 4, then interrupts and the MMU (panfrost_mmu.c, panfrost_job.c, io-pgtable-arm.c; Mesa genxml v9.xml):
//              GPU/MMU/JOB lines (DT "GPU","MMU","JOB" = SPI 0x18c..0x18e = INTID 428..430, level) attached, each handler reads its
//              STAT and writes it to CLEAR; GPU line checked with CLEAN_INV_CACHES. Address space 0: AArch64 4K page tables (4 levels,
//              48-bit input as MMU_FEATURES says) in physically contiguous write-combined memory, panfrost's MAIR/memattr/transcfg
//              for a non-coherent GPU; a Write Value job on JS1 writes 0xC0FFEE30 through it, then a second one writes to an unmapped
//              address and must raise an MMU page fault for that address; the GPU is soft-reset after that.
//   t30-gpu=6  as 4, then this service is registered for T30Mali (T30Mali.cpp), the driver, which takes the GPU over (its interrupts,
//              address spaces, jobs) and runs its self-test (t30-mali-test=0 leaves the test out).
//   t30-gpu-mhz=N (with t30-gpu>=4; default 0: the clock as the bootloader left it, mainpll_d6 = 364 MHz): before the soft reset,
//              MFGPLL is set to N MHz and the GPU's clock mux (TOPCKGEN CLK_CFG_4 bit 18, mfg_pll_sel) moved to it. 907..990 MHz: steps of
//              Android's GPU table that the VGPU voltage the PMIC reports allows (850 mV: 990). 1003 MHz, the most Android gives a chip of this speed
//              grade: only if the chip's fuse allows it at that voltage (T30GpuClock.h), else 990. The PMIC is never written. The PLL is not feeding the GPU then (the mux is
//              on mfg_ref), so it is reprogrammed the plain way: disabled, CON1 = posdiv << 24 | pcw (26 MHz * pcw / 2^14 / 2^posdiv),
//              enabled, 100 us to lock; then the mux. The GPU's cycle counter (GPU_COMMAND 5, CYCLE_COUNT 0x90) against kernel time
//              measures the clock before and after; more than 4 MHz off at 1003: 990 instead; +-10 % off below: mfg_ref.
//   t30-gpu>=4 also writes MFGCFG+0x130 = 3 before the soft reset, as gpufreq_mt6789 does, so that GPU_TIMESTAMP counts
//              (t30-gpu-ts=0 leaves it out).
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <pexpert/pexpert.h>
#include <kern/clock.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include "T30GpuClock.h"

extern "C" __attribute__((weak)) IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context, uint32_t *readback, uint64_t *router);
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
  // poll until (read(offset) & mask) == want, up to us microseconds
  bool wait(uint32_t offset, uint32_t mask, uint32_t want, uint32_t us)
  {
    for (uint32_t t = 0; t <= us; t += 10) { if ((read(offset) & mask) == want) return true; IODelay(10); }
    return false;
  }
  void close() { OSSafeReleaseNULL(map); }
};

constexpr uint64_t kSpm = 0x10006000, kInfraAo = 0x10001000, kTop = 0x10000000, kApmixed = 0x1000c000, kMfgcfg = 0x13fbf000, kMali = 0x13000000;
constexpr uint32_t kMfgMask = 0x3c;      // PWR_STATUS bits of MFG0..MFG3 (b2..b5)
constexpr uint64_t kPwrap = 0x10026000;

// One 16-bit PMIC register through the ARB wrapper: FSM in 0x8A8 [3:1] (0 idle, 6 wait for valid-clear), command 0x880 = address,
// data 0x894 [15:0], clear 0x8A4 = 1. -1 on timeout.
int32_t pmic(Area &w, uint32_t adr)
{
  auto fsm = [&w] { return w.read(0x8a8) >> 1 & 7; };
  for (int t = 0; fsm() != 0; t++) { if (t > 1000) { if (fsm() == 6) w.write(0x8a4, 1); return -1; } IODelay(10); }
  w.write(0x880, adr);
  for (int t = 0; fsm() != 6; t++) { if (t > 1000) return -1; IODelay(10); }
  const int32_t v = static_cast<int32_t>(w.read(0x894) & 0xffff);
  w.write(0x8a4, 1);
  return v;
}
}

class T30Gpu : public IOService {
  OSDeclareDefaultStructors(T30Gpu)
public:
  bool start(IOService *provider) override;
private:
  void note(const char *format, ...) __printflike(2, 3);
  bool powerUp(Area &spm, Area &infra);
  bool bringUp(Area &mali);
  void mmuTest();
  static void gpuIrq(void *c);
  static void mmuIrq(void *c);
  static void jobIrq(void *c);
  Area fMali;                                     // kept mapped: the interrupt handlers read it
  volatile uint32_t fGpuCount = 0, fGpuStat = 0, fMmuCount = 0, fMmuStat = 0, fJobCount = 0, fJobStat = 0;
  volatile uint32_t fFaultStatus = 0;
  volatile uint64_t fFaultAddress = 0;
  IOBufferMemoryDescriptor *fMem = nullptr;
  uint32_t fVgpuMv = 0;                           // as the PMIC reported it in powerUp; 0 if not read
  uint32_t measureMhz(Area &mali);
  void setClock(Area &top, Area &apmixed, Area &mali, uint32_t asked);
  bool pllClock(Area &top, Area &apmixed, Area &mali, uint32_t mhz);
};

OSDefineMetaClassAndStructors(T30Gpu, IOService)

void T30Gpu::note(const char *format, ...)
{
  char line[300];
  va_list a; va_start(a, format); vsnprintf(line, sizeof(line), format, a); va_end(a);
  IOLog("T30Gpu: %s\n", line);
}

bool T30Gpu::start(IOService *provider)
{
  const uint32_t mode = number("t30-gpu", 0);
  if (!mode || !IOService::start(provider)) return false;
  Area spm, infra, top, apmixed;
  if (!spm.open(kSpm, 0x1000) || !infra.open(kInfraAo, 0x1000) || !top.open(kTop, 0x1000) || !apmixed.open(kApmixed, 0x1000)) {
    note("GPUTEST: FAILED, cannot map the always-on blocks");
    return true;
  }
  const uint32_t status = spm.read(0x16c), status2 = spm.read(0x170);
  note("SPM: POWERON_CONFIG_EN %#x, PWR_STATUS %#x, PWR_STATUS_2ND %#x: MFG0..3 %#x / %#x (all on: %#x)", spm.read(0x0), status, status2,
       (status & kMfgMask) >> 2, (status2 & kMfgMask) >> 2, kMfgMask >> 2);
  for (unsigned i = 0; i < 4; i++) {
    const uint32_t c = spm.read(0x308 + 4 * i);
    note("SPM: MFG%u_PWR_CON %#x (RST_B %u ISO %u PWR_ON %u PWR_ON_2ND %u CLK_DIS %u SRAM_PDN %u SRAM_PDN_ACK %u)", i, c, c & 1, c >> 1 & 1,
         c >> 2 & 1, c >> 3 & 1, c >> 4 & 1, c >> 8 & 1, c >> 12 & 1);
  }
  const uint32_t p228 = infra.read(0x228), p258 = infra.read(0x258), p724 = infra.read(0x724);
  const bool protectedMfg = (p228 & (3u << 21)) || (p258 & (1u << 21)) || (p724 & (7u << 5));
  note("INFRACFG_AO bus protection status: 0x228 %#x, 0x258 %#x, 0x724 %#x: MFG %s", p228, p258, p724, protectedMfg ? "PROTECTED" : "released");
  const uint32_t cfg4 = top.read(0x50);
  note("TOPCKGEN CLK_CFG_4 %#x: mfg_ref_sel %u, mfg_ref gate %s, mfg_pll_sel %s", cfg4, cfg4 >> 16 & 3, cfg4 >> 23 & 1 ? "OFF" : "on",
       cfg4 >> 18 & 1 ? "MFGPLL" : "mfg_ref_ck");
  const uint32_t con0 = apmixed.read(0x268), con1 = apmixed.read(0x26c), con3 = apmixed.read(0x274);
  const uint32_t pcw = con1 & 0x3fffff, posdiv = con1 >> 24 & 7;
  note("MFGPLL: CON0 %#x (enable %u), CON1 %#x (posdiv %u, pcw %#x: %u MHz), CON3 %#x (power %u)", con0, con0 & 1, con1, posdiv, pcw,
       static_cast<uint32_t>((26ull * pcw >> 14) >> posdiv), con3, con3 & 1);
  bool powered = (status & kMfgMask) == kMfgMask && (status2 & kMfgMask) == kMfgMask && !protectedMfg;
  if (mode >= 3 && !powered) {
    powered = powerUp(spm, infra);
    if (!powered) { note("GPUTEST: power up NOT done (see above)"); spm.close(); infra.close(); top.close(); apmixed.close(); return true; }
  }
  if (mode < 2) {
    note("GPUTEST: state read (t30-gpu=1 reads the always-on blocks only); GPU %s", powered ? "powered" : "NOT powered");
  } else if (!powered) {
    note("GPUTEST: GPU registers NOT read: MFG not all on, or bus protection active");
  } else {
    Area mfg, mali;
    if (mfg.open(kMfgcfg, 0x1000) && mali.open(kMali, 0x4000)) {
      if (mode >= 3) { mfg.write(0x8, 1); IODelay(10); }       // MFGCFG CG CLR: bg3d clock on
      note("MFGCFG: CG %#x (bg3d %s)", mfg.read(0x0), mfg.read(0x0) & 1 ? "gated" : "running");
      note("Mali: GPU_ID %#x, L2_FEATURES %#x, MMU_FEATURES %#x, AS_PRESENT %#x, JS_PRESENT %#x, GPU_STATUS %#x", mali.read(0x0), mali.read(0x4),
           mali.read(0x14), mali.read(0x18), mali.read(0x1c), mali.read(0x34));
      note("Mali: SHADER_PRESENT %#x, L2_PRESENT %#x, SHADER_READY %#x, L2_READY %#x", mali.read(0x100), mali.read(0x120), mali.read(0x140),
           mali.read(0x160));
      note("GPUTEST: GPU registers read");
      if (mode >= 4 && number("t30-gpu-ts", 1)) {
        // MediaTek's gpufreq_mt6789 (__gpufreq_set_timestamp) writes 3 here at every GPU power-on: bit 0 top_tsvalueb_en feeds the
        // SoC's system counter to the GPU, bit 1 timer_sel picks it. Without it GPU_TIMESTAMP stays 0 (CTS on vkm10: every
        // System Timestamp write job wrote 0). Found through HelioDarwin's MT6789 notes. t30-gpu-ts=0 leaves it as the bootloader did.
        const uint32_t before = mfg.read(0x130);
        mfg.write(0x130, 3);
        note("MFGCFG: timestamp select %#x -> %#x (top_tsvalueb_en | timer_sel)", before, mfg.read(0x130));
      }
      if (mode >= 4 && number("t30-gpu-mhz", 0)) setClock(top, apmixed, mali, number("t30-gpu-mhz", 0));
      const bool up = mode >= 4 && bringUp(mali);
      if (mode == 5) mmuTest();
      if (mode >= 6 && up) { note("GPU handed to T30Mali"); registerService(); }
    }
    mfg.close(); mali.close();
  }
  spm.close(); infra.close(); top.close(); apmixed.close();
  return true;
}

// gpufreq_mt6789 __gpufreq_mtcmos_control / mtk-scpsys-mt6789, with checks. Rails are only read.
bool T30Gpu::powerUp(Area &spm, Area &infra)
{
  Area w;
  if (!w.open(kPwrap, 0x1000)) { note("power: cannot map the pmic wrapper"); return false; }
  const uint32_t st = w.read(0x8a8);
  if (!(st & 0x8000)) { note("power: pmic wrapper not set up by the bootloader (0x8A8 %#x)", st); w.close(); return false; }
  const int32_t swcid = pmic(w, 0xa), hwcid = pmic(w, 0x8), gEn = pmic(w, 0x1508), gSt = pmic(w, 0x1520), gSel = pmic(w, 0x1526), gDbg = pmic(w, 0x151e),
                sEn = pmic(w, 0x1bc8), sSt = pmic(w, 0x1be4), sSel = pmic(w, 0x1bf4), sDbg = pmic(w, 0x1be2), gOp = pmic(w, 0x1510), sOp = pmic(w, 0x1bd0);
  w.close();
  note("PMIC: SWCID %#x HWCID %#x", swcid, hwcid);
  note("PMIC: VGPU CON0 %#x DBG1 %#x ELR0 %#x DBG0 %#x OP_EN %#x; VSRAM_GPU CON0 %#x DBG1 %#x CON3 %#x DBG0 %#x OP_EN %#x", gEn, gSt, gSel, gDbg, gOp,
       sEn, sSt, sSel, sDbg, sOp);
  if (swcid < 0 || gEn < 0 || gSt < 0 || gSel < 0 || sEn < 0 || sSt < 0 || sDbg < 0) { note("power: PMIC read timed out"); return false; }
  if ((swcid >> 8 & 0xff) != 0x66) { note("power: PMIC is not an MT6366 (SWCID %#x): stop", swcid); return false; }
  const uint32_t vgpu = 500 + (gSel & 0x7f) * 625 / 100, vsram = 500 + (sDbg >> 8 & 0x7f) * 625 / 100;
  const bool gOn = gSt & 1, sOn = sSt & 1;
  note("PMIC: VGPU %s %u mV, VSRAM_GPU %s %u mV", gOn ? "ON" : "off", vgpu, sOn ? "ON" : "off", vsram);
  if (gOn && sOn) fVgpuMv = vgpu;
  if (!gOn || !sOn) { note("power: a GPU rail is off: not switched on here (needs PMIC writes): stop"); return false; }
  if (vgpu < 600 || vgpu > 950 || vsram < vgpu || vsram > vgpu + 200) { note("power: rail voltages outside the safe window: stop"); return false; }

  const uint32_t cfg = spm.read(0x0);
  if (!(cfg & 1)) { note("power: SPM register access not enabled (POWERON_CONFIG_EN %#x): stop", cfg); return false; }
  // per domain: PWR_ON, PWR_ON_2ND, both status bits, 100 us, CLK_DIS off, ISO off, RST_B on, SRAM_PDN off, SRAM_PDN_ACK 0
  auto off = [&](unsigned i) {
    const uint32_t r = 0x308 + 4 * i;
    spm.write(r, spm.read(r) | 0x100);   // SRAM_PDN
    spm.write(r, spm.read(r) | 0x2);     // ISO
    spm.write(r, spm.read(r) | 0x10);    // CLK_DIS
    spm.write(r, spm.read(r) & ~1u);     // RST_B
    spm.write(r, spm.read(r) & ~0x4u);   // PWR_ON
    spm.write(r, spm.read(r) & ~0x8u);   // PWR_ON_2ND
  };
  auto on = [&](unsigned i) {
    const uint32_t r = 0x308 + 4 * i, bit = 1u << (2 + i);
    spm.write(r, spm.read(r) | 0x4);
    spm.write(r, spm.read(r) | 0x8);
    if (!spm.wait(0x16c, bit, bit, 1000) || !spm.wait(0x170, bit, bit, 1000)) {
      note("power: MFG%u status did not come on (PWR_CON %#x, STATUS %#x / %#x)", i, spm.read(r), spm.read(0x16c), spm.read(0x170)); return false; }
    IODelay(100);
    spm.write(r, spm.read(r) & ~0x10u);
    spm.write(r, spm.read(r) & ~0x2u);
    spm.write(r, spm.read(r) | 0x1);
    spm.write(r, spm.read(r) & ~0x100u);
    if (!spm.wait(r, 0x1000, 0, 1000)) { note("power: MFG%u SRAM_PDN_ACK stayed 1 (PWR_CON %#x)", i, spm.read(r)); return false; }
    note("power: MFG%u on (PWR_CON %#x)", i, spm.read(r));
    return true;
  };
  unsigned done = 0;
  bool ok = on(0) && ++done && on(1) && ++done;
  if (ok) {           // MFG1's bus protection, released in the driver's order: CLR register, then its status bits must clear
    const struct { uint32_t clr, sta, bits; } step[] = {{0x718, 0x724, 1u << 7}, {0x2a4, 0x228, 3u << 21}, {0x718, 0x724, 3u << 5}, {0x2ac, 0x258, 1u << 21}};
    for (auto &x : step) {
      infra.write(x.clr, x.bits);
      if (!infra.wait(x.sta, x.bits, 0, 1000)) { note("power: bus protection %#x bits %#x did not release (%#x)", x.sta, x.bits, infra.read(x.sta)); ok = false; break; }
    }
    if (ok) note("power: MFG1 bus protection released (0x228 %#x, 0x258 %#x, 0x724 %#x)", infra.read(0x228), infra.read(0x258), infra.read(0x724));
  }
  ok = ok && on(2) && ++done && on(3) && ++done;
  if (!ok) {
    if (done >= 2) {      // protection back on before MFG1 goes off: SET registers
      infra.write(0x2a8, 1u << 21); infra.write(0x714, 3u << 5); infra.write(0x2a0, 3u << 21); infra.write(0x714, 1u << 7);
    }
    for (int i = 3; i >= 0; i--) off(i);
    note("power: undone, MFG0..3 off again (STATUS %#x)", spm.read(0x16c));
    return false;
  }
  note("power: MFG0..3 on, STATUS %#x / %#x", spm.read(0x16c), spm.read(0x170));
  return true;
}

// Mali JM registers (panfrost_regs.h): GPU_IRQ_RAWSTAT 0x20, _CLEAR 0x24, _MASK 0x28, GPU_COMMAND 0x30 (1 = SOFT_RESET), GPU_STATUS 0x34;
// IRQ bits RESET_COMPLETED 8, POWER_CHANGED_ALL 10; *_PRESENT 0x100/0x110/0x120, *_READY 0x140/0x150/0x160, *_PWRON 0x180/0x190/0x1a0,
// *_PWRTRANS 0x200/0x210/0x220 (low words: this GPU has 2 cores, 1 L2, 1 tiler).
// The GPU clock from its cycle counter over 20 ms of kernel time (mach_absolute_time). 0 if the counter does not move.
uint32_t T30Gpu::measureMhz(Area &mali)
{
  mali.write(0x30, 5);                            // GPU_COMMAND CYCLE_COUNT_START
  IODelay(100);
  const auto cycles = [&mali] {
    uint32_t hi, lo;
    do { hi = mali.read(0x94); lo = mali.read(0x90); } while (hi != mali.read(0x94));
    return uint64_t(hi) << 32 | lo;
  };
  const uint64_t c0 = cycles(), t0 = mach_absolute_time();
  IODelay(20000);
  const uint64_t c1 = cycles(), t1 = mach_absolute_time();
  mali.write(0x30, 6);                            // CYCLE_COUNT_STOP
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(t1 - t0, &ns);
  return ns ? static_cast<uint32_t>((c1 - c0) * 1000 / ns) : 0;
}

// t30-gpu-mhz (see the top of this file and T30GpuClock.h).
void T30Gpu::setClock(Area &top, Area &apmixed, Area &mali, uint32_t asked)
{
  uint32_t fused = 0;
  Area fuse;
  if (asked > t30gpuclock::kSafe && fuse.open(0x11c10000, 0x1000)) { fused = fuse.read(0x5c0); fuse.close(); }      // read only, the page T30Vdec reads too
  if (asked > t30gpuclock::kSafe)
    note("clock: fuse: 1100 MHz word %#x (%u MHz at %u.%02u mV)", fused, t30gpuclock::fuseMhz(fused), t30gpuclock::fuseUv(fused) / 1000,
         t30gpuclock::fuseUv(fused) % 1000 / 10);
  const t30gpuclock::Choice c = t30gpuclock::choose(asked, fVgpuMv, fused);
  note("clock: GPU at %u MHz measured (cycle counter); asked for %u MHz, VGPU %u mV: %u MHz (%s)", measureMhz(mali), asked, fVgpuMv, c.mhz, c.why);
  if (!c.mhz) { note("clock: left alone (the PMIC is not written)"); return; }
  const uint32_t cfg4 = top.read(0x50);
  if (cfg4 >> 18 & 1) { note("clock: the GPU already runs on MFGPLL (CLK_CFG_4 %#x): left alone", cfg4); return; }
  if (pllClock(top, apmixed, mali, c.mhz)) return;
  if (c.mhz > t30gpuclock::kSafe && pllClock(top, apmixed, mali, t30gpuclock::kSafe)) return;
  note("clock: stays on mfg_ref");
}

// The GPU is on mfg_ref, MFGPLL feeds nothing. True: the GPU runs on it at mhz; else it is back on mfg_ref.
bool T30Gpu::pllClock(Area &top, Area &apmixed, Area &mali, uint32_t mhz)
{
  // VCO 1.5..3.8 GHz: posdiv 1 (/2) for 750..1900 MHz
  const uint32_t posdiv = 1, pcw = static_cast<uint32_t>((uint64_t(mhz) << (14 + posdiv)) / 26);
  const uint32_t con0 = apmixed.read(0x268), con1 = apmixed.read(0x26c), want = (con1 & ~(0x7u << 24 | 0x3fffffu)) | posdiv << 24 | pcw;
  apmixed.write(0x268, con0 & ~1u);               // PLL off (it feeds nothing now)
  IODelay(10);
  apmixed.write(0x26c, want);
  apmixed.write(0x268, con0 | 1u);
  IODelay(100);
  const uint32_t n1 = apmixed.read(0x26c);
  note("clock: MFGPLL CON1 %#x -> %#x (posdiv %u, pcw %#x: %u MHz), CON0 %#x", con1, n1, n1 >> 24 & 7, n1 & 0x3fffff,
       static_cast<uint32_t>((26ull * (n1 & 0x3fffff) >> 14) >> (n1 >> 24 & 7)), apmixed.read(0x268));
  if ((n1 ^ want) & 0x73fffff) { note("clock: MFGPLL did not take %u MHz", mhz); return false; }
  const uint32_t cfg4 = top.read(0x50);
  top.write(0x54, 1u << 18);                      // CLK_CFG_4_SET: mfg_pll_sel = MFGPLL
  IODelay(10);
  const uint32_t after = measureMhz(mali);
  note("clock: CLK_CFG_4 %#x -> %#x, GPU at %u MHz measured", cfg4, top.read(0x50), after);
  if (t30gpuclock::measuredRight(mhz, after)) return true;
  top.write(0x58, 1u << 18);                      // CLK_CFG_4_CLR: back to mfg_ref
  IODelay(10);
  note("clock: not the %u MHz asked for: back to mfg_ref (CLK_CFG_4 %#x, GPU at %u MHz measured)", mhz, top.read(0x50), measureMhz(mali));
  return false;
}

bool T30Gpu::bringUp(Area &mali)
{
  mali.write(0x28, 0);              // GPU_IRQ_MASK: nothing (no interrupt handler yet; everything is polled)
  mali.write(0x24, 0xffffffff);     // GPU_IRQ_CLEAR
  mali.write(0x30, 1);              // SOFT_RESET
  if (!mali.wait(0x20, 1u << 8, 1u << 8, 10000)) {
    note("GPUTEST: soft reset did NOT complete in 10 ms (RAWSTAT %#x, STATUS %#x): stop", mali.read(0x20), mali.read(0x34));
    return false;
  }
  mali.write(0x24, 0xffffffff);
  note("Mali: soft reset done; GPU_ID %#x, STATUS %#x, SHADER/TILER/L2 READY %#x/%#x/%#x", mali.read(0x0), mali.read(0x34), mali.read(0x140),
       mali.read(0x150), mali.read(0x160));
  const struct { const char *name; uint32_t present, ready, pwron, trans; } part[] = {
    {"L2", 0x120, 0x160, 0x1a0, 0x220}, {"shader cores", 0x100, 0x140, 0x180, 0x200}, {"tiler", 0x110, 0x150, 0x190, 0x210}};
  for (auto &x : part) {
    const uint32_t present = mali.read(x.present);
    if (!present) { note("Mali: no %s present: stop", x.name); return false; }
    mali.write(x.pwron, present);
    if (!mali.wait(x.ready, present, present, 20000)) {
      note("GPUTEST: %s did NOT power on in 20 ms (present %#x, ready %#x, transitioning %#x, RAWSTAT %#x): stop", x.name, present,
           mali.read(x.ready), mali.read(x.trans), mali.read(0x20));
      return false;
    }
    note("Mali: %s on (present %#x, ready %#x)", x.name, present, mali.read(x.ready));
  }
  note("Mali: RAWSTAT %#x, STATUS %#x, JS0..2 STATUS %#x %#x %#x", mali.read(0x20), mali.read(0x34), mali.read(0x1800 + 0x24),
       mali.read(0x1880 + 0x24), mali.read(0x1900 + 0x24));
  mali.write(0x24, 0xffffffff);
  note("GPUTEST: PASSED, GPU reset and L2, shader cores and tiler on");
  return true;
}

void T30Gpu::gpuIrq(void *c)
{
  T30Gpu *g = static_cast<T30Gpu *>(c);
  const uint32_t st = g->fMali.read(0x2c);
  g->fMali.write(0x24, st);
  g->fGpuStat = g->fGpuStat | st;
  g->fGpuCount = g->fGpuCount + 1;
}

void T30Gpu::mmuIrq(void *c)
{
  T30Gpu *g = static_cast<T30Gpu *>(c);
  const uint32_t st = g->fMali.read(0x200c);
  if (st & 1) {      // AS0 page fault: its fault registers, read before the clear
    g->fFaultStatus = g->fMali.read(0x2400 + 0x1c);
    g->fFaultAddress = uint64_t(g->fMali.read(0x2400 + 0x24)) << 32 | g->fMali.read(0x2400 + 0x20);
  }
  g->fMali.write(0x2004, st);
  g->fMmuStat = g->fMmuStat | st;
  g->fMmuCount = g->fMmuCount + 1;
}

void T30Gpu::jobIrq(void *c)
{
  T30Gpu *g = static_cast<T30Gpu *>(c);
  const uint32_t st = g->fMali.read(0x100c);
  g->fMali.write(0x1004, st);
  g->fJobStat = g->fJobStat | st;
  g->fJobCount = g->fJobCount + 1;
}

namespace {
bool waitFor(volatile uint32_t &counter, uint32_t atLeast, uint32_t us)
{
  for (uint32_t t = 0; t <= us; t += 10) { if (counter >= atLeast) return true; IODelay(10); }
  return false;
}
// panfrost_mmu.c mair_to_memattr for a non-coherent GPU
uint64_t memattrFromMair(uint64_t mair)
{
  uint64_t memattr = 0;
  for (unsigned i = 0; i < 8; i++) {
    const uint8_t in = uint8_t(mair >> (8 * i)), outer = in >> 4, inner = in & 0xf;
    uint8_t out;
    if (!(outer & 3) || !(outer & 4) || !(inner & 4)) out = (1 << 6) | (0 << 4) | (3 << 2);              // INNER_OUTER_NC, SH_MIDGARD_INNER, ALLOC_EXPL(0,0)
    else out = uint8_t((2 << 6) | (3 << 2) | ((inner & 1) ? 1 : 0) | ((inner & 2) ? 2 : 0) | (0 << 4));     // INNER_OUTER_WB, ALLOC_EXPL(w,r), SH_MIDGARD_INNER
    memattr |= uint64_t(out) << (8 * i);
  }
  return memattr;
}
}  // namespace

void T30Gpu::mmuTest()
{
  Area &m = fMali;
  if (!m.open(kMali, 0x4000)) { note("GPUTEST: cannot map the GPU for the MMU test"); return; }
  if (!armcpu_spi_attach) { note("GPUTEST: the kernel has no armcpu_spi_attach: MMU test not done"); return; }
  // quiet and clear all three blocks before the lines are attached
  m.write(0x28, 0); m.write(0x24, 0xffffffff); m.write(0x1008, 0); m.write(0x1004, 0xffffffff); m.write(0x2008, 0); m.write(0x2004, 0xffffffff);
  const struct { uint32_t intid; void (*fn)(void *); const char *name; } line[] = {{428, gpuIrq, "GPU"}, {429, mmuIrq, "MMU"}, {430, jobIrq, "JOB"}};
  for (auto &l : line) {
    uint32_t readback = 0; uint64_t router = 0;
    const IOReturn rc = armcpu_spi_attach(l.intid, false, l.fn, this, &readback, &router);
    if (rc != kIOReturnSuccess) { note("GPUTEST: %s interrupt %u not attached (%#x): stop", l.name, l.intid, rc); return; }
    note("irq: %s line INTID %u attached (readback %#x, router %#llx)", l.name, l.intid, readback, router);
  }
  // 1. GPU line: CLEAN_INV_CACHES -> CLEAN_CACHES_COMPLETED (bit 17); GPU_FAULT (0) and MULTIPLE_GPU_FAULTS (7) also unmasked
  m.write(0x28, (1u << 17) | 1u | (1u << 7));
  m.write(0x30, 8);
  if (!waitFor(fGpuCount, 1, 10000)) { note("GPUTEST: no GPU interrupt after CLEAN_INV_CACHES (RAWSTAT %#x): stop", m.read(0x20)); return; }
  note("irq: GPU interrupt came (%u, status %#x)", fGpuCount, fGpuStat);
  m.write(0x1004, 0xffffffff); m.write(0x1008, 0xffffffff);    // JOB: every slot's done and error bits
  m.write(0x2004, 0xffffffff); m.write(0x2008, 0xffffffff);    // MMU: every address space's fault and bus error bits

  // 2. memory: 6 pages of 4 KiB: L0, L1, L2, L3 tables, job, data
  fMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous) | IOOptionBits(kIOMapWriteCombineCache),
                                                           6 * 4096, 0x000000fffffff000ULL);
  if (!fMem || fMem->prepare() != kIOReturnSuccess) { note("GPUTEST: no contiguous memory: stop"); return; }
  uint8_t *cpu = static_cast<uint8_t *>(fMem->getBytesNoCopy());
  const uint64_t pa = fMem->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
  if (!cpu || !pa || (pa & 0xfff)) { note("GPUTEST: memory not usable (cpu %p, pa %#llx): stop", cpu, pa); return; }
  bzero(cpu, 6 * 4096);
  auto page = [&](unsigned i) { return reinterpret_cast<volatile uint64_t *>(cpu + i * 4096); };
  auto phys = [&](unsigned i) { return pa + i * 4096ull; };
  const uint64_t va = 0x1000000;      // job at va, data at va + 0x1000
  page(0)[(va >> 39) & 511] = phys(1) | 3;
  page(1)[(va >> 30) & 511] = phys(2) | 3;
  page(2)[(va >> 21) & 511] = phys(3) | 3;
  // L3 pages as io-pgtable-arm makes them for IOMMU_READ|WRITE|CACHE|NOEXEC: page, attr index 1, AP unprivileged, SH_IS, AF, nG, XN
  const uint64_t attrs = 3 | (1ull << 2) | (1ull << 6) | (3ull << 8) | (1ull << 10) | (1ull << 11) | (3ull << 53);
  page(3)[((va >> 12) & 511) + 0] = phys(4) | attrs;
  page(3)[((va >> 12) & 511) + 1] = phys(5) | attrs;
  volatile uint32_t *data = reinterpret_cast<volatile uint32_t *>(page(5));
  data[0] = 0x11111111;
  // Write Value job (v9: header 32 bytes, payload at +32: address, type 6 = Immediate 32, value)
  auto job = [&](uint64_t target, uint32_t value) {
    volatile uint32_t *j = reinterpret_cast<volatile uint32_t *>(page(4));
    for (unsigned i = 0; i < 32; i++) j[i] = 0;
    j[4] = 1u | (2u << 1) | (1u << 16);      // is 64-bit, type Write value, index 1
    j[8] = uint32_t(target); j[9] = uint32_t(target >> 32);
    j[10] = 6;
    j[12] = value; j[13] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
  };
  // 3. address space 0 (panfrost_mmu_enable), 48-bit input (MMU_FEATURES 0x2830: va 48, pa 40)
  const uint64_t mair = 0x44ull | (0xffull << 8) | (0x04ull << 16) | (0xf4ull << 24);
  const uint64_t memattr = memattrFromMair(mair);
  const uint64_t transcfg = (2ull << 24) | (1ull << 30) | 6 | ((55ull - 48) << 6);    // PTW_MEMATTR_WB, PTW_RA, AARCH64_4K, INA_BITS
  const uint32_t as = 0x2400;
  m.write(as + 0x00, uint32_t(phys(0))); m.write(as + 0x04, uint32_t(phys(0) >> 32));
  m.write(as + 0x08, uint32_t(memattr)); m.write(as + 0x0c, uint32_t(memattr >> 32));
  m.write(as + 0x30, uint32_t(transcfg)); m.write(as + 0x34, uint32_t(transcfg >> 32));
  m.write(as + 0x18, 1);      // UPDATE
  if (!m.wait(as + 0x28, 1, 0, 100000)) { note("GPUTEST: AS0 stays ACTIVE after UPDATE (STATUS %#x): stop", m.read(as + 0x28)); return; }
  note("mmu: AS0 set: tables at %#llx, memattr %#llx, transcfg %#llx", phys(0), memattr, transcfg);
  // 4. the job on JS1 (panfrost_job_hw_submit): config = AS 0, thread priority 8, clean+invalidate at start and end
  auto run = [&](uint32_t jobsBefore) {
    const uint32_t js = 0x1800 + 1 * 0x80;
    m.write(js + 0x40, uint32_t(va)); m.write(js + 0x44, uint32_t(va >> 32));
    m.write(js + 0x50, m.read(0x100)); m.write(js + 0x54, 0);
    m.write(js + 0x58, 0 | (8u << 16) | (3u << 8) | (3u << 12));
    m.write(js + 0x60, 1);      // START
    return waitFor(fJobCount, jobsBefore + 1, 100000);
  };
  job(va + 0x1000, 0xC0FFEE30);
  const bool came = run(0);
  const volatile uint32_t *hdr = reinterpret_cast<volatile uint32_t *>(page(4));
  note("job: interrupt %s (count %u, JOB status %#x), JS1 STATUS %#x, job exception status %#x, MMU count %u", came ? "came" : "did NOT come",
       fJobCount, fJobStat, m.read(0x1800 + 0x80 + 0x24), hdr[0], fMmuCount);
  if (data[0] != 0xC0FFEE30) {
    note("GPUTEST: FAILED, data word %#x (want 0xc0ffee30); fault status %#x address %#llx", data[0], fFaultStatus, fFaultAddress);
    return;
  }
  note("GPUTEST: MMU PASSED: the GPU wrote %#x through its own page tables (job done bit %s)", data[0], fJobStat & 2 ? "set" : "NOT set");
  // 5. a write to an unmapped address must fault there
  const uint64_t hole = va + 0x5000;
  const uint32_t jobsBefore = fJobCount, faultsBefore = fMmuCount;
  job(hole, 0xDEADBEEF);
  run(jobsBefore);
  waitFor(fMmuCount, faultsBefore + 1, 100000);
  note("fault: MMU interrupts %u (status %#x), AS0 fault status %#x at %#llx (want %#llx), JS1 STATUS %#x, job interrupts %u (status %#x)",
       fMmuCount, fMmuStat, fFaultStatus, fFaultAddress, hole, m.read(0x1800 + 0x80 + 0x24), fJobCount, fJobStat);
  const bool faultRight = fMmuCount > faultsBefore && fFaultAddress == hole;
  // the faulted address space and job are cleared by a soft reset; everything masked first
  m.write(0x2008, 0); m.write(0x1008, 0); m.write(0x28, 0);
  m.write(0x24, 0xffffffff); m.write(0x30, 1);
  const bool reset = m.wait(0x20, 1u << 8, 1u << 8, 10000);
  m.write(0x24, 0xffffffff); m.write(0x1004, 0xffffffff); m.write(0x2004, 0xffffffff);
  note("GPUTEST: fault test %s; GPU soft reset afterwards %s; interrupts masked, GPU left idle", faultRight ? "PASSED" : "FAILED",
       reset ? "done" : "did NOT complete");
}
