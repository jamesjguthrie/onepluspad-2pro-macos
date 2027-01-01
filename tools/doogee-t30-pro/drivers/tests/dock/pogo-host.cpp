// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of HidReport.h, DockPins.h, PogoDock.h and MusbHost.h against a model of the controller, the pins and the case. Run: run.sh   (an argument: show the notes)
#include "bench.h"
static void parser() {
  Descriptor d; Input in;
  CHECK(!d.read(kBootKeyboard, sizeof kBootKeyboard)); CHECK(!d.numbered && d.has(kKeyboard) && !d.has(kMouse) && d.bytes(0, Kind::Input) == 8 && d.bytes(0, Kind::Output) == 1 && !d.bytes(0, Kind::Feature));
  const uint8_t a[] = {2, 0, 4, 5, 0, 0, 0, 0}; CHECK(in.take(d, a, 8)); CHECK(in.key(0xe1) && in.key(4) && in.key(5) && !in.key(6) && in.anything());
  const uint8_t roll[] = {2, 0, 1, 1, 1, 1, 1, 1}; CHECK(in.take(d, roll, 8)); CHECK(in.overflows == 1 && in.key(4));      // held keys stay
  CHECK(!in.take(d, a, 7) && in.ignored == 1);
  uint8_t zero[8]; CHECK(releaseReport(d, 0, zero, 8) == 8); CHECK(in.take(d, zero, 8)); CHECK(!in.anything()); CHECK(!releaseReport(d, 0, zero, 7) && !releaseReport(d, 9, zero, 8));
  CHECK(!d.read(kBootMouse, sizeof kBootMouse)); in = Input(); const uint8_t m[] = {5, 0xff, 2}; CHECK(in.take(d, m, 3)); CHECK(in.take(d, m, 3)); CHECK(in.buttons == 5 && in.dx == -2 && in.dy == 4); in.taken(); CHECK(!in.dx && in.buttons == 5);
  CHECK(!d.read(kMouseMedia.data(), unsigned(kMouseMedia.size()))); in = Input(); CHECK(d.numbered && d.bytes(1, Kind::Input) == 7 && d.bytes(2, Kind::Input) == 5 && !d.bytes(3, Kind::Input) && d.has(kConsumerControl));
  const uint8_t w[] = {1, 2, 0xfe, 0x0f, 0x80, 0xff, 1}; CHECK(in.take(d, w, 7)); CHECK(in.buttons == 2 && in.dx == -2 && in.dy == -2048 && in.wheel == -1 && in.pan == 1);
  const uint8_t v[] = {2, 0xe9, 0, 0, 0}; CHECK(in.take(d, v, 5)); CHECK(in.consumer[0] == 0xe9 && in.buttons == 2); const uint8_t v0[] = {2, 0, 0, 0, 0}; CHECK(in.take(d, v0, 5)); CHECK(!in.consumer[0]);
  const V t = touchpad(); CHECK(!d.read(t.data(), unsigned(t.size()))); CHECK(d.has(kTouchpad) && d.has(kMouse) && d.bytes(4, Kind::Input) == 1 + 30 + 2 + 1 + 1 && d.bytes(3, Kind::Feature) == 2); const Field *f = d.find(Kind::Feature, kInputMode); CHECK(f && f->id == 3 && f->size == 8);
  V r(35); r[0] = 4; r[1] = 3; r[2] = 7; r[3] = 0x34; r[4] = 2; r[5] = 1; r[7] = 1; r[8] = 8; r[33] = 2; r[34] = 1; in = Input(); CHECK(in.take(d, r.data(), 35)); CHECK(in.contacts == 2 && in.contact[0].tip && in.contact[0].sure && in.contact[0].id == 7 && in.contact[0].x == 0x234 && in.contact[0].y == 1 && !in.contact[1].tip && in.buttons == 1);
  // keys as a bit field (n-key rollover), an array that begins above 0, and 0..255 in one byte
  const uint8_t nkro[] = {0x05, 1, 0x09, 6, 0xa1, 1, 0x05, 7, 0x19, 0, 0x29, 0x67, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 0x68, 0x81, 2, 0xc0}; CHECK(!d.read(nkro, sizeof nkro)); in = Input(); uint8_t n[13] = {0x10, 0, 1}; CHECK(in.take(d, n, 13)); CHECK(in.key(4) && in.key(16));
  const uint8_t above[] = {0x05, 0x0c, 0x09, 1, 0xa1, 1, 0x09, 0xe9, 0x09, 0xea, 0x15, 1, 0x25, 2, 0x75, 8, 0x95, 1, 0x81, 0, 0xc0}; CHECK(!d.read(above, sizeof above));
  // broken ones are refused
  for (V b : {V{}, V{0x05}, V{0xa1, 1}, V{0xc0}, V{0xb4}, V{0x77, 0, 0, 1, 0}, V{0x85, 0}, V{0x26, 1}, V{0xa1, 1, 0xc0}, V{0x75, 32, 0x96, 0xff, 0xff, 0x81, 2}, V{0x76, 0xff, 0xff, 0x95, 2, 0x81, 2}, V{0xfe, 200, 0}}) CHECK(d.read(b.data(), unsigned(b.size())));
  std::mt19937 g(7); static const uint8_t heads[] = {5, 9, 0x15, 0x25, 0x26, 0x75, 0x95, 0x81, 0x91, 0xb1, 0x85, 0xa1, 0xc0, 0x19, 0x29, 0xa4, 0xb4, 0xfe, 0x0b, 0x96}; unsigned good = 0;
  for (gRun = 0; gRun < 400000; gRun++) {
    V x; if (gRun & 1) { x = gRun & 2 ? t : kMouseMedia; for (unsigned k = 1 + g() % 6; k--;) x[g() % x.size()] = uint8_t(g()); if (g() % 4 == 0) x.resize(g() % x.size()); } else for (unsigned k = g() % 60; k--;) x.push_back(g() % 2 ? heads[g() % sizeof heads] : uint8_t(g()));
    const uint8_t *px = x.empty() ? nullptr : &x[0];
    if (!d.read(px, unsigned(x.size()))) { good++; for (unsigned i = 0; i < d.reportCount(); i++) { const uint8_t id = d.reportNumber(i); const unsigned n2 = d.bytes(id, Kind::Input); V q(n2 ? n2 : 1); Input s;
      for (unsigned how = 0; how < 6; how++) {      // several to the same input: the sums must stand it
        for (size_t k = 0; k < q.size(); k++) q[k] = how == 0 || how == 5 ? uint8_t(g()) : how < 3 ? 0xff : k % 4 == 3 || k + 1 == q.size() ? 0x7f : 0xff;
        if (d.numbered) q[0] = id; CHECK(s.take(d, q.data(), unsigned(q.size())) == (n2 > 0)); } } } }
  gRun = 0; printf("report descriptors: passed (%u of 400000 random ones were usable)\n", good); }

