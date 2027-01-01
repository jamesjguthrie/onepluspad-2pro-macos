// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30audiohw-host.cpp   the speakers' hardware logic (drivers/T30AudioHw.h) against the model of the chips (T30AudioHwModel.h), with one fault at a time at every access.
// clang++ -std=c++20 -O2 -Wall -Wextra -Werror -o t30audiohw-host t30audiohw-host.cpp && ./t30audiohw-host            all groups (exit 0 = good)
// ./t30audiohw-host --trace DIR      writes the accesses of a start and stop for work/audio/build/compare-trace.py
// Anything the model forbids ends the test at once: on the tablet there would be no "after". Only the group MODEL provokes it, to see that it is noticed.
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#define private public      // the guards are called directly in LIMITS, and a sweep starts in the middle of the stages
#include "../T30AudioHw.h"
#undef private
#include "../T30AudioHwModel.h"
using namespace t30audiomodel;
using t30audiohw::Limiters; using t30audiohw::Fault; using t30audiohw::Side;

static std::atomic<uint32_t> checks{0}, failures{0};
static const char *group = "";
static t30audiohw::AmpRow row(unsigned n) { return n < sizeof(t30audiohw::kMusic) / sizeof(*t30audiohw::kMusic) ? t30audiohw::kMusic[n] : t30audiohw::AmpRow{}; }      // the table is not in the public copy
static bool ok(bool good, const char *f, ...) __attribute__((format(printf, 2, 3)));
static bool ok(bool good, const char *f, ...)
{
  checks++; if (good) return true;
  if (failures++ < 40) { char b[500]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); printf("  FAILED %s: %s\n", group, b); }
  return false;
}

struct Forbidden { const char *what; uint32_t number; };
struct Abandon {};      // a panic: the command never goes on
struct Host {
  bool provoked = false; std::string context = "start", last; std::function<void(uint32_t)> at;
  [[noreturn]] void forbidden(const char *what, uint32_t number)
  {
    if (provoked) throw Forbidden{ what, number };
    printf("FORBIDDEN %s: %s (%#x)\n  in: %s\n  last line of the log: %s\n", group, what, number, context.c_str(), last.c_str()); fflush(stdout); _Exit(1);
  }
  void access(uint32_t n) { if (at) at(n); }
  void said(const char *line) { last = line; }
};
using Chip = Chips<Host>; using Hw = t30audiohw::Hw<Chip>; using t30audiohw::Run; using t30audiohw::Answers; using t30audiohw::Look;

static constexpr uint64_t kRingLow = 0x90000000, kRingHigh = 0x234560000, kRingAcross = 0x1fffe0000;      // the last: the upper bits change inside the ring
struct Rig {
  Host host; Chip chip; Hw hw;
  Rig(uint32_t fill = 0, uint64_t ring = kRingLow) : chip(host, fill, ring), hw(chip) { if (!hw.setRing(ring)) { printf("ring refused\n"); _Exit(1); } }
  void ready(unsigned stages)      // as if these stages had been good
  {
    for (unsigned i = 1; i <= stages && i <= 4; i++) hw.good |= 1u << i;
    if (stages >= 2) hw.lowPower = true;
    if (stages >= 5) hw.silentGood = 0xf;
  }
};

// ---- the commands a sweep goes through ----
struct Command { const char *name; unsigned needs; bool codec; std::function<bool(Hw &)> run; };
static const Command kCommands[] = {
  { "amplifiers", 1, false, [](Hw &h) { Answers a; return h.amplifiers(a); } },
  { "front end", 2, false, [](Hw &h) { Run r; return h.frontEnd(r, false, 1000); } },
  { "front end with ADDA", 2, false, [](Hw &h) { Run r; return h.frontEnd(r, true, 1000); } },
  { "codec", 3, true, [](Hw &h) { Run r; return h.codec(r, 1, 100); } },
  { "silent", 4, true, [](Hw &h) { Run r; return h.silent(2, r); } },
  { "tone", 5, true, [](Hw &h) { Run r; return h.tone(1, Side::Left, 0, r); } },
  { "limiters", 2, false, [](Hw &h) { Limiters l; return h.limiters(l); } },
};
static constexpr int kCommandCount = sizeof(kCommands) / sizeof(*kCommands);

// Amplifiers first, then the codec, then DL1: looked up in the trace, besides the model's own rules
static bool endOrder(const std::vector<Event> &t, std::string &why)
{
  long dl1 = -1, codec = -1, first = -1, amp[4] = { -1, -1, -1, -1 }; const uint32_t place[4] = { 0x15801, 0x65801, 0x65901, 0x15901 };
  for (long i = long(t.size()); i-- > 0 && dl1 < 0;) if (t[size_t(i)].what == kWrite && t[size_t(i)].address == 0x11211b08) dl1 = i;
  for (long i = 0; i < long(t.size()); i++) if (t[size_t(i)].what == kPmicUpdate) codec = i;
  if (codec < 0) return true;
  for (long i = codec; i >= 0 && t[size_t(i)].what != kI2cWrite && t[size_t(i)].what != kI2cRead; i--) first = i;      // the last block of codec rows without an amplifier in between
  for (int a = 0; a < 4; a++) for (long i = 0; i < first; i++) if (t[size_t(i)].what == kI2cWrite && t[size_t(i)].address == place[a] && t[size_t(i)].value == 0) amp[a] = i;
  for (int a = 0; a < 4; a++) if (amp[a] < 0) { why = "amplifier " + std::to_string(a) + " not told to go off before the codec"; return false; }
  if (dl1 < codec) { why = "DL1 off before the codec"; return false; }
  return true;
}

static bool pinHigh(const Chip &c) { return c.word(0x10005110) >> 17 & 1; }
static uint32_t length(const Command &c, uint32_t fill)      // accesses of the command when nothing goes wrong
{
  Rig r(fill); r.ready(c.needs); r.host.context = c.name;
  ok(c.run(r.hw), "%s: does not work without a fault: %s (%#x)", c.name, t30audiohw::name(r.hw.fault()), r.hw.faultAt());
  return r.chip.accesses;
}
// For each access: how long an amplifier goes on being on after it, when nothing goes wrong
static std::vector<uint64_t> liveAfter(const Command &c, uint32_t fill)
{
  Rig r(fill); r.ready(c.needs); r.chip.askHost = true; std::vector<uint64_t> at(1, 0), out; std::vector<bool> on(1, false);
  r.host.at = [&](uint32_t n) { at.resize(n + 1, 0); on.resize(n + 1, false); at[n] = r.chip.ns / 1000; on[n] = r.chip.anyAmpOn(); }; c.run(r.hw);
  out.resize(at.size(), 0); uint64_t end = 0; for (size_t i = at.size(); i-- > 0;) { if (!on[i]) { if (at[i]) end = at[i]; } else out[i] = end > at[i] ? end - at[i] : 0; }
  return out;
}

