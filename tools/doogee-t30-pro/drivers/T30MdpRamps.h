// SPDX-License-Identifier: BSD-2-Clause-Patent
// The test picture for the picture unit's scaler (T30MdpTest.h, stage 9). What a filter makes of noise cannot be foretold; of even ramps and of even squares it can, whatever
// the filter: a ramp of 4 levels a pixel shows the place of each output pixel to about a quarter of a source pixel, and a step where two strips meet.
// Five bands of rows: 0 grey ramps along x; 1 grey ramps along y; 2 and 3 the same with each colour at another place (the scaler keeps colours at half the width);
// 4 squares of 40 x 40 pixels, each with a colour of its own.
#ifndef T30_MDP_RAMPS_H
#define T30_MDP_RAMPS_H
#include "T30MdpScale.h"

namespace t30mdp {
struct Ramps {
  static constexpr uint32_t kBands = 5, kSquare = 40, kPeriod = 120, kAway = 6, kAwayColour = 10;      // source pixels from a turning point, an edge or a band's end that are not judged; colours reach further: half the width, six taps, and made smooth before
  static constexpr uint32_t kShift[3] = { 0, 60, 30 };      // where the three colours' ramps begin in bands 2 and 3: the first two run against each other
  uint32_t width, height, outWidth, outHeight;
  uint32_t band(uint32_t y) const { const uint32_t b = y * kBands / height; return b < kBands ? b : kBands - 1; }
  static uint32_t wave(uint32_t p) { p %= kPeriod; return 8 + 4 * (p < kPeriod / 2 ? p : kPeriod - p); }
  static uint32_t square(uint32_t x, uint32_t y) { uint32_t n = (y / kSquare * 131 + x / kSquare) * 0x9e3779b1u; return (n ^ n >> 13) & 0xffffff; }
  uint32_t pixel(uint32_t x, uint32_t y) const
  {
    const uint32_t b = band(y), p = b & 1 ? y : x;
    if (b == 4) return square(x, y);
    return b < 2 ? wave(p) * 0x10101u : wave(p + kShift[0]) | wave(p + kShift[1]) << 8 | wave(p + kShift[2]) << 16;
  }
  // What output pixel (x, y) has to hold, in 1/256 of a level for each colour; false: not judged. slope: how the colour changes along the ramp, +-1.
  // edge: near the picture's border, where the filter needs pixels that are not there (taken to be the last ones again).
  bool want(uint32_t x, uint32_t y, int32_t v[3], int32_t slope[3], uint32_t &b, bool &edge) const
  {
    const int64_t sx = scalePlace(x, width, outWidth), sy = scalePlace(y, height, outHeight);
    const uint32_t row = sy < 0 ? 0 : static_cast<uint32_t>(sy / kScaleOne), column = sx < 0 ? 0 : static_cast<uint32_t>(sx / kScaleOne);
    b = band(row);
    const uint32_t away = b < 2 ? kAway : kAwayColour;
    const bool top = row < away, bottom = row + away >= height;
    if (band(top ? 0 : row - away) != b || band(bottom ? height - 1 : row + away) != b) return false;
    edge = top || bottom || column < away || column + away >= width;
    if (b == 4) {
      const uint32_t cx = column % kSquare, cy = row % kSquare;
      if ((cx < away && column >= away) || (cx >= kSquare - away && column + away < width) || (cy < away && !top) || (cy >= kSquare - away && !bottom)) return false;
      const uint32_t c = square(column, row);
      for (uint32_t i = 0; i < 3; i++) { v[i] = static_cast<int32_t>((c >> i * 8 & 255) << 8); slope[i] = 0; }
      return true;
    }
    const uint32_t at = b & 1 ? row : column; const int64_t place = b & 1 ? sy : sx;
    for (uint32_t i = 0; i < 3; i++) {
      const uint32_t half = kPeriod / 2, begin = b < 2 ? 0 : kShift[i], in = (at + begin) % half;
      if (in < away || in >= half - away) return false;
      const bool up = (at + begin) % kPeriod < half; const int32_t part = static_cast<int32_t>((place - int64_t(at) * kScaleOne) * 1024 / kScaleOne);
      slope[i] = up ? 1 : -1;
      v[i] = static_cast<int32_t>(wave(at + begin) << 8) + slope[i] * part;
    }
    return true;
  }
};
}
#endif