static void pinWords() {
  PinWords w = {}; w.dir1 = 0x3ff7fc; w.out1 = 0x1020e0; w.in1 = 0x1028e0; w.in0 = ~0x0e7fe50eu & 0xffffffff; w.pullUpA = 5u << 20;      // out1 and in1 as metal76 showed them; in0 from the raw interrupt state since 21 December
  CHECK(atRest(w)); CHECK(docked(w) && !lidClosed(w)); CHECK(pin(w, 34).output && !pin(w, 34).out && pin(w, 10).pullUp && !pin(w, 10).pullDown); w.in0 |= 1u << 10; CHECK(!docked(w)); w.in0 &= ~(1u << 10); w.mode10 = 0x100; CHECK(!docked(w)); w.mode10 = 0; w.dir0 = 1u << 10; CHECK(!docked(w));
  for (uint32_t b : {kSwitchBit, kPowerBit, kEnableBit}) { PinWords x = w; x.out1 |= b; CHECK(!atRest(x)); x = w; x.in1 |= b; CHECK(!atRest(x)); x = w; x.dir1 &= ~b; CHECK(!atRest(x)); } PinWords x = w; x.mode34 = 1u << 16; CHECK(!atRest(x) && pin(x, 36).mode == 1); x = w; x.mode41 = 1u << 4; CHECK(!atRest(x) && pin(x, 41).mode == 1); x = w; x.mode34 = 1u << 8; CHECK(!atRest(x) && pin(x, 34).mode == 1);
  CHECK(kSwitchBit == 1u << 9 && kPowerBit == 1u << 4 && kEnableBit == 1u << 2);
  std::vector<uint32_t> asked; readPins([&](uint32_t o) { asked.push_back(o); return 0u; }); CHECK(asked.size() == 10); readPulls(x, [&](uint32_t o) { asked.push_back(o); return 0u; }, [&](uint32_t o) { asked.push_back(o); return 0u; }); CHECK(asked.size() == 14); puts("pins: passed"); }