static void afterwards(Rig &r, const Command &c, bool result, const std::string &what, bool again, uint64_t liveUs = 0)      // liveUs: how long an amplifier was on with the fault, had nobody ended it
{
  Chip &chip = r.chip; const Trouble t = chip.trouble;
  const bool lostAmp = t == kI2cDeadFrom || t == kOneAmpDeadFrom || t == kI2cGateShut, deadPmic = t == kPmicDeadFrom;
  if (chip.anyAmpOn() || (lostAmp && r.hw.mayBeOn)) {      // only if nobody could reach it, or read back that it is off: then the codec stays on, without sound
    ok(lostAmp, "%s: AN AMPLIFIER STAYED ON", what.c_str());
    if (r.hw.codecDirty) ok(chip.afeWord(0x10c) == 0 && chip.codecOn() && chip.soundInRing() == 0, "%s: amplifier out of reach, but gain %#x, codec %d, sound in the ring %d", what.c_str(), chip.afeWord(0x10c), chip.codecOn(), chip.soundInRing());
    ok(!result, "%s: an amplifier is on and the command says it is good", what.c_str());
  } else {
    if (!deadPmic) ok(!chip.codecOn() || r.hw.fault() == Fault::OffFailed, "%s: the codec stayed on", what.c_str());
    if (t != kAfeNeverStops && t != kDl1NeverStops) ok(!chip.dl1Runs(), "%s: DL1 still runs", what.c_str());
    ok(chip.soundInRing() == 0 || t == kDl1NeverStops || t == kAfeNeverStops || t == kPowerLostFrom, "%s: sound left in the ring", what.c_str());
    std::string why; if (!lostAmp && c.codec && t != kPowerLostFrom) ok(endOrder(chip.trace, why), "%s: %s", what.c_str(), why.c_str());
  }
  // A fault that an amplifier reports while it is on must end the command; only one that comes in the last quarter of a second before the end may be missed
  if ((t == kSettingsLostFrom || t == kTooHotFrom) && c.needs >= 4 && liveUs > 260000) ok(!result && (r.hw.fault() == Fault::AmpState || r.hw.fault() == Fault::AmpReadback), "%s: the amplifier reported it for %llu ms, and the command ended with: %s", what.c_str(), liveUs / 1000, t30audiohw::name(r.hw.fault()));
  if (result) ok(chip.allOff(), "%s: said good, but not all off", what.c_str());
  else ok(r.hw.fault() != Fault::None, "%s: failed without a reason", what.c_str());
  chip.heal(); r.host.at = nullptr; chip.askHost = false; chip.mustStayOff = false; r.hw.stop(false); r.host.context = what + ", then off()";
  const bool down = r.hw.off();
  ok(!pinHigh(chip), "%s: GPIO 49 is high after off()", what.c_str());
  ok(down && chip.allOff() && (!c.codec || !r.hw.onceDone || chip.codecFinalOff()), "%s: off() afterwards: %d, %s (%#x), all off %d", what.c_str(), down, t30audiohw::name(r.hw.fault()), r.hw.faultAt(), chip.allOff());
  if (again) { r.host.context = what + ", then the command again"; r.ready(c.needs); ok(c.run(r.hw) && chip.allOff(), "%s: the command again: %s (%#x)", what.c_str(), t30audiohw::name(r.hw.fault()), r.hw.faultAt()); }
}

template <class F> static void sideBySide(uint32_t count, F f)
{
  std::atomic<uint32_t> next{0}; std::vector<std::thread> t; const unsigned n = std::max(2u, std::thread::hardware_concurrency());
  for (unsigned i = 0; i < n; i++) t.emplace_back([&] { for (uint32_t k; (k = next++) < count;) f(k); });
  for (auto &x : t) x.join();
}
static std::string text(const char *f, ...) __attribute__((format(printf, 1, 2)));
static std::string text(const char *f, ...) { char b[300]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); return b; }
static uint32_t stride = 1;

// ---- groups ----
static void tones(Chip &c, Side side, int32_t peak, const char *what)      // what DL1 read, against the tone calculated with floating point
{
  const auto &h = c.heard; size_t from = 0, last = h.size(); while (from < h.size() && !h[from]) from++; while (last && !h[last - 1]) last--;
  if (!ok(from < last, "%s: nothing heard", what)) return;
  // the first and the last frames of the fades are too small for 16 bits. They are alike at both ends, so the middle gives the start to within a few frames; the best fit is taken
  const long middle = long(from + last) / 2 - 24000; int32_t most = 0; double worst = 1e9; bool other = false; long start = 0;
  auto at = [&](long i, bool wanted) { const uint32_t v = i >= 0 && size_t(i) < h.size() ? h[size_t(i)] : 0; return int32_t((side == Side::Left) == wanted ? int16_t(v) : int16_t(v >> 16)); };
  for (long s = middle - 4; s <= middle + 4; s++) {
    double off = 0;
    for (long i = 0; i < 48000; i++) off = std::max(off, std::fabs(std::sin(2 * M_PI * double(i % 48) / 48) * peak * std::min(1.0, double(std::min(i, 47999 - i)) / 2400) - at(s + i, true)));
    if (off < worst) { worst = off; start = s; }
  }
  for (long i = 0; i < long(h.size()); i++) { if (at(i, false) || ((i < start || i >= start + 48000) && at(i, true))) other = true; most = std::max(most, std::abs(at(i, true))); }
  ok(worst < 2.5 && most == peak && !other, "%s: heard is not the tone: off by %.1f, peak %d of %d, other side or a second time %d", what, worst, most, peak, other);
}

