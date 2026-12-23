// SPDX-License-Identifier: BSD-2-Clause-Patent
// hash.h   the checksums an HEVC stream carries for its own pictures (SEI "decoded picture hash", H.265 D.3.19) against decoded planes
#pragma once
#include <CommonCrypto/CommonDigest.h>
#include <stdint.h>
#include <string.h>
#include <vector>
struct PictureHash { int type = -1; uint8_t value[3][16]; };      // 0 MD5, 1 CRC, 2 checksum; -1: the stream has none
inline PictureHash hevcHash(const uint8_t *d, size_t n)      // of one access unit
{
  PictureHash h;
  for (size_t i = 0; i + 5 < n; i++) {
    if (d[i] || d[i + 1] || d[i + 2] != 1) continue;
    const uint32_t type = d[i + 3] >> 1 & 63; i += 2;
    if ((type != 40 && type != 39) || (d[i + 1] & 1) || d[i + 2] >> 3) continue;
    std::vector<uint8_t> b; for (size_t k = i + 3, z = 0; k < n; k++) { if (z >= 2 && d[k] == 3) { z = 0; continue; } if (z >= 2 && d[k] == 1) { b.resize(b.size() - 2); break; } z = d[k] ? 0 : z + 1; b.push_back(d[k]); }
    for (size_t k = 0; k + 2 < b.size() && b[k] != 0x80;) {
      size_t kind = 0, size = 0;
      while (k < b.size() && b[k] == 255) { kind += 255; k++; } if (k < b.size()) kind += b[k++];
      while (k < b.size() && b[k] == 255) { size += 255; k++; } if (k < b.size()) size += b[k++];
      if (kind == 132 && type == 40 && size && k + size <= b.size() && b[k] < 3) {
        const size_t one = b[k] == 0 ? 16 : b[k] == 1 ? 2 : 4;
        if (size >= 1 + 3 * one) { h.type = b[k]; for (size_t c = 0; c < 3; c++) memcpy(h.value[c], &b[k + 1 + c * one], one); }
      }
      k += size;
    }
  }
  return h;
}
// One plane, samples row by row (8 bits: a byte each, more: two, little endian), without cropping.
inline bool hashIsRight(const PictureHash &h, int plane, const uint8_t *s, uint32_t width, uint32_t height, uint32_t bitDepth)
{
  const uint32_t wide = bitDepth > 8 ? 2 : 1;
  if (h.type == 0) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    unsigned char m[16]; CC_MD5(s, CC_LONG(width * height * wide), m); return !memcmp(m, h.value[plane], 16);
#pragma clang diagnostic pop
  }
  if (h.type == 1) {
    static uint16_t table[256]; if (!table[1]) for (uint32_t i = 0; i < 256; i++) { uint16_t c = uint16_t(i << 8); for (int b = 0; b < 8; b++) c = uint16_t(c & 0x8000 ? c << 1 ^ 0x1021 : c << 1); table[i] = c; }
    uint32_t r = 0xffff;      // as the standard has it: the register starts with ones, the data is followed by 16 zero bits
    const size_t n = size_t(width) * height * wide; for (size_t i = 0; i < n; i++) r = (uint32_t(uint16_t(r << 8)) | s[i]) ^ table[r >> 8 & 255];
    for (int i = 0; i < 2; i++) r = uint32_t(uint16_t(r << 8)) ^ table[r >> 8 & 255];
    return r == uint32_t(h.value[plane][0] << 8 | h.value[plane][1]);
  }
  uint32_t sum = 0;
  for (uint32_t y = 0; y < height; y++) for (uint32_t x = 0; x < width; x++) {
    const uint32_t mask = (x & 255) ^ (y & 255) ^ (x >> 8) ^ (y >> 8); const uint8_t *p = s + (size_t(y) * width + x) * wide;
    sum += p[0] ^ mask; if (wide == 2) sum += p[1] ^ mask;
  }
  const uint8_t *v = h.value[plane]; return sum == (uint32_t(v[0]) << 24 | uint32_t(v[1]) << 16 | uint32_t(v[2]) << 8 | v[3]);
}
