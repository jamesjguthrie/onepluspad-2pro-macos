// SPDX-License-Identifier: BSD-2-Clause-Patent
// tiles.h   the pictures as the MT6789's video decoder writes them -> rows
#pragma once
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <vector>
// One plane out of its tiles, 16 bytes x `rows` each, tile row by tile row.
static void untile8(const uint8_t *from, uint32_t width, uint32_t height, uint32_t stored, uint32_t rows, std::vector<uint8_t> &out)
{
  out.resize(size_t(width) * height);
  for (uint32_t y = 0; y < height; y++) for (uint32_t x = 0; x < width; x += 16)
    memcpy(&out[size_t(y) * width + x], from + (size_t(y / rows) * (stored / 16) + x / 16) * 16 * rows + (y % rows) * 16, std::min(16u, width - x));
}
// 10 bits: every 16 x 4 samples take 80 bytes: 16 with the low two bits, 64 with the high eight. What is unknown until the tablet has shown it:
// how the low bits lie. mode 0: byte x holds column x, row r in bits 2r (MT2110T); 1: sample by sample along the rows, 4 a byte (MT2110R);
// 2 and 3: the same with the low bits behind the high ones.
static void untile10(const uint8_t *from, uint32_t width, uint32_t height, uint32_t stored, uint32_t rows, int mode, std::vector<uint8_t> &out)
{
  out.resize(size_t(width) * height * 2);
  for (uint32_t y = 0; y < height; y++) for (uint32_t x = 0; x < width; x++) {
    const uint8_t *block = from + (size_t(y / rows) * (stored / 16) + x / 16) * 20 * rows + (y % rows / 4) * 80; const uint32_t r = y & 3, c = x & 15;
    const uint8_t *low = mode < 2 ? block : block + 64, *high = mode < 2 ? block + 16 : block;
    const uint32_t v = uint32_t(high[r * 16 + c]) << 2 | (mode & 1 ? low[r * 4 + c / 4] >> (c % 4 * 2) & 3 : low[c] >> (r * 2) & 3);
    out[(size_t(y) * width + x) * 2] = uint8_t(v); out[(size_t(y) * width + x) * 2 + 1] = uint8_t(v >> 8);
  }
}
