// SPDX-License-Identifier: BSD-2-Clause-Patent
// Which clock the GPU gets (T30Gpu.cpp, t30-gpu-mhz). No hardware here: drivers/tests/t30gpuclock-host.cpp runs this file.
// MediaTek's table goes from 1100 MHz @ 900 mV down. Its driver (gpufreq_mt6789.c, __gpufreq_init_opp_table) starts at 1003 MHz for speed grade 1, which this tablet's
// bootloader reports, and at 1100 for every other: so 1003 is allowed for all of them and nothing above it is taken here. The grade itself cannot be read by us: Android gets it from
// the bootloader's list ("segment@78" is a place in that list; the register 0x11C10078 reads 0, metal91). The driver lowers the table's voltages by the chip's own fuses
// (__gpufreq_avs_adjustment): 0x11C105C0 holds what THIS chip needs at 1100 MHz (bits 7:0 in 6.25 mV; bits 18:8 the MHz, which must say 1100). The voltage is never
// raised here: 1003 MHz is taken at the bootloader's 850 mV (table: 856.25) only if the fuse says that even 1100 MHz needs 25 mV less than the PMIC reports. Else 990.
#pragma once
#include <stdint.h>

namespace t30gpuclock {
constexpr uint32_t kSafe = 990, kRated = 1003, kMarginUv = 25000;
struct Step { uint16_t mhz, mv; };
constexpr Step kSteps[] = {{990, 850}, {976, 844}, {962, 832}, {948, 825}, {935, 819}, {921, 813}, {907, 807}};
struct Choice { uint32_t mhz; const char *why; };      // mhz 0: leave the clock alone

static inline uint32_t fuseMhz(uint32_t v) { return v >> 8 & 0x7ff; }
static inline uint32_t fuseUv(uint32_t v) { return (v & 0xff) * 6250; }

// asked: t30-gpu-mhz; mv: VGPU as the PMIC reports it; fuse: the word at 0x11C105C0 (0 if not read)
static inline Choice choose(uint32_t asked, uint32_t mv, uint32_t fuse)
{
  const char *why = "as asked";
  if (asked > kSafe) {
    if (asked != kRated) why = "above 990 only 1003 MHz is allowed";
    else if (fuseMhz(fuse) != 1100 || fuseUv(fuse) < 600000 || fuseUv(fuse) > 900000) why = "the fused voltage is not set or odd";
    else if (mv > 900 || mv * 1000 < fuseUv(fuse) + kMarginUv) why = "the voltage is too low for the fused value";
    else return {kRated, "the fuse allows it at this voltage"};
    asked = kSafe;
  }
  for (const Step &s : kSteps) if (s.mhz == asked) return mv >= s.mv ? Choice{asked, why} : Choice{0, "the voltage is too low"};
  return {0, "not one of Android's steps"};
}
// The cycle counter's answer is whole MHz, rounded down (990 reads 989). 1003 must not be taken for 990; for the old steps +-10 % as before, a miss there means 364 MHz.
static inline bool measuredRight(uint32_t want, uint32_t got) { const uint32_t d = want > kSafe ? 4 : want / 10; return got + d >= want && got <= want + d; }
}
