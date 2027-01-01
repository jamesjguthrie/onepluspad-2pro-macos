// SPDX-License-Identifier: BSD-2-Clause-Patent
// The panel's light on this Mac: T30Light.h's own text on a model of the PWM block, with a clock that jumps from one event to the next.
// Usage: test [random runs = 4000]
#include "T30Light.h"
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <random>
using namespace t30light;
static unsigned checks, wrong;
#define CHECK(x) do { checks++; if (!(x)) { wrong++; if (wrong < 20) printf("WRONG line %d: %s\n", __LINE__, #x); } } while (0)

// The block as the vendor's module and the bootloader use it: a new duty word counts only once the commit bit goes 0 -> 1.
struct Model {
  uint32_t mux = 0x1000100, gate = 0x100;      // measured on the tablet at every start (T30Usb's line "now: selector")
  uint32_t on = 1, commit = 0, divider = 0x10000, duty = 0x03ff03ff, active = 0x03ff03ff;
  unsigned writes = 0, reads = 0, other = 0, frozen = 0, deaf = 0;      // deaf: so many writes get lost
  std::function<void()> each;      // called after each write
  bool clock() const { return !(mux >> 23 & 1) && !(gate >> 2 & 1); }
  uint32_t level() const { return on & 1 ? active >> 16 : 0; }
  uint32_t read(uint32_t a)
  {
    if (a == 0x100000a0) return mux;
    if (a == 0x100010ac) return gate;
    reads++; if (!clock()) { frozen++; return 0; }
    switch (a) { case 0x1100e000: return on; case 0x1100e00c: return commit; case 0x1100e018: return divider; case 0x1100e01c: return duty; }
    other++; return 0;
  }
  void write(uint32_t a, uint32_t v) { put(a, v); if (each) each(); }
  void put(uint32_t a, uint32_t v)
  {
    writes++; if (!clock()) { frozen++; return; }
    if (deaf) { deaf--; return; }
    switch (a) {
      case 0x1100e000: on = v; return;
      case 0x1100e00c: if (v & 1 && !(commit & 1)) active = duty; commit = v; return;
      case 0x1100e01c: duty = v; return;
    }
    other++;      // anything else, the clocks too: never written
  }
};

struct Rig {
  Light<Model> l; Model &m = l.block.io; uint64_t now = 1000 * kMs, due = 0; Say last = Say::Nothing; unsigned said[16] = {};
  void step() { due = l.step(now, &last); said[int(last)]++; }
  void run(uint64_t until) { while (due && due <= until) { if (due > now) now = due; const uint64_t was = due; step(); if (due && due <= was) { CHECK(!"the timer stands still"); break; } } if (until > now) now = until; }
  void ms(unsigned n) { run(now + n * kMs); }
  Light<Model>::Answer mode(int i) { const auto a = l.setMode(i, now); step(); return a; }
  void display(bool on) { l.setDisplay(on, now); step(); }
  void picture(uint32_t began) { if (l.picture(began, now)) step(); }
  void picture() { picture(l.epoch()); }
  bool press() { const bool did = l.press(now); if (did) step(); return did; }
};

