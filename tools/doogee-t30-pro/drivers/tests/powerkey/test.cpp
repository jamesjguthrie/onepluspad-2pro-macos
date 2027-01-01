// SPDX-License-Identifier: BSD-2-Clause-Patent
// The power button's decisions (T30PowerKey.h), run on a Mac by run.sh. A small model of the driver's loop, the display and the helper around the real header.
#include "T30PowerKey.h"
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>
using namespace t30powerkey;
static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)

// The driver's loop (T30Battery::keyRun) with the same calls in the same order, a display, and the helper: it waits, takes a request, runs a command that needs its time, comes back
struct Rig {
  Core k; Desk desk; uint64_t ms = 1000; bool button = false, readable = true; Display d = Display::On;
  uint64_t offAt = 0, onAt = 0; uint32_t offDelay = 300, onDelay = 400; bool helper = true, kernelWake = true; uint32_t holdUp = 0, pauseNow = 0;
  uint32_t pmsetTime = 100, spawn = 10; uint64_t backAt = 0; int running = kNothing; size_t pmsets = 0;      // the display goes dark offDelay after pmset has done its work, at its end
  unsigned stucks = 0, lates = 0, fails = 0, works = 0;
  std::vector<Act> acts; std::vector<uint64_t> actAt; std::vector<uint64_t> darkAt, panelLit;      // panelLit: when the driver asks T30Light, without macOS
  Rig() { desk.set(2); }
  void helperTurn()
  {
    if (running) {
      if (ms < backAt) return;
      if (running == kSleepDisplay) offAt = ms + offDelay; else { onAt = ms + onDelay; }
      running = kNothing;
    }
    if (!helper) { if (desk.waiting) desk.leave(); return; }
    if (!desk.waiting && !desk.enter(ms)) return;
    const int what = desk.take(ms);
    if (!what) return;
    desk.leave(); running = what; backAt = ms + spawn + (what == kSleepDisplay ? pmsetTime : 0); pmsets += what == kSleepDisplay;
  }
  void step()
  {
    if (offAt && ms >= offAt) { if (d != Display::Off) darkAt.push_back(ms); d = Display::Off; offAt = 0; }
    if (onAt && ms >= onAt) { d = Display::On; onAt = 0; }
    helperTurn();
    if (!desk.mode) { k.reset(); ms += 25; return; }
    const int32_t reg = desk.reading(readable ? button ? 0x0d : 0x0f : -1, k.ready());
    const Act a = k.sample(ms, level(reg), d, desk.sleeping(ms));
    if (desk.after(a, ms, d)) { panelLit.push_back(ms); if (kernelWake) onAt = ms + onDelay; }
    if (a != Act::None) { acts.push_back(a); actAt.push_back(ms); }
    stucks += k.said == Said::Stuck; lates += k.said == Said::LateSleep; fails += k.said == Said::Failing; works += k.said == Said::Working;
    pauseNow = k.pause(); ms += pauseNow + holdUp; holdUp = 0;
  }
  void run(uint64_t n) { const uint64_t end = ms + n; while (ms < end) step(); }
  void press(uint64_t n) { button = true; run(n); button = false; }
  size_t count(Act a) const { size_t n = 0; for (Act x : acts) n += x == a; return n; }
};