static void modes() {
  { Bench b(composite()); b.attach(); b.ms(3600000); CHECK(!b.w.sets && b.w.gadget && !b.w.cables); }      // an hour with the case attached: nothing is ever switched by itself
  { Bench b(composite()); CHECK(b.dock.start(Trial::Keyboard, 20) == Answer::NotDocked); b.attach(); for (unsigned s : {0u, 601u, 100000u}) CHECK(b.dock.start(Trial::Keyboard, s) == Answer::NoLimit && b.dock.start(Trial::Power, s) == Answer::NoLimit); CHECK(b.dock.start(Trial::Power, 5, 61) == Answer::NoLimit);
    b.w.foreign = true; CHECK(b.dock.start(Trial::Keyboard, 20) == Answer::PinsNotAtRest); b.w.foreign = false; CHECK(b.dock.renew(20) == Answer::NotOn); CHECK(!b.w.sets); }
  { Bench b(composite()); b.attach(); CHECK(b.dock.start(Trial::PowerCable, 121) == Answer::NoLimit); const uint64_t t = b.w.us; b.on(600); while (b.w.us - t < 599000000) b.ms(1); CHECK(b.dock.state == State::On && !b.cuts); b.ms(2500); CHECK(b.dock.state == State::Cable && b.dock.last == End::Time && b.w.gadget && b.w.us - t < 602600000); }      // image C: 600 s, and not longer
  { Bench b(composite()); b.attach(); const uint64_t t = b.w.us; b.on(20); CHECK(b.dock.state == State::On && b.w.open.size() == 3 && !b.w.gadget); CHECK(b.dock.start(Trial::Power, 5) == Answer::Busy);
    CHECK(b.w.trace.size() == 3 && b.w.trace[0].second == kSwitchBit && b.w.trace[1].second == (kSwitchBit | kPowerBit) && b.w.trace[2].second == kAllBits && b.w.trace[2].first - b.w.trace[1].first >= 50000);      // Android's order
    b.ms(25000); CHECK(b.dock.state == State::Cable && b.dock.last == End::Time && b.w.gadget); CHECK(b.w.trace.size() == 6 && b.w.trace[3].second == (kPowerBit | kEnableBit) && b.w.trace[5].second == 0 && b.w.trace[5].first - t < 20300000); CHECK(!b.cuts);
    b.on(5); CHECK(b.dock.state == State::On && b.w.open.size() == 3); b.ms(3000); CHECK(b.dock.renew(0) == Answer::NoLimit && b.dock.renew(700) == Answer::NoLimit && b.dock.renew(5) == Answer::Ok); b.ms(4000); CHECK(b.dock.state == State::On); b.ms(1500); CHECK(b.dock.state == State::Cable); }
  { Bench b(composite()); b.attach(); b.w.pull(); CHECK(b.dock.start(Trial::Power, 3, 10) == Answer::Ok); b.ms(9900); CHECK(!b.w.sets); b.ms(300); CHECK((b.w.out1 & kAllBits) == (kPowerBit | kEnableBit) && b.w.gadget && b.dock.state == State::On); b.ms(3200); CHECK(b.dock.state == State::Cable && !b.w.cables && b.w.gadget && b.dock.last == End::Time); }      // 5 V only: the log goes on
  { Bench b(composite()); b.attach(); b.w.pull(); b.ms(200); CHECK(b.dock.start(Trial::Power, 60) == Answer::Ok); b.ms(2000); CHECK(b.dock.state == State::On); b.w.attached = false; b.ms(150); CHECK(b.dock.state == State::Cable && b.dock.last == End::Off && !(b.w.out1 & kAllBits)); }      // no 5 V on open pins
  { Bench b(composite()); b.attach(); CHECK(b.dock.start(Trial::Keyboard, 3, 10) == Answer::Ok); b.ms(1000); b.dock.stop(); b.ms(20000); CHECK(!b.w.sets && b.dock.last == End::Asked); CHECK(b.dock.start(Trial::Keyboard, 3, 10) == Answer::Ok); b.w.attached = false; b.ms(20000); CHECK(!b.w.sets && b.dock.last == End::Off); }
  { Bench b(composite()); b.attach(); b.on(60); b.w.attached = false; const uint64_t t = b.w.us; b.ms(200); CHECK(b.dock.state == State::Cable && (b.dock.last == End::Off || b.dock.last == End::Lost) && b.w.gadget && b.w.trace.back().first - t < 200000); b.w.attached = true; b.ms(5000); CHECK(b.dock.state == State::Cable); b.on(10); CHECK(b.dock.state == State::On); }
  { Bench b(nullptr); b.attach(); for (int i = 0; i < 3; i++) { const uint64_t t = b.w.us; b.on(60); CHECK(b.dock.state == State::Cable && b.dock.last == End::NothingFound && b.w.gadget && b.w.us - t < 8500000); } CHECK(b.dock.start(Trial::Keyboard, 60) == Answer::TooManyFailures); b.w.attached = false; b.ms(100); b.attach(); CHECK(b.dock.start(Trial::Keyboard, 60) == Answer::Ok); }
  for (unsigned at = 1000; at < 1500000; at += 7919) {      // told to stop, or the case off, at any moment of the start: always back, soon
    for (int off : {0, 1}) { gRun = at; Bench b(hubWith([] { std::vector<std::unique_ptr<Fake>> c; c.push_back(composite()); return c; }())); b.attach(); CHECK(b.dock.start(Trial::Keyboard, 60) == Answer::Ok); b.w.stopAt = b.w.us + at; b.w.event = [&] { if (off) b.w.attached = false; else b.dock.stop(); }; const uint64_t t = b.w.us; b.ms(1); b.ms(2000); CHECK(b.dock.state == State::Cable && b.w.gadget && !(b.w.out1 & kAllBits)); CHECK(b.w.trace.back().first < t + at + 400000); } }
  gRun = 0;
  { Bench b(composite()); b.attach(); b.on(5); b.w.sticky = true; b.ms(6000); CHECK(b.dock.state == State::Stuck && b.w.gadget); CHECK(b.dock.start(Trial::Keyboard, 5) == Answer::Stuck); b.w.sticky = false; b.ms(5000); CHECK(b.cuts && !(b.w.out1 & kAllBits)); }      // a pin that stays high: said, never tried again, and cut again and again
  { Bench b(composite()); b.attach(); b.on(5); CHECK(!b.dock.overdue(b.w.us)); CHECK(!b.dock.overdue(b.w.us + 2000000)); CHECK(b.dock.overdue(b.w.us + 3100000)); b.dock.cut(); CHECK(!(b.w.out1 & kAllBits)); }      // the thread hangs: the timer cuts
  { Bench b(composite()); b.attach(); b.on(5); b.w.cableFails = 2; b.ms(6000); CHECK(b.w.gadget && b.w.cables == 3); }      // the cable's side is tried again
  { Bench b(composite()); b.attach(); CHECK(b.dock.start(Trial::Power, 5) == Answer::InputThere && !b.w.sets); CHECK(b.dock.start(Trial::PowerCable, 5) == Answer::Ok); b.ms(1000); CHECK(b.dock.state == State::On && b.w.gadget && (b.w.out1 & kAllBits) == (kPowerBit | kEnableBit)); b.ms(5000); CHECK(b.dock.state == State::Cable && b.dock.last == End::Time && !b.w.cables); }      // with the cable: another command
  { Bench b(composite()); b.w.joined = true; b.attach(); b.w.pull(); b.ms(200); CHECK(b.dock.start(Trial::Power, 25) == Answer::Ok); b.ms(3000); CHECK(b.dock.state == State::Cable && b.dock.last == End::Voltage && b.dock.failures == 1);      // seen once: nothing but the trial without a cable, until that has passed
    b.w.cableIn = true; b.ms(200); CHECK(b.dock.start(Trial::PowerCable, 5) == Answer::VoltageSeen && b.dock.start(Trial::Keyboard, 5) == Answer::VoltageSeen); b.w.pull(); b.w.joined = false; b.ms(200); CHECK(b.dock.start(Trial::Power, 5) == Answer::Ok); b.ms(8000); CHECK(b.dock.last == End::Time && b.dock.start(Trial::Keyboard, 5) == Answer::VoltageSeen);
    CHECK(b.dock.start(Trial::Power, 25) == Answer::Ok); b.ms(28000); CHECK(b.dock.last == End::Time && b.dock.start(Trial::Keyboard, 5) == Answer::Ok); }
  for (Trial t : {Trial::PowerCable, Trial::Keyboard}) { Bench b(composite()); b.attach(); b.w.battery = 29; b.ms(200); CHECK(b.dock.start(t, 5) == Answer::BatteryLow); b.w.battery = 30; b.w.chargerFault = true; b.ms(200); CHECK(b.dock.start(t, 5) == Answer::Fault); b.w.chargerFault = false; b.ms(200); CHECK(b.dock.start(t, 60) == Answer::Ok); b.ms(3000); b.w.battery = 26; b.ms(1000); CHECK(b.dock.state == State::On);
    b.w.battery = 24; b.ms(500); CHECK(b.dock.state == State::Cable && b.dock.last == End::Battery); b.w.battery = 80; b.ms(200); CHECK(b.dock.start(t, 60) == Answer::Ok); b.ms(3000); b.w.chargerFault = true; b.ms(500); CHECK(b.dock.state == State::Cable && b.dock.last == End::Fault);
    b.w.chargerFault = false; b.ms(200); CHECK(b.dock.start(t, 100) == Answer::Ok); b.ms(3000); b.w.chargerDead = true; b.ms(1500); CHECK(b.dock.state == State::On); b.ms(700); CHECK(b.dock.state == State::Cable && b.dock.last == End::Blind); CHECK(b.dock.start(t, 5) == Answer::NoReading); }
  { Bench b(composite()); b.attach(); b.w.bc12Refuses = true; b.on(20); CHECK(b.dock.state == State::Cable && b.dock.last == End::Detection && b.w.gadget && !(b.w.out1 & kAllBits)); for (auto &t : b.w.trace) CHECK(!t.second); }      // BC1.2 stays on: the switch never moves
  { Bench b(composite()); b.attach(); b.on(5); CHECK(b.dock.measuring()); b.ms(5000); CHECK(b.dock.state == State::Cable && b.dock.measuring()); b.ms(1500); CHECK(!b.dock.measuring() && b.w.said("dock: after:")); }
  { Bench b(composite()); b.attach(); b.on(5); b.w.cableFails = 6; b.ms(5300); CHECK(b.dock.cableOwed() && b.dock.start(Trial::Keyboard, 5) == Answer::CableOwed && b.w.said("THE CABLE'S SIDE DID NOT START")); b.ms(4000); CHECK(!b.dock.cableOwed() && b.w.cables == 7 && b.w.said("works again, try 7")); b.ms(5000); CHECK(b.w.cables == 7); }
  { Bench b(composite()); b.attach(); b.w.pull(); b.ms(200); CHECK(b.dock.start(Trial::Power, 25) == Answer::Ok); b.ms(3000); CHECK(b.dock.state == State::On); b.w.cableIn = true; b.w.everSeen = false; b.dock.stop(); b.ms(1); CHECK(b.dock.last == End::Voltage && b.dock.start(Trial::Keyboard, 5) == Answer::VoltageSeen); }      // voltage and `stop` at the same moment: the voltage is remembered
  { Bench b(composite()); b.attach(); b.w.pull(); b.ms(200); CHECK(b.dock.start(Trial::Power, 25) == Answer::Ok); while (!b.w.sets) { b.w.event = [&] { b.w.cableIn = true; b.w.everSeen = false; }; b.w.stopAt = b.w.us + 30000; b.ms(1); } CHECK(b.dock.last == End::Voltage); for (auto &t : b.w.trace) CHECK(!(t.second & kEnableBit)); }      // it appears within the 50 ms: the load switch never closes
  { Bench b(composite(), false); b.attach(); CHECK(!b.dock.isProved() && b.dock.start(Trial::Keyboard, 5) == Answer::NotProved && b.dock.start(Trial::PowerCable, 5) == Answer::NotProved && b.dock.start(Trial::Power, 5, 5) == Answer::Ok && b.dock.passedBefore() == Answer::Busy); b.dock.stop(); b.ms(5);      // the command of its own
    CHECK(!b.dock.isProved() && b.dock.passedBefore() == Answer::Ok && b.dock.isProved() && b.w.said("told that 5 V alone")); b.on(5); CHECK(b.dock.state == State::On && b.dock.passedBefore() == Answer::Busy); b.ms(7000);
    b.w.pull(); b.ms(200); CHECK(b.dock.start(Trial::Power, 25) == Answer::Ok); b.ms(3000); b.w.joined = true; b.ms(500); CHECK(b.dock.last == End::Voltage && !b.dock.isProved() && b.dock.passedBefore() == Answer::VoltageSeen && b.dock.start(Trial::Keyboard, 5) == Answer::VoltageSeen); b.w.joined = false; b.ms(2000);      // what was seen counts more than what is said
    CHECK(b.dock.start(Trial::Power, 25) == Answer::Ok); b.ms(28000); CHECK(b.dock.isProved() && b.w.said("5 V alone: 25 s without voltage")); }
  { Bench b(composite()); b.attach(); b.on(20); b.dock.cut(); CHECK(b.dock.wasCut() && b.dock.renew(20) == Answer::WasCut); b.ms(5); CHECK(b.dock.state == State::Cable && b.dock.last == End::Cut && b.w.gadget && b.dock.start(Trial::Keyboard, 5) == Answer::WasCut && b.w.said("CUT by")); }
  { Bench b(composite()); b.w.conversionFails = true; b.attach(); b.w.pull(); b.ms(200); CHECK(b.dock.start(Trial::Power, 25) == Answer::NoReading); CHECK(b.dock.start(Trial::Power, 25, 2) != Answer::Ok); b.ms(5000); CHECK(!b.w.sets);      // a conversion fails: no good reading at all
    b.w.conversionFails = false; b.ms(200); CHECK(b.dock.start(Trial::Power, 25) == Answer::Ok); b.ms(5000); CHECK(b.dock.state == State::On); b.w.conversionFails = true; b.ms(5); CHECK(b.dock.state == State::Cable && b.dock.last == End::Blind); }
  puts("cable or keyboard: passed"); }

