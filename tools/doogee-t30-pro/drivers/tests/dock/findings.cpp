// SPDX-License-Identifier: BSD-2-Clause-Patent
// One case for each finding on the core of the five reviews of 31 December 2026 (from "first without a cable" on: the second one, from "hang with the cable put in" on: the third, from "told to stop at any place" on: the fourth, from "hang, then stop" on: the fifth). Every one of them FAILS on the headers as they were before (seen then; tests/mutants.py puts the mistakes back in).
// Uses only what the old headers had too. findings N: case N alone (run.sh runs them side by side); without a number: how many there are.
#include "bench.h"

static bool on5V(const World &w) { return w.out1 & (kPowerBit | kEnableBit); }
static void trial(Bench &b, unsigned seconds, unsigned after) { b.attach(); CHECK(b.dock.start(Trial::Power, seconds, after) == Answer::Ok); }

static void cableStillIn() {      // told 15 s, but the cable stays: our 5 V must never come on
  Bench b(composite()); trial(b, 25, 15); b.ms(240000); CHECK(!b.w.sets && b.dock.state == State::Cable && b.w.gadget); }
static void slowlyFalling() {      // out after 5 s, but the voltage takes a minute to fall: wait for it, then begin
  Bench b(composite()); b.w.fallMs = 60000; trial(b, 25, 15); b.ms(5000); b.w.pull(); for (unsigned i = 0; i < 48000; i++) { b.ms(1); CHECK(!on5V(b.w)); } b.ms(3000); CHECK(on5V(b.w)); b.ms(27000); CHECK(!on5V(b.w) && b.dock.last == End::Time); }
static void voltageAppears() {      // the rails are joined, wholly or in part (then the charger's power bit stays off), or somebody puts the cable in
  for (int how = 0; how < 3; how++) { Bench b(composite()); b.w.joined = how < 2; b.w.joinedMv = how ? 2500 : 5000; b.attach(); b.w.pull(); b.ms(200); CHECK(b.dock.start(Trial::Power, 25, 2) == Answer::Ok);
    if (how == 2) { b.ms(8000); CHECK(on5V(b.w)); b.w.cableIn = true; b.ms(150); CHECK(!on5V(b.w)); } else { unsigned high = 0; for (unsigned i = 0; i < 10000; i++) { b.ms(1); high += on5V(b.w); } CHECK(b.w.sets && high < 250); }
    CHECK(b.dock.state == State::Cable && b.w.gadget); } }
static void lowBattery() { Bench b(composite()); b.w.battery = 29; b.attach(); b.w.pull(); b.ms(200); CHECK(b.dock.start(Trial::Power, 25) != Answer::Ok); CHECK(b.dock.start(Trial::Keyboard, 25) != Answer::Ok); b.ms(1000); CHECK(!b.w.sets); }
static void noReading() {      // the charger does not answer: no trial without a cable, and a running one ends
  Bench b(composite()); b.attach(); b.w.pull(); b.ms(200); CHECK(b.dock.start(Trial::Power, 25, 2) == Answer::Ok); b.ms(5000); CHECK(on5V(b.w)); b.w.chargerDead = true; b.ms(800); CHECK(!on5V(b.w)); const unsigned sets = b.w.sets;
  b.dock.start(Trial::Power, 25, 1); b.ms(240000); CHECK(b.w.sets == sets && b.dock.state == State::Cable); }
static void eachSecond() {      // the proof of a trial: a line before, one a second, one after
  Bench b(composite()); b.attach(); b.w.pull(); b.ms(200); CHECK(b.dock.start(Trial::Power, 25, 2) == Answer::Ok); b.ms(40000); unsigned before = 0, during = 0, after = 0; for (auto &l : b.w.log) if (l.find(" mV ") != std::string::npos) { before += l.find("before") != std::string::npos; during += l.find("during") != std::string::npos; after += l.find("after:") != std::string::npos; }
  CHECK(before == 1 && during >= 24 && during <= 26 && after == 1); }