static void cases()
{
  { // 0: not one access; 1: reads only
    Rig r; r.display(false); r.ms(5000); r.display(true); r.picture(); r.ms(5000); CHECK(!r.m.reads && !r.m.writes && r.m.level() == 1023);
    CHECK(r.mode(1) == r.l.Done && r.m.reads && r.l.block.found == 0x03ff03ff);
    r.display(false); CHECK(r.last == Say::WouldDarken); r.ms(5000); r.display(true); r.ms(300); r.picture(); r.ms(100); CHECK(r.said[int(Say::WouldLight)] == 1 && r.l.waitedNs == 340 * kMs);
    r.display(false); r.display(true); r.ms(3000); CHECK(r.said[int(Say::WouldLightLate)] == 1); CHECK(!r.m.writes && !r.l.darkened); }
  { // 2: dark at once, light 40 ms after the first new picture, the same word as before
    Rig r; CHECK(r.mode(2) == r.l.Done && !r.m.writes); r.display(false); CHECK(!r.m.level() && !(r.m.on & 1) && r.last == Say::Darkened); r.ms(60000); CHECK(!r.m.level());
    r.display(true); CHECK(!r.m.level()); r.ms(500); CHECK(!r.m.level()); r.picture(); CHECK(!r.m.level()); r.ms(39); CHECK(!r.m.level()); r.picture(); r.ms(1); CHECK(r.m.level() == 1023 && r.last == Say::Lit);
    CHECK(r.m.duty == 0x03ff03ff && r.m.divider == 0x10000 && r.m.on == 1 && !r.m.commit); r.ms(10000); CHECK(r.l.darkened == 1 && r.l.lit == 1 && !r.l.failures && !r.due); }
  { // no picture: light after 2 s; a picture begun before the wake does not count
    Rig r; r.mode(2); const uint32_t old = r.l.epoch(); r.display(false); const uint32_t dark = r.l.epoch(); r.picture(dark); r.ms(100); r.display(true); r.picture(old); r.picture(dark); r.ms(1999); CHECK(!r.m.level()); r.ms(1); CHECK(r.m.level() == 1023 && r.last == Say::LitLate && r.l.late == 1); }
  { // a picture just before the 2 s are over: not later than 2 s
    Rig r; r.mode(2); r.display(false); r.display(true); r.ms(1990); r.picture(); r.ms(10); CHECK(r.m.level() == 1023); }
  { // the same event again does not start the 2 s again
    Rig r; r.mode(2); r.display(false); r.display(true); r.ms(1500); r.display(true); r.ms(500); CHECK(r.m.level() == 1023); }
  { // off again before the picture; off again during the 40 ms
    Rig r; r.mode(2); r.display(false); r.display(true); r.ms(100); r.display(false); r.ms(5000); CHECK(!r.m.level()); r.display(true); r.picture(); r.ms(20); r.display(false); r.ms(5000); CHECK(!r.m.level() && r.l.darkened == 1); r.display(true); r.picture(); r.ms(40); CHECK(r.m.level()); }
  { // switched to 2 while the display is off, or while it waits for its picture (lit: stays lit); switched off while dark
    Rig r; r.display(false); r.mode(2); CHECK(!r.m.level()); r.mode(0); CHECK(r.m.level() == 1023); r.mode(2); r.mode(1); CHECK(r.m.level() == 1023); r.display(true); r.mode(2); CHECK(r.m.level() == 1023); r.ms(5000); CHECK(r.m.level() == 1023); }
  for (int bad = 0; bad < 2; bad++) { // the clock is off: nothing of the PWM is touched, the switch stays where it was
    Rig r; (bad ? r.m.gate : r.m.mux) |= bad ? 1u << 2 : 1u << 23; for (int i = 1; i <= 3; i++) CHECK(r.mode(i) == r.l.Refused && !r.l.mode); r.display(false); r.display(true); r.ms(9000); CHECK(!r.m.reads && !r.m.writes); }
  { // the clock goes off later: before the darkening nothing is written; while dark it lights as soon as the clock is back
    Rig r; r.mode(2); r.m.gate |= 4; r.display(false); CHECK(!r.m.writes && !r.m.frozen && r.last == Say::NotDark && r.l.mode == 2);
    Rig s; s.mode(2); s.display(false); s.m.mux |= 1u << 23; s.display(true); s.picture(); s.ms(3000); CHECK(!s.m.frozen && !s.m.level() && s.said[int(Say::NotLit)] == 1); s.m.mux &= ~(1u << 23); s.ms(200); CHECK(s.m.level() == 1023 && s.last == Say::Lit); }
  for (uint32_t duty : { 0x000003ffu, 0x20ff03ffu, 0x03ff1000u | 0xe000u, 0x05ff03ffu, 0x03ff0000u }) { Rig r; r.m.duty = r.m.active = duty; CHECK(r.mode(2) == r.l.Refused && !r.m.writes); }      // not as the bootloader leaves it
  { Rig r; r.m.on = 0; CHECK(r.mode(2) == r.l.Refused && !r.m.writes); Rig q; q.m.duty = q.m.active = 0x040003ff; CHECK(q.mode(2) == q.l.Done); }
  { // never brighter than at the start; a lower value found later is the one put back
    Rig r; r.m.duty = r.m.active = 0x019903ff; r.mode(2); r.m.duty = r.m.active = 0x03ff03ff; r.display(false); r.display(true); r.picture(); r.ms(40); CHECK(r.m.level() == 0x199);
    r.m.duty = r.m.active = 0x004003ff; r.display(false); r.display(true); r.picture(); r.ms(40); CHECK(r.m.level() == 0x40);
    r.m.duty = r.m.active = 0x004007ff; r.display(false); r.mode(0); CHECK(r.m.duty == 0x019903ff); }
  { // writes that get lost: not dark -> given up and lit; not lit -> again every 100 ms
    Rig r; r.mode(2); r.m.deaf = 5; r.display(false); CHECK(r.l.mode == 2 && r.last == Say::NotDark && r.m.level() == 1023 && !r.l.block.dark());
    Rig s; s.mode(2); s.display(false); s.display(true); s.picture(); s.m.deaf = 23; s.ms(39); CHECK(!s.m.level()); s.ms(600); CHECK(s.m.level() == 1023 && s.l.failures >= 4 && s.said[int(Say::NotLit)] == 1); }
  { // one darkening missed: lit until the display goes on, and the next display off works again
    Rig r; r.mode(2); r.m.gate |= 4; r.display(false); r.m.gate &= ~4u; r.step(); r.ms(60000); CHECK(r.m.level() == 1023 && !r.m.writes && r.l.mode == 2 && !r.press()); r.display(true); r.picture(); r.ms(40); r.display(false); CHECK(!r.m.level() && r.last == Say::Darkened); }
  { // three in a row: given up; two, a good one, two more: not; the user's own 2 starts the count anew, at once
    const auto miss = [](Rig &r) { r.display(true); r.picture(); r.ms(40); r.m.gate |= 4; r.display(false); r.m.gate &= ~4u; };
    Rig r; r.mode(2); miss(r); miss(r); CHECK(r.l.mode == 2); miss(r); CHECK(r.l.mode == 1 && r.last == Say::GivenUp && r.m.level() == 1023); r.mode(2); CHECK(!r.m.level());
    Rig q; q.mode(2); miss(q); miss(q); q.display(true); q.display(false); CHECK(!q.m.level()); miss(q); miss(q); CHECK(q.l.mode == 2 && q.l.failures == 4);
    Rig s; s.mode(2); miss(s); miss(s); s.mode(2); CHECK(!s.m.level()); miss(s); miss(s); CHECK(s.l.mode == 2);
    Rig t; t.mode(2); miss(t); miss(t); t.m.gate |= 4; t.mode(0); t.m.gate &= ~4u; t.mode(2); CHECK(!t.m.level()); miss(t); miss(t); CHECK(t.l.mode == 2);
    Rig v; v.mode(2); miss(v); miss(v); v.display(true); v.mode(2); miss(v); miss(v); CHECK(v.l.mode == 2);
    Rig u; u.m.deaf = 5; CHECK(u.mode(3) == u.l.Done && u.l.mode == 0 && u.m.level() == 1023 && u.last == Say::NotDark); u.ms(9000); CHECK(u.m.level() == 1023); }      // a trial that did not work leaves the mode
  { // the button in the dark: lit at once, without any event from macOS; told after 2 s, dark again after 10 s
    Rig r; r.mode(2); CHECK(!r.press()); r.display(false); r.ms(3600000); CHECK(!r.m.level() && !r.due); CHECK(r.press() && r.m.level() == 1023 && r.last == Say::LitPress && r.l.presses == 1);
    r.ms(1999); CHECK(!r.l.unanswered); r.ms(1); CHECK(r.l.unanswered == 1 && r.said[int(Say::NoAnswer)] == 1); r.ms(7999); CHECK(r.m.level() == 1023); r.ms(1); CHECK(!r.m.level() && r.last == Say::Darkened); r.ms(60000); CHECK(!r.m.level() && !r.due && !r.l.failures);
    CHECK(r.press() && r.m.level()); r.ms(6000); CHECK(r.press()); r.ms(9999); CHECK(r.m.level()); r.ms(1); CHECK(!r.m.level());      // pressed again: the time starts anew
    r.press(); r.mode(2); CHECK(r.m.level()); r.ms(10000); CHECK(!r.m.level());      // the same mode again does not end it
    r.press(); r.mode(1); r.mode(2); CHECK(!r.m.level());
    r.press(); r.ms(1000); r.press(); const uint32_t told = r.l.unanswered; r.ms(1999); CHECK(r.l.unanswered == told); r.ms(1); CHECK(r.l.unanswered == told + 1); }
  { // the button, and macOS answers: after 300 ms, or only after 5 s; it stays lit without a gap, and later the display goes dark as ever
    for (unsigned answer : { 300u, 5000u }) { Rig r; r.mode(2); r.display(false); r.ms(5000); r.press(); r.ms(answer); const unsigned w = r.m.writes; r.display(true); r.ms(500); r.picture(); r.ms(20000); CHECK(r.m.level() == 1023 && r.m.writes == w && r.l.unanswered == (answer > 2000)); r.display(false); CHECK(!r.m.level()); r.ms(20000); CHECK(!r.m.level() && !r.due); }
    Rig q; q.mode(2); q.display(false); q.press(); q.display(true); q.display(false); CHECK(!q.m.level());      // and off again at once: dark, the press is over
    Rig p; p.mode(2); p.display(false); p.press(); p.ms(1000); p.m.on = 0; p.ms(1000); CHECK(p.m.level() == 1023 && p.last == Say::WasDark); }
  { // the button with the switch at 0 or 1, with the display on or waiting for its picture, after a shutdown: nothing
    Rig r; r.display(false); CHECK(!r.press() && !r.m.reads && !r.m.writes); r.mode(1); CHECK(!r.press() && !r.m.writes); r.mode(2); r.display(true); CHECK(!r.press()); r.ms(5000); r.display(false); r.l.stop(); r.step(); CHECK(!r.press());
    for (int m = 0; m < 2; m++) { Rig q; q.mode(2); q.display(false); q.m.gate |= 4; q.mode(m); CHECK(!q.press() && !q.l.presses); q.m.gate &= ~4u; q.ms(200); CHECK(q.m.level() == 1023 && q.last == Say::Lit); } }      // switched off while dark and the clock is away: lit by the switch, not by the button
  { // the button while the clock is off: lit as soon as it is back; if that takes longer than the 10 s: nothing until the next event
    Rig r; r.mode(2); r.display(false); r.m.gate |= 4; CHECK(r.press()); r.ms(500); CHECK(!r.m.level() && r.said[int(Say::NotLit)] == 1); r.m.gate &= ~4u; r.ms(100); CHECK(r.m.level() == 1023); r.ms(9400); CHECK(!r.m.level());
    r.m.gate |= 4; r.press(); r.ms(20000); CHECK(!r.due && !r.m.frozen); CHECK(r.press()); r.ms(50); CHECK(r.said[int(Say::NotLit)] == 3); }
  { // somebody else put it out after the lighting: seen at the look 2 s later
    Rig r; r.mode(2); r.display(false); r.display(true); r.picture(); r.ms(100); r.m.on = 0; r.ms(1900); CHECK(!r.m.level()); r.ms(100); CHECK(r.m.level() == 1023 && r.last == Say::WasDark); }
  { // shutdown and restart with the display off; nothing makes it dark again
    Rig r; r.mode(2); r.display(false); r.l.stop(); r.step(); CHECK(r.m.level() == 1023); r.display(true); r.display(false); r.mode(2); r.ms(5000); CHECK(r.m.level() == 1023 && r.mode(3) == r.l.Busy); }
  { // the first lighting of a shutdown did not work: again after 100 ms
    Rig r; r.mode(2); r.display(false); r.m.gate |= 4; r.l.stop(); r.step(); CHECK(!r.m.level() && r.due); r.ms(250); r.m.gate &= ~4u; r.ms(100); CHECK(r.m.level() == 1023); }
  for (unsigned n = 1; n <= 5; n++) { // panic after each single write of the darkening, on a copy of the state at that moment
    Rig q; q.mode(2); unsigned w = 0; q.m.each = [&] { if (++w != n) return; Block<Model> c = q.l.block; c.io.each = nullptr; c.last(); CHECK(c.io.level() == 1023 && c.io.on == 1); }; q.display(false); CHECK(w == 5 && !q.m.level()); q.m.each = nullptr; }
  { // panic: from any point of the darkening, without a lock; without the darkening nothing is written
    Rig r; r.mode(2); r.l.block.last(); CHECK(!r.m.writes);
    for (unsigned lost = 0; lost <= 5; lost++) { Rig q; q.mode(2); q.display(false); if (lost) { q.m = Model(); unsigned n = 0; const uint32_t seq[5][2] = { { kCommit, 0 }, { kDuty, 0x3ff }, { kOn, 0 }, { kCommit, 1 }, { kCommit, 0 } }; for (; n < lost; n++) q.m.write(seq[n][0], seq[n][1]); } q.l.block.last(); CHECK(q.m.level() == 1023 && q.m.on == 1); }
    Rig c; c.mode(2); c.display(false); c.m.gate |= 4; c.l.block.last(); CHECK(!c.m.frozen); }
  { // the trial: 2 s dark with the display on, then back by itself, the mode as before; not while the display is off
    Rig r; CHECK(r.mode(3) == r.l.Done && !r.m.level() && !r.l.mode); r.ms(1999); r.picture(); CHECK(!r.m.level()); r.ms(1); CHECK(r.m.level() == 1023 && r.l.block.found == 0x03ff03ff); r.ms(9000); CHECK(!r.due);
    r.mode(2); r.display(false); CHECK(r.mode(3) == r.l.Busy && r.l.mode == 2); r.display(true); CHECK(r.mode(3) == r.l.Busy); r.picture(); r.ms(40); CHECK(r.mode(3) == r.l.Done); r.ms(1000); CHECK(!r.m.level()); r.display(false); r.ms(3000); CHECK(!r.m.level()); r.display(true); r.ms(2000); CHECK(r.m.level());
    r.mode(3); r.mode(0); r.ms(2000); CHECK(r.m.level()); }
}