static void timerRuns() {      // no second timer: nothing begins, and what runs ends. Voltage that poll() sees itself is not a cut
  { Bench b(composite()); b.attach(); b.w.timerGone = true; for (Trial t : {Trial::PowerCable, Trial::Keyboard}) CHECK(b.dock.start(t, 20) == Answer::NoTimer); CHECK(!b.w.sets); }
  for (Trial t : {Trial::PowerCable, Trial::Keyboard}) { Bench b(composite()); b.attach(); CHECK(b.dock.start(t, 20) == Answer::Ok); b.ms(3000); CHECK(b.dock.state == State::On); b.w.timerGone = true; b.ms(2); CHECK(b.dock.state == State::Cable && b.dock.last == End::NoTimer && !(b.w.out1 & kAllBits) && b.w.gadget); }
  { Bench b(composite()); b.attach(); b.w.pull(); b.ms(200); CHECK(b.dock.start(Trial::Power, 60) == Answer::Ok); b.ms(3000); b.w.cableIn = true; b.ms(300); CHECK(b.dock.last == End::Voltage && !b.cuts && !b.dock.wasCut()); }
  puts("second timer: passed"); }

static void bus() {
  { Bench b(composite()); b.attach(); b.on(100); CHECK(b.w.said("1234:9999")); CHECK(b.w.said("keyboard") && b.w.said("touchpad with a finger mode")); auto &f = b.device->faces;
    f[0].out = {{2, 0, 4, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}}; b.ms(1); b.ms(1); b.ms(1); CHECK(b.w.got.size() == 2 && b.w.got[0].second[2] == 4 && !b.w.open[0].second.anything());
    f[1].out = {{1, 0, 5, 0, 0, 0, 0}}; b.ms(3); CHECK(b.w.open[1].second.dx == 5);
    f[0].out = {{0, 0, 6, 0, 0, 0, 0, 0}}; b.ms(3);      // an odd number of packets, so that clearing the refusal must also start the toggles anew
    f[0].out = {{0, 0, 9, 0, 0, 0, 0, 0}}; f[0].halted = true; b.ms(5); CHECK(b.host->count.stalls == 1 && b.w.open[0].second.key(9));      // refused once: cleared, nothing lost
    CHECK(b.host->fingers(2, true) == 2); CHECK(f[2].mode == 3); V r(35); r[0] = 4; r[1] = 3; r[33] = 1; f[2].out = {r}; b.ms(3); CHECK(b.w.open[2].second.contacts == 1 && b.w.open[2].second.contact[0].tip); CHECK(b.host->fingers(2, false) == 2 && f[2].mode == 0); CHECK(b.host->fingers(0, true) < 0);
    const uint8_t twenty[20] = {9}; CHECK(b.host->setReport(2, Kind::Feature, twenty, 20) == 20);
    const uint8_t led = 2; CHECK(b.host->setReport(0, Kind::Output, &led, 1) == 1); b.ms(1000); CHECK(b.dock.state == State::On); f[0].halted = true; b.device->alwaysHalted = true; b.ms(50); CHECK(b.dock.state == State::Cable && b.dock.last == End::Lost); }
  { auto k = keyboard(); k->faces[0] = {0, 0, 1, 8, touchpad()}; Bench b(std::move(k)); b.attach(); b.on(60); V r(35); r[0] = 4; r[1] = 3; r[4] = 0; r[33] = 1; for (int i = 0; i < 40; i++) b.device->faces[0].out.push_back(r); b.ms(400); CHECK(b.w.got.size() == 40); for (auto &g : b.w.got) CHECK(g.second == r); }      // 35 bytes in packets of 8
  { std::vector<std::unique_ptr<Fake>> c; c.push_back(keyboard()); c.push_back(nullptr); auto low = keyboard(); low->speed = Speed::Low; low->product = 0x77; low->faces[0] = {1, 2, 1, 4, BYTES(kBootMouse)}; c.push_back(std::move(low)); Bench b(hubWith(std::move(c))); b.attach(); b.on(60); CHECK(b.w.open.size() == 2);
    b.device->children[2]->faces[0].out = {{1, 3, 4}}; b.device->children[0]->faces[0].out = {{0, 0, 30, 0, 0, 0, 0, 0}}; b.ms(5); CHECK(b.w.open[0].second.key(30) && b.w.open[1].second.dx == 3); }
  { std::vector<std::unique_ptr<Fake>> c; c.push_back(keyboard()); c.push_back(composite()); c[0]->silent = true; Bench b(hubWith(std::move(c))); b.attach(); b.on(60); CHECK(b.dock.state == State::On && b.w.open.size() == 3); CHECK(b.w.said("hub port 1 left out")); }
  { auto k = keyboard(); k->speed = Speed::Low; Bench b(std::move(k)); b.attach(); b.on(60); CHECK(b.w.open.size() == 1); }
  { auto k = keyboard(); k->refuseIdle = true; k->slow = true; Bench b(std::move(k)); b.attach(); b.on(60); CHECK(b.w.open.size() == 1); }
  { auto k = keyboard(); k->refuseDescriptor = true; Bench b(std::move(k)); b.attach(); b.on(60); CHECK(b.w.open.size() == 1 && b.w.open[0].first->boot && b.device->faces[0].boot); b.device->faces[0].out = {{0, 0, 4, 0, 0, 0, 0, 0}}; b.ms(3); CHECK(b.w.open[0].second.key(4)); }
  { auto k = composite(); k->faces[1].descriptor = {0xa1, 1}; Bench b(std::move(k)); b.attach(); b.on(60); CHECK(b.w.open.size() == 2 && b.w.open[1].first->number == 2); }      // one bad interface: the others work
  { auto k = keyboard(); k->badConfiguration = true; Bench b(std::move(k)); b.attach(); b.on(60); CHECK(b.dock.state == State::Cable && b.dock.last == End::NothingFound); }
  { Bench b(composite()); b.attach(); b.on(100); b.device->silent = true; b.ms(2000); CHECK(b.dock.state == State::Cable && b.dock.last == End::Lost && b.w.gadget); b.device->silent = false; b.on(100); CHECK(b.dock.state == State::On); }
  { auto k = keyboard(); V v = k->configuration(); v[v.size() - 7] = 200; k->fuzz = v; Bench b(std::move(k)); b.attach(); b.on(60); CHECK(b.dock.last == End::NothingFound && b.w.said("a wrong length in the configuration")); }      // the last piece says it is longer than what is there
  { std::vector<std::unique_ptr<Fake>> c; for (int i = 0; i < 2; i++) { c.push_back(composite()); c[size_t(i)]->slow = true; } Bench b(hubWith(std::move(c))); b.device->slow = true; b.attach(); const uint64_t t = b.w.us; b.on(100); CHECK(b.dock.state == State::Cable && b.dock.last == End::NothingFound && b.w.us - t < 8500000); }      // answers, but far too slowly: 8 s, then the cable
  for (int n = 0; n < 40; n++) for (int how : {0, 1}) { gRun = unsigned(n); std::vector<std::unique_ptr<Fake>> c; c.push_back(composite()); (how ? c[0]->silentAfter : c[0]->dieAfter) = n; Bench b(hubWith(std::move(c))); b.attach(); const uint64_t t = b.w.us; b.on(100); CHECK(b.w.us - t < 8500000); b.ms(3000); if (b.dock.state == State::Cable) CHECK(b.w.gadget); }
  std::mt19937 g(11); unsigned came = 0;
  for (gRun = 0; gRun < 3000; gRun++) { auto k = composite(); V v = k->configuration(); for (unsigned i = 1 + g() % 4; i--;) v[4 + g() % (v.size() - 4)] = uint8_t(g() % 2 ? g() % 12 : g()); if (g() % 5 == 0) v[2] = uint8_t(g()); k->fuzz = v; Bench b(std::move(k)); for (auto &f : b.device->faces) if (g() % 6 == 0) f.descriptor[g() % f.descriptor.size()] = uint8_t(g());
    b.attach(); CHECK(b.dock.start(Trial::Keyboard, 10) == Answer::Ok);
    b.dock.poll(); came += b.dock.state == State::On; b.ms(20); b.dock.stop(); b.ms(200); CHECK(b.dock.state == State::Cable && b.w.gadget); }
  gRun = 0; printf("bus: passed (%u of 3000 damaged configurations still gave an interface)\n", came); }