static void cableOwed() {      // the cable's side does not start 3, 10, 100 times: tried until it does, nothing else before
  for (unsigned fails : {3u, 10u, 100u}) { gRun = fails; Bench b(composite()); b.attach(); b.on(5); b.w.cableFails = fails; b.ms(6000); if (fails > 3) CHECK(b.dock.start(Trial::Keyboard, 5) != Answer::Ok); b.ms(fails * 1000 + 2000); CHECK(b.w.gadget && b.w.cables == fails + 1 && b.dock.state == State::Cable); CHECK(b.dock.start(Trial::Keyboard, 5) == Answer::Ok); }
  gRun = 0; { Bench b(composite()); b.attach(); b.on(5); b.w.sticky = true; b.w.cableFails = 10; b.ms(20000); CHECK(b.dock.state == State::Stuck && b.w.gadget); } }
static void levelAtThePin() {      // the output word says one thing, the pin another
  for (uint32_t bit : {kSwitchBit, kPowerBit, kEnableBit}) { gRun = bit;
    { Bench b(composite()); b.w.heldLow = bit; b.attach(); b.on(20); b.ms(100); CHECK(b.dock.state == State::Cable && b.dock.last == End::SwitchFailed && !(b.w.out1 & kAllBits) && b.w.gadget && !b.w.hosts); }
    { Bench b(composite()); b.w.heldHigh = bit; b.attach(); CHECK(b.dock.start(Trial::Keyboard, 20) == Answer::PinsNotAtRest); }
    { Bench b(composite()); b.attach(); b.on(5); b.w.heldHigh = bit; b.ms(6000); CHECK(b.dock.state == State::Stuck && !(b.w.out1 & kAllBits) && b.w.gadget); }
    { Bench b(composite()); b.attach(); b.on(20); CHECK(b.dock.state == State::On); b.w.turned = bit; b.ms(200); CHECK(b.dock.state != State::On && !(b.w.out1 & kAllBits) && b.dock.last == End::SwitchFailed); } } }
static void hostMode() {      // the controller shows a speed bit but stays in device mode
  Bench b(composite()); b.w.staysDevice = true; b.attach(); b.on(60); CHECK(b.dock.state == State::Cable && b.dock.last == End::NothingFound && !b.w.attaches); CHECK(b.w.said("not in host mode")); }
static void bc12() { Bench b(composite()); b.attach(); b.on(5); CHECK(b.dock.state == State::On && !b.w.bc12AtSwitch && !b.w.bc12); b.ms(6000); CHECK(b.dock.state == State::Cable && b.w.bc12); }      // off before the switch moves, put back afterwards

static void farMovement() {
  const uint8_t wide[] = {0x05, 1, 0x09, 2, 0xa1, 1, 0x09, 0x30, 0x17, 0, 0, 0, 0x80, 0x27, 0xff, 0xff, 0xff, 0x7f, 0x75, 32, 0x95, 1, 0x81, 6, 0xc0}; Descriptor d; CHECK(!d.read(wide, sizeof wide)); Input in;
  const uint8_t far[] = {0xff, 0xff, 0xff, 0x7f}, back[] = {0, 0, 0, 0x80}; for (int i = 0; i < 5; i++) CHECK(in.take(d, far, 4)); CHECK(in.dx > 0); in.taken(); for (int i = 0; i < 5; i++) CHECK(in.take(d, back, 4)); CHECK(in.dx < 0); }
static void farKeys() {
  const uint8_t keys[] = {0x05, 1, 0x09, 6, 0xa1, 1, 0x05, 7, 0x19, 0, 0x29, 0xff, 0x17, 0, 0, 0, 0x80, 0x27, 0xff, 0xff, 0xff, 0x7f, 0x75, 32, 0x95, 2, 0x81, 0, 0xc0}; Descriptor d; CHECK(!d.read(keys, sizeof keys)); Input in;
  const uint8_t all[] = {0xff, 0xff, 0xff, 0x7f, 0xff, 0xff, 0xff, 0xff}; CHECK(in.take(d, all, 8)); CHECK(!in.anything()); const uint8_t a[] = {4, 0, 0, 0x80, 0, 0, 0, 0x80}; CHECK(in.take(d, a, 8)); CHECK(in.key(4)); }