static void anyOrder(unsigned runs)
{
  unsigned long steps = 0, darks = 0;
  for (unsigned n = 0; n < runs; n++) {
    std::mt19937 g(n); Rig r; const uint32_t start = 1 + g() % 1024; r.m.duty = r.m.active = start << 16 | 0x3ff;
    uint64_t onSince = r.now, picture = 0; bool on = true, stopped = false; int mode = 0; uint32_t began[3] = {}; uint64_t button = 0;      // button: lit by it until then
    for (int i = 0; i < 120; i++, steps++) {
      const unsigned what = g() % 22;
      if (what < 8) r.ms(g() % (g() % 4 ? 60 : 3000));
      else if (what < 11) { on = !on; button = 0; if (on) { onSince = r.now; picture = 0; } r.display(on); }
      else if (what < 16) { const uint32_t e = g() % 3 ? r.l.epoch() : began[g() % 3]; if (on && e == r.l.epoch() && !picture) picture = r.now; r.picture(e); began[g() % 3] = r.l.epoch(); }
      else if (what < 18) { const int m = g() % 4; const auto a = r.mode(m); if (a == r.l.Done && m < 3) { if (m != mode) button = 0; mode = m; } }
      else if (what == 18) { r.display(on); r.step(); }      // the same again, and a timer that comes for nothing
      else if (what > 19) { const bool should = mode == 2 && !on && !stopped; CHECK(r.press() == should); if (should) button = r.now + kPressLit; }
      else if (g() % 60 == 0) { stopped = true; r.l.stop(); r.step(); }
      const bool trial = r.m.level() == 0 && on && mode != 2;
      CHECK(r.m.level() == 0 || r.m.level() == start); CHECK(!r.m.frozen && !r.m.other); CHECK(r.l.mode == mode);
      if (stopped) CHECK(r.m.level() == start);
      else if (!on) { CHECK((r.m.level() == 0) == (mode == 2 && r.now >= button)); if (r.now < button) CHECK(r.due && r.due <= button); }
      else if (picture && r.now >= picture + kSettle && r.now >= onSince + kLatest + kBlink && !trial) CHECK(r.m.level() == start || r.due);
      if (r.m.level() == 0) { darks++; CHECK(r.due || !on); }      // dark with the display on: a time is set at which that ends
    }
    if (!on) r.display(true);
    r.ms(unsigned((kLatest + kBlink) / kMs)); CHECK(r.m.level() == start && r.m.duty == (start << 16 | 0x3ff) && r.m.divider == 0x10000);
  }
  printf("%u random runs, %lu steps, %lu of them dark\n", runs, steps, darks);
}

int main(int argc, char **argv)
{
  cases(); anyOrder(argc > 1 ? unsigned(atoi(argv[1])) : 4000);
  printf("%u checks, %u wrong\n", checks, wrong);
  return wrong != 0;
}
