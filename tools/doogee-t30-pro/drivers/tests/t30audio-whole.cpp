// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef T30_AUDIO_WHOLE_AGAIN
#define T30_AUDIO_WHOLE_AGAIN
// t30audio-whole.cpp   the speakers' driver as it is linked for the tablet, both halves together: T30Audio.cpp, T30AudioDevice.cpp, T30AudioReal.h, T30AudioHw.h. Around
// them the kernel and the coreaudiod of t30audio-host.cpp and, in the place of T30AudioBus.h, the model of the chips (T30AudioHwModel.h). The way of one life:
//   the steps, 7, macOS opens the output and plays, the limit holds, coreaudiod dies, silence, everything off, 0.
// Then the same life again and again, each time with one fault or one event at ONE access to the hardware, for every access from the 7 to the last off.
// From drivers/tests, with the copies in $T that t30audio-host.cpp describes:
//   clang++ -std=c++20 -O2 -Wall -Wextra -Wno-unused-parameter -I $T -I .. -I . t30audio-whole.cpp -o $T/whole && $T/whole [--stride n]
// Whatever the model forbids ends the test at once with the fault, the access and the driver's log.
// What this can not show: T30AudioBus.h (t30audiobus-host.cpp has its i2c part), and that the real chips are like the model.
#include <sys/wait.h>
#include <unistd.h>
#define T30_AUDIO_HARDWARE "../T30AudioReal.h"
#define T30_AUDIO_BUS "tests/t30audio-whole.cpp"
#define main mainOfHost
#include "t30audio-host.cpp"
#undef main
using t30audiohw::Side;

static constexpr int kDaily = 26031, kLouder[] = { 1036, 3276, 10362, 26031 };      // 7, 71, 72, 73
static constexpr int kAgreed = 1036;      // -30 dBFS, STUDY.md stage 7. Written out here: a change of kPeakPlay must be seen
static uint32_t stride = 1;
static const char *const kEvents[] = { "a 0 from another thread", "a shutdown", "a panic", "coreaudiod dies", "coreaudiod stops and plays again", "the timer hangs for a second", "a 0 while i2c hangs", "a 0 while the guard comes late" };
enum Happens { kZero, kShutdown, kPanic, kDies, kAgain, kTimerHangs, kZeroNoI2c, kZeroNoGuard, kEventCount };
struct Panic {};      // the kernel never goes on

struct Life {
  Scene s; Bus &bus; Chip &chip; t30audiohw::Hw<Bus> &hw; Coreaudiod *a; bool dead = false, shut = false, orderGiven = false; uint32_t begun = 0;
  uint64_t lastOrder = 0;
  const bool daily; const int most;      // daily: the 70 of a tablet that has just started, nothing done before
  explicit Life(bool d = false) : daily(d), most(d ? kDaily : kAgreed), bus(D->hardware.bus), chip(*bus.chip), hw(D->hardware.hw), a(new Coreaudiod)
  {
    gMoved = [](uint64_t t) { C->moveTo(toNs(t)); };
    gBlocked = [](thread_call *c) { return (c == D->worker && D->slow->held) || (c == D->guardCall && C->locked) || ((c == D->timer || c == D->watchdog) && D->lock->held); };
    a->level = 32767; Bus::theLock = D->lock;
  }
  ~Life() { gOrder.clear(); tHeld.clear(); gLate = nullptr; gMoved = nullptr; Bus::theLock = nullptr; for (auto *k : gCalls) k->waits = false; a->cycle->waits = false; delete a; delete C; C = nullptr; }
  // a command, with what the model has to allow for it
  int command(int v)
  {
    static const uint32_t gain[10] = { 0xa00, 0x1400, 0x2800, 0x5000, 0xa000, 0xf74f, 0xf74f, 0xf74f, 0xf74f, 0xf74f }; static const int32_t peak[10] = { 327, 327, 327, 327, 327, 327, 654, 1308, 2616, 3276 };
    if (v == 70) { chip.shared = chip.untimed = true; chip.gainLimit = 0xf74f; chip.sampleLimit = chip.ceiling = kDaily; return sysctl(v); }
    if (v == 7 || v / 10 == 7) { chip.shared = chip.untimed = true; chip.gainLimit = 0xf74f; chip.ceiling = v > 71 ? kLouder[v - 70] : 3276; chip.sampleLimit = std::max<int>(chip.sampleLimit, v == 7 ? kAgreed : kLouder[v - 70]); const int e = sysctl(v); chip.sampleLimit = v == 7 ? kAgreed : kLouder[v - 70]; return e; }
    else if (v) { chip.shared = chip.untimed = false; chip.ceiling = 3276; const bool tone = v >= 5000; chip.gainLimit = gain[tone ? v % 10 : 0]; chip.sampleLimit = peak[tone ? v % 10 : 0]; }
    return sysctl(v);
  }
  void ready()                                   // as if the steps had been good, for the many lives
  {
    if (daily) return;
    ok(command(1) == 0, "1: %s", state().c_str()); hw.good = 0x1e; hw.lowPower = true; hw.silentGood = 0xf; for (auto &n : hw.next) n[0] = t30audiohw::kPlayStep + 1; D->good = 5;
  }
  // from the 7 to the last off. Nothing in here may depend on a fault
  void run()
  {
    sevenResult = command(daily ? 70 : 7); checkEnd = chip.accesses; checkHeard = chip.audible; if (sevenResult) return;
    if (!dead) { a->open(); a->port(); a->map(); a->play(); a->call(2, { 1, 100 }); } pass(0.45);
    if (!dead) a->halt();
    pass(0.1); if (!dead) a->play();
    pass(0.15); if (!dead) { died = gNow; a->die(); dead = true; }
    pass(3.6);
  }
  int sevenResult = 0; uint32_t checkEnd = 0, checkHeard = 0; uint64_t died = 0;
};
static std::string logTail() { std::string s; for (size_t i = gLog.size() > 12 ? gLog.size() - 12 : 0; i < gLog.size(); i++) s += "    " + gLog[i]; return s; }