static void good()
{
  group = "GOOD";
  for (uint32_t fill : { 0u, ~0u }) for (uint64_t ring : { kRingLow, kRingHigh, kRingAcross }) {
    auto p = std::make_unique<Rig>(fill, ring); Rig &r = *p; Chip &c = r.chip; r.host.context = text("all stages, fill %#x ring %#llx", fill, ring);
    if (fill) { c.setWord(0x10005450, 0xffffffff & ~0xfff0u); c.setWord(0x10005400, 0xff00ffff); }      // pins that must be set
    c.leaveAmpsOn();      // as a restart may leave them
    c.keepTrace = true; Look l; ok(r.hw.look(l), "look: %s", t30audiohw::name(r.hw.fault()));
    bool only = true; for (auto &e : c.trace) only = only && (e.what == kRead || e.what == kPmicRead); ok(only, "stage 1 does more than read"); ok(l.pmic[0] == 1 && l.at(0x1000616c) == 0xf83a1bfd, "look: values");
    c.trace.clear(); c.keepTrace = false;
    Answers a; ok(r.hw.amplifiers(a) && a.known && a.reads == 100 && a.id[3] == 0x76 && a.value[2][9] == 0x4a, "amplifiers: %s", t30audiohw::name(r.hw.fault()));
    Run f; ok(r.hw.frontEnd(f), "front end: %s %u", t30audiohw::name(r.hw.fault()), f.rate); ok(f.rate >= 47999 && f.rate <= 48001 && f.first >= 0 && f.early >= 60 && f.early <= 72 && f.irqMask == 0x7f, "front end: rate %u first %d early %d", f.rate, f.first, f.early);
    Run k; ok(r.hw.codec(k, 2) && k.rounds == 2 && !r.hw.isGood(4), "codec, 2 rounds are not enough to go on"); ok(r.hw.codec(k) && k.rounds == 20 && r.hw.isGood(4), "codec: %s (%#x)", t30audiohw::name(r.hw.fault()), r.hw.faultAt());
    for (unsigned amp = 0; amp < 4; amp++) { Run s; ok(r.hw.silent(amp, s), "silent %u: %s (%#x)", amp, t30audiohw::name(r.hw.fault()), r.hw.faultAt()); ok(c.heard.empty(), "5a was not silent"); }
    for (unsigned amp = 0; amp < 4; amp++) for (uint8_t step = 0; step < 10; step++) for (Side side : { Side::Left, Side::Right }) {
      const int32_t peak[10] = { 327, 327, 327, 327, 327, 327, 654, 1308, 2616, 3276 }; const uint32_t gain[10] = { 0xa00, 0x1400, 0x2800, 0x5000, 0xa000, 0xf74f, 0xf74f, 0xf74f, 0xf74f, 0xf74f };
      c.sampleLimit = peak[step]; c.gainLimit = gain[step]; c.heard.clear(); Run t;
      ok(r.hw.tone(amp, side, step, t) && !t.late, "tone %u step %u: %s (%#x)", amp, step, t30audiohw::name(r.hw.fault()), r.hw.faultAt()); ok(c.afeWord(0x10c) == gain[step] << 16, "step %u: gain", step);
      tones(c, side, peak[step], "tone");
    }
    c.sampleLimit = 327; c.gainLimit = 0xa00; ok(r.hw.nextStep(0, Side::Left) == 9 && r.hw.nextStep(3, Side::Right) == 9 && r.hw.mayPlay() && c.allOff() && c.codecFinalOff() && !r.hw.cuts(), "the end: all off");
    if (fill) ok(c.word(0x10005450) == ((0xffffffff & ~0xffff0u) | 0x11110) && c.word(0x10005400) == 0xff11ffff, "pins");
  }
  // other defaults than expected: the Music table as it is
  Rig r; r.chip.defaultsDiffer = true; r.hw.good = 2; Answers a; ok(r.hw.amplifiers(a) && !a.known, "other defaults"); r.hw.good = 0x1e; bool seen = false;
  r.chip.askHost = true; r.host.at = [&](uint32_t) { if (r.chip.ampReg(0, 1)) seen = seen || (r.chip.ampReg(0, 6) == row(7).value && r.chip.ampReg(0, 8) == row(9).value); }; Run s; ok(r.hw.silent(0, s) && seen, "other defaults: Music unchanged");
  Rig q; q.ready(4); seen = false; q.chip.askHost = true; q.host.at = [&](uint32_t) { if (q.chip.ampReg(0, 1)) seen = seen || (q.chip.ampReg(0, 6) == 4 && q.chip.ampReg(0, 8) == 0); }; ok(q.hw.silent(0, s) && seen, "known chip: its limits at their lowest");
  // step 21 on a chip like the tablet's: 06 takes 04 to 0f only. One whose 06 takes nothing: every 5 fails, with all registers noted, also after a 21
  { Rig p; p.chip.limiterStuck = true; p.ready(4); Limiters l; Run x;
    for (int i = 0; i < 2; i++) { ok(!p.hw.silent(0, x) && p.hw.fault() == Fault::AmpReadback && p.hw.faultAt() == 0x607 && p.hw.lastDump().count == 0x0b + 0x22 && p.hw.lastDump().value[6] == 7 && p.chip.allOff(), "a limiter that does not move: %s (%#x), %u", t30audiohw::name(p.hw.fault()), p.hw.faultAt(), p.hw.lastDump().count);
      p.ready(4); const uint32_t before = p.hw.good; ok(p.hw.limiters(l) && l.slow[0][0] == 7 && l.slow[3][15] == 7 && l.fast[2][0] == 0 && l.fast[2][7] == 7 && p.chip.allOff() && p.hw.good == before, "step 21, stuck: %s (%#x)", t30audiohw::name(p.hw.fault()), p.hw.faultAt()); }
    Rig g; g.ready(4); ok(g.hw.limiters(l) && l.slow[1][0] == 7 && l.slow[1][3] == 7 && l.slow[1][4] == 4 && l.slow[1][15] == 15 && g.chip.ampReg(0, 6) == 4 && g.chip.ampReg(0, 8) == 0 && g.hw.silent(0, x), "step 21, as measured");
    Rig n; ok(!n.hw.limiters(l) && n.hw.fault() == Fault::Order, "step 21 before 2"); }
  // the pin step
  Rig w; w.ready(1); uint8_t id[4]; ok(w.hw.amplifiersWithPin(id) && id[2] == 0x76 && !w.hw.isGood(2) && !(w.chip.word(0x10005110) >> 17 & 1), "ids with GPIO 49 high");
}

static void order()
{
  group = "ORDER";
  Rig r; Run x; Answers a; uint8_t id[4]; r.chip.keepTrace = true; r.host.context = "commands in the wrong order";
  ok(!r.hw.amplifiers(a) && !r.hw.amplifiersWithPin(id) && !r.hw.frontEnd(x) && !r.hw.codec(x) && !r.hw.silent(0, x) && !r.hw.tone(0, Side::Left, 0, x) && r.hw.fault() == Fault::Order, "a stage without the one before it");
  bool touched = false; for (auto &e : r.chip.trace) touched = touched || (e.what != kNote); ok(!touched, "a refused command touched something");
  r.ready(4); ok(!r.hw.tone(0, Side::Left, 0, x), "tone before 5a"); r.hw.silentGood = 2; ok(!r.hw.tone(0, Side::Left, 0, x), "tone after 5a of another amplifier");
  ok(!r.hw.tone(1, Side::Left, 1, x) && r.hw.fault() == Fault::Order, "step 1 before step 0"); ok(r.hw.tone(1, Side::Left, 0, x) && r.hw.nextStep(1, Side::Left) == 1 && r.hw.nextStep(1, Side::Right) == 0 && r.hw.nextStep(0, Side::Left) == 0, "step 0"); ok(!r.hw.tone(1, Side::Right, 1, x) && r.hw.fault() == Fault::Order, "step 1 on the right after step 0 on the left"); ok(!r.hw.tone(1, Side::Left, 2, x), "step 2 after step 0");
  ok(!r.hw.tone(1, Side::Left, 10, x) && !r.hw.tone(1, Side::Left, 255, x) && !r.hw.tone(4, Side::Left, 0, x) && !r.hw.silent(4, x) && !r.hw.silent(~0u, x) && !r.hw.codec(x, 0) && !r.hw.codec(x, 21) && !r.hw.frontEnd(x, false, 0) && !r.hw.frontEnd(x, false, 60001), "numbers out of range");
  ok(r.chip.allOff(), "all off");
  r.hw.good = 0x1e; r.chip.trouble = kPmicDeadFrom; r.chip.troubleAt = 1; ok(!r.hw.codec(x, 1), "dead PMIC"); r.chip.heal(); ok(r.hw.off() && !r.hw.silent(1, x) && r.hw.fault() == Fault::Order, "after a bad stage 4 no stage 5");
  // two calls at a time
  Rig b; b.hw.busy = true; const uint32_t before = b.chip.accesses; Look l; ok(!b.hw.off() && !b.hw.look(l) && !b.hw.frontEnd(x) && b.hw.refusedCalls() == 3 && b.chip.accesses == before, "a second call at a time");
  // stop() before a command
  Rig s; s.ready(5); s.hw.stop(); ok(!s.hw.tone(0, Side::Left, 0, x) && s.hw.fault() == Fault::Stopped && s.hw.off(), "stopped"); s.hw.stop(false); ok(s.hw.tone(0, Side::Left, 0, x), "and on again");
}

