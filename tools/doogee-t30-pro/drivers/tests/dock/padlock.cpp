// SPDX-License-Identifier: BSD-2-Clause-Patent
// The case's padlock key behind the real rules of the power button (T30PowerKey.h): T30Battery::keyRun()'s calls in its order, a display that needs its time, and the helper
#include "../T30PowerKey.h"
#include <cstdio>
#include <cstdlib>
using namespace t30powerkey;
#define CHECK(x) do { if (!(x)) { printf("PADLOCKTEST: FAILED, line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
struct Rig {
  Core key; Desk desk; uint64_t ms = 1000, offAt = 0, onAt = 0, backAt = 0; uint32_t count = 0; bool button = false, readable = true; Display lit = Display::On; unsigned sleeps = 0, wakes = 0;
  void round() {
    if (offAt && ms >= offAt) { lit = Display::Off; offAt = 0; } if (onAt && ms >= onAt) { lit = Display::On; onAt = 0; }
    if (!desk.mode) { key.reset(); desk.lend(count, false); ms += 25; return; }
    desk.lend(count, key.ready()); const int32_t reg = desk.reading(readable ? button ? 0x0d : 0x0f : -1, key.ready()); const Act a = key.sample(ms, level(reg), lit, desk.sleeping(ms));
    if (desk.after(a, ms, lit)) { wakes++; onAt = ms + 400; }
    if (ms >= backAt && (desk.waiting || desk.enter(ms))) { const int w = desk.take(ms); if (w) { desk.leave(); backAt = ms + 110; if (w == kSleepDisplay) { sleeps++; offAt = ms + 410; } else onAt = ms + 400; } }
    ms += key.pause();
  }
  void run(uint32_t t) { for (const uint64_t end = ms + t; ms < end;) round(); }
  void press() { count++; }
  Rig(uint32_t mode = 2) { desk.set(int(mode)); run(200); }
};
int main() {
  { Rig r; r.press(); r.run(1500); CHECK(r.sleeps == 1 && r.lit == Display::Off && r.desk.lent == 1 && !r.wakes); r.run(20000); CHECK(r.lit == Display::Off); r.press(); r.run(1000); CHECK(r.wakes == 1 && r.lit == Display::On && r.sleeps == 1); r.run(5000); CHECK(r.lit == Display::On && r.sleeps == 1);
    for (unsigned i = 0; i < 20; i++) { r.press(); r.run(4000); CHECK(r.lit == (i & 1 ? Display::On : Display::Off)); } }
  { Rig r; r.press(); r.run(60); r.press(); r.run(60); r.press(); r.run(3500); CHECK(r.sleeps == 1 && r.lit == Display::Off && !r.wakes); }      // tapped three times: once
  { Rig r; r.press(); r.run(300); r.press(); r.run(5000); CHECK(r.sleeps == 1 && r.lit == Display::Off && !r.wakes); }      // again while it is going dark: nothing, as with the button
  { Rig r(1); r.press(); r.run(3000); CHECK(!r.sleeps && !r.wakes && r.key.sleeps == 1); }      // only logged
  { Rig r(0); r.press(); r.run(1000); CHECK(!r.key.presses); r.desk.set(2); r.run(3000); CHECK(!r.sleeps && !r.key.presses && !r.desk.lent); r.press(); r.run(1500); CHECK(r.sleeps == 1); }      // off: not made up for later
  { Rig r; r.desk.set(0); r.run(200); r.press(); r.desk.set(2); r.run(2000); CHECK(r.key.sleeps <= 1); }
  { Rig r; r.button = true; r.run(100); r.press(); r.run(300); r.button = false; r.run(1500); CHECK(r.sleeps == 1 && r.key.presses == 1); }      // with the button held: one press
  { Rig r; r.readable = false; r.run(1000); r.readable = true; r.run(0); r.press(); r.round(); r.run(5000); CHECK(r.sleeps <= 1); }
  { Rig r; r.button = true; r.run(100); r.desk.set(0); r.run(100); r.desk.set(2); r.run(300); CHECK(!r.key.ready()); r.press(); r.run(300); CHECK(!r.desk.lent && !r.desk.play); r.button = false; r.run(3000); CHECK(!r.sleeps && r.lit == Display::On); }      // not ready: forgotten
  { Rig r; r.count = 0xffffffff; r.run(4000); CHECK(r.sleeps == 1); r.press(); r.run(2000); CHECK(!r.count && r.lit == Display::On); }      // the count runs over
  { Desk d; CHECK(!d.lend(1, true) && !d.play); d.set(2); CHECK(!d.lend(1, true) && d.lend(2, true) && d.play == kPlayed && !d.lend(2, true)); d.play = 3; CHECK(!d.lend(3, true) && d.play == 3 && d.lent == 1); d.play = 0; CHECK(!d.lend(3, true) && !d.lend(4, false) && !d.play && d.lend(5, true)); }      // off, one still being played, not ready: dropped, and not made up for
  puts("PADLOCKTEST: PASSED");
}