// A mouse behind something we have no room for: it must still work
static void limitCase(const V &before, bool numbered) {
  const V mouse = {0x05, 1, 0x09, 2, 0xa1, 1, 0x05, 9, 0x19, 1, 0x29, 3, 0x15, 0, 0x25, 1, 0x95, 3, 0x75, 1, 0x81, 2, 0x95, 1, 0x75, 5, 0x81, 1, 0x05, 1, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7f, 0x75, 8, 0x95, 2, 0x81, 6, 0xc0};
  V v; if (numbered) { v = mouse; v.insert(v.begin() + 6, {0x85, 1}); v.insert(v.end(), before.begin(), before.end()); } else { v = before; v.insert(v.end(), mouse.begin(), mouse.end()); }
  auto k = keyboard(); k->faces[0] = {0, 0, 1, 64, v}; Bench b(std::move(k)); b.attach(); b.on(60); CHECK(b.dock.state == State::On && b.w.open.size() == 1 && b.w.open[0].first->descriptorBytes == v.size()); Descriptor d; CHECK(!d.read(v.data(), unsigned(v.size())));
  const unsigned n = d.bytes(numbered ? 1 : 0, Kind::Input); V r(n); if (numbered) { r[0] = 1; r[1] = 1; r[2] = 5; } else { r[n - 3] = 1; r[n - 2] = 5; } b.device->faces[0].out = {r}; b.ms(20); CHECK(b.w.open[0].second.dx == 5 && b.w.open[0].second.buttons == 1); }
static void manyVendorFields() { V v = {0x06, 0, 0xff, 0x09, 1, 0xa1, 1, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 1}; for (int i = 0; i < 200; i++) v.insert(v.end(), {0x09, 2, 0x81, 2}); v.push_back(0xc0); limitCase(v, false); }
static void manyFields() { V v = {0x05, 1, 0x09, 6, 0xa1, 1, 0x85, 2, 0x05, 7, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 1}; for (int i = 0; i < 200; i++) v.insert(v.end(), {0x09, 4, 0x81, 2}); v.push_back(0xc0); limitCase(v, true); }
static void manyReports() { V v = {0x05, 12, 0x09, 1, 0xa1, 1, 0x15, 0, 0x25, 1, 0x75, 8, 0x95, 1}; for (uint8_t i = 2; i < 60; i++) v.insert(v.end(), {0x85, i, 0x09, 0xe9, 0x81, 2}); v.push_back(0xc0); limitCase(v, true); }
static void wideField() { limitCase({0x05, 12, 0x09, 1, 0xa1, 1, 0x75, 64, 0x95, 1, 0x09, 0xe9, 0x81, 2, 0x75, 64, 0x81, 1, 0xc0}, false); }
static void longReport() {      // a feature of 512 bytes, an input report of 300 bytes: that one is dropped to its end, the next one is right again
  V v = {0x06, 0, 0xff, 0x09, 1, 0xa1, 1, 0x85, 2, 0x15, 0, 0x26, 0xff, 0, 0x75, 8, 0x96, 0, 2, 0x09, 2, 0xb1, 2, 0x85, 3, 0x96, 0x2b, 1, 0x09, 3, 0x81, 2, 0xc0}; limitCase(v, true);
  const V mouse = {0x05, 1, 0x09, 2, 0xa1, 1, 0x85, 1, 0x09, 0x30, 0x15, 0x81, 0x25, 0x7f, 0x75, 8, 0x95, 1, 0x81, 6, 0xc0}; v[26] = 0x3f; v.insert(v.end(), mouse.begin(), mouse.end());      // 0x13f + 1 = 320 bytes: five whole packets, no short one to end it
  auto k = keyboard(); k->faces[0] = {0, 0, 1, 64, v}; Bench b(std::move(k)); b.attach(); b.on(60); CHECK(b.w.open.size() == 1); V big(320, 0x55); big[0] = 3; b.device->faces[0].out = {big, {1, 7}, big, {1, 2}}; b.ms(30); CHECK(b.w.got.size() == 2 && b.w.open[0].second.dx == 9 && b.host->count.strays == 2); }

