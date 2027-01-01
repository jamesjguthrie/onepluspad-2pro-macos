// SPDX-License-Identifier: BSD-2-Clause-Patent
// Image F, in made-up time: what T30Battery reads of the port (DockSupply.h), what Plug makes of it, and the core's everyday use (PogoDock.h) behind the real Charger and with the made-up controller of musb-model.h.
// How CC and the voltage of the real chip move when a cable is put in or pulled is a guess here.
#include "bench.h"
#include "../DockPlug.h"
#include <cstdarg>
#include <set>
struct Chip {
  uint64_t t = 1000000; uint8_t state = 4, channel = 0, cc = 0x1f; unsigned mv = 5000; bool power = true, ccFails = false, adcFails = false, readyFails = false, emulator = false; std::map<uint16_t, unsigned> reads; unsigned writes = 0; std::vector<std::string> said;
  int read(uint16_t r, uint8_t *to, unsigned n) {
    reads[r]++; if (r == 0x01d) { if (ccFails) return -1; *to = cc; return 0; } if (r == 0x134) { *to = state; return 0; } if (r == 0x1e0) { *to = power | 0x40; return readyFails ? -1 : 0; } if (r == 0x1a4) { *to = 0x80; return 0; } if (r == 0x1a6) { *to = adcFails ? 0xf0 : 0; return 0; }
    CHECK(n == 2 && r == 0x1aa + 2 * (channel - 1)); const unsigned v = channel == 1 ? mv * 4 / 25 : channel == 4 ? 3200 : 400; to[0] = uint8_t(v >> 8); to[1] = uint8_t(v); return 0; }
  int write(uint16_t r, uint8_t v) { CHECK(r == 0x1a6); writes++; channel = v >> 4; return 0; }
  void wait(unsigned) {} uint64_t now() { return t; } bool fake() { return emulator; }
  __attribute__((format(printf, 2, 3))) void note(const char *f, ...) { char l[300]; va_list a; va_start(a, f); vsnprintf(l, sizeof l, f, a); va_end(a); said.push_back(l); }
};

static void readings() {      // what is read, how often, and what the word says
  Chip c; Charger<Chip> g(c); Desk d; const auto go = [&](unsigned ms) { for (; ms; ms -= 100) { c.t += 100000; g.serve(d, 80, true); } }; const auto line = [&] { return Line::of(d.line); };
  go(5000); CHECK(c.reads.empty() && !d.line);      // nobody asked
  d.watch = 1; go(100); CHECK(line().cc == 3 && line().power && line().at == c.t); go(9900); CHECK(c.reads[0x1d] == 10 && c.reads[0x1e0] == 10 && c.reads.size() == 2 && !c.writes); Supply s = {}; CHECK(!d.look(s));      // once a second two registers, and no write
  const struct { uint8_t reg, want; } all[] = {{0x10, 0}, {0x11, 1}, {0x12, 2}, {0x13, 3}, {0x14, 1}, {0x18, 2}, {0x1c, 3}, {0x0f, 0}, {0x3f, 0}, {0x19, 2}, {0x16, 2}, {0xd3, 3}}; for (auto &a : all) { c.cc = a.reg; go(1000); CHECK(line().cc == a.want); }
  c.power = false; go(1000); CHECK(!line().power); const uint64_t was = d.line; c.readyFails = true; go(3000); CHECK(d.line == was); c.readyFails = false;      // not read: the old word, and its age tells
  c.ccFails = true; c.mv = 999; go(1000); CHECK(line().cc == kNoCc && line().low); c.mv = 1000; go(1000); CHECK(line().cc == kNoCc && !line().low); c.mv = 0; c.adcFails = true; go(1000); CHECK(line().cc == kNoCc && !line().low); c.adcFails = false; c.ccFails = false; CHECK(c.said.empty());
  c.state = 8; c.mv = 5000; c.ccFails = true; go(20000); d.fast = kOften; go(2900); CHECK(d.look(s) && !s.fault && s.cc == kNoCc); c.ccFails = false; go(200); CHECK(d.look(s) && s.fault && s.cc == 3 && line().at == s.at); c.state = 4;      // a fault's time before the trial does not count
  c.reads.clear(); go(10000); CHECK(c.reads[0x134] == 100); d.fast = kSeldom; c.reads.clear(); go(10000); CHECK(c.reads[0x134] == 20 && c.reads[0x1d] == 20); d.fast = 0; go(100); d.fast = kSeldom; c.reads.clear(); go(100); CHECK(c.reads[0x134] == 1);      // at once after a pause
  d.fast = kOften; c.adcFails = true; go(100); CHECK(d.look(s) && s.failed && s.cc == 3); c.cc = 0x10; go(100); CHECK(d.look(s) && !s.cc); c.adcFails = false; d.watch = 0; c.reads.clear(); go(1000); CHECK(!c.reads[0x1d] && d.look(s) && s.cc == kNoCc);      // without the service: as image E
  Chip e; e.emulator = true; Charger<Chip> h(e); Desk x; x.watch = 1; h.serve(x, 80, true); CHECK(Line::of(x.line).cc == 3 && Line::of(x.line).power && e.reads.empty()); x.fast = 1; h.serve(x, 80, true); CHECK(x.look(s) && s.cc == 3 && e.reads.empty());
  for (unsigned i = 0; i < 64; i++) { Line l; l.cc = i & 4 ? kNoCc : i & 3; l.power = i & 8; l.low = i & 16; l.at = 1234567890123ull + i; const Line o = Line::of(l.word()); CHECK(o.cc == l.cc && o.power == l.power && o.low == l.low && o.at == l.at); } }

