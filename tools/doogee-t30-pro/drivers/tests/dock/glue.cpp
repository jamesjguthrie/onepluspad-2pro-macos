// SPDX-License-Identifier: BSD-2-Clause-Patent
// DockGlue.h and DockSupply.h as the drivers use them, with REAL threads: the driver's, the second timer's, T30Battery's and the sysctl's, in real time on this Mac. run.sh builds it twice: with address checks
// and with the thread checker. What it can not show: the tablet's registers, its memory order (this Mac's is as weak, but it is another chip), and the kernel's own calls (T30Usb.cpp).
#include "../DockGlue.h"
#include "mac-model.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
using namespace t30usb;
#define CHECK(x) do { if (!(x)) { printf("GLUETEST: FAILED, line %d: %s\n", __LINE__, #x); fflush(stdout); _Exit(1); } } while (0)
static uint64_t us() { return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }
static void nap(unsigned ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

struct Chip {      // the MT6375 behind its bus
  uint8_t reg[0x200] = {}; std::atomic<int> failAt{-1}; std::vector<std::string> said; bool never = false, stuckBit = false, deadConverter = false; std::atomic<unsigned> state{0}, vin{0}, power{0}, vbat{3200}, cc{0x10}; unsigned writes = 0; std::vector<uint16_t> written; uint8_t channel = 0;
  Chip() { reg[0x1a4] = 0x80; reg[0x150] = 0xa0; }
  int read(uint16_t r, uint8_t *to, unsigned n) {
    if (r == failAt) return -1;
    if (r == 0x1e0) reg[r] = uint8_t(power.load());
    if (r == 0x134) { to[0] = uint8_t(state.load() | 0x20); return 0; }      // the upper bits are others
    if (r == 0x01d) { to[0] = uint8_t(cc.load()); return 0; }      // 0x10 no cable, 0x1f 3 A
    if (r == 0x1a6) reg[r] = never ? uint8_t(channel << 4) : 0;
    if (r >= 0x1aa && r < 0x1ba) { const unsigned c = (r - 0x1aau) / 2 + 1, v = deadConverter ? 0 : c == 1 ? vin.load() : c == 4 ? vbat.load() : c == 5 ? 400 : 0; CHECK(n == 2 && c == channel); to[0] = uint8_t(v >> 8); to[1] = uint8_t(v); return 0; }
    for (unsigned i = 0; i < n; i++) to[i] = reg[r + i];
    return 0; }
  int write(uint16_t r, uint8_t v) { writes++; written.push_back(r); CHECK(r == 0x1a6 || (r == 0x150 && !((v ^ reg[r]) & 0x7f))); if (r == failAt + 0x1000) return -1; if (r == 0x1a6) channel = v >> 4; else if (!stuckBit) reg[r] = v; return 0; }
  void wait(unsigned) {}
  uint64_t now() { return us(); }
  bool fake() { return false; }
  __attribute__((format(printf, 2, 3))) void note(const char *f, ...) { char l[120]; va_list a; va_start(a, f); vsnprintf(l, sizeof l, f, a); va_end(a); said.push_back(l); }      // read only after the threads have ended
};

struct Port : MacModel {
  std::atomic<bool> caseThere{false} /* the made-up case */, noCourier{false}, lampWorks{true}; std::atomic<unsigned> steps{0}; Keys<Port> *keys = nullptr; std::thread courierThread; std::vector<uint32_t> fifo;      // fifo: what went to endpoint 0, the driver's thread's until it has ended
  std::atomic<uint32_t> out{0x1020e0}, in0{~(1u << 10)}; uint32_t dir = 0x3ff7fc; std::atomic<bool> emulator{false}, gadgetOn{true}, isReady{true}; std::atomic<unsigned> sets{0}, clears{0}, gadgets{0}, readies{0}; uint32_t phy = 0x3f2f; std::vector<uint32_t> phySeen;
  Desk theDesk; bool deskThere = true, timerThere = true; std::atomic<bool> timerStops{false}, stop{false}, freeze{false}, batteryFreeze{false}, holdBefore{false}, held{false}; DockGlue<Port> *glue = nullptr; std::thread timerThread; std::mutex m; std::string log; std::map<uint32_t, uint32_t> usb;
  uint64_t now() { return us(); }
  void sleep(unsigned ms) { nap(ms); while (freeze && std::this_thread::get_id() == driver) nap(5); }      // `freeze`: the driver's thread hangs at whatever it does
  std::thread::id driver;
  void spin(unsigned n) { std::this_thread::sleep_for(std::chrono::microseconds(n)); }
  bool fake() { return emulator; }
  uint32_t gpio(uint32_t o) { return o == 0x010 ? dir : o == 0x110 || o == 0x210 ? out.load() : o == 0x200 ? in0.load() : 0; }
  void gpioWrite(uint32_t o, uint32_t v) { CHECK((o == 0x114 || o == 0x118) && v && !(v & ~kAllBits)); if (o == 0x114) { sets++; out |= v; } else { clears++; out &= ~v; } }
  uint32_t phyRead() { return phy; }
  void phyChange(uint32_t c, uint32_t s) { phy = (phy & ~c) | s; phySeen.push_back(phy); }
  uint8_t rd8(uint32_t a) { return uint8_t(usb[a]); } uint16_t rd16(uint32_t a) { return uint16_t(usb[a]); } uint32_t rd32(uint32_t a) { return usb[a]; }
  void wr8(uint32_t a, uint32_t v) { CHECK(!gadgetOn); usb[a] = a == INTRUSB ? 0 : v; if (a == FIFO_) fifo.push_back(v | 0x100); } void wr16(uint32_t a, uint32_t v) { CHECK(!gadgetOn); usb[a] = a == INTRRX ? 0 : a != TXCSR || !lampWorks ? v : v & H_REQUEST ? v | RXREADY : v & ~uint32_t(TXREADY); }      // endpoint 0 takes and answers everything at once
  void wr32(uint32_t a, uint32_t v) { CHECK(!gadgetOn); usb[a] = v; if (a == FIFO_) fifo.push_back(v); }
  bool reset() { return true; }
  bool ready() { readies++; return isReady; }
  void gadget(bool on) { gadgetOn = on; gadgets++; }
  Desk *desk() { return deskThere ? &theDesk : nullptr; }
  bool timer() { if (timerThere) timerThread = std::thread([this] { while (!stop) { nap(kTickMs); if (!timerStops) glue->tick(); } }); return timerThere; }
  void vnote(const char *f, va_list a) { char l[256]; vsnprintf(l, sizeof l, f, a); { std::lock_guard<std::mutex> g(m); log += l; log += '\n'; } if (holdBefore && strstr(l, "dock: before:")) { held = true; nap(100); } }
  bool said(const char *t) { std::lock_guard<std::mutex> g(m); return log.find(t) != std::string::npos; }
  bool madeUp() { return caseThere; }
  std::atomic<uint32_t> setups{0}, resets{0}, wakes{0}; void asked(uint32_t &s, uint32_t &r) { s = setups; r = resets; } std::mutex waitM; std::condition_variable waitC; void wake() { { std::lock_guard<std::mutex> g(waitM); wakes++; } waitC.notify_all(); }      // what the gadget counted, and who waits for a change
  Keys<Port> *courier() { if (noCourier) return nullptr; keys = new Keys<Port>(*this); courierThread = std::thread([this] { while (!stop) { steps++; nap(keys->step() ? 1 : 20); } keys->close(); keys->step(); }); return keys; }
  __attribute__((format(printf, 2, 3))) void note(const char *f, ...) { va_list a; va_start(a, f); vnote(f, a); va_end(a); }
  Host<DockGlue<Port>> *made = nullptr;
  Host<DockGlue<Port>> *make(DockGlue<Port> &g) { return made = new Host<DockGlue<Port>>(g); }
};
struct Rig {      // all the threads of the two drivers
  using Given = DockGlue<Port>::Given;
  Chip chip; Port p; DockGlue<Port> glue{p}; std::thread driver, battery, looker; std::atomic<bool> seenOn{false}; std::atomic<uint32_t> tries{0};
  std::atomic<unsigned> percent{80}; Rig() { p.glue = &glue; }
  void go() {
    std::atomic<bool> set{false}; driver = std::thread([&] { p.driver = std::this_thread::get_id(); set = true; while (!p.stop) { glue.run(); p.sleep(1); } }); while (!set) nap(1);
    battery = std::thread([this] { Charger<Chip> c(chip); while (!p.stop) { if (p.batteryFreeze) { nap(5); continue; }
      c.serve(p.theDesk, uint8_t(percent.load()), true); nap(50); } }); }
  ~Rig() { p.freeze = false; ends(); if (p.timerThread.joinable()) p.timerThread.join(); p.stuck = false; if (p.courierThread.joinable()) p.courierThread.join(); delete p.keys; delete p.made; }
  bool high() { return p.out & kAllBits; }
  uint64_t untilLow(unsigned most) { const uint64_t t = us(); while (high() && us() - t < most * 1000ull) nap(1); CHECK(!high()); const uint64_t ms = (us() - t) / 1000; nap(150); return ms; }      // the words come after the pins
  void give(const char *c, Given want = Given::Done) { const Given g = glue.command(c); if (g != want) { char l[640]; glue.state(l, sizeof l); printf("'%s' gave %d: %s\n%s", c, int(g), l, p.log.c_str()); } CHECK(g == want); }
  void looks() { looker = std::thread([this] { char l[640]; while (!p.stop) { glue.state(l, sizeof l); if (strstr(l, "state: on")) seenOn = true; nap(3); } }); }      // the sysctl is read the whole time
  void ends() { p.stop = true; for (std::thread *t : {&driver, &battery, &looker}) if (t->joinable()) t->join(); }
  void cableIn() { chip.vin = 800; chip.power = 1; chip.cc = 0x1f; }
  void cableOut() { chip.cc = 0x10; chip.power = 0; chip.vin = 0; }
};
using Given = Rig::Given;

static void words() {
  Order o; for (const char *bad : {"", "pulls", "power", "power ", "power 0", "power 121", "power 1000", "power 25 61", "power 25 15 1", "power 25 ", "power -5", "power 2x", "powerr 5", "Power 5", " power 5", "stop 1", "power-cable", "passed-before 1", "hang 1", "power-cable 121", "power 600", "keyboard 601", "keyboard 1000", "keyboard 0", "keyboard ", "keyboard 600 61", "keyboards", "hang 600", "keyboard 20\n", "power 4294967301", "everyday", "everyday 0", "everyday 121", "everyday 60 1", "everyday 60 ", "renew", "renew 0", "renew 121", "renew 5 5", "look", "look 0", "look 16", "look 5 1", "looks 5", "everyday60"}) CHECK(!parse(bad, o) && o.what == Do::Nothing);
  CHECK(parse("power 25 15", o) && o.what == Do::Power && o.seconds == 25 && o.after == 15); CHECK(parse("power-cable 120", o) && o.what == Do::PowerCable && o.seconds == 120 && !o.after); CHECK(parse("keyboard 20 60", o) && o.what == Do::Keyboard && o.after == 60); CHECK(parse("keyboard 600 60", o) && o.what == Do::Keyboard && o.seconds == 600 && o.after == 60); CHECK(parse("keyboard", o) && o.seconds == 20 && !o.after); CHECK(parse("everyday 120", o) && o.what == Do::Everyday && o.seconds == 120 && !o.after); CHECK(parse("renew 1", o) && o.what == Do::Renew && o.seconds == 1); CHECK(parse("look 15", o) && o.what == Do::Look && o.seconds == 15);
  { uint32_t a = 9, b = 9; for (const char *bad : {"", "1", "1 ", " 1 1", "1 1 ", "1  1", "x 1", "1 x", "1 60001", "4294967296 1", "-1 1", "1 99999999999"}) CHECK(!parseWait(bad, a, b) && a == 9 && b == 9); CHECK(parseWait("0 0", a, b) && !a && !b); CHECK(parseWait("4294967295 60000", a, b) && a == 4294967295u && b == 60000); }
  CHECK(parse("stop", o) && parse("passed-before", o) && parse("hang", o)); }
static void charger() {      // every reading that can fail, alone; and the enable bit
  Supply s = {}; { Chip c; Charger<Chip> g(c); CHECK(g.measure(s) && !s.power && !s.mv && s.ma == 1000 && !s.fault); c.vin = 800; c.power = 1; c.state = 8; s.at = 7000000; CHECK(g.measure(s) && s.power && s.mv == 5000 && !s.fault && s.state == 8); s.at += 2999999; CHECK(g.measure(s) && !s.fault); s.at++; CHECK(g.measure(s) && s.fault); c.state = 4; CHECK(g.measure(s) && !s.fault && s.state == 4); c.state = 15; CHECK(g.measure(s) && s.fault && s.state == 15); for (uint16_t r : c.written) CHECK(r == 0x1a6); }
  for (int r : {0x1e0, 0x134, 0x1a4, 0x1a6, 0x1aa, 0x1b2, 0x1b0, 0x11a6}) { Chip c; c.failAt = r == 0x11a6 ? 0x1a6 - 0x1000 : r; Charger<Chip> g(c); CHECK(!g.measure(s)); }
  { Chip c; c.never = true; Charger<Chip> g(c); CHECK(!g.measure(s)); } { Chip c; c.deadConverter = true; Charger<Chip> g(c); CHECK(!g.measure(s)); } { Chip c; c.reg[0x1a4] = 0; Charger<Chip> g(c); CHECK(!g.measure(s)); }
  for (unsigned was : {0xa0u, 0x20u}) { Chip c; c.reg[0x150] = uint8_t(was); Charger<Chip> g(c); CHECK(g.detection(true) && !c.writes); CHECK(g.detection(false) && c.reg[0x150] == 0x20); CHECK(g.detection(false)); c.reg[0x150] |= 1; CHECK(g.detection(true) && c.reg[0x150] == (was | 1)); const unsigned n = c.writes; CHECK(g.detection(true) && c.writes == n); }
  { Chip c; c.stuckBit = true; Charger<Chip> g(c); CHECK(!g.detection(false)); } { Chip c; c.failAt = 0x150; Charger<Chip> g(c); CHECK(!g.detection(false) && !c.writes); } }
static void desk() {      // one writes, two read: never half of one and half of another
  Desk d; Supply s = {}; CHECK(!d.look(s)); std::atomic<bool> stop{false}; std::atomic<unsigned> good{0};
  std::thread w([&] { for (uint64_t n = 1; n < 200000 || (good <= 100 && n < 50000000); n++) d.put({true, bool(n & 1), false, false, uint32_t(n), uint32_t(~n), uint8_t(n), uint8_t(~n), n * 3}); stop = true; });
  auto read = [&] { Supply x = {}; while (!stop) if (d.look(x)) { good++; CHECK(x.ma == ~x.mv && x.at == x.mv * 3ull && x.battery == uint8_t(x.mv) && x.state == uint8_t(~x.mv) && x.power == bool(x.mv & 1)); } }; std::thread a(read), b(read); w.join(); a.join(); b.join(); CHECK(good > 100); }

static void quiet() {      // no command: nothing is read of the charger, nothing written, no timer
  Rig r; r.go(); nap(600); CHECK(!r.p.sets && !r.p.clears && !r.chip.writes && !__atomic_load_n(&r.p.theDesk.fast, __ATOMIC_ACQUIRE) && !r.p.gadgets && !r.p.timerThread.joinable() && r.p.log.empty()); r.glue.shutdown(); CHECK(!r.glue.panicked() && !r.p.clears && r.p.log.empty()); r.give("hang", Given::Unknown); r.give("pulls", Given::Unknown); CHECK(!r.p.clears); }
static void trial() {      // 5 V alone, ended by its time; the cable in: refused; `stop`
  Rig r; r.go(); r.looks(); r.give("power 2"); nap(1300); CHECK((r.p.out & kAllBits) == (kPowerBit | kEnableBit) && r.p.gadgetOn && r.chip.reg[0x150] == 0xa0); r.give("power 2", Given::Refused); nap(3500); CHECK(!r.high() && r.p.said("back to the cable: the time is up") && !r.p.gadgets && !__atomic_load_n(&r.p.theDesk.fast, __ATOMIC_ACQUIRE));
  r.give("keyboard 5", Given::Refused); r.give("power-cable 5", Given::Refused); CHECK(r.p.said("not proved since this start")); r.cableIn(); nap(100); r.give("power 2", Given::Refused); CHECK(r.p.said("there is voltage at USB-C")); r.give("passed-before"); r.give("power-cable 20"); nap(300); CHECK(r.high()); r.give("stop"); CHECK(r.untilLow(200) < 200); r.ends(); CHECK(r.seenOn); }
static void appears() { Rig r; r.go(); r.give("power 20"); nap(1300); CHECK(r.high()); r.cableIn(); const uint64_t ms = r.untilLow(400); CHECK(r.p.said("VOLTAGE AT USB-C")); char l[80]; snprintf(l, sizeof l, "  the cable put in: low after %llu ms\n", (unsigned long long)ms); fputs(l, stdout); }
static void hangs() {      // the driver's thread stands still: the second timer alone cuts, for good
  { Rig r; r.go(); r.cableIn(); r.give("passed-before"); r.give("power-cable 60"); nap(300); CHECK(r.high()); r.p.freeze = true; const uint64_t ms = r.untilLow(4000); CHECK(ms > 2000 && r.p.said("SECOND TIMER HAS CUT")); printf("  hang: low after %llu ms\n", (unsigned long long)ms); r.p.freeze = false; nap(300); CHECK(r.p.said("back to the cable: CUT")); r.give("power-cable 5", Given::Refused); CHECK(!r.high()); }
  { Rig r; r.go(); r.give("power 60"); nap(1300); CHECK(r.high()); r.p.freeze = true; nap(100); r.cableIn(); const uint64_t ms = r.untilLow(700); printf("  hang and the cable put in: low after %llu ms\n", (unsigned long long)ms); }
  { Rig r; r.go(); r.cableIn(); r.give("passed-before"); r.give("power-cable 60"); nap(300); CHECK(r.high()); r.p.freeze = true; nap(20); r.give("stop"); const uint64_t ms = r.untilLow(700); printf("  hang, then stop: low after %llu ms\n", (unsigned long long)ms); } }
static void batteryHangs() { Rig r; r.go(); r.give("power 60"); nap(1300); CHECK(r.high()); r.p.batteryFreeze = true; r.untilLow(900); CHECK(r.p.said("no fresh reading")); nap(1000); r.give("power 5", Given::Refused); }
static void passingFault() {      // state 8 with all threads: 2 s do not end a trial, a lasting one does after 3 s; 15 at once. The same when only the second timer is left, and the proof of both is in the log
  const auto begin = [](Rig &r) { r.go(); r.cableIn(); r.chip.state = 4; r.give("passed-before"); r.give("power-cable 60"); nap(2300); CHECK(r.high()); };
  { Rig r; begin(r); r.chip.state = 8; nap(2000); r.chip.state = 0; nap(8500); CHECK(r.high()); r.chip.state = 8; const uint64_t ms = r.untilLow(3900); CHECK(ms >= 2850 && r.p.said("back to the cable: the charger reports a fault")); printf("  a fault that stays: low after %llu ms\n", (unsigned long long)ms); nap(1100); r.give("power-cable 5", Given::Refused); CHECK(r.p.said("state 8;")); r.chip.state = 4; nap(200); r.give("power-cable 5");
    r.ends(); unsigned n = 0; for (auto &l : r.chip.said) n += l.find("dock: charger state 4 -> 8 after ") == 0 || l.find("dock: charger state 8 -> 0 after ") == 0; CHECK(n == 2); }
  { Rig r; begin(r); r.chip.state = 15; CHECK(r.untilLow(300) < 300); }
  { Rig r; begin(r); r.p.freeze = true; nap(300); r.chip.state = 8; nap(600); r.chip.state = 0; nap(400); CHECK(r.high()); }
  { Rig r; begin(r); r.chip.state = 8; nap(1500); CHECK(r.high()); r.p.freeze = true; const uint64_t ms = r.untilLow(2400); CHECK(ms >= 1300 && ms < 2300 && r.p.said("SECOND TIMER HAS CUT")); } }
static void missing() {      // a part of the glue is not there: refused, and a timer that dies ends the trial
  { Rig r; r.p.deskThere = false; r.go(); r.give("power 5", Given::Refused); CHECK(!r.p.sets && r.p.said("readings MISSING")); } { Rig r; r.p.timerThere = false; r.go(); r.give("power 5", Given::Refused); CHECK(!r.p.sets && r.p.said("second timer does not run")); }
  { Rig r; r.go(); r.cableIn(); r.give("passed-before"); r.give("power-cable 60"); nap(300); CHECK(r.high()); r.p.timerStops = true; r.untilLow(1600); CHECK(r.p.said("back to the cable: the second timer does not run")); } }
static void ends() {      // shutdown and panic in the middle of a trial
  { Rig r; r.go(); r.cableIn(); r.give("passed-before"); r.give("power-cable 60"); nap(300); CHECK(r.high()); r.glue.shutdown(); CHECK(!r.high() && r.p.said("the port is the cable's")); r.give("power-cable 5", Given::Refused); }
  { Rig r; r.go(); r.cableIn(); r.give("passed-before"); r.give("power-cable 60"); nap(300); r.p.freeze = true; nap(20); CHECK(r.high()); const unsigned n = r.p.clears; CHECK(r.glue.panicked()); CHECK(!r.high() && r.p.clears == n + 1 && !r.glue.panicked()); }
  { Rig r; r.go(); r.cableIn(); r.give("passed-before"); r.give("power-cable 60"); nap(300); r.p.freeze = true; nap(20); CHECK(r.high()); r.glue.shutdown(); CHECK(!r.high() && !r.p.said("SECOND TIMER")); } }      // the driver's thread hangs: the shutdown itself cuts
static void keyboardNobody() {      // the port changes hands and comes back; BC1.2 off before the switch, as before after it; a controller that never becomes host
  Rig r; r.go(); r.looks(); r.cableIn(); r.give("passed-before"); r.give("keyboard 20"); const uint64_t t = us(); bool host = false, off = false; while (us() - t < 11000000 && !(host && r.p.gadgetOn)) { if (r.p.out & kSwitchBit) { host = true; CHECK(!r.p.gadgetOn); off |= __atomic_load_n(&r.p.theDesk.answer, __ATOMIC_ACQUIRE) == 5; } nap(1); }
  nap(300); CHECK(host && off && r.p.gadgetOn && !r.high() && r.p.readies == 1); CHECK(r.p.said("not in host mode") && r.p.said("back to the cable: no keyboard answered")); r.ends(); CHECK(r.chip.reg[0x150] == 0xa0); bool dev = false; for (uint32_t v : r.p.phySeen) dev |= v == 0x3f2d; CHECK(dev && (r.p.phy & 0x3f3f) == 0x3f11); }
static void keyboardStopped() {      // shutdown while the keyboard is being looked for: the port comes back before the restart, and the charger's bit
  Rig r; r.go(); r.cableIn(); r.give("passed-before"); r.give("keyboard 20"); while (!(r.p.out & kEnableBit)) nap(1); nap(200); r.glue.shutdown(); CHECK(!r.high() && r.p.gadgetOn); r.p.stop = true; r.battery.join(); CHECK(r.chip.reg[0x150] == 0xa0); }
static void serves() {      // T30Battery's part alone: what it answers, and what a reading is worth
  struct Still : Chip { uint64_t t = 5000000; } c;
  struct Bus { Still &c; uint64_t now() { return c.t; } bool emulator = false; bool fake() { return emulator; } int read(uint16_t r, uint8_t *to, unsigned n) { c.t += 100; return c.read(r, to, n); } int write(uint16_t r, uint8_t v) { return c.write(r, v); } void wait(unsigned n) { c.t += n; } __attribute__((format(printf, 2, 3))) void note(const char *f, ...) { c.said.push_back(f); } } bus{c};
  Charger<Bus> s(bus); Desk d; Supply x = {}; s.serve(d, 57, true); CHECK(!c.writes && !d.look(x) && c.said.empty());      // not asked: nothing
  d.fast = 1; const uint64_t from = c.t; s.serve(d, 57, true); CHECK(d.look(x) && x.known && x.battery == 57 && x.at == from && c.t > from); const uint64_t second = c.t; s.serve(d, 99, false); CHECK(d.look(x) && x.known && x.failed && x.at == second); c.never = true; s.serve(d, 57, true); CHECK(d.look(x) && x.known && x.failed && x.at == second); c.never = false; s.serve(d, 57, true); CHECK(d.look(x) && x.known && !x.failed); d.fast = 0;
  d.wish = 2; s.serve(d, 57, true); CHECK(d.answer == 5 && c.reg[0x150] == 0x20); c.failAt = 0x150; d.wish = 5; s.serve(d, 57, true); CHECK(d.answer == 10 && c.reg[0x150] == 0x20);
  const size_t said = c.said.size(); for (unsigned i = 0; i < 100; i++) { c.t += 100000; s.serve(d, 57, true); } CHECK(d.answer == 10 && c.said.size() == said); c.failAt = -1; c.t += 1000000; s.serve(d, 57, true); CHECK(d.answer == 11 && c.reg[0x150] == 0xa0 && c.said.size() == said + 1);      // again until it works
  const unsigned n = c.writes; for (unsigned i = 0; i < 30; i++) { c.t += 100000; s.serve(d, 57, true); } CHECK(c.writes == n && c.said.size() == said + 1);
  d.wish = 6; s.serve(d, 57, true); c.failAt = 0x150; d.wish = 9; s.serve(d, 57, true); CHECK(c.said.size() == said + 3); c.failAt = -1; d.wish = 10; s.serve(d, 57, true); c.t += 5000000; s.serve(d, 57, true); CHECK(c.reg[0x150] == 0x20);      // a new "off" ends the trying
  c.failAt = 0x150; d.wish = 12; s.serve(d, 57, true); CHECK(d.answer == 24); c.failAt = -1; c.t += 5000000; s.serve(d, 57, true); CHECK(d.answer == 24);      // "off" is never tried again by itself
  bus.emulator = true; d.fast = 1; d.wish = 14; const unsigned w = c.writes; s.serve(d, 57, true); CHECK(d.answer == 29 && d.look(x) && x.known && x.mv == 5000 && c.writes == w); }
static void stopWaiting() {      // `stop` while the order still waits for a reading and the timer: it never begins, and its sender hears that. After that a new one works
  for (unsigned after : {0u, 100u, 350u}) { Rig r; r.go(); Given g = Given::Done; std::thread t([&] { g = r.glue.command("power 5"); }); nap(after + 5); r.give("stop"); t.join(); CHECK(g == Given::Refused && r.p.said("stopped before it began")); nap(1200); CHECK(!r.p.sets);
    if (after) { r.give("power 5"); nap(1300); CHECK(r.high()); } } }
static void stopKeyboard() {      // `stop` while on() waits for T30Battery (held until `stop` has returned), before the first pin: none goes up
  for (unsigned i = 0; i < 6; i++) { Rig r; r.go(); r.cableIn(); r.give("passed-before"); r.give("keyboard 20 1"); nap(200); r.p.batteryFreeze = true; while (r.p.gadgetOn) nap(1); nap(i * 10); r.give("stop"); r.p.batteryFreeze = false; nap(700); CHECK(!r.p.sets && !r.high() && r.p.gadgetOn); r.ends(); CHECK(r.chip.reg[0x150] == 0xa0); } }
static void takenBack() {      // an order read before poll() needed 8 s: its sender has long been told "no answer", so it must not begin
  Rig r; r.go(); r.cableIn(); r.give("passed-before"); r.give("keyboard 20 1"); nap(300); r.p.batteryFreeze = true; nap(100); Given g = Given::Done; std::thread t([&] { g = r.glue.command("power-cable 5"); }); while (r.p.gadgetOn) nap(1); r.p.batteryFreeze = false;
  t.join(); CHECK(g == Given::NoAnswer); while (!r.p.gadgetOn) nap(1); const unsigned n = r.p.sets; nap(1500); CHECK(n == 3 && r.p.sets == n && !r.high()); }
static void putBackLater() {      // the charger does not answer when the BC1.2 bit is put back: T30Battery goes on trying
  Rig r; r.go(); r.cableIn(); r.give("passed-before"); r.give("keyboard 20"); while (!(r.p.out & kEnableBit)) nap(1); r.chip.failAt = 0x150; r.give("stop"); while (!r.p.gadgetOn) nap(1); nap(1300); CHECK(r.p.said("is not put back yet")); r.chip.failAt = -1; nap(1300); r.ends(); CHECK(r.chip.reg[0x150] == 0xa0); }
static void race() {      // cut at any moment of switching on: low from then on
  for (unsigned i = 0; i < 12; i++) { Rig r; r.go(); r.cableIn(); r.give("passed-before"); r.give("power-cable 60"); nap(i * 7); r.glue.dock.cut(); nap(120); for (unsigned k = 0; k < 40; k++) { CHECK(!r.high()); nap(1); } } }
static void endsFirst() {      // shutdown or panic before the first command: a command that comes afterwards is refused, and nothing was written
  for (bool panic : {false, true}) { Rig r; r.go(); nap(20); if (panic) CHECK(!r.glue.panicked()); else r.glue.shutdown(); CHECK(r.p.log.empty()); r.give("power 5", Given::Refused); nap(1300); CHECK(!r.p.sets && !r.p.clears && r.p.said("the pins were cut")); } }
static void twoSenders() {      // two commands within the 10 ms in which the first sender sleeps: each hears its own answer. The second one asks without a pause
  Rig r; r.go(); r.cableIn(); r.give("passed-before"); for (unsigned i = 0; i < 12; i++) { Given g = Given::Busy; std::thread t([&] { while ((g = r.glue.command("power-cable 5 1")) == Given::Busy) {} }); while (r.glue.command("passed-before") != Given::Refused) {} t.join(); CHECK(g == Given::Done); r.give("stop"); nap(20); } CHECK(!r.p.sets);
  for (unsigned i = 0; i < 8; i++) {      // 255 refused as busy meanwhile: they use no number up, so the next command does not get the first sender's
    r.p.batteryFreeze = true; nap(100); Given g = Given::Busy; std::thread t([&] { g = r.glue.command("power-cable 5 1"); }); nap(20); for (unsigned k = 0; k < 255; k++) r.give("power 5", Given::Busy);
    r.p.batteryFreeze = false; while (r.glue.dock.state != State::Waiting) {} nap(1); r.glue.command("passed-before"); t.join(); CHECK(g == Given::Done); r.give("stop"); nap(20); }
  for (unsigned i = 0; i < 256; i++) r.give("passed-before");      // the numbers come round: an old answer is not taken for a new one
  r.p.batteryFreeze = true; nap(100); Given g = Given::Done; std::thread t([&] { g = r.glue.command("power-cable 5"); }); nap(50); r.give("stop"); t.join(); CHECK(g == Given::Refused && !r.p.sets); }
static void shutdownEntering() {      // the shutdown falls between the core's last look at the mark and its giving the port away: it waits until both are back
  Rig r; r.go(); r.cableIn(); r.give("passed-before"); r.p.holdBefore = true; r.give("keyboard 20 1"); while (!r.p.held) nap(1); r.glue.shutdown(); CHECK(r.p.gadgets == 2 && r.p.gadgetOn && !r.p.sets); r.p.stop = true; r.battery.join(); CHECK(r.chip.reg[0x150] == 0xa0); }

// --- image C: the case's keyboard and mouse as devices of macOS (mac-model.h), with the made-up case of DockFake.h
struct Case : Rig {
  Case() { p.caseThere = true; go(); cableIn(); give("passed-before"); }
  bool until(std::function<bool()> what, unsigned most) { for (const uint64_t t = us(); us() - t < most * 1000ull; nap(1)) if (what()) return true; return false; }
  void typed(const char *c = "keyboard 60") { const unsigned n = p.taken(); give(c); CHECK(until([&] { return p.present() == 2; }, 1500)); CHECK(until([&] { return p.taken() >= n + kFakeCount; }, 4500)); }      // the last two reports stay held
  void over(unsigned devices, unsigned most = 400) { CHECK(until([&] { return p.gadgetOn && !high(); }, most)); CHECK(until([&] { return p.good(devices); }, 400)); }
};
static void together(std::vector<std::function<void()>> all) { std::vector<std::thread> t; for (auto &f : all) t.emplace_back(f); for (auto &x : t) x.join(); }      // rigs of their own: they mostly wait
static void devices() {      // two trials: the devices come, take reports without a sleep key, and go with everything let go; the state says so
  Case r; r.looks(); for (unsigned t = 1; t <= 2; t++) { r.typed("keyboard 5"); char l[640]; r.glue.state(l, sizeof l); CHECK(strstr(l, "case reports: 15, to macOS 15, sleep keys taken out 4, short 0, unknown 0, lost 0, devices 2")); { std::lock_guard<std::mutex> g(r.p.lock); CHECK(r.p.open[0]->now.key(6)); } r.over(2 * t, 3500); CHECK(r.p.endedHolding == 0 && r.p.heldBefore == 2 * t && r.p.alive == 0); nap(1100); }
  CHECK(r.p.said("back to the cable: the time is up") && !r.p.said("CUT")); }
static void devicesEnd() {      // stop, the case off, a shutdown, a hang with the second timer's cut: the same
  together({[] { Case r; r.typed(); r.give("stop"); r.over(2); }, [] { Case r; r.typed(); r.p.in0 = ~0u; r.over(2); CHECK(r.p.said("the case came off")); }, [] { Case r; r.typed(); r.glue.shutdown(); CHECK(r.p.gadgetOn); r.over(2); },
  [] { Case r; r.typed(); r.p.batteryFreeze = true; r.over(2, 5500); CHECK(r.p.said("no fresh reading")); },
  [] { Case r; r.typed(); r.p.freeze = true; CHECK(r.until([&] { return r.p.good(2); }, 4000)); CHECK(!r.high() && !r.p.gadgetOn && r.p.said("SECOND TIMER HAS CUT")); },      // the driver's thread still hangs
  [] { Case r; r.typed(); r.p.freeze = true; nap(20); r.glue.shutdown(); CHECK(r.until([&] { return r.p.good(2); }, 200)); }, [] { Case r; r.typed(); CHECK(r.glue.panicked() && !r.high()); r.over(2); },}); }
static void macSlow() {      // macOS stands still in the middle of a report, a start or an end: the time limit, the port and `stop` do not wait for it; the next trial's devices come when it goes on
  together({[] { Case r; r.typed(); r.p.stuck = true; nap(50); r.give("stop"); CHECK(r.until([&] { return r.p.gadgetOn && !r.high(); }, 400)); r.give("keyboard 3"); CHECK(r.until([&] { return !r.p.gadgetOn; }, 1500) && r.until([&] { return r.p.gadgetOn.load(); }, 3600)); CHECK(r.until([&] { return r.p.said("the time is up"); }, 300)); r.give("keyboard 60"); nap(700); CHECK(!r.p.gone()); r.p.stuck = false; CHECK(r.until([&] { return r.p.gone() == 2 && r.p.present() == 2; }, 500)); r.give("stop"); r.over(4); },
  [] { Case r; r.p.stuck = true; r.give("keyboard 60"); nap(600); CHECK(!r.p.shown()); r.glue.shutdown(); CHECK(r.p.gadgetOn && !r.high()); r.p.stuck = false; r.over(1); },      // stuck in making the first: the second is never made
  [] { Case r; r.p.slowTake = 1500; r.typed(); r.give("stop"); CHECK(r.until([&] { return r.p.gadgetOn && !r.high(); }, 400)); CHECK(r.p.gone() < 2 && r.until([&] { return r.p.good(2); }, 3500)); },}); }
static void lamps() {      // an old device's light while the courier is stuck in its trial does not go out in the new one. Caps Lock's light goes to the case from the driver's thread as SET_REPORT; a case that does not take it is asked three times, and the trial goes on
  together({[] { Case r; r.typed(); r.p.caseThere = false; const uint8_t caps = 2; r.p.keys->light(1, 0, &caps, 1); nap(300); r.give("stop"); r.over(2); CHECK(r.p.said("its lights were set 1 times")); r.ends(); const std::vector<uint32_t> want = {0x02000921, 0x00010000, 0x102}; CHECK(r.p.fifo == want); },
  [] { Case r; r.typed(); r.p.stuck = true; nap(50); r.give("stop"); CHECK(r.until([&] { return r.p.gadgetOn && !r.high(); }, 400)); r.give("keyboard 60"); CHECK(r.until([&] { return !r.p.gadgetOn && r.high(); }, 1500)); nap(300); r.p.caseThere = false; const uint8_t caps = 2; r.p.keys->light(1, 0, &caps, 1); nap(300); CHECK(!r.p.gone());
    r.p.stuck = false; CHECK(r.until([&] { return r.p.gone() == 2 && r.p.present() == 2; }, 500)); nap(100); r.give("stop"); r.over(4); r.ends(); CHECK(r.p.fifo.empty() && r.p.said("its lights were set 0 times")); },
  [] { Case r; r.typed(); r.p.lampWorks = false; r.p.caseThere = false; for (uint8_t i = 0; i < 5; i++) { const uint64_t t = us(); r.p.keys->light(1, 0, &i, 1); nap(1300); CHECK(us() - t < 2000000 && r.high()); } r.give("stop"); r.over(2); CHECK(r.p.said("its lights were set 0 times") && !r.p.said("CUT")); size_t n = 0; for (size_t at = 0; (at = r.p.log.find("did not take its lights", at)) != std::string::npos; at++) n++; CHECK(n == 3); },}); }
static void noKeysNoCourier() {      // without a keyboard command there is no courier; without a courier no keyboard trial
  together({[] { Case r; r.give("keyboard 600 1"); nap(1500); unsigned left = 0; char l[640]; r.glue.state(l, sizeof l); CHECK(sscanf(l, "state: on; trial: keyboard, %u", &left) == 1 && left >= 598 && left <= 600); r.give("stop"); r.over(2); }, [] { Case r; r.give("power-cable 2"); nap(300); CHECK(!r.p.steps && !r.p.keys && r.high()); r.give("stop"); r.untilLow(400); CHECK(!r.p.shown()); }, [] { Case r; r.p.noCourier = true; r.give("keyboard 5", Given::Refused); nap(200); CHECK(!r.p.sets && r.p.gadgetOn); },}); }

// --- everyday use. What the service does is done here by hand; wait() is the loop of T30Usb.cpp's dockWait()
struct Daily : Rig {
  explicit Daily(bool proof = true, bool watched = true) { p.caseThere = true; go(); if (watched) glue.watch(); if (proof) give("passed-before"); }
  bool until(std::function<bool()> what, unsigned most) { for (const uint64_t t = us(); us() - t < most * 1000ull; nap(1)) if (what()) return true; return false; }
  std::string line() { char l[256]; glue.waitLine(l, sizeof l); return l; }
  bool has(const char *t) { return line().find(t) != std::string::npos; }
  unsigned number(const char *k) { const std::string s = line(); const size_t at = s.find(k); CHECK(at != std::string::npos); return unsigned(atoi(s.c_str() + at + strlen(k))); }
  std::string wait(uint32_t seq, unsigned ms) { std::unique_lock<std::mutex> g(p.waitM); p.waitC.wait_for(g, std::chrono::milliseconds(ms), [&] { return glue.sequence() != seq; }); g.unlock(); return line(); }
  void typed(const char *c = "everyday 60") { const unsigned n = p.taken(); give(c); CHECK(until([&] { return p.present() == 2 && p.taken() >= n + kFakeCount; }, 5000)); }      // the last two reports stay held
  bool quiet() { std::lock_guard<std::mutex> g(p.lock); for (auto &d : p.open) if (d.second->now.anything()) return false; return true; }
};
static void onlyWatched() {      // the service only waits: no pin, no timer, no write to the charger. The cable comes and goes; what the Mac asked before its plug was noticed belongs to it, what an earlier one asked does not
  Daily r(false); CHECK(r.until([&] { return r.has("case=1 cable=0 plug=0"); }, 3500)); r.p.resets = 1; r.p.setups = 9; nap(1500); CHECK(r.has("setups=9")); r.cableIn(); r.p.setups = 30; r.p.resets = 3; CHECK(r.until([&] { return r.has("cable=1 plug=1 setups=21 resets=2 port=cable"); }, 1300));
  r.cableOut(); nap(600); CHECK(r.has("cable=1 plug=1")); CHECK(r.until([&] { return r.has("cable=0 plug=1 setups=21"); }, 2500)); r.cableIn(); CHECK(r.until([&] { return r.has("cable=1 plug=2 setups=0 resets=0"); }, 1300));
  r.chip.cc = 0x10; nap(400); r.chip.cc = 0x1f; nap(2500); CHECK(r.has("cable=1 plug=2")); r.p.batteryFreeze = true; CHECK(r.until([&] { return r.has("cable=unknown plug=2"); }, 6500)); r.p.batteryFreeze = false; CHECK(r.until([&] { return r.has("cable=1 plug=2"); }, 1500));
  r.p.in0 = ~0u; CHECK(r.until([&] { return r.has("case=0"); }, 200)); CHECK(!r.p.sets && !r.p.clears && !r.p.gadgets && !r.p.timerThread.joinable() && !r.p.said("first command")); }
static void noLimits() {      // 3 % and no cable: everyday use begins and stays, a trial by hand does not; the proof is needed for both. No line every second, and `renew` none at all
  together({[] { Daily r(false); r.percent = 3; r.give("everyday 60", Given::Refused); CHECK(r.p.said("not proved")); r.give("passed-before"); r.give("keyboard 60", Given::Refused); r.give("power-cable 5", Given::Refused); CHECK(r.p.said("below 30 %")); r.typed(); r.percent = 0; nap(1500); CHECK(r.high() && !r.p.said("dock: during") && r.has("port=case") && r.has("last=none")); size_t n; { std::lock_guard<std::mutex> g(r.p.m); n = r.p.log.size(); }
    r.p.batteryFreeze = true; nap(60); const uint64_t asked = us(); r.give("renew 100"); CHECK(us() - asked < 100000); r.p.batteryFreeze = false; CHECK(r.number("left-ms=") > 99000); r.give("renew 7"); CHECK(r.number("left-ms=") <= 7000); { std::lock_guard<std::mutex> g(r.p.m); CHECK(r.p.log.size() == n); } CHECK(r.number("quiet-ms=") > 1000 && r.number("quiet-ms=") < 30000); r.give("everyday 60", Given::Refused); CHECK(r.high()); r.p.in0 = ~0u; CHECK(r.until([&] { return r.p.good(2) && !r.high() && r.p.gadgetOn && r.has("case=0 cable=0") && r.has("last=case-off"); }, 600)); },
  [] { Daily r; r.give("everyday 1"); const uint64_t t = us(); while (us() - t < 4000000) { r.give("renew 1"); nap(300); } CHECK(r.high() && r.p.present() == 2); CHECK(r.until([&] { return !r.high() && r.p.gadgetOn && r.p.good(2); }, 1600)); CHECK(r.until([&] { return r.has("port=cable left-ms=0") && r.has("last=time"); }, 300)); r.give("renew 5", Given::Refused); CHECK(!r.high() && !r.p.said("CUT")); },      // the service dies: the cable has the port again
  [] { Daily r; r.give("keyboard 60"); nap(300); r.give("renew 120", Given::Refused); r.give("look 5", Given::Refused); CHECK(r.number("left-ms=") < 60000 && r.high()); r.give("stop"); CHECK(r.until([&] { return r.p.gadgetOn && !r.high() && r.p.good(r.p.shown()); }, 600)); r.give("look 5", Given::Refused); CHECK(r.has("port=cable")); },
  [] { Daily r; r.typed(); r.p.freeze = true; const uint64_t ms = r.untilLow(4000); CHECK(ms > 2000); CHECK(r.has("cut=1") && r.until([&] { return r.p.good(2); }, 300)); r.p.freeze = false; CHECK(r.until([&] { return r.has("port=cable") && r.has("last=cut"); }, 600)); r.give("everyday 5", Given::Refused); CHECK(r.has("cut=1")); },}); }      // the line says it although the driver's thread hangs
static void lookKeeps() {      // a look and back, three times: the same two devices, nothing held, the cable has the port meanwhile, and only its requests count
  Daily r; r.p.setups = 100; r.typed(); CHECK(!r.quiet()); r.cableIn(); CHECK(r.until([&] { return r.has("cable=1 plug=1"); }, 1000));
  for (unsigned i = 0; i < 3; i++) { const uint32_t s = r.p.lastSession; r.p.setups += 5; nap(5); r.give("look 10"); CHECK(!r.high() && r.p.gadgetOn); CHECK(r.until([&] { return r.quiet(); }, 60)); CHECK(r.until([&] { return r.has("setups=0 resets=0 port=looking") && r.has("last=look"); }, 50) && r.number("left-ms=") > 9000 && r.number("left-ms=") <= 10000); const uint32_t n = r.number("seq="); nap(150); CHECK(r.number("seq=") == n); const auto quick = [&](uint32_t from) { const uint64_t t = us(); const std::string l = r.wait(from, 1000); CHECK(us() - t < 500000); return l; }; r.p.resets++; CHECK(quick(n).find("setups=0 resets=1 port=looking") != std::string::npos); r.p.setups++; CHECK(quick(n + 1).find("setups=1 resets=1 port=looking") != std::string::npos); r.p.setups++; nap(50); CHECK(r.has("setups=2") && r.number("seq=") == n + 2);
    r.give("look 5", Given::Refused); r.give("renew 5", Given::Refused); nap(1200); CHECK(r.p.present() == 2 && r.p.gadgetOn && !r.p.gone()); r.typed(); CHECK(r.p.lastSession == s && r.p.shown() == 2 && !r.p.gone() && !r.quiet() && r.has("port=case")); }
  nap(300); CHECK(!r.p.said("CUT")); r.give("stop"); CHECK(r.until([&] { return r.p.good(2) && r.p.gadgetOn; }, 600)); r.ends(); CHECK(r.chip.reg[0x150] == 0xa0); }
static void lookThenTime() {      // the trial after a look ends before the look would have: the devices go with it, and the port is the cable's, not "looking". Without the service's waiting CC is read all the same: a cable put in right after our 5 V is none of ours
  together({[] { Daily r; r.typed(); r.give("look 15"); nap(100); r.give("everyday 2"); CHECK(r.until([&] { return r.has("last=time"); }, 2600)); CHECK(r.has("port=cable left-ms=0")); CHECK(r.until([&] { return r.p.good(2); }, 200)); },
  [] { Daily r(true, false); r.give("everyday 60"); CHECK(r.until([&] { return bool(r.p.out & kPowerBit); }, 1500)); r.cableIn(); nap(1500); CHECK(r.high() && r.has("cable=1 plug=1") && r.has("backfeed=0")); },}); }
static void lookEnds() {      // every way in which a look ends without an everyday trial: the devices go, the cable keeps the port
  const auto over = [](Daily &r, unsigned most) { CHECK(r.until([&] { return r.p.good(2); }, most)); CHECK(!r.high() && r.p.gadgetOn); CHECK(r.until([&] { return r.has("port=cable left-ms=0"); }, 100)); };
  together({[&] { Daily r; r.typed(); r.give("look 2"); const uint64_t t = us(); nap(1700); CHECK(r.p.present() == 2 && r.has("port=looking")); over(r, 700); CHECK(us() - t >= 1900000); r.typed(); CHECK(r.p.shown() == 4); },
  [&] { Daily r; r.typed(); r.give("look 15"); nap(200); CHECK(r.p.present() == 2); r.give("stop"); over(r, 150); }, [&] { Daily r; r.typed(); r.give("look 15"); nap(200); r.p.in0 = ~0u; over(r, 250); }, [&] { Daily r; r.typed(); r.give("look 15"); nap(200); r.glue.shutdown(); over(r, 150); },
  [&] { Daily r; r.typed(); r.give("look 15"); nap(200); r.glue.dock.cut(); over(r, 150); CHECK(r.has("cut=1")); },
  [&] { Daily r; r.typed(); r.give("look 15"); nap(200); r.percent = 80; r.give("keyboard 60"); CHECK(r.until([&] { return r.p.shown() == 4 && r.p.gone() == 2 && r.p.present() == 2; }, 1500)); CHECK(r.has("port=case")); r.give("stop"); CHECK(r.until([&] { return r.p.good(4); }, 400)); },      // by hand: devices of its own
  [&] { Daily r; r.typed(); r.give("look 2"); r.p.caseThere = false; r.give("everyday 60"); CHECK(r.until([&] { return r.p.gadgetOn && r.has("last=not-found"); }, 10000)); over(r, 300); CHECK(r.number("fails=") == 1); },      // the keyboard does not answer after it: longer than the look, so they go with the trial
  [&] { Daily r; r.typed(); r.p.stuck = true; nap(50); r.give("look 2"); CHECK(!r.high() && r.p.gadgetOn); r.give("everyday 60"); nap(400); CHECK(r.high()); r.p.stuck = false; CHECK(r.until([&] { return r.quiet(); }, 200)); nap(3800); CHECK(r.p.shown() == 2 && !r.quiet()); r.give("stop"); CHECK(r.until([&] { return r.p.good(2); }, 400)); },}); }      // macOS was stuck in a report during the look: first all is let go, then the new reports come
static void lateOrder() {      // the look runs out while the next everyday command waits for its reading: it still has the devices
  for (unsigned wait : {700u, 800u, 890u}) { Daily r; r.typed(); r.give("look 1"); nap(wait - 200); r.p.batteryFreeze = true; nap(150); Given g = Given::Busy; std::thread t([&] { g = r.glue.command("everyday 60"); }); nap(500); CHECK(r.p.present() == 2); r.p.batteryFreeze = false; t.join(); CHECK(g == Given::Done); nap(700); CHECK(r.p.present() == 2 && r.p.shown() == 2 && r.high()); } }
static void ownVoltage() {      // with all threads: our 5 V comes back at USB-C. Low within about 0.4 s, and nothing is switched on any more
  Daily r; r.give("everyday 60"); CHECK(r.until([&] { return bool(r.p.out & kPowerBit); }, 1500)); r.chip.vin = 760; const uint64_t ms = r.untilLow(600); printf("  our own 5 V at USB-C: low after %llu ms\n", (unsigned long long)ms); CHECK(r.until([&] { return r.has("proved=0 cut=1 last=voltage fails=1 backfeed=1") && r.has("port=cable"); }, 300)); CHECK(r.p.said("OUR OWN 5 V COMES BACK")); r.chip.vin = 0; nap(1200); r.give("passed-before", Given::Refused); r.give("everyday 5", Given::Refused); CHECK(!r.high() && r.p.gadgetOn && r.p.good(r.p.shown())); }
static void tooMany() {      // macOS still has 64 old devices, or 63: then this keyboard or its trackpad would be dead. The trial ends and says why; by hand it goes on as before. And macOS takes none: as a keyboard that was not found
  for (unsigned old : {64u, 63u}) { Daily r; r.p.alive = old; r.give("everyday 60"); CHECK(r.until([&] { return r.has("port=cable") && r.has("last=full"); }, 3000)); CHECK(!r.high() && r.p.gadgetOn && r.has("fails=0") && r.p.said("is NOT given to macOS")); CHECK(r.until([&] { return r.p.good(64 - old); }, 300));
    r.p.alive = 64; r.percent = 80; r.give("keyboard 60"); nap(1500); CHECK(r.high() && r.has("port=case") && !r.p.present()); r.give("stop"); CHECK(r.until([&] { return r.p.gadgetOn && !r.high(); }, 600)); r.p.alive = 0; r.typed(); r.give("look 10"); nap(100); r.p.alive = 64; r.typed(); CHECK(r.high() && r.p.present() == 2); }
  Daily r; r.p.refuses = true; r.give("everyday 60"); CHECK(r.until([&] { return r.has("port=cable") && r.has("last=not-found fails=1"); }, 3000)); CHECK(!r.high()); }
static void waiters() {      // two wait for changes, and never miss the last one
  Daily r; std::atomic<bool> stop{false}; std::atomic<uint32_t> seen[2] = {}; std::vector<std::thread> t; for (unsigned i = 0; i < 2; i++) t.emplace_back([&, i] { uint32_t s = 0; while (!stop) { const std::string l = r.wait(s, 300); s = uint32_t(atoi(l.c_str() + 7)); seen[i] = s; } });
  CHECK(r.until([&] { return r.has("case=1"); }, 600)); unsigned n = 0; for (unsigned i = 0; i < 40; i++) { r.p.in0 = i & 1 ? ~(1u << 10) : ~0u; n += r.until([&] { return r.has(i & 1 ? "case=1" : "case=0"); }, 600); CHECK(r.until([&] { return seen[0] == r.glue.sequence() && seen[1] == r.glue.sequence(); }, 100)); } CHECK(n == 40 && r.p.wakes >= 40); stop = true; for (auto &x : t) x.join(); }
static void everybody() {      // commands from three threads at random moments, the case loose, readers all the time; then a stop: everything is back, and a cut at any moment is final
  for (unsigned seed = 1; seed <= 4; seed++) { Daily r; r.looks(); std::atomic<bool> stop{false}; std::vector<std::thread> t; static const char *const all[] = {"everyday 5", "look 1", "renew 3", "everyday 1", "look 2", "stop", "keyboard 2", "everyday 60", "look 15", "passed-before"};
    for (unsigned i = 0; i < 3; i++) t.emplace_back([&, i] { uint32_t x = seed * 977 + i * 131; while (!stop) { x = x * 1103515245 + 12345; r.glue.command(all[(x >> 16) % 10]); r.line(); nap((x >> 8) % 90); } });
    for (unsigned i = 0; i < 60; i++) { nap(100); if (i % 20 == 19) { r.p.in0 = ~0u; nap(80); r.p.in0 = ~(1u << 10); } if (r.p.gadgetOn) r.p.setups++; } if (seed & 1) { r.glue.dock.cut(); for (unsigned k = 0; k < 1500; k++) { CHECK(!r.high()); nap(1); } } stop = true; for (auto &x : t) x.join();
    r.give("stop"); CHECK(r.until([&] { return !r.high() && r.p.gadgetOn && r.has("port=cable left-ms=0"); }, 600)); CHECK(r.until([&] { return r.p.good(r.p.shown()); }, 600)); CHECK(r.has(seed & 1 ? "cut=1" : "cut=0")); printf("  seed %u: %u devices\n", seed, r.p.shown()); } }

int main(int argc, char **argv) {
  static const struct { const char *name; void (*run)(); } all[] = {{"commands", words}, {"charger", charger}, {"desk", desk}, {"nothing by itself", quiet}, {"trial", trial}, {"voltage appears", appears}, {"hang", hangs}, {"T30Battery hangs", batteryHangs}, {"a fault that passes", passingFault},
    {"a part is missing", missing}, {"shutdown and panic", ends}, {"nobody answers", keyboardNobody}, {"shutdown in keyboard mode", keyboardStopped}, {"cut at any moment", race}, {"T30Battery's part", serves}, {"stop while it waits", stopWaiting}, {"stop before the first pin", stopKeyboard}, {"an order taken back", takenBack}, {"BC1.2 put back later", putBackLater},
    {"shutdown before the first command", endsFirst}, {"two senders", twoSenders}, {"shutdown while it begins", shutdownEntering},
    {"two trials with devices", devices}, {"every end with devices", devicesEnd}, {"macOS slow or stuck", macSlow}, {"lights", lamps}, {"no courier", noKeysNoCourier},
    {"only watched", onlyWatched}, {"everyday: no limits", noLimits}, {"a look keeps the devices", lookKeeps}, {"every end of a look", lookEnds}, {"the look runs out", lateOrder}, {"time after a look", lookThenTime}, {"our own 5 V", ownVoltage}, {"too many old devices", tooMany}, {"two wait", waiters}, {"everybody at once", everybody}};
  const unsigned n = sizeof(all) / sizeof(all[0]); if (argc < 2) { printf("%u\n", n); return 0; }
  const unsigned i = unsigned(atoi(argv[1])); CHECK(i < n); all[i].run(); printf("glue, %s: passed\n", all[i].name); }
