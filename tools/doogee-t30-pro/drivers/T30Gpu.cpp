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
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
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
  if (mode == 3 && !powered) {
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
      if (mode == 3) { mfg.write(0x8, 1); IODelay(10); }       // MFGCFG CG CLR: bg3d clock on
      note("MFGCFG: CG %#x (bg3d %s)", mfg.read(0x0), mfg.read(0x0) & 1 ? "gated" : "running");
      note("Mali: GPU_ID %#x, L2_FEATURES %#x, MMU_FEATURES %#x, AS_PRESENT %#x, JS_PRESENT %#x, GPU_STATUS %#x", mali.read(0x0), mali.read(0x4),
           mali.read(0x14), mali.read(0x18), mali.read(0x1c), mali.read(0x34));
      note("Mali: SHADER_PRESENT %#x, L2_PRESENT %#x, SHADER_READY %#x, L2_READY %#x", mali.read(0x100), mali.read(0x120), mali.read(0x140),
           mali.read(0x160));
      note("GPUTEST: GPU registers read");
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