static void plugs() {
  Plug p; uint64_t t = 1000000; uint32_t s = 0, r = 0; const auto see = [&](int cc, bool power, bool low, unsigned ms) { t += ms * 1000ull; Line l; l.cc = cc < 0 ? kNoCc : uint8_t(cc); l.power = power; l.low = low; l.at = t; p.see(l, s, r); };
  see(-1, true, false, 0); see(3, false, false, 500); CHECK(!p.known && !p.count); s = 7; r = 2; see(3, true, false, 100); CHECK(p.known && p.in && p.count == 1 && !p.setups && !p.resets && !p.unsure());
  s = 9; see(0, true, false, 500); CHECK(p.in && p.unsure()); see(0, true, false, 999); CHECK(p.in); see(3, true, false, 100); CHECK(p.in && p.count == 1 && !p.setups && !p.unsure());      // a gap of less than a second: the same cable, the same counts
  see(0, true, false, 500); see(3, false, false, 500); see(0, true, false, 600); CHECK(p.in); see(0, true, false, 1000); CHECK(!p.in && p.known && !p.unsure());      // an offer without power in between: the second begins anew
  see(0, true, false, 60000); CHECK(!p.in && p.count == 1); see(1, false, false, 500); CHECK(!p.in); s = 30; r = 5; see(1, true, false, 500); CHECK(p.in && p.count == 2 && p.setups == 9 && p.resets == 2);      // the power-ready bit alone is no cable; the offer alone neither
  see(0, true, false, 500); see(-1, true, false, 500); CHECK(p.in); see(-1, true, false, 5000); CHECK(p.in && p.unsure()); see(-1, false, true, 500); CHECK(!p.in);      // no answer any more, and the voltage falls
  see(-1, true, false, 500); CHECK(!p.in); see(-1, false, true, 500); see(2, true, false, 500); CHECK(p.in && p.count == 3); see(-1, true, false, 60000); CHECK(p.in && !p.unsure()); see(-1, false, true, 500); CHECK(p.in); see(-1, false, true, 1000); CHECK(!p.in); p.from(50, 6); CHECK(p.setups == 50 && p.resets == 6); }

struct Rig : Bench {
  Chip c; Charger<Chip> charger{c}; Desk desk; uint64_t last = 0; unsigned percent = 3; bool always = false, comesBack = false, slow = true; std::function<void()> script;
  explicit Rig(bool proved = true) : Bench(composite(), proved) { out(); desk.watch = 1; w.real = [this] { serve(); Supply s = {}; desk.look(s); return s; }; }
  void out() { c.cc = 0x10; c.power = false; c.mv = 0; c.state = 0; } void in() { c.cc = 0x1f; c.power = true; c.mv = 5000; c.state = 4; }
  void serve() { if (script) script(); if (w.us - last < 100000) return; last = w.us; const unsigned was = c.mv; if (comesBack && w.out1 & kPowerBit) c.mv = 4800; c.t = w.us; desk.fast = always || (dock.measuring() && !(slow && calmNow)) ? kOften : dock.measuring() ? kSeldom : 0; charger.serve(desk, uint8_t(percent), true); c.mv = was; }
  bool calmNow = false; void run(unsigned n) { while (n--) { calmNow = dock.calm(); ms(1); } }
  Answer ask(Trial t, unsigned s) { always = true; for (unsigned i = 0; i < 250; i++) { serve(); ms(1); } const Answer a = dock.start(t, s); always = false; return a; }
  void begin(unsigned s = 60) { attach(); CHECK(ask(Trial::Everyday, s) == Answer::Ok); run(3000); CHECK(on5() && w.isHost); }
  bool on5() { return dock.state == State::On && w.powered(); }
  unsigned during() { unsigned n = 0; for (auto &l : w.log) n += l.find("dock: during") == 0; return n; }
};