static void anything() {      // commands, the case on and off, refusals, silence, at random; the rules are checked in Bench::ms and World::set
  std::mt19937 g(3); unsigned runs = 0, keys = 0;
  for (gRun = 0; gRun < 1500; gRun++) {
    std::vector<std::unique_ptr<Fake>> c; c.push_back(composite()); const bool proved = gRun % 4; Bench b(g() % 2 ? composite() : hubWith(std::move(c)), proved); Fake *k = b.device->hub() ? b.device->children[0].get() : b.device.get(); uint64_t high = 0, limit = 0;
    for (unsigned s = 0; s < 40; s++) {
      switch (g() % 11) {
      case 0: b.w.attached = !b.w.attached; break; case 1: case 2: case 3: { const unsigned n = g() % 10; if (b.dock.start(g() % 4 ? Trial::Keyboard : g() % 2 ? Trial::Power : Trial::PowerCable, n, g() % 3) == Answer::Ok) limit = n; break; }
      case 4: b.dock.stop(); break; case 5: { const unsigned n = g() % 10; if (b.dock.renew(n) == Answer::Ok) { limit = n; high = 0; } break; } case 6: k->silent = g() % 2; break; case 7: k->faces[0].halted = true; break;
      case 9: if (b.w.cableIn) b.w.pull(); else b.w.cableIn = true; break; case 10: b.w.cableFails = g() % 6; break;
      case 8: b.w.stopAt = b.w.us + g() % 3000000; b.w.event = [&, w = g() % 3] { if (w == 0) b.w.attached = false; else if (w == 1) k->silent = true; else b.dock.stop(); }; break; }
      if (g() % 2) { const uint8_t u = uint8_t(4 + g() % 90); k->faces[0].out.push_back({0, 0, u, 0, 0, 0, 0, 0}); }
      if (g() % 4 == 0) k->faces[0].out.clear();
      for (unsigned m = g() % 1500; m--;) { const uint64_t t = b.w.us; b.ms(1); if (b.w.out1 & kAllBits) { high += b.w.us - t; CHECK(high <= (limit + 1) * kSecond); } else high = 0; if (!proved && b.dock.state == State::On) CHECK(b.dock.trial == Trial::Power); }      // no trial here is long enough to pass
    }
    b.dock.stop(); b.w.attached = false; b.ms(6000); CHECK(b.dock.state == State::Cable && b.w.gadget && !b.cuts); runs += b.dock.runs; keys += unsigned(b.w.got.size()); }
  gRun = 0; printf("anything at random: passed (%u times switched, %u reports)\n", runs, keys); }

int main(int argc, char **) { loud = argc > 1; parser(); pinWords(); modes(); timerRuns(); bus(); anything(); puts("POGOTEST: PASSED"); }
