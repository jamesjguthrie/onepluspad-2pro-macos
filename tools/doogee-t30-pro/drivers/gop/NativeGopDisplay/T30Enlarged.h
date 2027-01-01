// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30: is the picture that the chip's unit has enlarged the frame's? Its filter is not the CPU's (GopScale.h), so equal pixels cannot be asked for. Where the frame is even over
// the widest filter's reach (colours have half the width inside the unit), every filter has to give that same colour: only such points are judged.
#pragma once
#include "GopScale.h"

namespace t30enlarged {
struct Found { unsigned usable, wrong; };
constexpr unsigned kEnough = 400, kAllowed = 2, kTries = 16;      // fewer usable points say nothing (a screen full of text); after so many tries nobody asks any more

// source(x, y): the frame's pixel; shown(x, y): the display's, landscape, width x height of them.
template <class Source, class Shown>
inline Found compare(const gopscale::BaseGeometry &g, int32_t width, int32_t height, Source source, Shown shown)
{
  Found f = {0, 0};
  const int32_t x0 = int32_t(g.source.x), x1 = int32_t(g.source.right()) - 1, y0 = int32_t(g.source.y), y1 = int32_t(g.source.bottom()) - 1;
  for (int32_t y = 7; y < height; y += 32) {
    const gopscale::Axis ay = gopscale::axis(y, int32_t(g.destination.y), int32_t(g.destination.h), y0, int32_t(g.source.h));
    for (int32_t x = 5; x < width; x += 32) {
      const gopscale::Axis ax = gopscale::axis(x, int32_t(g.destination.x), int32_t(g.destination.w), x0, int32_t(g.source.w));
      uint32_t low = 0xffffff, high = 0;
      bool same = true;
      for (int32_t sy = int32_t(ay.lo) - 3; same && sy <= int32_t(ay.hi) + 3; sy++) {
        for (int32_t sx = int32_t(ax.lo) - 7; same && sx <= int32_t(ax.hi) + 7; sx++) {
          const uint32_t v = source(sx < x0 ? x0 : sx > x1 ? x1 : sx, sy < y0 ? y0 : sy > y1 ? y1 : sy);
          uint32_t l = 0, h = 0;
          for (unsigned c = 0; c < 24; c += 8) {
            const uint32_t p = v >> c & 255, a = low >> c & 255, b = high >> c & 255;
            l |= (p < a ? p : a) << c;
            h |= (p > b ? p : b) << c;
          }
          low = l;
          high = h;
          for (unsigned c = 0; c < 24; c += 8) same &= (high >> c & 255) - (low >> c & 255) <= 4;
        }
      }
      if (!same) continue;
      f.usable++;
      const uint32_t v = shown(x, y);
      for (unsigned c = 0; c < 24; c += 8) {
        const uint32_t p = v >> c & 255;
        if (p + 4 < (low >> c & 255) || p > (high >> c & 255) + 4) { f.wrong++; break; }
      }
    }
  }
  return f;
}
} // namespace t30enlarged