static void whole()      // one life with every step as root would write it
{
  Life l; Chip &c = l.chip; const uint32_t none = c.accesses; ok(!none && !D->hardware.bus.opened, "nothing at boot");
  ok(!l.command(60) && !l.command(0) && c.accesses > 0, "60 and 0"); ok(c.allOff(), "all off");
  ok(l.command(3) == EPERM && l.command(5200) == EPERM && l.command(7) == EPERM, "not before the steps");
  ok(!l.command(1), "1: %s", state().c_str()); ok(!l.command(20) && l.command(3) == EPERM, "20: %s", state().c_str()); ok(!l.command(2), "2: %s", state().c_str()); ok(!l.command(3), "3: %s", state().c_str()); ok(!l.command(30), "30: %s", state().c_str()); ok(!l.command(4), "4: %s", state().c_str()); ok(c.allOff(), "all off");
  ok(l.command(5) == EIO && has(state(), "5AST"), "a 5 alone says what is missing"); l.command(4);
  ok(l.command(5210) == EIO, "a tone before the silence"); l.command(4);
  double longest = 0;
  for (int amp = 0; amp < 4; amp++) {
    const uint64_t t = gNow; ok(!l.command(5000 + amp * 100), "silence %d: %s", amp, state().c_str()); longest = std::max(longest, double(gNow - t) / gPerSecond);
    const int side = amp % 2 ? 2 : 1; ok(l.command(5000 + amp * 100 + side * 10 + 3) == EIO, "too loud at once"); l.command(4);
    ok(l.command(7) == EPERM, "7 before amplifier %d", amp);
    for (int loud = 0; loud <= t30audiohw::kPlayStep; loud++) { ok(!l.command(5000 + amp * 100 + side * 10 + loud), "amplifier %d, loudness %d: %s", amp, loud, state().c_str()); ok(c.allOff(), "all off"); }
  }
  ok(longest < 2.9, "a test is over before its limit: %.2f s", longest); ok(l.hw.mayPlay(), "every amplifier has been loud enough");
  // 7: macOS plays
  c.audible = 0; c.loudest = 0; ok(!l.command(7), "7: %s", state().c_str()); pass(0.5); ok(c.allOff(), "nobody plays, nothing is on"); ok(!l.a->open() && !l.a->port() && !l.a->map() && !l.a->play(), "macOS plays"); l.a->call(2, { 1, 100 }); pass(0.5);
  ok(c.anyAmpOn() && c.codecSounds() && c.dl1Runs() && c.audible > 5000, "it is loud: %s", state().c_str()); pass(4); ok(c.loudest <= kAgreed && c.loudest > kAgreed * 9 / 10, "the limit holds a full sine: %d of %d", c.loudest, kAgreed); ok(!D->engine.lost && l.a->worstJump < 0.3, "nothing lost, the clock steps %.3f ms", l.a->worstJump);
  ok(c.ampReg(0, 1) == 7 && c.ampReg(1, 1) == 7 && c.ampReg(2, 1) == 7 && c.ampReg(3, 1) == 7, "all four"); ok((c.at(0x248c) & 0x1f) == 0x12 && c.afeWord(0x10c) == 0xf74f0000, "gains"); ok(c.soundInRing() <= int(kLead) + 16 && c.soundInRing(), "%d frames of sound in ring 2", c.soundInRing());
  for (int i = 1; i < 4; i++) { ok(!l.command(70 + i), "7%d: %s", i, state().c_str()); c.loudest = 0; pass(2); ok(c.anyAmpOn() && c.loudest <= kLouder[i] && c.loudest > kLouder[i] * 9 / 10, "7%d: %d of %d", i, c.loudest, kLouder[i]); ok(c.ampReg(0, 6) == 4 && c.ampReg(3, 6) == 4 && !c.ampReg(0, 8) && !c.ampReg(3, 8) && (c.at(0x248c) & 0x1f) == 0x12, "7%d: limiters and codec stay", i); }
  const uint64_t dies = gNow; l.a->die(); l.dead = true; pass(1); ok(!c.soundInRing() && c.lastHeard < toNs(dies) + 25000000, "coreaudiod dies: silent after %.1f ms", (double(c.lastHeard) - double(toNs(dies))) / 1e6); ok(c.anyAmpOn(), "on for a moment"); pass(3); ok(c.allOff() && c.codecFinalOff(), "then all off");
  ok(!l.command(0) && c.allOff() && !pinIsHigh(c), "0"); pass(1); ok(gObjects <= l.s.objects + 1 && !D->ticking, "nothing left"); ok(!c.broken, "nothing broken");
}