// --- the second review
static void firstWithoutCable() {      // the core itself keeps the order, after every start of the driver anew
  for (Trial t : {Trial::PowerCable, Trial::Keyboard}) for (unsigned after : {0u, 5u}) { Bench b(composite(), false); b.w.joined = true; b.attach(); CHECK(b.dock.start(t, 20, after) != Answer::Ok); b.ms(10000); CHECK(!b.w.sets && !b.w.cables && b.w.gadget); }
  for (Trial t : {Trial::PowerCable, Trial::Keyboard}) { Bench b(composite(), false); b.attach(); b.w.pull(); b.ms(200);
    auto refused = [&] { b.ms(2500); const unsigned n = b.w.sets; CHECK(b.dock.state == State::Cable && b.dock.start(t, 5) != Answer::Ok); b.ms(100); CHECK(b.w.sets == n); };
    CHECK(b.dock.start(Trial::Power, 19) == Answer::Ok); b.ms(21000); CHECK(b.dock.last == End::Time); refused();      // too short
    CHECK(b.dock.start(Trial::Power, 60) == Answer::Ok); b.ms(30000); b.dock.stop(); b.ms(10); CHECK(b.dock.last == End::Asked); refused();      // not ended by its time
    CHECK(b.dock.start(Trial::Power, 25) == Answer::Ok); b.ms(23000); b.w.joined = true; b.ms(3000); CHECK(b.dock.last == End::Voltage); refused(); b.w.joined = false;      // voltage at the end
    CHECK(b.dock.start(Trial::Power, 25) == Answer::Ok); b.ms(29000); CHECK(b.dock.last == End::Time); b.w.cableIn = true; b.ms(200); CHECK(b.dock.start(t, 5) == Answer::Ok); b.ms(8000); CHECK(b.dock.state == State::Cable && b.dock.last == End::Time); } }
static void cutAnywhere() {      // another thread cuts between any two steps: from then on the pins are low whenever time passes (World::pass), at most the write already on its way still raises one, and the cable comes back
  for (Trial t : {Trial::Power, Trial::PowerCable, Trial::Keyboard}) { unsigned inTheWrite = 0;
    for (unsigned long k = 1; k < 1200; k += k < 200 ? 1 : 37) { gRun = k; Bench b(composite()); b.attach(); if (t == Trial::Power) b.w.pull(); b.ms(200); CHECK(b.dock.start(t, 20) == Answer::Ok); if (t == Trial::Power) b.ms(998); b.timer = false;
      b.w.calls = 0; b.w.cutIn = k; b.dock.poll(); for (unsigned i = 0; i < 3000 && !b.w.isCut; i++) b.ms(1); CHECK(b.w.isCut); b.ms(6000); inTheWrite += b.w.mayRaise;
      CHECK(b.w.raised <= b.w.mayRaise); CHECK(b.dock.state == State::Cable && b.w.gadget && !b.w.isHost && b.w.bc12 && !(b.w.out1 & kAllBits)); const unsigned n = b.w.sets; for (Trial u : {Trial::Power, Trial::PowerCable, Trial::Keyboard}) CHECK(b.dock.start(u, 5, 1) != Answer::Ok); b.ms(5000); CHECK(b.w.sets == n); }
    CHECK(inTheWrite == (t == Trial::Keyboard ? 3 : 2)); }      // every write that raises a pin was met
  gRun = 0; { Bench b(composite()); b.attach(); CHECK(b.dock.start(Trial::Keyboard, 20, 5) == Answer::Ok); b.ms(1000); b.dock.cut(); b.ms(10000); CHECK(b.dock.state == State::Cable && b.w.sets == 1 && b.w.gadget); } }      // a shutdown while it waits
