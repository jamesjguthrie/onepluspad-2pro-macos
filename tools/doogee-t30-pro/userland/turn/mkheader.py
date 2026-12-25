# SPDX-License-Identifier: MIT
# mkheader.py TRACE OUT   drivers/T30MaliTurn.h from PanVK's own trace of turnbench's fastest variant (the shader's bytes) and pack.c's words
import re, sys
t = open(sys.argv[1]).read(); s = t[t.index('\nShader 0x'):]
b = bytearray()
for l in s.splitlines()[2:]:
    m = re.match(r'((?:[0-9a-f]{2} ){8}) ', l)
    if not m: break
    b += bytes.fromhex(m[1].replace(' ', ''))
assert len(b) == 147 * 8 and b[-1] == 0x78, len(b)
b += bytes(1280 - len(b))
w = [int.from_bytes(b[i:i + 4], 'little') for i in range(0, len(b), 4)]
rows = '\n'.join('  ' + ' '.join('0x%08x,' % x for x in w[i:i + 8]) for i in range(0, len(w), 8))
open(sys.argv[2], 'w').write('''// SPDX-License-Identifier: MIT
// The GPU job that turns a landscape picture onto the portrait panel: panel (px, py) = landscape (py, height - 1 - px), 32 bits a pixel,
// both linear, alpha set to 0xff. Made by userland/turn/mkheader.py: the shader is userland/turn/turn.comp (4x4 pixels a thread, squares
// of 64) as Mesa's compiler (panfrost, MIT) builds it for the Mali-G57, the descriptors are what PanVK gives that dispatch (checked with
// Mesa's decoder, userland/turn/check.sh). No kernel headers: the same code runs in userland/turn/turnraw.c.
#pragma once
#include <stdint.h>
namespace t30turn {
static constexpr uint32_t kShader[%d] = {
%s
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
''' % (len(w), rows))