// The accesses of a life without a fault: how many, and what each one was (for the messages)
struct Plan { uint32_t from = 0, to = 0, loud = 0, off = 0, checked = 0; bool daily = false; };
static Plan plan(bool daily = false)
{
  Plan p; p.daily = daily; Life l(daily); l.ready(); p.from = l.chip.accesses + 1; l.chip.askHost = true;
  l.bus.host.at = [&](uint32_t n) { if (l.chip.anyAmpOn() && l.chip.codecOn()) { if (!p.loud) p.loud = n; p.off = n; } };      // the soft reset of stage 2 lets register 01 read 06 for a moment, with the codec off
  l.run(); ok(l.chip.allOff() && l.chip.audible > 20000, "a life without a fault: %u frames heard, %s", l.chip.audible, state().c_str()); p.to = l.chip.accesses; p.checked = l.checkEnd; if (daily) ok(l.chip.loudest > kDaily * 9 / 10 && p.checked < p.loud && !l.checkHeard, "70: %d at most, the check ends at %u, the first amplifier under a codec at %u, %u heard in the check", l.chip.loudest, p.checked, p.loud, l.checkHeard);
  ok(!l.command(0), "0"); return p;
}

static void afterFault(Life &l, const std::string &what, Trouble t, bool event)
{
  Chip &c = l.chip; const bool lostAmp = t == kI2cDeadFrom || t == kOneAmpDeadFrom || t == kI2cGateShut, stuckAfe = t == kAfeNeverStops || t == kDl1NeverStops;
  if (c.anyAmpOn()) { ok(lostAmp, "%s: AN AMPLIFIER STAYED ON\n%s", what.c_str(), logTail().c_str()); ok(!c.soundInRing() && (!pinIsHigh(c) || t == kWriteLost), "%s: sound, or GPIO 49, under an amplifier out of reach", what.c_str()); if (!l.sevenResult) ok(D->unproved && has(state(), "AN AMPLIFIER MAY BE ON"), "%s: nobody says so: %s", what.c_str(), state().c_str()); }
  else if (!lostAmp && !stuckAfe && t != kPmicDeadFrom && !D->unproved) ok(!c.dl1Runs(), "%s: DL1 still runs", what.c_str());
  ok(c.loudest <= l.most, "%s: too loud", what.c_str());
  if (l.died && c.lastHeard > toNs(l.died)) ok(c.lastHeard - toNs(l.died) < 45000000, "%s: heard for %.1f ms after coreaudiod's end", what.c_str(), double(c.lastHeard - toNs(l.died)) / 1e6);
  if (!l.sevenResult && !l.shut && !event) ok(l.a->stampSeen >= 2 && l.a->worstJump < 12, "%s: macOS's clock: %llu stamps, step %.2f ms", what.c_str(), (unsigned long long)l.a->stampSeen, l.a->worstJump);
  // the fault goes: a 0 must bring everything down
  l.bus.host.at = nullptr; c.askHost = false; c.heal(); gLate = nullptr; pass(0.2);
  const int r = l.command(0); ok(!r && c.allOff() && !pinIsHigh(c) && !c.soundInRing(), "%s: 0 afterwards: %d, all off %d, %s\n%s", what.c_str(), r, c.allOff(), state().c_str(), logTail().c_str());
}
static void again(Life &l, const std::string &what)      // and then it plays again
{
  if (l.shut) return;
  Chip &c = l.chip; if (!l.daily) { l.hw.good = 0x1e; D->good = 5; } c.audible = 0; ok(!l.command(l.daily ? 70 : 7), "%s: again: %s", what.c_str(), state().c_str()); Coreaudiod b; ok(!b.open() && !b.map() && !b.play(), "%s: opens", what.c_str()); b.call(2, { 1, 100 }); pass(0.5); ok(c.audible > 3000, "%s: does not play again: %s\n%s", what.c_str(), state().c_str(), logTail().c_str()); b.die(); ok(!l.command(0) && c.allOff(), "%s: and off", what.c_str());
}

