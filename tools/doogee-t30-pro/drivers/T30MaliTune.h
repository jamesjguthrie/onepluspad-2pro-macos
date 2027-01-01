// SPDX-License-Identifier: BSD-2-Clause-Patent
// The GPU's four configuration registers (kern.t30_gpu_tune): what the chip starts with, and other values for trials.
// They are written between the soft reset and the L2's power-on, the only time they may change. Without a switch nothing is written.
// f00 job manager, f04 shader cores, f08 tiler, f0c L2 and MMU (bits 24-27: limits on outstanding reads and writes).
#pragma once
#include <stdint.h>

// Regs: read(offset), write(offset, value)
template <class Regs> struct T30MaliTuneT {
  static constexpr unsigned kCount = 4;
  static constexpr uint32_t kReg[kCount] = {0xf00, 0xf04, 0xf08, 0xf0c};
  uint32_t found[kCount] = {}, now[kCount] = {}, want[kCount] = {};
  bool set[kCount] = {};
  bool pending = false;      // changed; the next moment without a running chain resets the GPU

  void apply(Regs &r)      // the GPU just reset, everything off
  {
    for (unsigned i = 0; i < kCount; i++) {
      found[i] = r.read(kReg[i]);
      if (set[i]) r.write(kReg[i], want[i]);
      now[i] = r.read(kReg[i]);
    }
    pending = false;
  }

  static int digit(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
  // "f0c=1234abcd" (hexadecimal, 1 to 8 digits), "f0c=-" as the chip starts, "-" all four. Anything else changes nothing
  bool parse(const char *s)
  {
    if (s[0] == '-' && !s[1]) { for (bool &b : set) b = false; pending = true; return true; }
    uint32_t reg = 0, v = 0; unsigned n = 0;
    for (; n < 3; n++) { const int d = digit(s[n]); if (d < 0) return false; reg = reg << 4 | uint32_t(d); }
    if (s[3] != '=') return false;
    unsigned i = 0; while (i < kCount && kReg[i] != reg) i++;
    if (i == kCount) return false;
    s += 4;
    if (s[0] == '-' && !s[1]) { set[i] = false; pending = true; return true; }
    for (n = 0; s[n]; n++) { const int d = digit(s[n]); if (d < 0 || n == 8) return false; v = v << 4 | uint32_t(d); }
    if (!n) return false;
    want[i] = v; set[i] = true; pending = true; return true;
  }
  // "f00 0 -> 0, ..." with * behind values of ours; out holds at least 128 bytes
  void print(char *out) const
  {
    auto hex = [&](uint32_t v) { char b[8]; int n = 0; do { b[n++] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v); while (n) *out++ = b[--n]; };
    for (unsigned i = 0; i < kCount; i++) {
      if (i) { *out++ = ','; *out++ = ' '; }
      hex(kReg[i]); *out++ = ' '; hex(found[i]); *out++ = '>'; hex(now[i]); if (set[i]) *out++ = '*';
    }
    if (pending) for (const char *t = " (pending)"; *t; t++) *out++ = *t;
    *out = 0;
  }
};

// Read-only window on the blocks that set the pace between GPU and memory (kern.t30_peek): always powered ones, and the GPU's own
// top block, which T30Gpu leaves on. The memory's protection unit and the DRAM's own controller are left out on purpose.
struct T30Peek {
  static constexpr uint32_t kPage[] = {0x10000000, 0x10001000, 0x10006000, 0x1000c000, 0x10012000, 0x1020e000, 0x10215000, 0x10219000, 0x1021c000, 0x10235000, 0x10245000, 0x13fbf000};
  static bool allowed(uint64_t a) { if (a & 3) return false; for (uint32_t p : kPage) if ((a & ~0xfffull) == p) return true; return false; }
};
