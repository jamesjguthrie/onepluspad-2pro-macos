// SPDX-License-Identifier: BSD-2-Clause-Patent
// The battery's percentage (drivers/T30BatteryCharge.h): real lines of 1 Jan 2027, a made-up cell, and bad readings. run.sh
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <algorithm>
#include "T30BatteryCharge.h"
#include "real.h"
using namespace t30battery;
static unsigned checks, bad;
#define CHECK(c, ...) do { checks++; if (!(c)) { bad++; printf("FAILED line %d: %s: ", __LINE__, #c); printf(__VA_ARGS__); puts(""); } } while (0)
static double pc(const Charge &c) { return c.uah() * 100.0 / kFullUah; }
static Reading rd(double s, double ma, double mah, double mv) { Reading r; r.gauge = true; r.mv = int32_t(lround(mv)); r.ua = int64_t(ma * 1000); r.uah = int64_t(mah * 1000); r.at = uint64_t(s * 1e6); return r; }
// the cell: the curve, its resistance times k, a slow part (time constant 200 s), the gauge's errors
struct Cell {
  double left, k = 1.08, slowOhm = 0.025, slow = 0, counter = 0, drift = 1, offset = 0, t = 5;
  double ocv() const { double d = (1 - left / (kFullUah / 1000.0)) * kOcv25[kOcvRows - 1].dod; for (unsigned i = 1; i < kOcvRows; i++) if (d <= kOcv25[i].dod) { auto &a = kOcv25[i - 1], &b = kOcv25[i]; return (a.ocv - (a.ocv - double(b.ocv)) * (d - a.dod) / (b.dod - a.dod)) / 10; } return 3480; }
  void run(double s, double ma) { left = std::clamp(left + ma * s / 3600, 0.0, kFullUah / 1000.0); slow += (ma * slowOhm - slow) * (1 - exp(-s / 200)); counter += ma * s / 3600 * drift; t += s; }
  Reading read(double ma) { return rd(t, ma, counter, ocv() + ma * k * resistance(int32_t(ocv())) / 10000 + slow + offset); }
  double percent() const { return left * 100000 / kFullUah; }
};
int main()
{
  // the curve itself
  CHECK(chargeAt(4385) == kFullUah && chargeAt(4500) == kFullUah && chargeAt(3480) == 0 && chargeAt(3000) == 0 && chargeAt(0) == 0 && chargeAt(-50) == 0, "ends");
  for (int v = 3400; v < 4450; v++) CHECK(chargeAt(v) <= chargeAt(v + 1), "not rising at %d", v);
  for (unsigned i = 0; i < kOcvRows; i++) if (kOcv25[i].ocv % 10 == 0) CHECK(chargeAt(kOcv25[i].ocv / 10) == kFullUah - int64_t(kOcv25[i].dod) * 100, "row %u", i);
  CHECK(openVoltage(3725, -1854000) > 3835 && openVoltage(3725, -1854000) < 3850, "%d", openVoltage(3725, -1854000)); CHECK(openVoltage(3949, 1446400) > 3850 && openVoltage(3949, 1446400) < 3865, "%d", openVoltage(3949, 1446400));
  // real: today. Cable out, in, out with the keyboard on, in: the percent follows the counter; never a jump
  { Charge c; double before = 0, first = 0, c0 = 0, low = 200, high = -1; for (const Real &r : day) { const bool start = &r == day; c.step(rd(r.s, r.ma, r.mah, r.mv)); if (start) { first = before = pc(c); c0 = r.mah; }
      if (r.s >= 3437) { low = std::min(low, pc(c)); high = std::max(high, pc(c)); if (r.s > 3437) CHECK(fabs(pc(c) - before) < 1.0, "jump %.1f -> %.1f at %.0f", before, pc(c), r.s); }
      printf("  day %7.0f s %7.0f mA %d mV: %.1f %%, by voltage %.1f %%\n", r.s, r.ma, r.mv, pc(c), c.byVoltage * 100.0 / kFullUah); before = pc(c); }
    CHECK(low > 38 && high < 48, "%.1f .. %.1f", low, high); CHECK(c.jumps == 0, "%u", c.jumps); CHECK(fabs(pc(c) - first - (day[sizeof(day) / sizeof(*day) - 1].mah - c0) / 77.22) < 6, "%.1f from %.1f", pc(c), first); }
  // real: last night. From full at 02:50 the counter took about 6150 mAh (80 %) in 10.5 hours: about 20 % left
  { Charge c; for (const Real &r : night) c.step(rd(r.s, r.ma, r.mah, r.mv)); printf("  night: %.1f %%\n", pc(c)); CHECK(pc(c) > 17 && pc(c) < 25, "%.1f", pc(c)); }
  // made-up cell: start anywhere, gauge up to 3 % wrong, voltage up to 12 mV wrong, cable in and out at random, rounds missed
  srand(1); double worst = 0, worstStep = 0, at = 0, usual = 0;
  for (int n = 0; n < 400; n++) {
    Cell b; b.left = (5 + rand() % 95) * 77.22; b.drift = 0.97 + rand() % 61 / 1000.0; b.offset = rand() % 25 - 12; Charge c; double ma = -600, was = 0; 
    for (int i = 0; i < 4000; i++) { if (i % 30 == 0) ma = rand() % 2 ? 1400 : -(300 + rand() % 1700); if (b.percent() >= 99) ma = std::min(ma, 0.0); if (b.percent() < 3) ma = std::max(ma, 1400.0);
      b.run(10, ma); Reading r = b.read(ma); if (rand() % 50 == 0) { r.gauge = false; } c.step(r);
      if (i > 180) worst = std::max(worst, fabs(pc(c) - b.percent())); if (i) { if (pc(c) > 12 && was > 12) usual = std::max(usual, fabs(pc(c) - was)); if (fabs(pc(c) - was) > worstStep) { worstStep = fabs(pc(c) - was); at = b.percent(); } } was = pc(c);
      CHECK(c.percent() <= 100 && c.uah() >= 0, "range"); } if (getenv("SHOW")) printf("%d drift %.3f offset %.0f end %.1f true %.1f\n", n, b.drift, b.offset, pc(c), b.percent()); }
  printf("  made-up cell: at most %.1f points wrong after half an hour, at most %.2f points in one round (at %.0f %%), above 12 %%: %.2f\n", worst, worstStep, at, usual); CHECK(worst < 9, "%.1f", worst); CHECK(worstStep < 2, "%.2f", worstStep); CHECK(usual < 0.6, "%.2f", usual);
  // a wrong start comes right within an hour, and the cable does not matter for it
  { Cell b; b.left = 60 * 77.22; Charge c; c.step(rd(5, 0, 0, 4300)); b.counter = 0; CHECK(pc(c) > 90, "%.1f", pc(c)); for (int i = 0; i < 360; i++) { b.run(10, -200); c.step(b.read(-200)); } CHECK(fabs(pc(c) - b.percent()) < 4, "%.1f is %.1f", pc(c), b.percent()); }
  // nearly empty: too much shown comes down within minutes, too little goes up slowly
  { Cell b; b.left = 3 * 77.22; Charge c; c.step(rd(5, 0, 0, 3850)); for (int i = 0; i < 24; i++) { b.run(10, -600); c.step(b.read(-600)); } CHECK(pc(c) < 5, "%.1f", pc(c)); }
  { Cell b; b.left = 9 * 77.22; Charge c; c.step(rd(5, 0, 0, 3300)); for (int i = 0; i < 12; i++) { b.run(10, 0); c.step(b.read(0)); } CHECK(pc(c) < 3, "%.1f", pc(c)); }
  { Cell b; b.left = 3 * 77.22; Charge c; c.step(rd(5, 0, 0, 3300)); for (int i = 0; i < 12; i++) { b.run(10, 0); c.step(b.read(0)); } CHECK(pc(c) < 1, "up only slowly, also below 4 %%: %.1f", pc(c)); }
  // full: 100 at once, and from there it counts down, no drop when the cable goes
  { Cell b; b.left = 7600; Charge c; c.step(b.read(300)); b.run(10, 100); Reading r = b.read(100); r.full = true; c.step(r); CHECK(c.percent() == 100, "%u", c.percent()); b.left = 7722; for (int i = 0; i < 6; i++) { b.run(10, -600); c.step(b.read(-600)); } CHECK(pc(c) > 98 && pc(c) < 100, "%.1f", pc(c)); }
  { Charge c; Reading r; r.mv = 4390; r.full = true; c.step(r); CHECK(c.percent() == 100, "full without the gauge"); Charge d; d.step(rd(5, 0, 0, 3800)); r.mv = 4000; d.step(r); CHECK(d.percent() == 100, "full in a missed round"); }
  // the counter jumps (the PMIC's reset, a wrong word): not believed, counted from the new place; the current fills in
  { Charge c; c.step(rd(10, -600, 500, 3800)); const double p = pc(c); c.step(rd(20, -600, -90000, 3800)); CHECK(c.jumps == 1 && fabs(pc(c) - p) < 0.3, "%.2f %.2f", p, pc(c)); CHECK(pc(c) < p + 0.1, "down"); c.step(rd(30, -600, -90001.7, 3800)); CHECK(c.jumps == 1 && fabs(pc(c) - p) < 0.5, "%.2f", pc(c)); c.step(rd(40, 1400, 3000, 3900)); CHECK(c.jumps == 2, "up"); }
  { Charge c; c.step(rd(10, -2000, 500, 3800)); const int64_t v = c.uah(); c.step(rd(610, -2000, 90000, 3800)); const int64_t took = v - c.uah(); CHECK(c.jumps == 1 && took > 300000 && took < 340000, "10 minutes at 2 A are 333 mAh: %lld", (long long)took); }
  { Charge c; c.step(rd(10, -600, 500, 3825)); const int64_t a = c.uah(); c.step(rd(10 + 3600, -3600, 500 + 1e6, 4060)); CHECK(c.jumps == 1 && c.uah() < kFullUah, "an hour"); (void)a; }
  // 6 rounds without the gauge: the number stands, and the counter brings the missed charge; the 7th goes by the charger, then the gauge again starts from the voltage
  { Charge c; c.step(rd(10, 1400, 100, 3944)); const int64_t a = c.uah(); Reading none; none.mv = 3600; for (unsigned i = 0; i < kHold; i++) { c.step(none); CHECK(c.uah() == a, "held %u", i); } c.step(rd(80, 1400, 127, 3944)); CHECK(llabs(c.uah() - a - 27000) < 9000 && c.jumps == 0, "%lld", (long long)(c.uah() - a));
    for (unsigned i = 0; i < kHold; i++) c.step(none); const int64_t h = c.uah(); c.step(none); CHECK(c.uah() < h, "the charger's"); c.step(rd(400, 0, -5000, 4000)); CHECK(c.uah() == chargeAt(4000) && c.jumps == 0, "starts anew"); }
  // without a gauge: as before metal100
  { Charge c; Reading r; r.mv = 3800; c.step(r); CHECK(c.uah() == chargeAt(3800), "first"); r.mv = 3900; c.step(r); CHECK(c.uah() == (chargeAt(3800) * 3 + chargeAt(3900)) / 4, "smoothed"); r.ua = 1000000; c.step(r); CHECK(c.byVoltage < chargeAt(3900), "drop"); }
  // the clock stands still or goes back: nothing breaks
  { Charge c; c.step(rd(10, 0, 0, 3800)); const int64_t a = c.uah(); c.step(rd(10, 0, 0, 4200)); CHECK(c.uah() == a, "same time"); c.step(rd(5, 0, 0, 4200)); CHECK(c.uah() == a, "back"); }
  // what a trial of the keyboard case needs: at 45 % it stays above 25 % for 10 minutes at 1.9 A
  { Cell b; b.left = 45 * 77.22; Charge c; for (int i = 0; i < 100; i++) { b.run(10, 1); c.step(b.read(1)); } unsigned low = 100; for (int i = 0; i < 60; i++) { b.run(10, -1900); c.step(b.read(-1900)); low = std::min(low, c.percent()); } printf("  trial from 45 %%: lowest %u %% (true %.1f)\n", low, b.percent()); CHECK(low >= 35, "%u", low); }
  printf("charge: %u checks, %u failed\n", checks, bad); return bad != 0;
}