static void withTrouble(const Plan &p, Trouble t, uint32_t at, unsigned amp)
{
  Life l(p.daily); Chip &c = l.chip; gContext = (p.daily ? "70: " : "") + std::string(kTroubleName[t]) + " at access " + std::to_string(at) + (amp ? ", amplifier " + std::to_string(amp) : ""); l.ready();
  c.trouble = t; c.troubleAt = at; c.troubleAmp = amp; l.run();
  const bool seen = t == kTooHotFrom || t == kSettingsLostFrom || t == kPositionStopsFrom || t == kPowerLostFrom;
  if (seen && at > p.loud && at + 600 < p.off) ok(D->failed && !c.anyAmpOn(), "%s: played on", gContext.c_str());      // well before the end of the sound
  afterFault(l, gContext, t, false); if (at % 5 == 0) again(l, gContext); pass(0.1);
}
static void withEvent(const Plan &p, Happens e, uint32_t at)
{
  auto *life = new Life(p.daily); Life &l = *life; Chip &c = l.chip; gContext = (p.daily ? "70: " : "") + std::string(kEvents[e]) + " at access " + std::to_string(at); l.ready(); bool done = false; uint64_t when = 0; bool ampsBefore = false; uint32_t onAfter = 0;
  c.askHost = true;
  l.bus.host.at = [&](uint32_t n) {
    if (done) { if ((e == kZero || e == kZeroNoGuard || e == kShutdown) && !ampsBefore && c.anyAmpOn()) onAfter++; return; }
    if (n < at || D->lock->held) return;         // the other thread would wait for the lock: its turn comes at the next access
    done = true; when = gNow; ampsBefore = c.anyAmpOn();
    if (e == kZeroNoI2c) { c.trouble = kI2cDeadFrom; c.troubleAt = n; }      // now only the cut can end the sound
    if (e == kZeroNoGuard) gLate = [](thread_call *k) -> uint64_t { return k == D->guardCall ? toTicks(1) : 0; };      // now only the stop keeps the amplifiers off
    if (e == kZero || e == kZeroNoI2c || e == kZeroNoGuard) D->halt(false);              // what a 0 does before it waits for the command at work
    if (e == kShutdown) { D->halt(true); l.shut = true; }
    if (e == kPanic) { auto *name = OSSymbol::withCString("IOPlatformPanicAction"); c.panicking(); D->callPlatformFunction(name, false, nullptr, nullptr, nullptr, nullptr); name->release(); throw Panic{}; }
    if (e == kDies && !l.dead) { l.died = gNow; l.a->die(); l.dead = true; }
    if (e == kAgain && !l.dead && l.a->client) { l.a->halt(); l.a->play(); }
    if (e == kTimerHangs) { const uint64_t until = gNow + toTicks(1); gLate = [until](thread_call *k) -> uint64_t { return k == D->timer && gNow < until ? until - gNow : 0; }; if (D->timer->waits) D->timer->runDue = std::max(D->timer->runDue, until); }
  };
  try { l.run(); } catch (Panic &) {      // nothing runs any more; the DMA goes round
    ok(!pinIsHigh(c) && !c.dl1Runs(), "%s: GPIO 49 %d, DL1 %d", gContext.c_str(), pinIsHigh(c), c.dl1Runs()); const uint32_t heard = c.audible; for (auto *k : gCalls) k->waits = false; c.askHost = false; c.moveTo(c.ns + 3000000000ull); ok(c.audible <= heard, "%s: heard after the panic", gContext.c_str()); delete life; return;
  }
  ok(!onAfter, "%s: an amplifier was switched on after it (%u accesses)", gContext.c_str(), onAfter);
  if (e == kZero || e == kShutdown || e == kZeroNoI2c || e == kZeroNoGuard) { ok(e == kZeroNoI2c || (!c.anyAmpOn() && !c.dl1Runs()), "%s: something is still on", gContext.c_str()); if (done && c.lastHeard > toNs(when)) ok(c.lastHeard - toNs(when) < 3000000, "%s: heard for %.1f ms after it", gContext.c_str(), double(c.lastHeard - toNs(when)) / 1e6); }
  if (e == kShutdown) D->systemWillShutdown(0);
  (void)p; afterFault(l, gContext, c.trouble, true); if (at % 5 == 0) again(l, gContext); pass(0.1); delete life;
}