static void battery() {      // from 3 % down to 0: everyday use begins and stays for an hour of renewals, without a line every second. By hand: 30 and 25 % as ever
  Rig r; r.attach(); CHECK(r.ask(Trial::Keyboard, 60) == Answer::BatteryLow && r.ask(Trial::PowerCable, 60) == Answer::BatteryLow); CHECK(!r.w.sets); CHECK(r.dock.start(Trial::Everyday, 121) == Answer::NoLimit && r.dock.start(Trial::Everyday, 0) == Answer::NoLimit);
  CHECK(r.ask(Trial::Everyday, 120) == Answer::Ok); CHECK(r.dock.start(Trial::Everyday, 20) == Answer::Busy); r.run(5000); CHECK(r.on5()); for (unsigned i = 0; i < 180; i++) { r.percent = i < 60 ? 3 : i < 120 ? 1 : 0; r.run(20000); CHECK(r.on5() && r.dock.renew(60) == Answer::Ok && r.dock.leftUs() == 60000000); } CHECK(!r.during() && !r.cuts && r.dock.runs == 1);
  CHECK(r.dock.renew(121) == Answer::NoLimit && r.dock.renew(0) == Answer::NoLimit); while (r.dock.leftUs() > 20000) r.run(1); CHECK(r.on5()); r.run(200); CHECK(r.dock.state == State::Cable && r.dock.last == End::Time && r.w.gadget); CHECK(r.dock.renew(60) == Answer::NotOn && r.dock.look() == Answer::NotOn);      // nobody renews any more
  r.percent = 80; CHECK(r.ask(Trial::Keyboard, 60) == Answer::Ok); r.run(3500); CHECK(r.on5() && r.during() >= 2 && r.dock.look() == Answer::NotOn && r.on5() && !r.dock.calm()); r.percent = 24; r.run(200); CHECK(r.dock.last == End::Battery); }
static void rulesStay() {      // all the other rules are those of the keyboard by hand
  { Rig r(false); r.attach(); CHECK(r.ask(Trial::Everyday, 60) == Answer::NotProved && !r.w.sets); } { Rig r; CHECK(r.ask(Trial::Everyday, 60) == Answer::NotDocked); r.attach(); r.w.timerGone = true; CHECK(r.ask(Trial::Everyday, 60) == Answer::NoTimer); r.w.timerGone = false; r.c.state = 8; CHECK(r.ask(Trial::Everyday, 60) == Answer::Fault); r.c.state = 0; r.c.adcFails = true; r.ms(3000); CHECK(r.ask(Trial::Everyday, 60) == Answer::NoReading && !r.w.sets); }
  const auto ends = [](std::function<void(Rig &)> f, End e, unsigned most) { Rig r; r.begin(); r.run(2000); f(r); r.run(most); CHECK(r.dock.state != State::On && r.dock.last == e && !(r.w.out1 & kAllBits) && r.w.gadget); };
  ends([](Rig &r) { r.w.attached = false; }, End::Lost, 100);      // its devices are gone sooner than the pin is steady
  ends([](Rig &r) { r.c.state = 15; }, End::Fault, 600); ends([](Rig &r) { r.c.state = 8; r.in(); r.c.state = 8; }, End::Fault, 4000); ends([](Rig &r) { r.c.adcFails = true; }, End::Blind, 2200); ends([](Rig &r) { r.w.timerGone = true; }, End::NoTimer, 10); ends([](Rig &r) { r.dock.stop(); }, End::Asked, 200); ends([](Rig &r) { r.w.heldLow = kPowerBit; }, End::SwitchFailed, 100); ends([](Rig &r) { r.dock.cut(); }, End::Cut, 100); ends([](Rig &r) { r.w.device = nullptr; r.w.wasPlugged = true; }, End::Lost, 1000);
  { Rig r; r.begin(); CHECK(!r.dock.overdue(r.w.us + 100000, r.w.supply(), r.w.pins()) && !r.dock.overdue(r.w.us + 300000, r.w.supply(), r.w.pins()) && r.dock.overdue(r.w.us + 3100000)); } }      // the second timer too: 3 % is no reason for it
