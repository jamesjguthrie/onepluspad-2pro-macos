// SPDX-License-Identifier: BSD-2-Clause-Patent
// units.h   splits an HEVC Annex B stream into access units (H.265 7.4.2.4.4): each has at most one picture, its parameter sets in front.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <utility>
#include <vector>
inline std::vector<std::pair<size_t, size_t>> hevcUnits(const uint8_t *d, size_t n)      // [from, to) of each unit
{
  std::vector<std::pair<size_t, size_t>> out; size_t from = 0; bool any = false, picture = false;
  for (size_t i = 0; i + 5 < n; i++) {
    if (d[i] || d[i + 1] || d[i + 2] != 1) continue;
    const size_t at = i && !d[i - 1] ? i - 1 : i; const uint32_t type = d[i + 3] >> 1 & 63; const bool slice = type < 32, base = !(d[i + 3] & 1) && !(d[i + 4] >> 3);
    if (!any) { from = at; any = true; }
    else if (picture && base && ((slice && d[i + 5] >> 7) || (type >= 32 && type <= 35) || type == 39 || (type >= 41 && type <= 44) || (type >= 48 && type <= 55))) { out.push_back({ from, at }); from = at; picture = false; }
    picture |= slice && base; i += 2;
  }
  if (any) out.push_back({ from, n });
  return out;
}