int main(int n, char **v)
{
  if (n > 2 && !strcmp(v[1], "--stride")) stride = uint32_t(std::max(1, atoi(v[2])));
  group = "whole"; gPerSecond = 24000000; const Plan p = [] { whole(); printf("one life  %u checks, %s\n", unsigned(checks), failures ? "FAILED" : "good"); fflush(stdout); return plan(); }(), q = plan(true);
  if (failures) return 1;
  struct Run { int trouble, event; uint32_t at; unsigned amp; bool daily = false; }; std::vector<Run> runs;
  static const Trouble every[] = { kWriteLost, kPmicReadFails, kPmicUpdateFails, kPmicFailsButLands, kPmicDoesNotStick, kPmicDeadFrom, kI2cFails, kI2cFailsButLands, kI2cDeadFrom, kOneAmpDeadFrom, kPositionStopsFrom, kPowerLostFrom, kSettingsLostFrom, kTooHotFrom };
  static const Trouble always[] = { kStatusNever, kStatus2Never, kSramStuck, kProtectStuck, kAfeNeverStops, kDl1NeverStops, kGateStuck, kMuxStuck, kI2cGateShut, kI2cNoSetUp, kWrongId, kWrongRate, kAfeGateStuck };
  for (uint32_t at = p.from; at <= p.to; at += stride) { for (Trouble t : every) runs.push_back({ t, -1, at, t == kOneAmpDeadFrom || t == kSettingsLostFrom || t == kTooHotFrom ? at % 4 : 0 }); for (int e = 0; e < kEventCount; e++) runs.push_back({ 0, e, at, 0 }); }
  for (Trouble t : always) for (unsigned amp = 0; amp < 4; amp++) runs.push_back({ t, -1, 1, amp });
  for (uint32_t at = q.from; at <= q.checked + 40; at += stride) { for (Trouble t : every) runs.push_back({ t, -1, at, t == kOneAmpDeadFrom || t == kSettingsLostFrom || t == kTooHotFrom ? at % 4 : 0, true }); for (int e : { kZero, kShutdown, kPanic, kZeroNoI2c, kZeroNoGuard }) runs.push_back({ 0, e, at, 0, true }); }
  for (Trouble t : always) for (unsigned amp = 0; amp < 4; amp++) runs.push_back({ t, -1, 1, amp, true });
  const unsigned workers = std::max(2u, std::thread::hardware_concurrency()); std::vector<pid_t> child; fflush(stdout);
  for (unsigned w = 0; w < workers; w++) {      // the invented kernel is one world in one process
    const pid_t pid = fork(); if (pid) { child.push_back(pid); continue; }
    failures = 0; for (size_t i = w; i < runs.size() && failures < 6; i += workers) { if (runs[i].event < 0) withTrouble(runs[i].daily ? q : p, Trouble(runs[i].trouble), runs[i].at, runs[i].amp); else withEvent(runs[i].daily ? q : p, Happens(runs[i].event), runs[i].at); }
    fflush(stdout); _Exit(failures != 0);
  }
  bool good = true; for (pid_t c : child) { int r = 0; waitpid(c, &r, 0); good &= WIFEXITED(r) && !WEXITSTATUS(r); }
  printf("whole     %zu lives, one fault or event each, at accesses %u to %u (amplifiers on from %u to %u), and in a 70 at %u to %u: %s\n", runs.size(), p.from, p.to, p.loud, p.off, q.from, q.checked + 40, good ? "good" : "FAILED"); return !good;
}
#else
// ==== second reading of this file, from T30AudioReal.h (T30_AUDIO_BUS): the model of the chips in the place of the tablet ====
#ifndef T30_AUDIO_WHOLE_BUS
#define T30_AUDIO_WHOLE_BUS
#include "../T30AudioHwModel.h"
using namespace t30audiomodel;
static std::string gContext = "one life";
static uint64_t toNs(uint64_t t) { return uint64_t((unsigned __int128)t * 1000000000 / gPerSecond); }
struct WholeHost {
  std::function<void(uint32_t)> at; uint32_t *accesses = nullptr;
  [[noreturn]] void forbidden(const char *what, uint32_t number)
  {
    printf("FORBIDDEN: %s (%#x), access %u\n  in: %s\n  the log:\n", what, number, accesses ? *accesses : 0, gContext.c_str()); for (size_t i = gLog.size() > 14 ? gLog.size() - 14 : 0; i < gLog.size(); i++) printf("    %s", gLog[i].c_str()); fflush(stdout); _Exit(1);
  }
  void access(uint32_t n) { if (at) at(n); }
  void said(const char *line) { IOLog("T30Audio: %s\n", line); }
};
using Chip = Chips<WholeHost>; static Chip *C = nullptr;
static bool pinIsHigh(const Chip &c) { return c.word(0x10005110) >> 17 & 1; }
struct Bus {
  static constexpr uint64_t kAt = 0x234560000;
  WholeHost host; Chip *chip; bool opened = false;
  Bus() : chip(new Chip(host, 0, kAt)) { host.accesses = &chip->accesses; C = chip; chip->ns = toNs(gNow); }
  bool open() { opened = true; return true; }
  uint32_t *openRing(uint64_t &physical) { physical = kAt; return chip->window(); }
  // One clock for both worlds: what an access takes also passes for the threads. While somebody holds the engine's lock nobody else gets a turn.
  void sync() { const uint64_t t = uint64_t((unsigned __int128)chip->ns * gPerSecond / 1000000000); if (t <= gNow) return; if (chip->locked || (theLock && theLock->held)) gNow = t; else passTicks(t - gNow); }
  static inline IOLock *theLock = nullptr;
  uint32_t read(uint32_t pa) const { const uint32_t v = chip->read(pa); const_cast<Bus *>(this)->sync(); return v; }
  void write(uint32_t pa, uint32_t v) { chip->write(pa, v); sync(); }
  int32_t pmicRead(uint32_t a) { const int32_t v = chip->pmicRead(a); sync(); return v; }
  bool pmicUpdate(uint32_t a, uint32_t m, uint32_t v) { const bool r = chip->pmicUpdate(a, m, v); sync(); return r; }
  bool i2cSetUp(unsigned c) { const bool r = chip->i2cSetUp(c); sync(); return r; }
  int i2c(unsigned c, uint8_t a, const uint8_t *o, unsigned on, uint8_t *i, unsigned in) { const int r = chip->i2c(c, a, o, on, i, in); sync(); return r; }
  void i2cLock() { chip->i2cLock(); }
  void i2cUnlock() { chip->i2cUnlock(); sync(); }
  void ringWrite(uint32_t f, uint32_t v) { chip->ringWrite(f, v); }
  void delay(uint32_t us) { chip->slept(us); if (!us) return; passTicks(toTicks(us * 1e-6) + 1); }
  uint64_t now() { return chip->now(); }
  __attribute__((format(printf, 2, 3))) void note(const char *f, ...) { char b[300]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); chip->note("%s", b); }
};
#endif
#endif