static void seldom() {      // after 3 s with our 5 V two readings a second are enough; before that, and at every other trial, ten
  Rig r; r.attach(); CHECK(r.ask(Trial::Everyday, 60) == Answer::Ok); while (!(r.w.out1 & kPowerBit)) r.run(1); uint64_t up = 0; for (auto &x : r.w.trace) if (!up && x.second & kPowerBit) up = x.first; while (!r.dock.calm()) r.run(1); CHECK(r.w.us - up >= 2990000 && r.w.us - up < 3200000); r.run(100); r.c.reads.clear(); r.run(10000); CHECK(r.c.reads[0x134] >= 19 && r.c.reads[0x134] <= 21 && r.on5());
  r.in(); r.c.state = 8; r.run(1500); r.c.state = 4; r.run(10000); CHECK(r.on5()); r.out(); r.run(60000); CHECK(!r.on5()); }
static void failures() {      // a keyboard lost after a minute of good use is the first failure again, before that one more; the third in a row is the last
  const auto lose = [](Rig &r, unsigned s) { CHECK(r.ask(Trial::Everyday, 120) == Answer::Ok); r.run(3000); CHECK(r.on5()); Fake *f = r.w.device; for (; s; s--) { r.run(1000); r.dock.renew(120); } r.w.device = nullptr; r.run(1000); CHECK(r.dock.last == End::Lost); r.w.device = f; r.run(500); return r.dock.failures; };
  Rig r; r.attach(); CHECK(lose(r, 5) == 1 && lose(r, 50) == 2 && lose(r, 60) == 1 && lose(r, 5) == 2); CHECK(r.ask(Trial::Everyday, 60) == Answer::Ok); r.run(3000); CHECK(r.dock.look() == Answer::Ok && r.dock.failures == 2); CHECK(lose(r, 5) == 3); CHECK(r.ask(Trial::Everyday, 60) == Answer::TooManyFailures); r.w.attached = false; r.run(200); r.w.attached = true; r.run(500); CHECK(r.ask(Trial::Everyday, 60) == Answer::Ok); }

static void looks() {      // 20 looks: the cable has the port at once, the order of the pins is that of every end, and the next trial begins as ever
  Rig r; r.begin(); for (unsigned i = 0; i < 20; i++) { r.w.trace.clear(); CHECK(r.dock.look() == Answer::Ok && r.dock.state == State::Cable && r.dock.last == End::Look && r.w.gadget && r.w.bc12 && !(r.w.out1 & kAllBits)); CHECK(r.w.trace.size() == 3 && r.w.trace[0].second == (kPowerBit | kEnableBit) && r.w.trace[1].second == kEnableBit && !r.w.trace[2].second); CHECK(r.dock.look() == Answer::NotOn && r.dock.renew(5) == Answer::NotOn); r.run(3000); CHECK(r.ask(Trial::Everyday, 60) == Answer::Ok); r.run(3000); CHECK(r.on5()); } CHECK(!r.cuts && !r.dock.failures);
  { Rig s; s.begin(); s.w.sticky = true; s.dock.look(); CHECK(s.dock.state == State::Stuck && s.dock.wasCut()); } { Rig s; s.begin(); s.w.cableFails = 5; s.dock.look(); CHECK(s.dock.cableOwed() && s.ask(Trial::Everyday, 60) == Answer::CableOwed); s.run(4000); CHECK(!s.dock.cableOwed() && s.ask(Trial::Everyday, 60) == Answer::Ok); } }
