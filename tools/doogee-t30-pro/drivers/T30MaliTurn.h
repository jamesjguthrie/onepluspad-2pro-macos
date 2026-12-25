// SPDX-License-Identifier: MIT
// The GPU job that turns a landscape picture onto the portrait panel: panel (px, py) = landscape (py, height - 1 - px), 32 bits a pixel,
// both linear, alpha set to 0xff. Made by userland/turn/mkheader.py: the shader is userland/turn/turn.comp (4x4 pixels a thread, squares
// of 64) as Mesa's compiler (panfrost, MIT) builds it for the Mali-G57, the descriptors are what PanVK gives that dispatch (checked with
// Mesa's decoder, userland/turn/check.sh). No kernel headers: the same code runs in userland/turn/turnraw.cpp.
#pragma once
#include <stdint.h>
namespace t30turn {
static constexpr uint32_t kShader[320] = {
  0x00008079, 0x00a8c000, 0x0000817a, 0x00a8c100, 0x11c0c900, 0x00b4c200, 0x19c0c842, 0x00b4c201,
  0x1000c0c8, 0x00b4c371, 0x00004342, 0x00a8c200, 0x19c0c841, 0x00b4c101, 0x108cc040, 0x00b4c001,
  0x19c0c840, 0x00b4c000, 0x00004041, 0x00a8c000, 0x10140037, 0x0090c100, 0x00140077, 0x0090c300,
  0x19c0c842, 0x00b4c201, 0x00004342, 0x00a8c200, 0x19c0c840, 0x00b4c001, 0x00004140, 0x00a8c000,
  0x19c0c840, 0x00b4c001, 0x000a8800, 0x00a0c100, 0x108dc002, 0x00b4c301, 0x00004341, 0x00a8c100,
  0x11c0cf01, 0x00b4c300, 0x1dc0cf01, 0x00b4c404, 0x11c0c944, 0x00b4c401, 0x1143c044, 0x00b4c301,
  0x11c0c901, 0x00b4c401, 0x00000084, 0x0091c600, 0x00000085, 0x0091c700, 0x00000043, 0x0091c500,
  0x00074406, 0x01abc400, 0x00008801, 0x00a8c300, 0x11c0cf03, 0x00b4c800, 0x1dc0cf03, 0x00b4c904,
  0x11c0c949, 0x00b4c901, 0x1148c049, 0x00b4c801, 0x11c0c943, 0x00b4c301, 0x00000043, 0x0091ca00,
  0x00000048, 0x0091cb00, 0x00074a06, 0x01abc800, 0x000000c4, 0x0091c300, 0x1dc00388, 0x00b4ca01,
  0x00004a01, 0x00a8ca00, 0x11c0cf0a, 0x00b4cb00, 0x1dc0cf0a, 0x00b4cc04, 0x11c0c94c, 0x00b4cc01,
  0x114bc04c, 0x00b4cb01, 0x11c0c94a, 0x00b4ca01, 0x00074a06, 0x01abca00, 0x000a88c8, 0x00a0cc70,
  0x00004c41, 0x00a8c100, 0x11c0cf01, 0x00b4cc00, 0x1dc0cf01, 0x00b4cd04, 0x11c0c94d, 0x00b4cd01,
  0x114cc04d, 0x00b4cc01, 0x11c0c941, 0x00b4c101, 0x00000041, 0x0091ce00, 0x0000004c, 0x0091cf00,
  0x00074e46, 0x01abc600, 0x19c0c842, 0x00b4c101, 0x000a8941, 0x00a0c100, 0xfffffc8a, 0x0110c2ff,
  0x00014042, 0x00a8c000, 0x19c0c840, 0x00b4c000, 0x00004041, 0x00a8c000, 0x38000046, 0x08608cf8,
  0x118bc04c, 0x00b4c101, 0x0000004a, 0x0091c600, 0x0000004b, 0x0091c700, 0x78000046, 0x1060b0f8,
  0x118bc070, 0x00b4c201, 0x00000048, 0x0091c600, 0x00000049, 0x0091c700, 0xb8000046, 0x206086f8,
  0x118bc046, 0x00b4c601, 0x38000044, 0x0860b4f8, 0x118bc074, 0x00b4c401, 0x11c0cf00, 0x00b4c500,
  0x1dc0cf00, 0x00b4ca04, 0x11c0c94a, 0x00b4ca01, 0x1145c04a, 0x00b4c501, 0x11c0c900, 0x00b4ca01,
  0x00000086, 0x0091f800, 0x00000087, 0x0091f900, 0x00000045, 0x0091cb00, 0x00074a38, 0x01abca00,
  0x00000041, 0x0091fa00, 0x00000042, 0x0091fb00, 0x00000046, 0x0091fc00, 0x00000044, 0x0091fd00,
  0x0000004a, 0x0091c400, 0x0000004b, 0x0091c500, 0x78000044, 0x00617a08, 0x00008900, 0x00a8c100,
  0x118bc04d, 0x00b4c201, 0x118bc071, 0x00b4c401, 0x118bc047, 0x00b4c501, 0x118bc075, 0x00b4c601,
  0x11c0cf01, 0x00b4c700, 0x1dc0cf01, 0x00b4ca04, 0x11c0c94a, 0x00b4ca01, 0x1147c04a, 0x00b4c701,
  0x11c0c941, 0x00b4c101, 0x00000041, 0x0091ca00, 0x00000047, 0x0091cb00, 0x00074a38, 0x01abca00,
  0x00000042, 0x0091fa00, 0x00000044, 0x0091fb00, 0x00000045, 0x0091fc00, 0x00000046, 0x0091fd00,
  0x0000004a, 0x0091c400, 0x0000004b, 0x1091c500, 0xb8000044, 0x00617a08, 0x1dc04389, 0x00b4c101,
  0x00004100, 0x00a8c100, 0x118bc04e, 0x00b4c201, 0x118bc072, 0x00b4c301, 0x118bc048, 0x00b4c401,
  0x118bc076, 0x00b4c501, 0x11c0cf01, 0x00b4c600, 0x1dc0cf01, 0x00b4c704, 0x11c0c947, 0x00b4c701,
  0x1146c047, 0x00b4c601, 0x11c0c941, 0x00b4c101, 0x00000041, 0x0091ca00, 0x00000046, 0x0091cb00,
  0x00074a38, 0x21abc600, 0x38000046, 0x00614208, 0x000a89c8, 0x00a0c170, 0x00004140, 0x00a8c000,
  0x118bc04f, 0x00b4c101, 0x118bc073, 0x00b4c201, 0x118bc049, 0x00b4c301, 0x118bc077, 0x00b4c401,
  0x11c0cf00, 0x00b4c500, 0x1dc0cf00, 0x00b4c604, 0x11c0c946, 0x00b4c601, 0x1105c046, 0x00b4c501,
  0x11c0c940, 0x00b4c001, 0x00000040, 0x0091c600, 0x00000005, 0x0091c700, 0x00074678, 0x01abc600,
  0x00000041, 0x0091c000, 0x00000002, 0x0091c100, 0x00000003, 0x0091c200, 0x00000004, 0x0091c300,
  0x00000046, 0x0091c400, 0x00000047, 0x0891c500, 0x78000044, 0x78614008, 0x00000000, 0x00000000,
  0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
  0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
  0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
};
struct Params {
  uint64_t src, dst;            // GPU addresses of the first pixels, multiples of 16
  uint32_t srcRow, dstRow;      // bytes a row, multiples of 16
  uint32_t width, height;       // the landscape's, multiples of 64
};
static constexpr uint32_t kRecordBytes = 512;      // one job with its descriptors; its address is a multiple of 128 and the job's own
inline bool fits(const Params &p)
{
  return p.src && p.dst && !((p.src | p.dst | p.srcRow | p.dstRow) & 15) && p.width && p.height && !((p.width | p.height) & 63) &&
         p.width <= 8192 && p.height <= 8192 && p.srcRow >= p.width * 4 && p.dstRow >= p.height * 4 && p.srcRow <= 65536 && p.dstRow <= 65536;
}
// The record at w (seen by the GPU at va) for the shader at `shader`: job header and payload, program, sampler (never used: PanVK's
// default one), thread storage (none), constants, resource table.
inline void build(volatile uint32_t *w, uint64_t va, uint64_t shader, const Params &p)
{
  enum { Program = 128, Sampler = 160, Storage = 192, Constants = 256, Resources = 320 };
  for (unsigned i = 0; i < kRecordBytes / 4; i++) w[i] = 0;
  const auto address = [&](unsigned word, uint64_t a) { w[word] = uint32_t(a); w[word + 1] = uint32_t(a >> 32); };
  w[4] = 0x00010008;                                      // compute job, index 1, nothing before or after it
  w[8] = 0x80000c03;                                      // workgroups of 4 x 4 threads, may be merged
  w[9] = 0x00008001;
  w[10] = p.width / 64 * 16; w[11] = p.height / 64; w[12] = 1;
  w[17] = 7;                                              // constants, in pairs of words
  address(24, (va + Resources) | 4);                      // a table of four
  address(26, va + Program);
  address(28, va + Storage);
  address(30, va + Constants);
  w[Program / 4] = 0x80000018; w[Program / 4 + 1] = 0x0680; address(Program / 4 + 2, shader);
  w[Sampler / 4] = 0x06a99901;
  w[Storage / 4 + 1] = 0x1f;
  address(Constants / 4 + 4, p.src);
  address(Constants / 4 + 6, p.dst);
  w[Constants / 4 + 8] = p.srcRow / 16; w[Constants / 4 + 9] = p.dstRow / 16;
  w[Constants / 4 + 10] = p.height; w[Constants / 4 + 11] = 0xff000000u;
  w[Constants / 4 + 12] = 15; w[Constants / 4 + 13] = 0x3fffffff;
  address(Resources / 4, (va + Sampler) | 1ull << 56); w[Resources / 4 + 2] = 32;
}
}  // namespace t30turn