int main()
{
  { CHECK(level(-1) == Level::Unreadable); CHECK(level(0) == Level::Down); CHECK(level(2) == Level::Up); CHECK(level(0xfffd) == Level::Down); CHECK(level(0xffff) == Level::Up); }
  { Rig r; r.run(200); CHECK(r.k.ready()); r.press(120); r.run(100); CHECK(r.acts == std::vector<Act>{Act::Sleep}); r.run(3000); CHECK(r.d == Display::Off);      // lock
    r.press(120); CHECK(r.acts.back() == Act::Wake); r.run(3000); CHECK(r.d == Display::On); CHECK(r.acts.size() == 2);      // wake, and its release does not lock again
    r.run(500); r.press(120); r.run(1000); CHECK(r.d == Display::Off); CHECK(r.acts.size() == 3); }
  { Rig r; r.run(200); r.press(60); r.run(100); CHECK(r.count(Act::Sleep) == 1); }      // a quick tap
  { Rig r; r.run(200); r.press(400); CHECK(r.acts.empty()); r.run(60); CHECK(r.acts.size() == 1); }      // decided at the release only
  { Rig r; r.run(200); r.press(1400); r.run(100); CHECK(r.count(Act::Sleep) == 1); }
  { Rig r; r.run(200); r.press(1600); r.run(5000); CHECK(r.acts.empty()); CHECK(r.k.longs == 1); CHECK(r.d == Display::On); }      // long: nothing
  { Rig r; r.run(200); r.press(20000); r.run(100); CHECK(r.acts.empty()); }      // the forced restart's hold
  { Rig r; r.d = Display::Off; r.run(200); r.press(20000); r.run(5000); CHECK(r.acts == std::vector<Act>{Act::Wake}); CHECK(r.d == Display::On); }      // held in the dark: wakes once, never sleeps
  { Rig r; r.button = true; r.run(9000); CHECK(!r.k.ready()); r.button = false; r.run(200); CHECK(r.acts.empty()); CHECK(r.k.presses == 0); r.press(100); r.run(60); CHECK(r.count(Act::Sleep) == 1); }      // still held from switching on
  { Rig r; r.run(200); r.offDelay = 1000; r.press(100); r.run(200); r.press(100); r.run(200); r.press(100); r.run(100); CHECK(r.acts.size() == 1); CHECK(r.k.ignored == 2); r.run(3000); CHECK(r.d == Display::Off); }      // pressed again on the way down
  { Rig r; r.d = Display::Off; r.run(200); r.press(100); while (r.d != Display::On) r.step(); r.run(100); r.press(100); r.run(2900); CHECK(r.d == Display::On); CHECK(r.count(Act::Sleep) == 0); r.press(100); r.run(1000); CHECK(r.d == Display::Off); }      // impatient second press after waking
  { Rig r; r.d = Display::Off; r.kernelWake = false; r.run(200); r.press(100); r.run(4000); CHECK(r.count(Act::Wake) == 1); CHECK(r.count(Act::WakeAgain) == 1); CHECK(r.d == Display::On); }      // powerd does not answer
  { Rig r; r.d = Display::Off; r.kernelWake = r.helper = false; r.run(200); r.press(100); r.run(9000); CHECK(r.count(Act::WakeAgain) == 1); r.press(100); r.run(100); CHECK(r.count(Act::Wake) == 2); }      // nobody answers: asks once a press, no storm
  { Rig r; r.helper = false; r.run(200); r.press(100); r.run(1000); r.press(100); r.run(4000); CHECK(r.count(Act::Sleep) == 1); r.press(100); r.run(100); CHECK(r.count(Act::Sleep) == 2); CHECK(r.d == Display::On); }      // no helper: harmless, may be tried again after 3 s
  { Rig r; r.d = Display::Unknown; r.run(200); r.press(100); r.run(100); CHECK(r.count(Act::Sleep) == 0); CHECK(r.count(Act::Wake) == 1); }      // display not known: never sleep
  { Rig r; r.run(200); r.button = true; r.run(300); r.d = Display::Off; r.run(200); r.button = false; r.run(200); CHECK(r.acts.empty()); }      // went dark by itself while pressed
  { Rig r; r.run(200); for (int i = 0; i < 50; i++) { r.button = true; r.step(); r.button = false; r.step(); r.step(); } CHECK(r.acts.empty()); CHECK(r.k.presses == 0); }      // one odd reading at a time
  { Rig r; r.run(200); r.button = true; r.run(100); r.holdUp = 100; r.step(); r.run(50); r.button = false; r.run(100); CHECK(r.count(Act::Sleep) == 1); CHECK(r.k.gaps == 0); }      // the gauge holds the lock for 100 ms
  { Rig r; r.run(200); r.button = true; r.run(100); r.holdUp = 700; r.step(); r.run(50); r.button = false; r.run(200); CHECK(r.acts.empty()); CHECK(r.k.gaps == 1); r.press(100); r.run(60); CHECK(r.count(Act::Sleep) == 1); }      // gap in a press: forgotten
  { Rig r; r.run(200); r.readable = false; for (int i = 0; i < 19; i++) r.step(); CHECK(r.desk.mode == 2); r.readable = true; r.step(); CHECK(r.k.failures == 0); CHECK(r.desk.mode == 2); r.run(200); r.press(100); r.run(60); CHECK(r.count(Act::Sleep) == 1); }      // 19 failed readings: goes on
  // Readings that keep failing (the second review): never off for good. Told once, read every 2 s, and the first press after the chip is back wakes the dark tablet
  { Rig r; r.run(200); r.pmsetTime = 0; r.press(100); r.run(2000); CHECK(r.d == Display::Off); r.readable = false; for (int i = 0; i < 19; i++) r.step(); CHECK(!r.k.broken() && r.pauseNow == kIdleMs && !r.fails); r.step(); CHECK(r.k.broken() && r.fails == 1 && r.pauseNow == 2000 && r.desk.mode == 2);
    r.run(300000); CHECK(r.fails == 1 && r.k.outages == 1 && r.pauseNow == kFailPauseMs); r.readable = true; r.run(2300); CHECK(r.works == 1 && r.pauseNow == kIdleMs && r.k.ready() && r.k.failures == 0); r.press(100); CHECK(r.count(Act::Wake) == 1); r.run(1000); CHECK(r.d == Display::On); }
  { Rig r; r.run(200); r.button = true; r.run(100); r.readable = false; r.run(3000); r.readable = true; r.run(5000); CHECK(!r.k.ready()); r.button = false; r.run(300); CHECK(r.acts.empty()); r.press(100); r.run(60); CHECK(r.count(Act::Sleep) == 1); }      // the press they fell into is forgotten; counts again after a release
  // Just lit, however long that took and whatever did it (the second review): the impatient second press does not lock
  for (bool kernel : {true, false}) for (unsigned slow = 200; slow <= 9000; slow += 100) for (unsigned second : {50u, 100u, 300u, 500u, 700u}) {
    Rig r; r.d = Display::Off; r.kernelWake = kernel; r.onDelay = slow; r.run(200); r.press(100); while (r.d != Display::On) r.step(); r.run(second); const uint32_t before = r.k.ignored; r.press(60); r.run(1000); CHECK(r.count(Act::Sleep) == 0); CHECK(r.d == Display::On); CHECK(r.k.ignored == before + 1); r.run(2900); r.press(60); r.run(1000); CHECK(r.count(Act::Sleep) == 1); CHECK(r.d == Display::Off); }
  for (unsigned second : {50u, 300u, 700u}) { Rig r; r.d = Display::Off; r.run(5000); r.d = Display::On; r.run(second); r.press(60); r.run(2900); CHECK(r.acts.empty()); CHECK(r.d == Display::On); r.press(60); r.run(1000); CHECK(r.d == Display::Off); }      // lit by a tap
  { Rig r; r.d = Display::On; r.run(100); r.press(60); r.run(60); CHECK(r.count(Act::Sleep) == 1); }      // lit already at the first look: no waiting
  // Neither macOS's own wake nor, for 20 s, the helper: the wake waits for the helper (the second review); the panel is asked for at each press
  { Rig r; r.kernelWake = false; r.pmsetTime = 20000; r.run(200); r.press(100); r.run(300); r.d = Display::Off; const uint64_t from = r.ms; for (int i = 0; i < 4; i++) { r.run(2500); r.press(100); } CHECK(r.count(Act::Wake) == 4 && r.panelLit.size() == 4 && r.d == Display::Off); r.offDelay = 0; while (r.d != Display::On && r.ms < from + 40000) r.step(); CHECK(r.d == Display::On && r.ms < from + 21500); CHECK(r.desk.stale == 0); }
  // but not for ever, and not once the display is on: an old wake must not light it later
  for (unsigned late : {24900u, 25100u}) { Desk k; k.set(2); k.after(Act::WakeAgain, 5000, Display::Off); CHECK(k.enter(5000 + late)); CHECK(k.take(5000 + late) == (late < 25000 ? kWakeDisplay : kNothing)); CHECK(k.stale == (late > 25000)); }
  { Desk k; k.set(2); k.after(Act::WakeAgain, 5000, Display::Unknown); k.after(Act::None, 5010, Display::Off); k.after(Act::None, 5020, Display::Unknown); CHECK(k.ask == kWakeDisplay); k.after(Act::None, 5030, Display::On); CHECK(k.ask == kNothing); k.after(Act::Sleep, 5040, Display::On); k.after(Act::None, 5050, Display::On); CHECK(k.ask == kSleepDisplay); }
  // The panel is asked for in the reading that sees the press, before macOS has done anything; never in mode 1, never by a press on a lit display
  { Rig r; r.d = Display::Off; r.kernelWake = r.helper = false; r.run(200); const uint64_t at = r.ms; r.press(100); CHECK(r.panelLit.size() == 1 && r.panelLit[0] <= at + 60); r.run(20000); CHECK(r.panelLit.size() == 1); r.press(100); CHECK(r.panelLit.size() == 2);
    Rig q; q.desk.set(1); q.d = Display::Off; q.run(200); q.press(100); q.run(2000); CHECK(q.count(Act::Wake) == 1 && q.panelLit.empty()); Rig p; p.run(200); p.press(100); p.run(100); CHECK(p.count(Act::Sleep) == 1 && p.panelLit.empty()); }
  { Rig r; r.run(200); r.button = true; r.run(100); r.k.reset(); r.run(300); r.button = false; r.run(300); CHECK(r.acts.empty()); r.press(100); r.run(60); CHECK(r.count(Act::Sleep) == 1); }      // switched off and on in the middle of a press
  { Rig r; CHECK(r.desk.set(3)); r.run(400); CHECK(r.count(Act::Sleep) == 1); CHECK(r.k.presses == 1); CHECK(r.k.heldMs > 40 && r.k.heldMs < 300); CHECK(r.pmsets == 1); }      // the made-up press waits until the button was seen released
  { Rig r; r.desk.set(0); CHECK(!r.desk.set(3)); CHECK(r.desk.play == 0); r.run(500); CHECK(r.acts.empty()); r.desk.set(2); r.run(500); CHECK(r.acts.empty()); }      // refused while off, and not kept for later
  { Rig r; r.run(200); r.desk.set(3); r.desk.set(2); r.run(500); CHECK(r.acts.empty()); }      // setting the switch drops it
  { Desk k; k.set(2); k.set(3); CHECK(k.reading(-1, true) == -1); CHECK(k.play == kPlayed - 1); CHECK(k.reading(0x0f, false) == 0x0f); CHECK(k.play == kPlayed - 1); CHECK(k.reading(0x0f, true) == 0x0d); }
  { Rig r; r.ms = 0; r.run(300); r.press(100); r.run(100); CHECK(r.count(Act::Sleep) == 1); }      // time 0
  { Rig r; r.desk.set(1); r.run(200); r.press(100); r.run(4000); CHECK(r.count(Act::Sleep) == 1); CHECK(r.pmsets == 0); r.d = Display::Off; r.press(100); r.run(3000); CHECK(r.count(Act::Wake) == 1); CHECK(r.d == Display::Off); CHECK(r.desk.taken == 0); }      // only logged: nothing is asked for
  // Just lit through the button: up to 2.5 s later a press is ignored (with the light's switch at 2 the panel may still be dark for 2 s), one 2.9 s later counts
  for (unsigned wait : {600u, 900u, 1500u, 2500u, 2900u}) { Rig r; r.d = Display::Off; r.run(200); r.press(100); while (r.d != Display::On) r.step(); r.run(wait); r.press(100); r.run(100); CHECK(r.count(Act::Sleep) == (wait == 2900)); CHECK(r.k.ignored == (wait != 2900)); }
  // Dark through the button, lit by a tap on the glass, pressed within 3 s of the first press: that is a new wish
  { Rig r; r.pmsetTime = 0; r.offDelay = r.spawn = 0; r.run(200); r.press(100); while (r.d != Display::Off) r.step(); r.step(); r.d = Display::On; r.run(2810); CHECK(r.ms - r.actAt[0] < 2965); r.press(100); r.run(100); CHECK(r.count(Act::Sleep) == 2); }
  // Every second or third reading fails, in the dark: presses still count, and light it (the review's case)
  for (unsigned every : {2u, 3u}) { Rig r; r.d = Display::Off; r.kernelWake = r.helper = false; unsigned n = 0, lit = 0; auto go = [&](uint64_t t) { const uint64_t end = r.ms + t; while (r.ms < end) { r.readable = ++n % every != 0; r.step(); } };
    go(500); for (int i = 0; i < 20; i++) { r.button = true; go(200); r.button = false; go(1500); } for (Act a : r.acts) lit += a == Act::Wake; CHECK(lit == 20); CHECK(r.k.outages == 0); }
  // The same limit without having been dark: pmset does nothing
  for (unsigned wait : {2700u, 3100u}) { Rig r; r.helper = false; r.run(200); r.press(100); r.run(60); while (r.ms < r.actAt[0] + wait) r.step(); r.press(100); r.run(60); CHECK(r.count(Act::Sleep) == (wait == 3100 ? 2 : 1)); }

  // ---- a slow helper ----
  // The review's case: pmset needs 3.4 to 4 s, the user presses again meanwhile, then wakes. Never a second pmset, and the woken display stays on
  for (unsigned slow = 0; slow <= 9000; slow += 200) for (unsigned second = 300; second <= 9000; second += 300) {
    Rig r; r.pmsetTime = slow; r.run(200); r.press(100); r.run(second); const bool lit = r.d == Display::On; r.press(100);
    if (!lit) { r.run(200); CHECK(r.count(Act::Wake) == 1); r.run(12000); CHECK(r.d == Display::On); CHECK(r.pmsets == 1); continue; }
    while (r.d != Display::Off) { r.step(); if (r.ms > 40000) break; }
    CHECK(r.d == Display::Off); CHECK(r.pmsets == 1); r.run(300); r.press(100); r.run(1000); CHECK(r.d == Display::On); const size_t dark = r.darkAt.size(); r.run(15000); CHECK(r.d == Display::On); CHECK(r.darkAt.size() == dark); CHECK(r.pmsets == 1);
  }
  // Went dark for another reason while pmset is still starting; woken; then pmset darkens it after all: lit again at once, once, and within 1 s
  for (unsigned slow = 1500; slow <= 9000; slow += 500) {
    Rig r; r.pmsetTime = slow; r.run(200); r.press(100); r.run(300); r.d = Display::Off; r.run(100); r.press(100); r.run(600); CHECK(r.d == Display::On); r.run(slow + 3000);
    CHECK(r.d == Display::On); CHECK(r.k.relit == 1); CHECK(r.lates == 1); CHECK(r.pmsets == 1); CHECK(r.darkAt.size() == 1);
    r.d = Display::Off; r.run(3000); CHECK(r.d == Display::Off); CHECK(r.k.relit == 1);      // later darkness is left alone
  }
  // The same, but requestUserActive does not work here: the helper lights it
  { Rig r; r.kernelWake = false; r.pmsetTime = 1500; r.run(200); r.press(100); r.run(100); r.d = Display::Off; r.run(50); r.press(100); r.onAt = r.ms + 100; r.run(9000); CHECK(r.k.relit == 1); CHECK(r.k.wakesAgain >= 1); CHECK(r.d == Display::On); }
  // Posted but not taken: the wake press drops it
  { Rig r; r.helper = false; r.run(200); r.press(100); r.run(60); CHECK(r.desk.ask == kSleepDisplay); r.d = Display::Off; r.run(50); r.press(60); CHECK(r.count(Act::Wake) == 1); CHECK(r.desk.ask == kNothing); CHECK(r.desk.cancelled == 1); r.helper = true; r.run(5000); CHECK(r.pmsets == 0); CHECK(r.d == Display::On); CHECK(r.k.relit == 0); }
  // Taken too late: 1900 ms still counts, 2100 ms does not; and a helper that comes that late can not lock a tablet in use
  for (unsigned late : {1900u, 2100u}) { Desk k; k.set(2); k.after(Act::Sleep, 5000, Display::Off); CHECK(k.enter(5000 + late)); CHECK(k.take(5000 + late) == (late == 1900 ? kSleepDisplay : kNothing)); CHECK(k.stale == (late == 2100)); CHECK(k.taken == (late == 1900)); CHECK(k.ask == kNothing); }
  // One waiter only; a request goes out once; the newest wins; turning it off drops it; a wake does not make the helper count as busy with a sleep
  { Desk k; k.set(2); CHECK(k.enter(1)); CHECK(!k.enter(2)); CHECK(k.waiting); CHECK(k.take(2) == kNothing); k.after(Act::Sleep, 3, Display::Off); CHECK(k.sleeping(3)); CHECK(k.take(4) == kSleepDisplay); CHECK(k.take(4) == kNothing); k.leave(); CHECK(k.sleeping(4)); CHECK(k.sleeping(3)); CHECK(k.sleeping(29000)); CHECK(!k.sleeping(30100));      // 3 < 4: the two threads' clocks may cross
    CHECK(k.enter(20000)); CHECK(k.sleeping(21400)); CHECK(!k.sleeping(21600)); k.leave(); CHECK(k.enter(21000)); CHECK(!k.sleeping(21600)); k.after(Act::Sleep, 30000, Display::Off); k.after(Act::WakeAgain, 30010, Display::Off); CHECK(k.take(30020) == kWakeDisplay); CHECK(!k.sleeping(30020)); k.after(Act::Sleep, 30030, Display::Off); k.set(0); CHECK(k.take(30040) == kNothing); }
  { Desk k; k.set(1); CHECK(!k.after(Act::Wake, 5, Display::Off)); k.after(Act::Sleep, 5, Display::Off); CHECK(k.ask == kNothing); k.set(2); CHECK(k.after(Act::Wake, 5, Display::Off)); CHECK(!k.after(Act::Sleep, 5, Display::Off)); CHECK(!k.after(Act::None, 5, Display::Off)); CHECK(k.ask == kSleepDisplay); }

  // ---- how often the chip is read ----
  { Rig r; r.button = true; r.run(1000); CHECK(!r.k.ready()); CHECK(r.pauseNow == kIdleMs); r.run(28000); CHECK(r.stucks == 0); CHECK(r.pauseNow == kIdleMs); r.run(3000); CHECK(r.stucks == 1); CHECK(r.pauseNow == kStuckPauseMs);
    r.run(600000); CHECK(r.stucks == 1); CHECK(r.pauseNow == kStuckPauseMs); CHECK(r.acts.empty()); r.button = false; r.run(600); CHECK(r.pauseNow == kIdleMs); CHECK(r.k.ready()); CHECK(r.k.gaps == 0); r.press(100); r.run(100); CHECK(r.count(Act::Sleep) == 1); }      // reads as pressed for ever
  { Rig r; r.run(200); r.press(40000); r.run(1000); CHECK(r.stucks == 1); CHECK(r.pauseNow == kIdleMs); CHECK(r.acts.empty()); r.button = true; r.run(1000); CHECK(r.stucks == 1); CHECK(r.pauseNow == kIdleMs); }      // the time starts anew with each press
  { Rig r; r.run(200); CHECK(r.pauseNow == kIdleMs); r.button = true; while (r.pauseNow == kIdleMs && r.ms < 5000) r.step(); CHECK(r.pauseNow == kEdgeMs); r.step(); CHECK(r.pauseNow == kIdleMs); CHECK(r.k.presses == 1); }

  // Random presses, delays, failures and gaps, against rules that must always hold
  std::mt19937 g(20261231);
  uint64_t sleeps = 0, wakes = 0;
  for (int run = 0; run < 3000; run++) {
    Rig r; r.d = Display(int(g() % 3) - 1); r.helper = g() % 5; r.kernelWake = g() % 5; r.offDelay = g() % 2500; r.onDelay = g() % 2500; r.button = g() % 4 == 0; r.pmsetTime = g() % 3 ? g() % 300 : g() % 6000;
    uint64_t pressAt = 0, lastSleep = 0; bool was = r.button, everUp = !r.button, clean = false, darkSince = true;
    for (int i = 0; i < 1500; i++) {
      if (g() % 25 == 0) r.button = !r.button;
      r.readable = g() % 50 != 0; if (g() % 200 == 0) r.holdUp = g() % 900;
      if (g() % 300 == 0) r.d = Display(int(g() % 3) - 1);      // touch, time-out, driver not there yet
      if (r.button && !was) { pressAt = r.ms; clean = everUp; }
      if (!r.button) everUp = true;
      was = r.button;
      const size_t n = r.acts.size(), ran = r.pmsets; const uint64_t at = r.ms; const int busy = r.running; const uint32_t relit = r.k.relit;
      r.step();
      if (r.d == Display::Off) darkSince = true;
      if (r.pmsets != ran) CHECK(busy != kSleepDisplay || r.ms >= r.backAt);
      if (r.acts.size() == n) continue;
      const Act a = r.acts.back();
      if (a == Act::Sleep) {
        sleeps++; CHECK(!r.button); CHECK(r.k.heldMs < kShortMs); CHECK(clean); CHECK(at - pressAt < kShortMs + 1600);
        CHECK(darkSince || at - lastSleep >= kGoingDarkMs); lastSleep = at; darkSince = r.d == Display::Off;      // the press began at least 3 s after it, or the display was dark in between
        CHECK(r.running != kSleepDisplay);      // never a second one behind a pmset that is still running
      }
      if (a == Act::Wake) { wakes++; CHECK(r.button || r.k.relit != relit); }
    }
    CHECK(r.k.sleeps == r.count(Act::Sleep)); CHECK(r.k.wakes + r.k.relit >= r.count(Act::Wake) && r.k.wakes <= r.count(Act::Wake)); CHECK(r.k.wakesAgain <= r.k.wakes + r.k.relit); CHECK(r.k.relit <= r.pmsets); CHECK(r.k.sleeps + r.k.longs + r.k.ignored + r.k.wakes <= r.k.presses);
  }
  CHECK(sleeps > 1000); CHECK(wakes > 1000);
  printf("%d checks, %d failed; random runs: %llu sleeps, %llu wakes\n", checks, failed, (unsigned long long)sleeps, (unsigned long long)wakes);
  return failed != 0;
}
