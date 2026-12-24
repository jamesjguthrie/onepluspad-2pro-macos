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

// H.264 (7.4.1.2.3): each unit holds one frame or both fields of one, with what stands in front of it. Which field belongs to which needs the headers.
#include <memory>
#include "../../drivers/T30H264.h"
inline std::vector<std::pair<size_t, size_t>> h264Units(const uint8_t *d, size_t n)
{
  std::vector<std::pair<size_t, size_t>> out; size_t from = 0, cut = 0; bool any = false, picture = false, open = false;      // open: something behind the last slice may belong to the next picture, from `cut` on
  auto headers = std::make_unique<t30h264::Headers>(); auto p = std::make_unique<t30h264::Picture>();
  for (size_t i = 0; i + 4 < n; i++) {
    if (d[i] || d[i + 1] || d[i + 2] != 1) continue;
    const size_t at = i && !d[i - 1] ? i - 1 : i; size_t e = i + 3; while (e + 3 <= n && (d[e] || d[e + 1] || d[e + 2] != 1)) e++;
    const size_t next = e + 3 <= n ? e : n; e = next; while (e > i + 3 && !d[e - 1]) e--;
    const uint32_t type = d[i + 3] & 31; const bool slice = type == 1 || type == 2 || type == 5;
    if (!any) { from = at; any = true; }
    if (e > i + 3) {
      const t30h264::Result r = headers->feed(d + i + 3, uint32_t(e - i - 3), *p); if (r == t30h264::kOk) headers->release(p->slot);
      if (slice) {
        const bool begins = r == t30h264::kOk ? !p->secondField : r != t30h264::kLaterSlice && r != t30h264::kNotAPicture && d[i + 4] >> 7;
        if (begins && picture) { out.push_back({ from, open ? cut : at }); from = open ? cut : at; }
        picture = true; open = false;
      } else if (picture && !open && (type >= 6 && type <= 9)) { open = true; cut = at; }
    }
    i = next - 1;
  }
  if (any) out.push_back({ from, n });
  return out;
}