static void restart()
{
  group = "RESTART";
  for (uint32_t fill : { 0u, ~0u }) {
    Rig r(fill); r.chip.leaveAmpsOn(); r.chip.keepTrace = true; r.host.context = "off() as the first command, amplifiers left on"; ok(r.hw.off() && !r.chip.anyAmpOn(), "amplifiers off after a restart");
    // the codec left on as well (the power chip keeps its values). off() must take the amplifiers first, then find the codec
    Rig q(fill); for (auto [a, v] : { std::pair<uint16_t, uint16_t>{ 0x2408, 0x3aff }, { 0x2422, 1 }, { 0x228a, 1 }, { 0x2240, 0 }, { 0x7ac, 0x2000 }, { 0x248c, 0x068d } }) q.chip.setPmic(a, v);
    q.chip.leaveAmpsOn(); q.chip.keepTrace = true; q.host.context = "off() as the first command, everything left on"; ok(q.hw.off() && q.chip.allOff() && q.chip.codecFinalOff(), "codec off after a restart");
    uint32_t most = 0x1f; for (auto &e : q.chip.trace) if (e.what == kPmicUpdate && e.address == 0x248c) most = std::min(most, e.value & 0x1f); ok(most == 0x0d, "gain down from the present index, not from the top: %#x", most);
    // a command as the first thing does the same
    Rig c(fill); c.chip.setPmic(0x2408, 0x3aff); c.chip.setPmic(0x228a, 1); c.chip.leaveAmpsOn(); c.ready(1); Answers a; c.host.context = "stage 2 with the codec left on"; ok(c.hw.amplifiers(a) && c.chip.allOff(), "stage 2 with the codec left on");
    // wrong id: nothing is written to that chip
    Rig w(fill); w.chip.trouble = kWrongId; w.chip.troubleAt = 1; w.chip.troubleAmp = 1; w.chip.leaveAmpsOn(); ok(!w.hw.off() && w.hw.fault() == Fault::AmpId && !w.chip.ampReg(0, 1) && !w.chip.ampReg(2, 1) && !w.chip.ampReg(3, 1), "the other three go off");
  }
}

static const Trouble kEverywhere[] = { kWriteLost, kPmicReadFails, kPmicUpdateFails, kPmicFailsButLands, kPmicDoesNotStick, kPmicDeadFrom, kI2cFails, kI2cFailsButLands, kI2cDeadFrom, kOneAmpDeadFrom, kPositionStopsFrom, kPowerLostFrom, kSettingsLostFrom, kTooHotFrom };
static void sweep()
{
  group = "SWEEP"; std::atomic<uint32_t> runs{0}, bad{0};
  for (int ci = 0; ci < kCommandCount; ci++) for (uint32_t fill : { 0u, ~0u }) {
    const Command &c = kCommands[ci]; const uint32_t n = length(c, fill), kinds = sizeof(kEverywhere) / sizeof(*kEverywhere); const std::vector<uint64_t> live = liveAfter(c, fill);
    sideBySide(n / stride * kinds, [&](uint32_t k) {
      const Trouble t = kEverywhere[k % kinds]; const uint32_t at = k / kinds * stride + 1; if (fill && t != kPmicFailsButLands && t != kPmicDeadFrom && t != kI2cDeadFrom && at % 3) return;      // the second fill: every third place is enough
      auto r = std::make_unique<Rig>(fill); r->ready(c.needs); r->chip.trouble = t; r->chip.troubleAt = at; r->chip.troubleAmp = c.needs == 4 ? 2 : 1; r->chip.keepTrace = true;
      const std::string what = text("%s, %s, access %u of %u, fill %#x", c.name, kTroubleName[t], at, n, fill); r->host.context = what;
      // the one lost write that nothing on the chip shows: "take the new clock over" (it clears itself)
      if (t == kWriteLost) { bool blind = false; Rig p(fill); p.ready(c.needs); p.chip.askHost = true; p.host.provoked = true; p.chip.keepTrace = true; p.host.at = [&](uint32_t a) { if (a > at) throw Abandon{}; }; try { c.run(p.hw); } catch (Abandon &) {} if (!p.chip.trace.empty()) for (auto &e : p.chip.trace) blind = e.what == kWrite && e.address == 0x10000008; if (blind) return; }
      const bool result = c.run(r->hw); runs++; if (!result) bad++;
      afterwards(*r, c, result, what, k % 7 == 0, at < live.size() ? live[at] : 0);
    });
  }
  printf("  %u runs with one fault, %u of them ended the command\n", runs.load(), bad.load());
}

// What the reviewers found, each as they showed it (work/audio/build/review.txt)
static void found()
{
  group = "FOUND"; Run x;
  // the ladder: ten clean steps on the left say nothing about the right
  { Rig r; r.ready(5); r.host.context = "left 0..9, then right"; const int32_t peak[10] = { 327, 327, 327, 327, 327, 327, 654, 1308, 2616, 3276 };
    r.chip.gainLimit = 0xf74f; for (uint8_t s = 0; s < 10; s++) { r.chip.sampleLimit = peak[s]; ok(r.hw.tone(0, Side::Left, s, x), "left %u", s); }
    r.chip.gainLimit = 0xa00; r.chip.sampleLimit = 327; for (uint8_t s = 9; s > 0; s--) ok(!r.hw.tone(0, Side::Right, s, x) && r.hw.fault() == Fault::Order, "right %u after nothing but left", s);
    ok(r.hw.tone(0, Side::Right, 0, x), "right 0"); r.chip.gainLimit = 0x1400; ok(!r.hw.tone(0, Side::Right, 2, x) && r.hw.tone(0, Side::Right, 1, x), "right 2, right 1"); }
  // one lost write to the AFE's gate; then a panic, or the timer's look, at every access of the next command
  uint32_t gate = 0; { Rig r; r.ready(5); r.chip.keepTrace = true; r.chip.askHost = true; r.host.at = [&](uint32_t n) { if (!gate && !r.chip.trace.empty() && r.chip.trace.back().what == kWrite && r.chip.trace.back().address == 0x11210000) gate = n - 1; }; kCommands[1].run(r.hw); }
  if (ok(gate, "where the gate is written")) { uint32_t places = 0; for (uint32_t at = 1; at < 260; at++) for (int kind = 0; kind < 2; kind++) {
      Rig r; r.ready(5); r.chip.trouble = kWriteLost; r.chip.troubleAt = gate; r.host.context = text("the gate's write is lost, %s at access %u of the next command", kind ? "position()" : "lastCut()", at); ok(!kCommands[1].run(r.hw) && r.hw.fault() == Fault::AfeReadback && !r.hw.powered(), "a lost gate write: %s", t30audiohw::name(r.hw.fault()));
      const uint32_t from = r.chip.accesses; r.chip.askHost = true; r.host.at = [&](uint32_t n) { if (n != from + at) return; r.chip.askHost = false; places++; uint32_t f; if (kind) r.hw.position(f); else { r.chip.panicking(); r.hw.lastCut(); throw Abandon{}; } }; try { kCommands[1].run(r.hw); } catch (Abandon &) {} }
    ok(places > 400, "%u places", places); }
  // the gate falls shut again after it was open: nothing but its own word is touched, now and by the next command
  { Rig r; r.ready(5); ok(kCommands[1].run(r.hw), "front end"); r.chip.trouble = kAfeGateStuck; r.host.context = "the gate stays shut at a later start"; r.chip.write(0x11210000, r.chip.afeWord(0)); ok(!kCommands[1].run(r.hw) && !r.hw.powered() && !kCommands[5].run(r.hw), "a gate that shut again"); r.chip.heal(); ok(r.hw.off() && kCommands[1].run(r.hw), "and opens again"); }
  // position(): only while DL1 runs
  { Rig r; r.ready(5); uint32_t f; ok(!r.hw.position(f), "before the first start"); ok(kCommands[1].run(r.hw) && r.hw.powered() && !r.hw.position(f), "after a stop"); r.hw.dl1On = true; r.chip.trouble = kPowerLostFrom; r.chip.troubleAt = 1; r.hw.first = Fault::None; ok(!r.hw.position(f) && r.hw.fault() == Fault::None, "the domain is gone: no value, and no word"); }
  // an amplifier that is stuck on (dead i2c); i2c comes back; the next command is refused, for its order or because stop() is still set
  for (int kind = 0; kind < 3; kind++) { Rig r; r.ready(5); r.chip.askHost = true; r.host.context = "an amplifier stuck on, then a command that is refused"; r.host.at = [&](uint32_t n) { if (r.chip.anyAmpOn() && r.chip.trouble == kNothing) { r.chip.trouble = kI2cDeadFrom; r.chip.troubleAt = n; } }; ok(!r.hw.tone(0, Side::Left, 0, x) && r.chip.anyAmpOn(), "stuck on");
    r.host.at = nullptr; r.chip.heal(); if (kind == 0) r.hw.good &= ~2u; if (kind == 1) r.hw.stop(); if (kind == 2) r.hw.ring = 0; ok(!r.hw.silent(0, x) && r.hw.fault() == (kind == 0 ? Fault::Order : kind == 1 ? Fault::Stopped : Fault::Ring), "refused %d: %s", kind, t30audiohw::name(r.hw.fault())); ok(!r.chip.anyAmpOn() && r.hw.quiet(), "refused %d, and the amplifier stays on", kind); }
  // a panic with an amplifier on after the domain was lost
  { Rig r; r.ready(5); r.chip.askHost = true; bool done = false; r.host.at = [&](uint32_t) { if (done || !r.chip.anyAmpOn()) return; done = true; r.chip.askHost = false; ok(pinHigh(r.chip), "the pin is up"); r.chip.panicking(); r.hw.power = false; r.hw.lastCut(); throw Abandon{}; }; try { r.hw.tone(0, Side::Left, 0, x); } catch (Abandon &) {} ok(done && !pinHigh(r.chip), "a panic without the domain leaves GPIO 49 high"); }
  // the pin goes low in off() although this start never raised it (a restart may have left it high)
  { Rig r; r.chip.setWord(0x10005110, 1u << 17); ok(r.hw.off() && !pinHigh(r.chip), "off() after a restart leaves GPIO 49 high"); }
}

