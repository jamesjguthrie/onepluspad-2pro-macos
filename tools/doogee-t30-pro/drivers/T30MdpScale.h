// SPDX-License-Identifier: BSD-2-Clause-Patent
// The MT6789 picture unit's scaler (T30MdpUnit.h): which source columns a strip of the enlarged picture needs, and where its first pixel lies.
// Output pixel i has its centre at source position (i + 1/2) * in / out - 1/2. The scaler counts in 1/32768 of a source pixel: position = whole + part / 32768 + i * step / 32768.
// Every strip's start is worked out from the picture's beginning, never from the strip before: a rounded step cannot add up from strip to strip.
#ifndef T30_MDP_SCALE_H
#define T30_MDP_SCALE_H
#include <stdint.h>

namespace t30mdp {
struct ScaleStrip {
  uint32_t in, inWidth;             // source columns; `in` is even
  uint32_t whole, part;             // the first output pixel, counted from the first column that is left after the cut; whole: 16 bits, 0xffff = -1
  uint32_t flags;                   // for the scaler's +0x8: bit 11 = two more columns on the left, only for the colours' prefilter, cut off behind it; 12 = the last column has an odd number: whole pairs; 13 = not the last strip
};
static constexpr uint32_t kScaleFlags = 7u << 11, kScaleOne = 32768, kScaleRoom = 544;      // kScaleRoom: columns its line memory holds

static inline int64_t scalePlace(uint32_t i, uint32_t in, uint32_t out)      // in 1/32768, rounded to the nearest
{
  const int64_t n = (int64_t(2) * i + 1) * in * kScaleOne - int64_t(out) * kScaleOne;      // over 2 * out; can be a little below 0
  const int64_t d = int64_t(2) * out;
  return n >= 0 ? (n + d / 2) / d : -((-n + d / 2) / d);
}
static inline uint32_t scaleStep(uint32_t in, uint32_t out) { return static_cast<uint32_t>((uint64_t(in) * kScaleOne + out / 2) / out); }
static inline bool scaleSound(uint32_t in, uint32_t out) { return in >= 64 && in <= out && out <= 4096 && uint64_t(in) * 4 >= out; }

// Output columns x .. x + w - 1 of `out`, from `in` source columns.
static inline ScaleStrip scaleStrip(uint32_t x, uint32_t w, uint32_t in, uint32_t out)
{
  const int64_t from = scalePlace(x, in, out);
  const int64_t first = from >= 0 ? from / kScaleOne : -1, last = scalePlace(x + w - 1, in, out) / kScaleOne;
  ScaleStrip s = {};
  int64_t a = first - 3; if (a < 0) a = 0;
  a &= ~int64_t(1);
  const bool cut = a >= 2; if (cut) a -= 2;                            // two more for the prefilter
  int64_t b = last + 5; b += !(b & 1);                                 // the last one, an odd number: whole pairs
  if (b > int64_t(in) - 1) b = int64_t(in) - 1;
  s.in = static_cast<uint32_t>(a); s.inWidth = static_cast<uint32_t>(b - a + 1);
  const int64_t place = from - (a + (cut ? 2 : 0)) * int64_t(kScaleOne);
  s.part = static_cast<uint32_t>(place & (kScaleOne - 1)); s.whole = static_cast<uint32_t>((place - s.part) / kScaleOne) & 0xffff;
  s.flags = (cut ? 1u << 11 : 0) | (b & 1 ? 1u << 12 : 0) | (x + w < out ? 1u << 13 : 0);
  return s;
}
}
#endif
