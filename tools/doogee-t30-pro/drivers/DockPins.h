// SPDX-License-Identifier: BSD-2-Clause-Patent
// The five pins of the keyboard case, READ ONLY: what each register word means. No kernel calls: tests/pogo-host.cpp.
// Pins: the tablet's overlay (dtbo_2026 entry_00.dts, fragments 19, 21, 23). Register places: pinctrl-mt6789.ko's tables. Docked = GPIO 10 low: extcon-mtk-usb.ko get_is_docking.
#pragma once
#include <stdint.h>

namespace t30usb {

// Words of the GPIO block (0x10005000), which readPins() reads, and of the pull blocks for the pins 0/10 (0x11ea0000) and 34/36/41 (0x11e20000), which only readPulls() reads:
// no driver of ours has ever read 0x11e20000, and that it needs no clock is inferred, not measured. So it is read on request alone, never at a start
struct PinWords {
  uint32_t dir0, dir1, out0, out1, in0, in1, mode0, mode10, mode34, mode41;      // 0x000 0x010 0x100 0x110 0x200 0x210 0x300 0x310 0x340 0x350
  uint32_t pullUpA, pullDownA, pullUpB, pullDownB;                               // 0x11ea00c0 0x11ea0090, 0x11e20150 0x11e20110
};
template <class Gpio> PinWords readPins(Gpio &&g)
{
  PinWords w = {};
  w.dir0 = g(0x000); w.dir1 = g(0x010); w.out0 = g(0x100); w.out1 = g(0x110); w.in0 = g(0x200); w.in1 = g(0x210); w.mode0 = g(0x300); w.mode10 = g(0x310); w.mode34 = g(0x340); w.mode41 = g(0x350);
  return w;
}
template <class PullA, class PullB> void readPulls(PinWords &w, PullA &&a, PullB &&b)
{
  w.pullUpA = a(0x0c0); w.pullDownA = a(0x090); w.pullUpB = b(0x150); w.pullDownB = b(0x110);
}

struct Pin { uint8_t number, mode; bool output, out, in, pullUp, pullDown; };
inline Pin pin(const PinWords &w, unsigned n)
{
  const bool low = n < 32; const uint32_t bit = 1u << n % 32;
  const uint32_t mode = n == 0 ? w.mode0 : n == 10 ? w.mode10 >> 8 : n == 34 ? w.mode34 >> 8 : n == 36 ? w.mode34 >> 16 : w.mode41 >> 4;
  const uint32_t pull = 1u << (n == 0 ? 20 : n == 10 ? 22 : n == 34 ? 0 : n == 36 ? 3 : 6);
  return {static_cast<uint8_t>(n), static_cast<uint8_t>(mode & 15), !!((low ? w.dir0 : w.dir1) & bit), !!((low ? w.out0 : w.out1) & bit), !!((low ? w.in0 : w.in1) & bit),
          !!((low ? w.pullUpA : w.pullUpB) & pull), !!((low ? w.pullDownA : w.pullDownB) & pull)};
}
constexpr uint8_t kDetect = 10, kLid = 0, kEnable = 34, kPower = 36, kSwitch = 41;

inline bool detectValid(const PinWords &w) { const Pin p = pin(w, kDetect); return !p.mode && !p.output; }      // otherwise the pin says nothing about the case
inline bool docked(const PinWords &w) { return detectValid(w) && !pin(w, kDetect).in; }
inline bool lidClosed(const PinWords &w) { const Pin p = pin(w, kLid); return !p.mode && !p.output && !p.in; }
// As the boot loader leaves them (seen on the tablet on 2026-12-29): GPIO, outputs, low, and the pins themselves are low too. Nothing may be switched from any other state
inline bool atRest(const PinWords &w) { static constexpr uint8_t three[] = {kEnable, kPower, kSwitch}; for (uint8_t n : three) { const Pin p = pin(w, n); if (p.mode || !p.output || p.out || p.in) return false; } return true; }

// A level counts only when it has been the same for `long` us; the number of changes seen
struct Steady {
  bool level = false, last = false, known = false; uint64_t since = 0; uint32_t changes = 0;
  bool see(bool now, uint64_t us, uint64_t enough)      // true: the steady level is new
  {
    if (!since || now != last) { last = now; since = us ? us : 1; return false; }
    if (us - since < enough || (known && level == now)) return false;
    if (known) changes++;
    known = true; level = now;
    return true;
  }
};

}  // namespace t30usb