// Stage 7: what T30Audio.cpp uses for macOS's sound. The sweep with faults is in t30audio-whole.cpp
static void playing()
{
  group = "PLAYING"; Run x; const auto heard = [](Rig &r) { for (auto &n : r.hw.next) n[0] = t30audiohw::kPlayStep + 1; };
  { Rig r; r.ready(5); ok(!r.hw.playStart(x) && r.hw.fault() == Fault::Order && r.chip.allOff(), "without a clean tone of every amplifier"); heard(r); r.hw.next[2][0] = t30audiohw::kPlayStep; ok(!r.hw.mayPlay() && !r.hw.playStart(x), "one of them not loud enough yet"); r.hw.next[2][1] = t30audiohw::kPlayStep + 1; ok(r.hw.mayPlay(), "either side will do"); r.hw.good &= ~8u; ok(!r.hw.playStart(x), "a stage is missing"); }
  { Rig r; r.ready(5); heard(r); r.chip.gainLimit = 0xf74f; r.chip.untimed = true; r.host.context = "playing"; uint32_t f; ok(!r.hw.playLoud() && r.chip.allOff(), "loud before the start"); ok(r.hw.playStart(x) && r.chip.dl1Runs() && !r.chip.anyAmpOn() && !r.chip.codecOn() && r.hw.position(f), "start: %s", t30audiohw::name(r.hw.fault()));
    ok(r.hw.playLoud() && r.chip.ampReg(0, 1) == 7 && r.chip.ampReg(1, 1) == 7 && r.chip.ampReg(2, 1) == 7 && r.chip.ampReg(3, 1) == 7 && r.chip.codecSounds() && r.chip.afeWord(0x10c) == 0xf74f0000 && (r.chip.at(0x248c) & 0x1f) == 0x12, "loud: %s (%#x)", t30audiohw::name(r.hw.fault()), r.hw.faultAt());
    r.chip.skip(10000000); r.hw.watch(); ok(r.chip.anyAmpOn() && r.hw.playWell(x), "no time limit of a test"); r.chip.trouble = kTooHotFrom; r.chip.troubleAt = 1; ok(!r.hw.playWell(x) && r.hw.fault() == Fault::AmpState, "too hot is seen"); r.chip.heal(); r.hw.ampsNow(); ok(!r.chip.anyAmpOn() && !pinHigh(r.chip), "ampsNow()"); ok(r.hw.off() && r.chip.allOff(), "off"); ok(r.hw.playStart(x) && r.hw.playLoud() && r.hw.off(), "again"); }
  // stop() while they come up: no amplifier goes on any more, not even one whose row is already on its way to the bus
  { Rig r; r.ready(5); heard(r); r.chip.gainLimit = 0xf74f; r.chip.untimed = true; ok(r.hw.playStart(x), "start"); r.hw.buses(); r.hw.stop(); ok(!r.hw.setAmp(0, 0x67, 3) && r.hw.setAmp(0, 1, 0), "after stop() only off passes"); ok(!r.hw.playLoud() && r.hw.fault() == Fault::Stopped && r.chip.allOff(), "loud after stop()"); }
}

