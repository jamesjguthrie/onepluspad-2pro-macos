// SPDX-License-Identifier: BSD-2-Clause-Patent
// How full the battery is. The gauge's coulomb counter carries it from round to round; the voltage, freed of what the current adds to it or takes from it in the cell
// (both ways: + into the battery), only pulls it slowly to the curve. So a cable going in or out does not move it. Without the gauge: the charger's readings alone, as
// before metal100. Whole numbers only, no kernel calls: tests/battery/charge.cpp.
#pragma once
#include <stdint.h>
#include "T30BatteryOcv.h"
namespace t30battery {
constexpr int64_t kFullUah = int64_t(kOcv25[kOcvRows - 1].dod) * 100;      // the curve's depth is in 0.1 mAh
constexpr int64_t kPullUs = 900000000, kPullLowUs = 60000000;              // how slowly the voltage pulls at rest; faster when it says less than 4 %, where the curve is steep and so sure: too much shown there ends in a sudden off
constexpr int64_t kRestUa = 500000;                                        // at this current the voltage counts half: a long load or charge moves it further, over minutes, than the curve's resistance says
constexpr int64_t kMostUa = 8000000;                                       // more than any charge or load here: a counter that runs faster has jumped
constexpr unsigned kHold = 6;                                              // rounds without the gauge (10 s each) before the charger's readings count

inline uint32_t resistance(int32_t ocvMv)      // 0.1 milliohm
{
  const int32_t v = ocvMv * 10;
  for (unsigned i = 0; i < kOcvRows; i++) if (v >= int32_t(kOcv25[i].ocv)) return kOcv25[i].r;
  return kOcv25[kOcvRows - 1].r;
}
inline int64_t chargeAt(int32_t ocvMv)      // uAh left at this open-circuit voltage
{
  const int64_t v = int64_t(ocvMv) * 10;
  if (v >= kOcv25[0].ocv) return kFullUah;
  for (unsigned i = 1; i < kOcvRows; i++) {
    const OcvRow &a = kOcv25[i - 1], &b = kOcv25[i];
    if (v >= b.ocv) return kFullUah - (int64_t(a.dod) * 100 + int64_t(b.dod - a.dod) * 100 * (int64_t(a.ocv) - v) / int64_t(a.ocv - b.ocv));
  }
  return 0;
}
inline int32_t openVoltage(int32_t mv, int64_t ua)      // the terminal voltage without the current's share; the resistance is that at the result, near enough after two rounds
{
  int32_t ocv = mv;
  for (int i = 0; i < 2; i++) ocv = mv - int32_t(ua * resistance(ocv) / 10000000);      // uA x 0.1 mOhm = 0.1 nV
  return ocv;
}

struct Reading {
  bool gauge = false, full = false;      // gauge: ua and uah count. full: the charge has ended at Android's own charge voltage
  int32_t mv = 0;                        // at the battery's terminals, read with the current
  int64_t ua = 0, uah = 0;               // the current and the counter, + into the battery
  uint64_t at = 0;                       // us
};
class Charge {
  int64_t left = 0, counter = 0; uint64_t at = 0;
  unsigned without = 0; bool carried = false /* left and counter are the gauge's */, any = false;
  static int64_t within(int64_t v, int64_t low, int64_t high) { return v < low ? low : v > high ? high : v; }
public:
  int64_t byVoltage = 0;      // uAh, what the voltage alone says: for the log
  unsigned jumps = 0;         // how often the counter was not believed
  int64_t uah() const { return left; }
  uint32_t tenths() const { return uint32_t((left * 1000 + kFullUah / 2) / kFullUah); }
  uint32_t percent() const { return uint32_t((left * 100 + kFullUah / 2) / kFullUah); }
  void step(const Reading &r)
  {
    if (!r.gauge && carried && ++without <= kHold) { if (r.full) left = kFullUah; return; }      // a missed reading: what was known stays; the counter brings the rest later
    byVoltage = chargeAt(openVoltage(r.mv, r.ua));
    if (!r.gauge) { left = any ? (left * 3 + byVoltage) / 4 : byVoltage; carried = false; }
    else if (!carried) { left = byVoltage; carried = true; }
    else {
      const int64_t us = within(int64_t(r.at - at), 0, 3600000000), most = kMostUa * us / 3600000000 + 1000;
      int64_t moved = r.uah - counter;
      if (moved > most || moved < -most) { jumps++; moved = within(r.ua, -kMostUa, kMostUa) * us / 3600000000; }
      left = within(left + moved, 0, kFullUah);
      const int64_t i = within(r.ua, -kMostUa, kMostUa), pull = byVoltage < left && byVoltage < kFullUah / 25 ? kPullLowUs : kPullUs + kPullUs * (i * i / kRestUa) / kRestUa;
      left += (byVoltage - left) * within(us, 0, pull) / pull;
    }
    if (r.gauge) { counter = r.uah; at = r.at; without = 0; }
    if (r.full) left = kFullUah;
    any = true;
  }
};
}