static void cutIsNotPassed() {      // the thread hangs after 2 s, the timer cuts, and the thread goes on when the time is up: 5 V was on for 5 s only
  Bench b(composite(), false); b.attach(); b.w.pull(); b.ms(200); CHECK(b.dock.start(Trial::Power, 25) == Answer::Ok); b.ms(3000); CHECK(on5V(b.w)); for (unsigned i = 0; i < 30000; i++) { b.w.pass(1000); if (b.dock.overdue(b.w.us)) b.dock.cut(); } CHECK(!on5V(b.w)); b.ms(3000);
  CHECK(b.dock.state == State::Cable && b.dock.last != End::Time && !b.w.said("the time is up")); CHECK(b.dock.start(Trial::Keyboard, 5) != Answer::Ok); }

// --- the third review
static bool hangUntilLow(Bench &b, unsigned most) { for (unsigned i = 0; i < most; i++) { if (i % 250 == 249 && late(b.dock, b.w)) b.dock.cut(); if (!on5V(b.w)) return true; b.w.pass(1000); } return false; }      // poll() stands still, the timer comes every 250 ms
static void hangWithCable() {      // while the thread hangs: the cable is put in, the charger falls silent, the case is taken off
  for (int how = 0; how < 3; how++) { gRun = unsigned(how); Bench b(composite()); b.attach(); b.w.pull(); b.ms(200); CHECK(b.dock.start(Trial::Power, 60) == Answer::Ok); b.ms(3000); CHECK(on5V(b.w)); (void)late(b.dock, b.w);
    if (how == 0) b.w.cableIn = true; else if (how == 1) b.w.chargerDead = true; else b.w.attached = false; CHECK(hangUntilLow(b, how == 1 ? 1000 : 600)); b.ms(3000); CHECK(b.dock.state == State::Cable && b.dock.wasCut()); } }
static void lastLookBad() {      // the last look falls after the end of the time and is not good: not passed
  for (int how = 0; how < 3; how++) { gRun = unsigned(how); Bench b(composite(), false); b.attach(); b.w.pull(); b.ms(200); CHECK(b.dock.start(Trial::Power, 25) == Answer::Ok); while (!on5V(b.w)) b.ms(1); b.ms(24000); CHECK(on5V(b.w));
    if (how == 0) b.w.conversionFails = true; else if (how == 1) b.w.chargerFault = true; else b.w.heldLow = kPowerBit; b.w.pass(1950000); b.ms(3000);
    CHECK(b.dock.last != End::Time && !b.w.said("the time is up")); b.w.conversionFails = b.w.chargerFault = false; b.w.heldLow = 0; b.w.cableIn = true; b.ms(200); CHECK(b.dock.start(Trial::Keyboard, 5) != Answer::Ok); } }
static void stuckAtTheEnd() {      // a pin stays high when the time is up: no proof, and not the line that is taken for one
  Bench b(composite(), false); b.attach(); b.w.pull(); b.ms(200); CHECK(b.dock.start(Trial::Power, 25) == Answer::Ok); b.ms(5000); b.w.sticky = true; b.ms(25000); CHECK(b.dock.state == State::Stuck && !b.dock.isProved() && !b.w.said("are allowed until") && !b.w.said("the time is up")); }