static void limitsInTime()      // waits that never end, things that are wrong from the start
{
  group = "NEVER"; Run x;
  struct { Trouble t; int command; Fault want; } list[] = { { kStatusNever, 1, Fault::Domain }, { kStatus2Never, 1, Fault::Domain }, { kSramStuck, 1, Fault::Domain }, { kProtectStuck, 1, Fault::Domain }, { kGateStuck, 1, Fault::Clock }, { kMuxStuck, 1, Fault::Clock }, { kAfeNeverStops, 1, Fault::AfeStuck },
    { kDl1NeverStops, 1, Fault::AfeStuck }, { kAfeNeverStops, 5, Fault::AfeStuck }, { kDl1NeverStops, 5, Fault::AfeStuck }, { kI2cGateShut, 0, Fault::I2cClock }, { kI2cGateShut, 5, Fault::I2cClock }, { kI2cNoSetUp, 0, Fault::I2cSetUp }, { kWrongId, 0, Fault::AmpId }, { kWrongId, 5, Fault::AmpId }, { kWrongRate, 1, Fault::Rate },
    { kPositionStopsFrom, 1, Fault::Position }, { kPositionStopsFrom, 5, Fault::Position }, { kPmicDeadFrom, 3, Fault::Pmic }, { kI2cDeadFrom, 0, Fault::AmpSilent }, { kAfeGateStuck, 1, Fault::AfeReadback }, { kAfeGateStuck, 5, Fault::AfeReadback } };
  for (auto &l : list) for (uint32_t fill : { 0u, ~0u }) {
    const Command &c = kCommands[l.command]; Rig r(fill); r.ready(c.needs); r.chip.trouble = l.t; r.chip.troubleAt = 1; r.chip.keepTrace = true; r.host.context = text("%s, %s", c.name, kTroubleName[l.t]); const uint64_t from = r.chip.ns;
    const bool result = c.run(r.hw); ok(!result && r.hw.fault() == l.want, "%s: %s (%#x)", r.host.context.c_str(), t30audiohw::name(r.hw.fault()), r.hw.faultAt()); ok(r.chip.ns - from < 20000000000ull, "%s: took %llu ms", r.host.context.c_str(), (r.chip.ns - from) / 1000000);
    if (l.t == kStatusNever || l.t == kGateStuck || l.t == kMuxStuck || l.t == kSramStuck || l.t == kAfeGateStuck) ok(!r.hw.powered(), "%s: still counts as powered", r.host.context.c_str());
    if (l.t != kDl1NeverStops) { const std::string was = r.host.context; r.host.context += ", and the command a second time"; r.ready(c.needs); ok(!c.run(r.hw), "%s: good", r.host.context.c_str()); r.host.context = was; }      // sent again while the fault is still there
    afterwards(r, c, result, r.host.context, true);
  }
  Rig p; p.ready(4); p.chip.setWord(0x10005360, 0x10); ok(!p.hw.silent(0, x) && p.hw.fault() == Fault::Pins && p.chip.allOff(), "GPIO 49 in another mode"); Rig d; d.ready(4); d.chip.setWord(0x10005010, 0); ok(!d.hw.silent(0, x) && d.hw.fault() == Fault::Pins, "GPIO 49 an input");
  Rig v; v.chip.setPmic(0x1ac4, 0); Look l; ok(!v.hw.look(l) && v.hw.fault() == Fault::Supply && !v.hw.isGood(1), "vaud28 off");
  // a tired machine: each sleep of 5 ms takes 35. Sound with holes, but never a sample twice and never more than 20 ms in the ring
  Rig s; s.ready(5); s.chip.slowTicks = 30000; s.hw.tone(0, Side::Left, 0, x); ok(x.late > 5 && s.chip.allOff(), "late feeding: %u holes", x.late); int32_t most = 0; for (uint32_t w : s.chip.heard) most = std::max(most, std::abs(int(int16_t(w)))); ok(most <= 327 && s.chip.heard.size() < 48000 * 3, "late feeding: peak %d", most);
}

// Another thread at every access: the watch thread after its time is over, stop(), the panic hook
static void others()
{
  group = "OTHERS"; std::atomic<uint32_t> acted{0}, runs{0};
  for (int ci = 0; ci < kCommandCount; ci++) {
    const Command &c = kCommands[ci]; const uint32_t n = length(c, 0);
    sideBySide(n / stride * 4, [&](uint32_t k) {
      const uint32_t at = k / 4 * stride + 1, kind = k % 4; static const char *const kinds[] = { "watch", "stop", "panic", "position" };
      auto r = std::make_unique<Rig>(); r->ready(c.needs); Chip &chip = r->chip; Hw &hw = r->hw; chip.askHost = true; chip.keepTrace = true; bool cut = false, live = false;
      const std::string what = text("%s, %s at access %u of %u", c.name, kinds[kind], at, n); r->host.context = what; runs++;
      r->host.at = [&](uint32_t a) {
        if (a < at || live) return;
        live = true;
        if (kind == 0) { if (!hw.armedAt) return; chip.skip(3000100 - (chip.ns / 1000 - hw.armedAt)); chip.askHost = false; hw.watch(); cut = true; acted++; ok(!chip.anyAmpOn() && !pinHigh(chip), "%s: the watch thread left an amplifier on, or GPIO 49 high", what.c_str()); chip.mustStayOff = true; }
        else if (kind == 1) hw.stop();
        else if (kind == 3) { live = false; uint32_t f = 0; const Fault was = hw.first; chip.askHost = false; hw.position(f); chip.askHost = true; ok(hw.first == was && f < 49152, "%s: position() speaks of a fault", what.c_str()); }      // the timer: at every access from here on
        else { chip.panicking(); chip.askHost = false; const bool ran = chip.dl1Runs(), power = hw.powered() && hw.afeDirty; hw.lastCut(); if (power) ok(!chip.dl1Runs() && chip.afeWord(0x10c) == 0 && !(chip.word(0x10005110) >> 17 & 1), "%s: DL1 %d, gain %#x", what.c_str(), chip.dl1Runs(), chip.afeWord(0x10c)); else ok(!ran, "%s: DL1 ran without the flag", what.c_str()); ok(!pinHigh(chip), "%s: GPIO 49 stays high in a panic", what.c_str()); throw Abandon{}; }
      };
      bool result = false; try { result = c.run(hw); } catch (Abandon &) { return; }
      if (cut) ok(!result && hw.cuts() == 1, "%s: the command went on: %d", what.c_str(), result);
      if (kind == 3) ok(result, "%s: position() disturbs the command: %s", what.c_str(), t30audiohw::name(hw.fault()));
      if (kind == 1 && live && at + 400 < n && c.needs != 1) ok(!result, "%s: went on after stop()", what.c_str());
      afterwards(*r, c, result, what, k % 7 == 0);
    });
  }
  ok(acted > 300 / stride, "the watch thread had something to do only %u times", acted.load());
  // before its time it does nothing
  Rig r; r.ready(5); r.chip.askHost = true; r.host.at = [&](uint32_t) { r.chip.askHost = false; r.hw.watch(); r.chip.askHost = true; }; Run x; ok(r.hw.tone(0, Side::Left, 0, x) && !r.hw.cuts(), "the watch thread acts too early"); const uint32_t reads = r.chip.accesses; r.chip.skip(10000000); r.hw.watch(); ok(r.chip.accesses == reads, "the watch thread touches something while nothing runs");
  printf("  %u runs with a second thread, the watch thread switched off in %u\n", runs.load(), acted.load());
}

