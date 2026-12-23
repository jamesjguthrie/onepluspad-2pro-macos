// SPDX-License-Identifier: BSD-2-Clause-Patent
// The DRAM data rate of the MT6789 in MT/s, from the running DDRPHY settings (Android's DT, dramc@10230000, fmeter_version 1).
// read(area, offset): area 0 = DDRPHY NAO (0x10236000), 1 = DDRPHY AO (0x10238000). Reads only.
#pragma once
#include <stdint.h>

struct T30DramRate { uint32_t rate, level, pll; };      // MT/s as the PLL's settings give it (0: unknown), settings row 0-3, PLL 0-1

template <class Read> T30DramRate t30DramRate(Read read)
{
  const uint32_t now = read(0, 0x50c);
  T30DramRate r = { 0, now >> 16 & 3, now >> 8 & 1 };
  const uint32_t at = r.level * 0x700;
  if (at + 0xb74 >= 0x2000) return r;                   // row 3 would end past the block
  const uint32_t pcw = read(1, at + (r.pll ? 0x724 : 0x704)) >> 16, div = read(1, at + (r.pll ? 0x728 : 0x708)),
                 feedback = read(1, at + 0x70c) >> 6 & 1, halved = read(1, at + 0x744) >> 8 & 1, open = read(1, at + 0x870),
                 by4 = read(1, at + 0x874) >> 2 & 1, by2 = read(1, at + 0x8b4) >> 1 & 1, command4 = read(1, at + 0xb74) >> 2 & 1;
  uint32_t v = (52u >> (div >> 18 & 3)) * (pcw >> 7);
  v = v >> (div & 7) >> 1 >> by4 >> halved >> by2 << feedback;
  if (open >> 20 & 3) v >>= command4 ? 2 : 1;           // the open-loop modes of the slowest rows
  r.rate = v;
  return r;
}