// --- the fourth review
static void stopAnywhere() {      // told to stop between any two steps of switching on: no pin goes up any more, except by a write already on its way, and everything goes back
  for (Trial t : {Trial::Power, Trial::PowerCable, Trial::Keyboard}) { unsigned inTheWrite = 0;
    for (unsigned long k = 1; k < 1200; k += k < 200 ? 1 : 37) { gRun = k; Bench b(composite()); b.attach(); if (t == Trial::Power) b.w.pull(); b.ms(200); CHECK(b.dock.start(t, 20) == Answer::Ok); if (t == Trial::Power) b.ms(998);
      b.w.calls = 0; b.w.stopIn = k; b.dock.poll(); for (unsigned i = 0; i < 3000 && !b.w.isStopped; i++) b.ms(1); CHECK(b.w.isStopped); inTheWrite += b.w.mayRaise; b.ms(200);
      CHECK(b.w.raised <= b.w.mayRaise); CHECK(b.dock.state == State::Cable && b.dock.last == End::Asked && b.w.gadget && !b.w.isHost && b.w.bc12 && !(b.w.out1 & kAllBits)); }
    CHECK(inTheWrite == (t == Trial::Keyboard ? 3 : 2)); } gRun = 0; }

// --- the fifth review
static void hangThenStop() { for (Trial t : {Trial::PowerCable, Trial::Keyboard}) { Bench b(composite()); b.attach(); CHECK(b.dock.start(t, 60) == Answer::Ok); b.ms(3000); CHECK(on5V(b.w)); b.dock.stop(); CHECK(hangUntilLow(b, 600)); b.ms(3000); CHECK(b.dock.state == State::Cable && b.dock.wasCut() && b.w.gadget); } }
static void slowCharger() {      // switching BC1.2 off takes 1.5 s; meanwhile the time runs out, the timer dies, the charger reports a fault: no pin goes up, and everything goes back
  for (int how = 0; how < 3; how++) { gRun = unsigned(how); Bench b(composite()); b.attach(); b.w.bc12Takes = 1500; CHECK(b.dock.start(Trial::Keyboard, how ? 20 : 1) == Answer::Ok); b.w.stopAt = b.w.us + 500000; b.w.event = [&] { if (how == 1) b.w.timerGone = true; else if (how == 2) b.w.chargerFault = true; };
    b.ms(1000); for (auto &x : b.w.trace) CHECK(!x.second); CHECK(b.dock.state == State::Cable && b.dock.last == (how == 0 ? End::Time : how == 1 ? End::NoTimer : End::Fault) && b.w.gadget && b.w.bc12); } gRun = 0; }
static void stuckPutsBack() { Bench b(composite()); b.attach(); b.on(5); CHECK(b.dock.state == State::On && !b.w.bc12); b.w.sticky = true; b.ms(6000); CHECK(b.dock.state == State::Stuck && b.w.gadget && b.w.bc12); }

int main(int argc, char **argv) {
  static const struct { const char *name; void (*run)(); } all[] = {{"the cable is still in", cableStillIn}, {"the voltage falls slowly", slowlyFalling}, {"voltage appears", voltageAppears}, {"battery limit", lowBattery}, {"no reading", noReading}, {"a line each second", eachSecond}, {"the cable is owed", cableOwed},
    {"level at the pin", levelAtThePin}, {"host mode", hostMode}, {"BC1.2", bc12}, {"far movement", farMovement}, {"far keys", farKeys}, {"many vendor fields", manyVendorFields}, {"many fields", manyFields}, {"many report numbers", manyReports}, {"a wide field", wideField}, {"a long report", longReport},
    {"first without a cable", firstWithoutCable}, {"cut at any place", cutAnywhere}, {"a cut trial has not passed", cutIsNotPassed},
    {"hang with the cable put in", hangWithCable}, {"the last look was not good", lastLookBad}, {"a pin stays high at the end", stuckAtTheEnd}, {"told to stop at any place", stopAnywhere},
    {"hang, then stop", hangThenStop}, {"a slow charger", slowCharger}, {"BC1.2 after a stuck pin", stuckPutsBack}};
  const unsigned n = sizeof(all) / sizeof(all[0]); if (argc < 2) { printf("%u\n", n); return 0; }
  const unsigned i = unsigned(atoi(argv[1])); CHECK(i < n); loud = argc > 2; all[i].run(); printf("%s: passed\n", all[i].name); }