static void limits()
{
  group = "LIMITS";
  Rig r; Chip &c = r.chip; Hw &hw = r.hw; r.host.context = "the guards, called directly"; c.sampleLimit = 3276; c.gainLimit = 0xffff;
  for (int32_t l : { 0, 1, -1, 326, 3275, 3276, 3277, -3277, 32767, -32768, 1 << 20, -(1 << 20) }) for (int32_t peak : { 327, 3276, 3277, 32767, 1 << 30 }) { hw.put(5, l, -l, peak); hw.put(5, -l, l, peak); checks++; }
  c.sampleLimit = 327; hw.put(6, 30000, -30000, 327); hw.put(5, 0, 0, 327); hw.put(6, 0, 0, 327); ok(c.soundInRing() == 0, "zeros");
  // amplifiers: every register with every value. Allowed is only the table, its two quieter values, off and reset
  uint32_t may = 0; for (unsigned a = 0; a < 256; a++) for (unsigned v = 0; v < 256; v++) may += Hw::ampMay(uint8_t(a), uint8_t(v)); ok(may == 33 + 4 + 14 + 6 && !Hw::ampMay(6, 0x10) && !Hw::ampMay(8, 8), "amplifier writes that may pass: %u", may); ok(!Hw::ampMay(8, 9), "limiter off");
  hw.busesUp = true; c.i2cSetUp(1); c.i2cSetUp(6); ok(!hw.setAmp(0, 1, 0) && !hw.setAmp(4, 1, 0), "a write before the id"); 
  // codec gain
  c.keepTrace = true; c.trace.clear(); hw.fail(Fault::Order, 0);      // so that no line of the log comes in between
  for (unsigned i = 0; i < 32; i++) for (unsigned k = 0; k < 32; k++) { const bool in = i >= 0xa && i <= 0x12 && k >= 0xa && k <= 0x12; const size_t was = c.trace.size(); const bool did = hw.rowNow({ 0x248c, 0x0f9f, uint16_t(k << 7 | i), 0 }); ok(did == in && (in || c.trace.size() == was), "gain index %u %u", i, k); }
  // and no way past Android's level through the ramp
  { Rig g; g.host.context = "codecUp(0)"; Run x; g.ready(4); ok(g.hw.powerUp() && g.hw.frontEndUp(true, 0xa00, x) && g.hw.findCodec(), "start"); g.hw.mayBeOn = 0; g.chip.keepTrace = true; ok(g.hw.codecUp(0), "codecUp(0)"); uint32_t least = 99; for (auto &e : g.chip.trace) if (e.what == kPmicUpdate && e.address == 0x248c) least = std::min(least, e.value & 0x1f); ok(least == 0xa, "the ramp ends at %#x", least); ok(g.hw.off() && g.chip.allOff(), "off");
    g.chip.gainLimit = 0xf74f; ok(g.hw.frontEndUp(true, 0xffff, x) && g.chip.afeWord(0x10c) == 0xf74f0000, "AFE gain is limited"); ok(g.hw.off(), "off"); }
  // rings
  Host h; for (uint64_t bad : { 0ull, 0x1000ull, 0x90000800ull, 0x7cfe0000ull, 0x7d4ff000ull, 0xbefff000ull, 0xbf5ff000ull, 0xc3fff000ull, 0xcdfff000ull, 0x3fffe0000ull, 0x400000000ull, ~0ull & ~0xfffull }) { Chip k(h, 0, bad); Hw x(k); ok(!x.setRing(bad), "ring at %#llx accepted", bad); }
  { Chip k(h, 0, kRingLow); Hw x(k); x.good = 0xe; Run q; ok(!x.frontEnd(q) && x.fault() == Fault::Ring, "without a ring"); ok(x.setRing(0x3fffd0000) && !x.setRing(kRingLow), "the last place, and only once"); }
  // the AFE without power: refused, also in panic
  Rig n; uint32_t v; n.chip.keepTrace = true; ok(!n.hw.afe(0, v) && !n.hw.setAfe(0x10c, 0) && !n.hw.position(v), "AFE without power"); n.hw.lastCut(); ok(n.chip.trace.empty(), "lastCut() without power touches something");
  n.hw.power = true; ok(!n.hw.afe(0, v) && !n.hw.powered() && n.hw.fault() == Fault::PowerLost, "flag set but the domain is off"); n.hw.power = true; n.hw.lastCut(); bool wrote = false; for (auto &e : n.chip.trace) wrote = wrote || e.what == kWrite; ok(!wrote, "panic writes into a dead domain");
}

