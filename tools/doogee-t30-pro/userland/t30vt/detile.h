// SPDX-License-Identifier: BSD-2-Clause-Patent
// detile.h   the MT6789 video decoder's pictures -> the rows CoreVideo wants, tile by tile (each is read once, front to back).
// A plane is stored as tiles of 16 bytes x `rows` samples (luma 32, CbCr 16), tile row by tile row. 10 bits: 80 bytes for each 16 x 4 samples, first 16
// bytes with the low two bits, then 4 x 16 bytes with the high eight; written as 16 bits with the sample in the upper ten ('x420'). The low bits lie
// differently with each codec. HEVC: byte x has column x, row r in bits 2r and 2r+1. H.264 (`across`): four samples a byte along the rows, row 0 in bytes 0-3.
#pragma once
#include <arm_neon.h>
#include <stdint.h>
#include <string.h>
#ifndef T30VT_FOUR
#define T30VT_FOUR 1
#endif
struct Plane { const uint8_t *from; uint32_t stored, rows; bool deep, across; };      // stored: samples in a row of tiles
struct Window { uint32_t x, y, width, height; };                              // the part that is shown, in samples of this plane (x and width even for CbCr)

static inline void tileRows8(const uint8_t *t, uint32_t rows, uint8_t *to, size_t stride) { for (uint32_t r = 0; r < rows; r++, to += stride) vst1q_u8(to, vld1q_u8(t + 16 * r)); }
// Four tiles beside each other at once: each row's 64 bytes go out together, so that a line of the cache is written whole and only once in the hand
static inline void fourTiles8(const uint8_t *t, uint32_t rows, uint8_t *to, size_t stride)
{
  const uint8_t *a = t, *b = t + 16 * rows, *c = b + 16 * rows, *d = c + 16 * rows;
  for (uint32_t r = 0; r < rows; r++, to += stride, a += 16, b += 16, c += 16, d += 16) vst1q_u8_x4(to, (uint8x16x4_t{ { vld1q_u8(a), vld1q_u8(b), vld1q_u8(c), vld1q_u8(d) } }));
}
static inline void tileRows10(const uint8_t *t, uint32_t rows, uint8_t *to, size_t stride)
{
  const uint8x16_t top = vdupq_n_u8(0xc0);
  for (uint32_t b = 0; b < rows; b += 4, t += 80, to += 4 * stride) {
    const uint8x16_t low = vld1q_u8(t);
    vst2q_u8(to, (uint8x16x2_t{ { vshlq_n_u8(low, 6), vld1q_u8(t + 16) } }));
    vst2q_u8(to + stride, (uint8x16x2_t{ { vandq_u8(vshlq_n_u8(low, 4), top), vld1q_u8(t + 32) } }));
    vst2q_u8(to + 2 * stride, (uint8x16x2_t{ { vandq_u8(vshlq_n_u8(low, 2), top), vld1q_u8(t + 48) } }));
    vst2q_u8(to + 3 * stride, (uint8x16x2_t{ { vandq_u8(low, top), vld1q_u8(t + 64) } }));
  }
}
static inline void tileRows10Across(const uint8_t *t, uint32_t rows, uint8_t *to, size_t stride)
{
  static const uint8_t which[16] = { 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3 }; static const int8_t left[16] = { 6, 4, 2, 0, 6, 4, 2, 0, 6, 4, 2, 0, 6, 4, 2, 0 };
  const uint8x16_t top = vdupq_n_u8(0xc0), first = vld1q_u8(which), four = vdupq_n_u8(4); const int8x16_t shift = vld1q_s8(left);
  for (uint32_t b = 0; b < rows; b += 4, t += 80) {
    const uint8x16_t low = vld1q_u8(t); uint8x16_t from = first;
    for (uint32_t r = 0; r < 4; r++, to += stride, from = vaddq_u8(from, four)) vst2q_u8(to, (uint8x16x2_t{ { vandq_u8(vshlq_u8(vqtbl1q_u8(low, from), shift), top), vld1q_u8(t + 16 + 16 * r) } }));
  }
}
static inline void tileRows(const Plane &p, const uint8_t *t, uint8_t *to, size_t stride) { if (!p.deep) tileRows8(t, p.rows, to, stride); else if (p.across) tileRows10Across(t, p.rows, to, stride); else tileRows10(t, p.rows, to, stride); }
static void detile(const Plane &p, const Window &w, uint8_t *to, size_t stride)
{
  if (!w.width || !w.height) return;
  const uint32_t wide = p.deep ? 2 : 1, tileBytes = p.rows * (p.deep ? 20 : 16), across = p.stored / 16; alignas(16) uint8_t part[32 * 32];
  for (uint32_t ty = w.y / p.rows; ty * p.rows < w.y + w.height; ty++) for (uint32_t tx = w.x / 16; tx * 16 < w.x + w.width; tx++) {
    if (T30VT_FOUR && !p.deep && tx * 16 >= w.x && tx * 16 + 64 <= w.x + w.width && ty * p.rows >= w.y && (ty + 1) * p.rows <= w.y + w.height) {
      fourTiles8(p.from + (size_t(ty) * across + tx) * tileBytes, p.rows, to + size_t(ty * p.rows - w.y) * stride + (tx * 16 - w.x), stride); tx += 3; continue;
    }
    const uint8_t *t = p.from + (size_t(ty) * across + tx) * tileBytes; const uint32_t x = tx * 16, y = ty * p.rows;
    if (x >= w.x && x + 16 <= w.x + w.width && y >= w.y && y + p.rows <= w.y + w.height) {
      uint8_t *o = to + size_t(y - w.y) * stride + size_t(x - w.x) * wide;
      tileRows(p, t, o, stride);
      continue;
    }
    tileRows(p, t, part, 32);      // a tile at the edge: only its visible part
    const uint32_t x0 = x < w.x ? w.x - x : 0, x1 = x + 16 > w.x + w.width ? w.x + w.width - x : 16, y0 = y < w.y ? w.y - y : 0, y1 = y + p.rows > w.y + w.height ? w.y + w.height - y : p.rows;
    for (uint32_t r = y0; r < y1; r++) memcpy(to + size_t(y + r - w.y) * stride + size_t(x + x0 - w.x) * wide, part + r * 32 + x0 * wide, size_t(x1 - x0) * wide);
  }
}
