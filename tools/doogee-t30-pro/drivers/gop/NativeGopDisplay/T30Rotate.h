// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30 rotate=90 in 16x16 tiles: panel (px, py) = landscape (y = W-1-px, x = py). Source rows are read 64 bytes at a time (one cache
// line), each panel row gets whole 64-byte runs written as 8-byte pairs (no FP/NEON in the kernel), aligned to 16 panel pixels.
#pragma once
#include <stdint.h>
#include <string.h>
namespace t30rot {
inline void rotate90Tiled(uint8_t *portrait, uint64_t prow, const uint8_t *land, uint64_t lrow, int32_t W, int32_t x0, int32_t x1,
                          int32_t y0, int32_t y1)
{
    const int32_t p0 = W - y1, p1 = W - y0;      // panel columns this band covers
    alignas(16) uint32_t tile[16][16];
    for (int32_t py0 = x0; py0 < x1; py0 += 16) {
        const int32_t rows = x1 - py0 < 16 ? x1 - py0 : 16;
        for (int32_t pc = p0; pc < p1;) {
            int32_t n = 16 - (pc & 15);
            if (n > p1 - pc) n = p1 - pc;
            for (int32_t k = 0; k < n; k++) {
                const uint32_t *s = reinterpret_cast<const uint32_t *>(land + uint64_t(W - 1 - pc - k) * lrow) + py0;
                for (int32_t i = 0; i < rows; i++) tile[i][k] = s[i];
            }
            for (int32_t i = 0; i < rows; i++) {
                uint8_t *d = portrait + uint64_t(py0 + i) * prow + uint64_t(pc) * 4;
                if (n == 16 && !(reinterpret_cast<uintptr_t>(d) & 15)) {
                    volatile uint64_t *d64 = reinterpret_cast<volatile uint64_t *>(d);
                    const uint64_t *t = reinterpret_cast<const uint64_t *>(tile[i]);
                    for (int j = 0; j < 8; j += 2) { d64[j] = t[j]; d64[j + 1] = t[j + 1]; }
                } else {
                    volatile uint32_t *d32 = reinterpret_cast<volatile uint32_t *>(d);
                    for (int32_t k = 0; k < n; k++) d32[k] = tile[i][k];
                }
            }
            pc += n;
        }
    }
}
}