static void cutAnywhere() {      // another thread cuts, or says stop, at any step of an everyday trial, a look and the trial after it: low from then on, the cable's side works, and after a cut nothing begins
  for (bool stop : {false, true}) for (unsigned long k = 1, n = 0; n < 400; n++, k += 1 + k / 40) { gRun = k; Rig r; r.attach(); CHECK(r.ask(Trial::Everyday, 60) == Answer::Ok); r.w.calls = 0; (stop ? r.w.stopIn : r.w.cutIn) = k; r.run(1500); if (r.dock.state == State::On) { r.dock.look(); r.run(50); if (!r.w.isCut) { r.ask(Trial::Everyday, 60); r.run(1500); } }
    if (stop) { r.dock.stop(); r.run(300); CHECK(!(r.w.out1 & kAllBits) && r.w.gadget && !r.cuts); } else { r.w.cutIn = 0; r.w.cutNow(); r.run(300); CHECK(!(r.w.out1 & kAllBits) && r.w.gadget); const unsigned sets = r.w.sets; CHECK(r.ask(Trial::Everyday, 60) == Answer::WasCut); r.run(500); CHECK(r.w.sets == sets); } }
  gRun = 0; }

static void comesBack() {      // our own 5 V at USB-C: no cable on CC (or no answer), below 1 V before and above it within a second
  const auto low = [](Rig &r) { uint64_t up = 0, down = 0; for (auto &x : r.w.trace) { if (!up && x.second & kPowerBit) up = x.first; if (up && !down && !(x.second & kPowerBit)) down = x.first; } CHECK(up && down); return (down - up) / 1000; };
  for (bool answers : {true, false}) { Rig r; r.attach(); r.c.ccFails = !answers; r.comesBack = true; CHECK(r.ask(Trial::Everyday, 60) == Answer::Ok); r.run(3000); CHECK(low(r) <= 310); CHECK(r.dock.ownVoltage() && r.dock.wasCut() && !r.dock.isProved() && r.dock.last == End::Voltage && r.w.gadget && r.w.said("OUR OWN 5 V COMES BACK")); const unsigned sets = r.w.sets; r.comesBack = false; r.run(5000); CHECK(r.dock.passedBefore() == Answer::VoltageSeen && r.ask(Trial::Everyday, 60) == Answer::WasCut && r.w.sets == sets && !r.cuts); }
  const auto with = [](std::function<void(Rig &, unsigned)> f, std::function<void(Rig &)> before = nullptr, Trial t = Trial::Everyday) { Rig r; r.percent = 80; r.attach(); if (before) before(r); CHECK(r.ask(t, 60) == Answer::Ok); while (!(r.w.out1 & kPowerBit)) r.ms(1); uint64_t up = 0; for (auto &x : r.w.trace) if (!up && x.second & kPowerBit) up = x.first; r.script = [&, up] { f(r, unsigned((r.w.us - up) / 1000)); }; r.run(5000); r.script = nullptr; CHECK(r.dock.ownVoltage() == r.dock.wasCut()); return r.dock.ownVoltage(); };
  for (unsigned at : {0u, 300u, 700u}) { CHECK(with([&](Rig &r, unsigned ms) { r.c.mv = ms >= at ? 1100 : 0; })); CHECK(!with([&](Rig &r, unsigned ms) { if (ms >= at) r.in(); })); }      // at any time within the second; a cable put in then is none
  CHECK(!with([](Rig &r, unsigned ms) { r.c.mv = ms >= 1200 ? 4800 : 0; })); CHECK(!with([](Rig &r, unsigned) { r.c.mv = 990; })); for (unsigned two : {0u, 2u}) { unsigned first = 0; bool any = false; CHECK(!with([&](Rig &r, unsigned) { const unsigned n = r.c.reads[0x134]; if (!any) { any = true; first = n + 2; } r.c.mv = n == first || (two && n == first + two) ? 4800 : 0; })); CHECK(any); }      // later; too little; a single reading, and two with a good one between them
  { unsigned first = 0; CHECK(with([&](Rig &r, unsigned) { const unsigned n = r.c.reads[0x134]; if (!first) first = n + 2; r.c.mv = n == first || n == first + 1 ? 4800 : 0; })); }      // two in a row
  CHECK(!with([](Rig &r, unsigned ms) { r.c.mv = 4000 - ms / 2; r.c.power = true; }, [](Rig &r) { r.c.mv = 4200; r.c.power = true; }));      // it only falls, after a cable was pulled
  CHECK(!with([](Rig &r, unsigned ms) { if (ms < 150) { r.c.mv = 5000; r.c.power = true; } else r.in(); }));      // the voltage is there one reading sooner than the offer on CC
  CHECK(!with([](Rig &r, unsigned) { r.c.mv = 4800; }, nullptr, Trial::Keyboard)); CHECK(!with([](Rig &r, unsigned) { r.c.mv = 4800; }, nullptr, Trial::PowerCable)); }      // by hand: as before

