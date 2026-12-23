// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stand-in. The original replays, for tests 3 to 6 of T30VdecTest.h, the register steps that the vendor's library makes for a small clip, recorded in
// an emulator. The recordings are not published. Decoding (T30VdecStream.h, T30HevcHw.h) does not use them.
#pragma once
#include <stdint.h>
#include "T30VdecPicture.h"
namespace t30vdec {
struct Picture { uint32_t first, steps, stream, bytes; uint64_t luma, chroma; };
struct Clip { const char *name; const Step *steps; const Picture *pictures; uint32_t count; const uint8_t *data; };
static constexpr Clip kClips[1] = { { "none", nullptr, nullptr, 0, nullptr } };
}