// Each forbidden thing, done to the model on purpose
static void model()
{
  group = "MODEL"; uint32_t n = 0;
  auto up = [](Rig &r, bool codec, bool amp) { Run x; r.ready(5); r.hw.lowPower = false; r.hw.buses(); r.hw.ampsOff(); r.hw.findCodec(); if (!r.hw.powerUp() || !r.hw.codecPins() || !r.hw.frontEndUp(true, 0xa00, x) || (codec && !r.hw.codecUp(0x12)) || (amp && !r.hw.ampsUp(1))) { printf("start failed\n"); _Exit(1); } };
  auto must = [&](const char *part, int state, std::function<void(Rig &)> f) {      // state: 0 fresh, 1 AFE runs, 2 codec, 3 amplifier 0
    auto r = std::make_unique<Rig>(); r->host.context = part; if (state) up(*r, state > 1, state > 2); r->host.provoked = true; n++;
    try { f(*r); ok(false, "not noticed: %s", part); } catch (Forbidden &x) { ok(strstr(x.what, part), "'%s' was noticed as '%s'", part, x.what); }
  };
  auto one = [](Chip &c, unsigned bus, uint8_t a, uint8_t r, uint8_t v) { const uint8_t b[2] = { r, v }; c.i2cLock(); c.i2c(bus, a, b, 2, nullptr, 0); c.i2cUnlock(); };
  auto id = [](Chip &c, unsigned bus, uint8_t a) { uint8_t r = 0, v; c.i2cLock(); c.i2c(bus, a, &r, 1, &v, 1); c.i2cUnlock(); };
  must("AFE ACCESS WITHOUT POWER", 0, [](Rig &r) { r.chip.read(0x11210000); }); must("AFE ACCESS WITHOUT POWER", 0, [](Rig &r) { r.chip.write(0x1121010c, 0); });
  must("without a line in the log", 0, [](Rig &r) { Chip &c = r.chip; c.write(0x10000098, 0x83); c.write(0x10000008, 2); c.write(0x10000088, 0x83000000); c.write(0x10000008, 1); for (uint32_t v : { 0x1116u, 0x111eu }) c.write(0x10006358, v); c.delay(100); c.write(0x10006358, 0x110e); c.write(0x10006358, 0x110c); c.write(0x10006358, 0x110d); c.write(0x100010a8, 0x10); c.write(0x1000108c, 0x02000000); c.write(0x10006358, 0x100d); c.delay(100); c.write(0x10001718, 0x10); c.read(0x11210000); });
  must("own clock gate shut", 1, [](Rig &r) { r.chip.write(0x11210000 + 0x1b08, 0x10); r.chip.write(0x11210000, 4); r.chip.read(0x11210010); });
  must("PMIC address or bit", 0, [](Rig &r) { r.chip.pmicUpdate(0x1c58, 1, 1); }); must("PMIC address or bit", 0, [](Rig &r) { r.chip.pmicUpdate(0x7ac, 0xffff, 0x2000); }); must("PMIC address or bit", 0, [](Rig &r) { r.chip.pmicUpdate(0x7ac, 0x2001, 0); }); must("PMIC read outside", 0, [](Rig &r) { r.chip.pmicRead(0xd08); });
  must("PMIC value outside", 0, [](Rig &r) { r.chip.pmicUpdate(0x2422, 1, 3); }); must("own tone", 0, [](Rig &r) { r.chip.pmicUpdate(0x2290, 1, 1); }); must("codec gain index", 0, [](Rig &r) { r.chip.pmicUpdate(0x248c, 0xf9f, 0x489); }); must("codec gain index", 0, [](Rig &r) { r.chip.pmicUpdate(0x248c, 0xffff, 0); }); must("codec gain index", 0, [](Rig &r) { r.chip.pmicUpdate(0x248c, 0xf9f, 0x90a & ~0x1fu); });
  must("before its gain was set", 0, [](Rig &r) { r.chip.pmicUpdate(0x2408, 0xffff, 0x30c0); }); must("DAC on before the SoC", 0, [](Rig &r) { r.chip.pmicUpdate(0x2408, 0xf, 0xf); });
  must("i2c address", 0, [&](Rig &r) { r.chip.i2cSetUp(6); id(r.chip, 6, 0x11); }); must("i2c address", 0, [&](Rig &r) { r.chip.i2cSetUp(6); id(r.chip, 6, 0x6a); }); must("i2c controller", 0, [&](Rig &r) { r.chip.i2cSetUp(5); }); must("before the controller", 0, [&](Rig &r) { id(r.chip, 1, 0x58); }); must("without the lock", 0, [](Rig &r) { uint8_t a = 0, v; r.chip.i2cSetUp(1); r.chip.i2c(1, 0x58, &a, 1, &v, 1); });
  must("without its clock", 0, [&](Rig &r) { r.chip.setWord(0x11e02e00, 2); r.chip.i2cSetUp(1); }); must("before its id read 76", 0, [&](Rig &r) { r.chip.i2cSetUp(1); one(r.chip, 1, 0x58, 1, 0); });
  must("prepared before codec", 1, [&](Rig &r) { one(r.chip, 1, 0x58, row(0).reg, row(0).value); }); must("next row of the Music", 2, [&](Rig &r) { one(r.chip, 1, 0x58, row(31).reg, row(31).value); }); must("limiter off", 2, [&](Rig &r) { one(r.chip, 1, 0x58, 8, 9); }); must("next row of the Music", 2, [&](Rig &r) { one(r.chip, 1, 0x58, row(0).reg, row(0).value); one(r.chip, 1, 0x58, row(2).reg, row(2).value); }); must("only the soft reset", 0, [&](Rig &r) { r.chip.i2cSetUp(1); id(r.chip, 1, 0x58); one(r.chip, 1, 0x58, 0, 1); }); must("soft reset with the codec on", 2, [&](Rig &r) { one(r.chip, 1, 0x58, 0, 0xaa); });
  must("switched while an amplifier", 3, [](Rig &r) { r.chip.pmicUpdate(0x2408, 0xf00, 0); }); must("DL1 off", 3, [](Rig &r) { r.chip.write(0x11211b08, 0x10); }); must("DL1 off", 2, [](Rig &r) { r.chip.write(0x11211b08, 0x10); }); must("downlink off", 2, [](Rig &r) { r.chip.write(0x11210108, 0x83001802); }); must("longer than a test", 3, [](Rig &r) { r.chip.delay(4000000); });
  must("sample above", 0, [](Rig &r) { r.chip.ringWrite(0, 328); }); must("sample above", 0, [](Rig &r) { r.chip.sampleLimit = 32767; r.chip.ringWrite(0, uint32_t(uint16_t(-3277)) << 16); }); must("more than 20 ms", 0, [](Rig &r) { for (uint32_t i = 0; i < 961; i++) r.chip.ringWrite(i, 1); }); must("outside the ring", 0, [](Rig &r) { r.chip.ringWrite(49152, 0); });
  must("AFE gain above", 1, [](Rig &r) { r.chip.write(0x1121010c, 0xf7500000); }); must("addresses or format change", 1, [](Rig &r) { r.chip.write(0x11210054, 0x80000000); }); must("not in the study", 1, [](Rig &r) { r.chip.write(0x112101f0, 0x04a02a01); }); must("not in the study", 1, [](Rig &r) { r.chip.write(0x11210e40, 0x30); }); must("not in the study", 1, [](Rig &r) { r.chip.write(0x112103a0, 1); }); must("gate is shut while DL1", 1, [](Rig &r) { r.chip.write(0x11210000, r.chip.afeWord(0) | 4); }); must("AFE off while DL1", 1, [](Rig &r) { r.chip.write(0x11210010, 0); });
  must("domain is switched off", 1, [](Rig &r) { r.chip.write(0x10006358, 0x1112); }); must("status words", 0, [](Rig &r) { r.chip.write(0x10006358, 0x1116); r.chip.write(0x10006358, 0x1106); }); must("pins of others", 0, [](Rig &r) { r.chip.write(0x10005450, 0x11111); }); must("another pin than 49", 0, [](Rig &r) { r.chip.write(0x10005114, 1u << 18); }); must("not in the study", 0, [](Rig &r) { r.chip.write(0x10006304, 0); }); must("bits that are not ours", 0, [](Rig &r) { r.chip.write(0x100010a8, 0x12); });
  must("not the ring", 1, [](Rig &r) { r.chip.write(0x11211b08, 0x10); r.chip.write(0x11210054, 0xbf000000); r.chip.write(0x11211b04, 0x10); }); must("before our gain", 0, [](Rig &r) { r.hw.powerUp(); r.chip.write(0x11210108, 0x83001802); r.chip.write(0x11210108, 0x83001803); });
  printf("  %u forbidden things done on purpose\n", n);
}

static void dump(const std::vector<Event> &t, const std::string &path)
{
  FILE *f = fopen(path.c_str(), "w"); if (!f) { perror(path.c_str()); exit(2); }
  static const char *const what[] = { "read", "write", "pmicread", "pmic", "i2cread", "i2c", "wait", "note" };
  for (auto &e : t) fprintf(f, "%s\t%x\t%x\t%x\t%x\n", what[e.what], e.address, e.mask, e.value, e.old);
  fclose(f);
}
static void traces(const std::string &dir)
{
  group = "TRACE";
  for (uint32_t fill : { 0u, ~0u }) for (bool full : { true, false }) {      // full: all four amplifiers, gain up to -2 dB, the Music table as it is; else what the tests do
    Rig r(fill, kRingHigh); Chip &c = r.chip; Run x; r.host.context = "trace"; r.hw.buses(); r.hw.ampsOff(); r.hw.findCodec(); r.hw.lowPower = !full;
    const std::string base = dir + (full ? "/full" : "/test") + (fill ? "-ones" : "-zeros");
    auto part = [&](const char *name, bool worked) { if (!worked) { printf("%s did not work: %s\n", name, t30audiohw::name(r.hw.fault())); exit(2); } dump(c.trace, base + "-" + name + ".tsv"); c.trace.clear(); };
    c.keepTrace = true; part("power", r.hw.powerUp()); part("pins", r.hw.codecPins()); part("afe-on", r.hw.frontEndUp(true, 0xa00, x)); part("codec-on", r.hw.codecUp(full ? 0x0a : 0x12)); part("amps-on", r.hw.ampsUp(full ? 0xf : 1)); part("amps-off", r.hw.ampsOff()); part("codec-off", r.hw.codecDown()); part("afe-off", r.hw.frontEndDown());
  }
  { Rig r; r.ready(1); r.chip.keepTrace = true; Answers a; r.hw.amplifiers(a); dump(r.chip.trace, dir + "/stage2.tsv"); }
}

int main(int count, char **args)
{
  setvbuf(stdout, nullptr, _IOLBF, 0);
  if (count == 3 && !strcmp(args[1], "--trace")) { traces(args[2]); return 0; }
  if (count == 3 && !strcmp(args[1], "--stride")) stride = uint32_t(atoi(args[2]));      // sanitizers: only every n-th place
  if (!stride) return 2;
  for (auto g : { model, limits, good, order, restart, found, playing, limitsInTime, sweep, others }) { const uint32_t c = checks, f = failures; g(); printf("%-8s %u checks, %s\n", group, checks - c, failures == f ? "good" : "FAILED"); }
  printf("%u checks, %u failed\n", checks.load(), failures.load());
  return failures ? 1 : 0;
}
