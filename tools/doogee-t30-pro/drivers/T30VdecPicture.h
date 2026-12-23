// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stand-in. The original replays, for tests 3 to 6 of T30VdecTest.h, the register steps that the vendor's library makes for a small clip, recorded in
// an emulator. The recordings are not published. Decoding (T30VdecStream.h, T30HevcHw.h) does not use them.
#pragma once
#define T30VDEC_NO_RECORDINGS 1
#include <stdint.h>
namespace t30vdec {
enum : uint16_t { kPut, kAddress, kChange, kSame, kUntil, kIdle, kStart };
struct Step { uint16_t reg, what; uint32_t value, extra; };      // reg: from 0x16020000
static constexpr uint32_t kPictureWidth = 416, kPictureHeight = 240, kPicturePitch = 448, kPictureRows = 256;
// FNV-1a, 64 bits, of the right picture (ffmpeg's): luma, then CbCr pairs, row by row without padding
static constexpr uint64_t kLumaHash = 0xee638b78fd3de2c2ull, kChromaHash = 0x6af6ff161ad323dfull;
static constexpr Step kPicture[1] = { { 0, kPut, 0, 0 } };      // never run
}