static void stays() {      // our own 5 V behind an old cable's voltage: it never falls. Seconds until the cut; 0: none in `most` s. f: once a millisecond, with the seconds since our 5 V
  const auto with = [](std::function<void(Rig &, unsigned)> f, unsigned most, Trial t = Trial::Everyday) { Rig r; r.percent = 80; r.attach(); f(r, 0); CHECK(r.ask(t, t == Trial::Everyday ? 120 : 600) == Answer::Ok); while (!(r.w.out1 & kPowerBit)) r.ms(1); const uint64_t up = r.w.us; r.script = [&, up] { f(r, unsigned((r.w.us - up) / 1000000)); };
    unsigned s = 0; while (s < most && !r.dock.ownVoltage()) { r.run(1000); s++; if (r.dock.state == State::On && t == Trial::Everyday) r.dock.renew(60); } r.script = nullptr; CHECK(r.dock.ownVoltage() == r.dock.wasCut() && r.on5() != r.dock.ownVoltage()); if (r.dock.ownVoltage()) { r.run(200); CHECK(r.dock.last == End::Voltage && !r.dock.isProved() && r.w.gadget && !(r.w.out1 & kAllBits)); } return s < most ? s : 0; };
  const auto near = [](unsigned s, unsigned want) { CHECK(s >= want - 1 && s <= want + 3); };
  near(with([](Rig &r, unsigned) { r.c.mv = 4800; }, 400), 180); near(with([](Rig &r, unsigned) { r.c.mv = 4800; r.c.ccFails = true; }, 400), 180); near(with([](Rig &r, unsigned s) { r.c.mv = s >= 60 ? 4800 : 0; }, 500), 240);      // from the beginning, also with a CC that never answers; later in use
  CHECK(!with([](Rig &r, unsigned s) { r.c.mv = s < 60 ? 4800 - 80 * s : 0; }, 400)); CHECK(!with([](Rig &r, unsigned s) { r.c.mv = s < 170 ? 4800 : 0; }, 600)); CHECK(!with([](Rig &r, unsigned) { r.c.mv = 2900; }, 600));      // it falls, as after every pull; three minutes at most; a rest
  near(with([](Rig &r, unsigned s) { r.c.mv = s / 10 == 10 ? 500 : 4800; }, 500), 290);      // it was gone in between: from there on anew
  CHECK(!with([](Rig &r, unsigned) { r.in(); }, 900)); CHECK(!with([](Rig &r, unsigned s) { r.in(); r.c.ccFails = s > 30; }, 900)); CHECK(!with([](Rig &r, unsigned s) { if (s % 100 < 95) r.in(); else r.c.cc = 0x10; }, 900));      // a charger, also when CC falls silent or loses the offer for a moment
  { Rig r; r.attach(); r.c.mv = 4800; for (unsigned i = 0; i < 2; i++) { CHECK(r.ask(Trial::Everyday, 120) == Answer::Ok); r.run(110000); CHECK(r.on5()); if (!i) { CHECK(r.dock.look() == Answer::Ok); r.run(60000); } } CHECK(r.dock.renew(120) == Answer::Ok); r.run(85000); CHECK(r.dock.ownVoltage()); }      // each trial counts anew: without our 5 V it was somebody else's
  CHECK(!with([](Rig &r, unsigned) { r.c.mv = 4800; }, 400, Trial::Keyboard)); }      // by hand: as before

int main(int argc, char **argv) {
  static const struct { const char *name; void (*run)(); } all[] = {{"what is read", readings}, {"plugs", plugs}, {"the battery", battery}, {"the other rules", rulesStay}, {"fewer readings", seldom}, {"failures", failures}, {"looks", looks}, {"a cut or stop anywhere", cutAnywhere}, {"our own 5 V", comesBack}, {"our own 5 V, later", stays}};
  const unsigned n = sizeof(all) / sizeof(all[0]); if (argc < 2) { printf("%u\n", n); return 0; }
  const unsigned i = unsigned(atoi(argv[1])); CHECK(i < n); loud = argc > 2; all[i].run(); printf("everyday, %s: passed\n", all[i].name); }
