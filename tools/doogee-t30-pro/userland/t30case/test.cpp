// SPDX-License-Identifier: BSD-2-Clause-Patent
// test.cpp   the keyboard case's service, on a Mac, without the tablet (build.sh test runs all):
//   test rules          each rule of EVERYDAY.md with its section DECIDED, one after the other, against an invented kernel and an invented clock
//   test days SEED N    N invented days with everything going wrong at any moment; what must never happen is checked all the time, what must happen after each quiet time
// The invented kernel follows INTERFACE.md. It is NOT the real one.
#include "t30case.h"
#include <functional>
#include <string>
#include <vector>

static long checks, wrong; static const char *group = ""; static std::function<void()> tellMore;
static void fail(const char *what, int line) { if (++wrong <= 8) { printf("  WRONG (%s, line %d): %s\n", group, line, what); if (tellMore) tellMore(); } }
#define CHECK(X) do { checks++; if (!(X)) fail(#X, __LINE__); } while (0)
struct Killed {};
enum Thing { Nothing, Charger, Mac };
static const uint64_t NEVER = ~0ull;

struct World {
  uint64_t seed = 1; uint64_t chance() { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return seed; }
  uint64_t in(uint64_t a, uint64_t b) { return a + chance() % (b - a + 1); }
  bool one(unsigned of) { return of && chance() % of == 0; }      // 0: never
  // the tablet
  uint64_t t = 0; int boot = 1; int64_t day = 1800000000; uint64_t dayAt = 0;
  // the kernel
  bool there = false, rawCase = false; uint64_t caseFlip = NEVER; Thing thing = Nothing; bool cable = false, unknown = false; uint64_t cableFlip = NEVER;
  uint64_t seq = 1, plug = 0, setups = 0, resets = 0, macReset = 160, macSetup = 240, resetAt = NEVER, setupAt = NEVER, fails = 0, typed = 0;
  enum { Cable, Starting, Case, Looking } port = Cable; bool everyday = false, asked = false; uint64_t until = 0, readyAt = 0, lookUntil = 0; bool proved = false, cut = false, backfeed = false, missing = false, garbage = false, noCase = false, answers = true; std::string last = "none";
  unsigned refuseOdds = 0, lateOdds = 0, loseOdds = 0, garbageOdds = 0, sleepOdds = 0; bool deafProof = false, deafStop = false, manyOld = false /* macOS has too many old devices */, deafBit = false /* the charger's bit does not go off */, noLook = false, stuckLook = false; int refuse = 0;
  unsigned devices = 0, ended = 0, lapsed = 0, looks = 0, switched = 0, handStopped = 0;
  // the disk
  t30c_setting setting = T30C_AUTO; int settingBoot = 1; uint64_t stamp = 1; std::string why = "-"; bool proof = true, diskGood = true; t30c_guard guard = T30C_G_NONE; int guardBoot = 0; t30c_memory crashes = {}; int skipBoot = 0; int percent = 50;
  // seen
  std::vector<std::pair<uint64_t, std::string>> sent; std::vector<std::string> lines; t30c_status told = {}; int killIn = -1; size_t killed = 0; bool badGuard = false, badStart = false, badTyping = false; uint64_t wantedLook = 0; unsigned guardWrites = 0;
  static World &w(void *p) { World &a = *static_cast<World *>(p); if (a.killIn >= 0 && a.killIn-- == 0) { a.killed++; throw Killed(); } return a; }

  void back(const char *w) { if (port == Case || port == Starting) { ended++; if (!strcmp(w, "time") && everyday) lapsed++; if (!strcmp(w, "lost") || !strcmp(w, "not-found")) fails++; else fails = 0; } port = Cable; last = w; seq++; listen(); }
  void listen() { resetAt = setupAt = NEVER; if (thing == Mac && answers && (port == Cable || port == Looking)) { resetAt = t + macReset; setupAt = t + macSetup; } }
  void step()      // 10 ms of the kernel
  {
    t += 10;
    if (caseFlip <= t) { caseFlip = NEVER; there = rawCase; seq++; if (!there) { fails = 0; if (port == Starting || port == Case) back("case-off"); } }
    if (cableFlip <= t) { cableFlip = NEVER; cable = thing != Nothing; seq++; if (cable) { plug++; setups = resets = 0; listen(); } else resetAt = setupAt = NEVER; }
    if (resetAt <= t) { resetAt = NEVER; seq += !resets++; }
    if (setupAt <= t) { setupAt = NEVER; seq += !setups++; }
    if (port == Starting || port == Case) {
      if (cut) back("cut"); else if (asked) back("asked"); else if (t >= until) back("time");
      else if (port == Starting && t >= readyAt) { if (manyOld) back("full"); else if (noCase || deafBit) back(deafBit ? "detection" : "not-found"); else { port = Case; lookUntil = 0; seq++; } if (port == Cable && lookUntil > t && last != "full") { port = Looking; until = lookUntil; listen(); } }
      else if (port == Case && one(loseOdds)) back("lost");
      asked = false;
    } else { asked = false; if (port == Looking && t >= until) back("look"); }
    if (one(sleepOdds)) { const uint64_t to = t + in(100, 9000); while (t < to) { const unsigned s = sleepOdds; sleepOdds = 0; step(); sleepOdds = s; } }      // the service gets no processor for a while
  }
  void pass(uint64_t ms) { for (const uint64_t to = t + ms; t < to;) step(); }
  void put(bool on) { rawCase = on; caseFlip = on != there ? t + (on ? 300 : 52) : NEVER; }
  void plugIn(Thing x) { if (thing != Nothing && x != Nothing && cable) { cable = false; } thing = x; cableFlip = (x != Nothing) != cable ? t + (x != Nothing ? 50 : 1000) : NEVER; if (x == Nothing) resetAt = setupAt = NEVER; }
  void restart() { boot++; day += (int64_t)((t - dayAt) / 1000) + 30; t = dayAt = in(15000, 40000); typed = 0; port = Cable; proved = cut = backfeed = asked = false; fails = 0; there = rawCase; caseFlip = cableFlip = NEVER; seq = 1; cable = thing != Nothing; plug = cable; setups = resets = 0; last = "none"; listen(); }
  void user(t30c_setting s) { if (s != T30C_CABLE) { if (guardBoot != boot) guard = T30C_G_NONE; crashes = {}; skipBoot = 0; } setting = s; settingBoot = boot; stamp++; why = "-"; }

  std::string line()
  {
    if (garbage || one(garbageOdds)) return one(2) ? "" : "v1 seq=7 case=1 cable=0 plug=";
    char b[400]; snprintf(b, sizeof(b), "v1 seq=%llu case=%d cable=%s plug=%llu setups=%llu resets=%llu port=%s left-ms=%llu quiet-ms=%llu proved=%d cut=%d last=%s fails=%llu backfeed=%d", seq, there, unknown ? "unknown" : cable ? "1" : "0", plug, setups, resets,
      port == Case || port == Starting ? "case" : port == Looking ? "looking" : "cable", port != Cable && until > t ? until - t : 0ull, t - typed, proved, cut, last.c_str(), fails, backfeed);
    return b;
  }
  int order(const std::string &o)
  {
    sent.push_back({t, o}); CHECK(!missing);
    const unsigned n = (unsigned)atoi(o.c_str() + (o.find(' ') == std::string::npos ? o.size() : o.find(' '))); const std::string word = o.substr(0, o.find(' '));
    if (word == "stop") { if (deafStop) return 0; if (port == Case && !everyday) handStopped++; asked = port == Case || port == Starting; if (port == Looking) back("asked"); return 0; }
    pass(one(lateOdds) ? in(1000, 4000) : 10 * in(1, 20));
    if (refuse) return refuse;
    if (one(refuseOdds)) return one(3) ? EBUSY : one(2) ? ETIMEDOUT : EPERM;
    if (port == Starting) { for (unsigned i = 0; i < 400 && port == Starting; i++) step(); if (port == Starting) return ETIMEDOUT; }      // the driver's thread is looking for the keyboard
    if (word == "passed-before") { if (port != Cable) return EPERM; proved = !deafProof; if (proved) seq++; return 0; }
    if (word == "everyday") {
      if (n < 1 || n > 120) return EINVAL;
      badGuard |= (guard == T30C_G_NONE || guardBoot != boot) && diskGood; badStart |= t < 60000 || !proof || setting == T30C_CABLE || backfeed;
      if (cut || !proved || !there || fails >= 3 || port == Case || port == Starting) return EPERM;
      if (port == Cable) devices++;
      lookUntil = port == Looking ? until : 0; port = Starting; everyday = true; asked = false; until = t + n * 1000; readyAt = t + (noCase ? 8000 : 600); resetAt = setupAt = NEVER; switched++; seq++; return 0;
    }
    if (word == "renew") { if (n < 1 || n > 120) return EINVAL; if (port != Case || !everyday) return EPERM; until = t + n * 1000; return 0; }
    if (word == "look") {
      if (noLook || n < 1 || n > 15 || port != Case || !everyday) return noLook ? EINVAL : EPERM;
      if (stuckLook) return 0;
      if (t - typed < 900 && wantedLook && t - wantedLook < 9000) badTyping = true;
      port = Looking; until = t + n * 1000; setups = resets = 0; looks++; last = "look"; seq++; listen(); return 0;
    }
    return EINVAL;
  }
  void hand(unsigned s) { if (port == Cable) { port = Starting; everyday = false; until = t + s * 1000; readyAt = t + 600; asked = false; resetAt = setupAt = NEVER; } }

  t30c_sys sys()
  {
    return { this, [](void *m) { return w(m).t; }, [](void *m, const char *o) { return w(m).order(o); },
      [](void *m, uint64_t *s, char y[24]) { World &a = w(m); *s = a.stamp; snprintf(y, 24, "%s", a.why.c_str()); return a.setting == T30C_KEYBOARD && a.settingBoot != a.boot ? T30C_AUTO : a.setting; },
      [](void *m, const char *y) { World &a = w(m); if (!a.diskGood) return false; a.setting = T30C_CABLE; a.why = y; a.stamp++; return true; },
      [](void *m) { return w(m).proof; }, [](void *m) { w(m).proof = false; },
      [](void *m, bool *ours) { World &a = w(m); *ours = a.guard && a.guardBoot == a.boot; return a.guard; },
      [](void *m, t30c_guard g) { World &a = w(m); if (!a.diskGood) return false; a.guard = g; a.guardBoot = a.boot; a.guardWrites++; return true; }, [](void *m) { w(m).guard = T30C_G_NONE; },
      [](void *m, t30c_memory *to) { World &a = w(m); *to = a.crashes; to->skip = a.crashes.skip && a.skipBoot == a.boot; }, [](void *m, const t30c_memory *f) { World &a = w(m); if (!a.diskGood) return false; a.crashes = *f; a.skipBoot = a.boot; return true; },
      [](void *m) { return w(m).percent; }, [](void *m) { World &a = w(m); return (int64_t)(a.day + (int64_t)((a.t - a.dayAt) / 1000)); },
      [](void *m, const t30c_status *s) { w(m).told = *s; }, [](void *m, const char *l) { World &a = w(m); char b[40]; snprintf(b, sizeof(b), "%d/%llu.%03llu ", a.boot, a.t / 1000, a.t % 1000); a.lines.push_back(b + std::string(l)); } };
  }
  unsigned count(const char *word, uint64_t from = 0) const { unsigned n = 0; for (auto &s : sent) n += s.first >= from && s.second.compare(0, strlen(word), word) == 0; return n; }
};

struct Run {      // the world with the service in it
  World k; t30c c; bool alive = false; uint32_t wait = 1;
  Run() { tellMore = [this] { const size_t n = k.lines.size(); for (size_t i = n > 12 ? n - 12 : 0; i < n; i++) printf("      %s\n", k.lines[i].c_str()); printf("      now %d/%llu, service %s, wait %u of %u: %s\n", k.boot, k.t, alive ? "runs" : "DEAD", (unsigned)waiting, wait, k.line().c_str()); }; }
  ~Run() { tellMore = nullptr; }
  void begin(uint64_t after = T30C_START_AFTER) { const t30c_sys s = k.sys(); t30c_init(&c, &s, after); alive = true; wait = 1; waiting = 0; }
  void kill() { alive = false; }
  void end() { if (alive) try { t30c_end(&c); } catch (Killed) { k.killIn = -1; alive = false; return; } alive = false; }
  uint64_t waiting = 0;      // how much of the wait in the kernel has gone by
  void once(uint64_t to = NEVER)
  {
    if (!alive) { k.step(); return; }
    const uint64_t from = k.t; const uint64_t seen = c.l.seq; while (waiting < wait && k.seq == seen && k.t < to) { const uint64_t was = k.t; k.step(); waiting += k.t - was; }
    if (k.t >= to && waiting < wait && k.seq == seen) return;
    waiting = 0;
    if (k.port == World::Case && k.cable && !k.wantedLook) k.wantedLook = k.t; else if (k.port != World::Case || !k.cable) k.wantedLook = 0;
    try { const std::string l = k.line(); wait = t30c_tick(&c, k.missing ? nullptr : l.c_str()); CHECK(wait >= 1 && wait <= T30C_WAIT_MOST); } catch (Killed) { alive = false; k.killIn = -1; }
    if (k.t == from) k.step();
  }
  void go(uint64_t ms) { for (const uint64_t to = k.t + ms; k.t < to;) once(to); }
  bool keyboard() const { return k.port == World::Case; }
  void restart(bool hard) { if (hard) kill(); else { const bool was = alive; const size_t n = k.killed; end(); CHECK(!was || n != k.killed || k.guard == T30C_G_NONE || k.guardBoot != k.boot); } k.restart(); begin(); }
};
struct Ready : Run { Ready(bool on = true, Thing x = Nothing) { k.there = k.rawCase = on; k.t = 30000; if (x != Nothing) { k.thing = x; k.cable = true; k.plug = 1; k.listen(); } begin(); } };      // a start with these things there

static void rules()
{
  { group = "start"; Ready r; r.go(29500); CHECK(r.k.sent.empty() && r.k.told.state == T30C_S_WAIT); r.go(4000); CHECK(r.keyboard() && r.k.count("everyday 60") == 1 && r.k.count("passed-before") == 1 && r.k.sent[0].second == "passed-before"); CHECK(r.k.told.state == T30C_S_KEYBOARD); CHECK(!r.k.badGuard && !r.k.badStart); }
  { group = "start with a Mac"; Ready r(true, Mac); r.go(300000); CHECK(r.k.sent.empty() && r.k.told.answer == T30C_COMPUTER && !strcmp(r.k.told.why, "a-computer-is-on-the-cable")); r.k.plugIn(Nothing); r.go(4000); CHECK(r.keyboard()); }
  { group = "start with a charger"; Ready r(true, Charger); r.go(33500); CHECK(r.keyboard() && !r.k.looks && r.k.told.answer == T30C_CHARGER); r.go(600000); CHECK(!r.k.looks && !r.k.ended); }
  { group = "case off, then on"; Ready r(false); r.go(100000); CHECK(r.k.sent.empty() && !strcmp(r.k.told.why, "no-case")); r.k.put(true); const uint64_t t = r.k.t; while (!r.keyboard() && r.k.t < t + 9000) r.once(); CHECK(r.k.t - t <= 2200 && r.k.t - t >= 300 + T30C_STEADY + 600);
    r.k.put(false); r.go(500); CHECK(r.k.port == World::Cable); r.go(30000); CHECK(r.k.devices == 1 && !r.k.told.bad && r.k.guard == T30C_G_NONE); for (auto &l : r.k.lines) CHECK(l.find("failure") == std::string::npos); r.k.put(true); r.go(3000); CHECK(r.keyboard()); }
  { group = "the contact bounces"; Ready r(false); r.go(60000); for (int i = 0; i < 5; i++) { r.k.put(true); r.go(600); r.k.put(false); r.go(200); } CHECK(!r.k.switched); r.k.put(true); r.go(3000); CHECK(r.keyboard()); }
  { group = "charger"; Ready r; r.go(200000); r.k.typed = r.k.t - 5000; r.k.plugIn(Charger); const uint64_t t = r.k.t; uint64_t gone = 0; r.go(60); while (r.k.t < t + 15000) { r.once(); if (!r.keyboard() && !gone) gone = r.k.t; if (gone && r.keyboard()) break; }
    CHECK(gone && r.k.t - gone < 4600 && r.k.t - gone >= 3600); CHECK(r.k.devices == 1 && r.k.looks == 1 && r.k.told.answer == T30C_CHARGER); r.go(3600000); CHECK(r.k.looks == 1 && r.keyboard() && r.k.ended == 0 && !r.k.lapsed);
    r.k.plugIn(Nothing); r.go(20000); CHECK(r.k.ended == 0 && r.keyboard()); r.k.plugIn(Charger); r.go(20000); CHECK(r.k.looks == 2 && r.keyboard() && r.k.devices == 1); CHECK(!r.k.count("stop")); }
  { group = "Mac"; Ready r; r.go(100000); r.k.plugIn(Mac); r.go(4000); CHECK(!r.keyboard() && r.k.told.answer == T30C_COMPUTER); r.go(3600000); CHECK(r.k.port == World::Cable && r.k.looks == 1 && r.k.devices == 1 && r.k.count("stop") == 1 && r.k.guard == T30C_G_NONE); r.k.plugIn(Nothing); r.go(3500); CHECK(r.keyboard() && !r.k.told.bad); }
  { group = "charger, then Mac"; Ready r; r.go(100000); r.k.plugIn(Charger); r.go(10000); CHECK(r.keyboard()); r.k.plugIn(Nothing); r.go(3000); r.k.plugIn(Mac); r.go(5000); CHECK(!r.keyboard() && r.k.told.answer == T30C_COMPUTER); r.k.plugIn(Nothing); r.go(3000); r.k.plugIn(Charger); r.go(10000); CHECK(r.keyboard()); }
  { group = "a change that was not seen as out"; Ready r; r.go(100000); r.k.plugIn(Charger); r.go(10000); r.k.plugIn(Mac); r.go(8000); CHECK(!r.keyboard() && r.k.told.answer == T30C_COMPUTER); }
  { group = "slow computers"; for (uint64_t s : {2500ull, 4000ull, 7500ull}) { Ready r; r.go(100000); r.k.macReset = 2000; r.k.macSetup = s; r.k.plugIn(Mac); r.go(20000); CHECK(!r.keyboard() && r.k.told.answer == T30C_COMPUTER && r.k.switched == 1); }
    Ready r; r.go(100000); r.k.macReset = 2000; r.k.macSetup = 60000; r.k.plugIn(Mac); r.go(12000); CHECK(r.keyboard() && r.k.told.answer == T30C_CHARGER && r.k.devices == 1); }      // the known gap: later than 8 s is a charger
  { group = "charger answers after all"; Ready r(false, Charger); r.go(60000); CHECK(r.k.told.answer == T30C_CHARGER); r.k.setups = 1; r.k.seq++; r.go(1000); CHECK(r.k.told.answer == T30C_COMPUTER); r.k.put(true); r.go(20000); CHECK(!r.k.switched); }
  { group = "plugged while the case is off"; Ready r(false); r.go(60000); r.k.plugIn(Charger); r.go(6000); r.k.put(true); r.go(3000); CHECK(r.keyboard() && !r.k.looks); Ready q(false); q.go(60000); q.k.plugIn(Mac); q.go(6000); q.k.put(true); q.go(9000); CHECK(!q.k.switched); }
  { group = "typing"; Ready r; r.go(100000); r.k.plugIn(Charger); const uint64_t t = r.k.t; while (!r.k.looks && r.k.t < t + 30000) { r.k.typed = r.k.t; r.once(); } CHECK(r.k.t - t >= 9900 && r.k.t - t < 11500); CHECK(!r.k.badTyping);
    { Ready p; p.go(100000); const size_t lines = p.k.lines.size(); p.k.plugIn(Charger); for (const uint64_t from = p.k.t; p.k.t < from + 9500;) { p.k.typed = p.k.t; p.once(); CHECK(p.k.lines.size() == lines && p.k.told.cable == T30C_OUT && !strcmp(p.k.told.why, "-")); } CHECK(!p.k.looks); p.go(20000); CHECK(p.keyboard() && p.k.told.cable == T30C_IN && p.k.lines.size() > lines); for (auto &l : p.k.lines) CHECK(l.find("pause") == std::string::npos); }      // neither log nor status says that somebody typed
    Ready q; q.go(100000); q.k.plugIn(Charger); while (q.k.t < 133000) { q.k.typed = q.k.t; q.once(); } const uint64_t s = q.k.t; while (!q.k.looks && q.k.t < s + 30000) q.once(); CHECK(q.k.t - s >= 900 && q.k.t - s < 1500); }
  { group = "lease"; Ready r; r.go(35000); const uint64_t s = r.k.t; r.go(3600000); CHECK(r.k.count("renew 60", s) >= 170 && r.k.count("renew 60", s) <= 182 && !r.k.ended); r.kill(); r.go(61000); CHECK(r.k.port == World::Cable && r.k.last == "time"); }
  { group = "killed and back"; Ready r; r.go(300000); r.kill(); r.go(10000); r.begin(); r.go(60000); CHECK(!r.k.ended && r.k.devices == 1 && r.k.told.state == T30C_S_KEYBOARD && r.k.guard == T30C_G_GOOD); r.end(); r.go(100); CHECK(r.k.port == World::Cable && r.k.guard == T30C_G_NONE); }
  { group = "killed, set to cable meanwhile"; Ready r; r.go(300000); r.kill(); r.k.user(T30C_CABLE); r.begin(); r.go(3000); CHECK(r.k.port == World::Cable && r.k.count("renew 1") == r.k.count("renew 1", 300000) && !r.k.count("stop")); }
  { group = "setting"; Ready r; r.go(100000); r.k.user(T30C_CABLE); r.go(3000); CHECK(r.k.port == World::Cable && r.k.count("stop") == 1); r.go(1000000); CHECK(r.k.devices == 1 && r.k.told.state == T30C_S_CABLE); r.restart(false); r.go(300000); CHECK(r.k.devices == 1); r.k.user(T30C_AUTO); r.go(4000); CHECK(r.keyboard()); }
  { group = "keyboard wins until the next start"; Ready r(true, Mac); r.k.user(T30C_KEYBOARD); r.go(34000); CHECK(r.keyboard()); r.go(600000); CHECK(r.keyboard() && !r.k.looks && !r.k.ended); r.k.plugIn(Nothing); r.go(3000); r.k.plugIn(Mac); r.go(20000); CHECK(!r.k.looks && r.keyboard());
    r.restart(false); r.go(300000); CHECK(!r.keyboard() && r.k.told.setting == T30C_AUTO && r.k.devices == 1); }
  { group = "back from keyboard to auto"; Ready r; r.k.user(T30C_KEYBOARD); r.go(40000); r.k.plugIn(Mac); r.go(20000); CHECK(r.keyboard()); r.k.user(T30C_AUTO); r.go(8000); CHECK(!r.keyboard() && r.k.looks == 1 && r.k.told.answer == T30C_COMPUTER); }
  { group = "no battery limit"; for (int p : {100, 9, 4, 1, 0, -1}) { Ready r; r.k.percent = p; r.go(3600000); CHECK(r.keyboard() && !r.k.ended && r.k.devices == 1); } }
  { group = "no proof"; Ready r; r.k.proof = false; r.go(300000); CHECK(r.k.sent.empty() && !strcmp(r.k.told.why, "5-volt-proof-missing")); r.k.proof = true; r.go(5000); CHECK(r.keyboard()); Ready q; q.k.proved = true; q.k.proof = false; q.go(300000); CHECK(!q.k.switched); }
  { group = "proved already"; Ready r; r.k.proved = true; r.go(40000); CHECK(r.keyboard() && !r.k.count("passed-before")); }
  { group = "the proof has no effect"; Ready r; r.k.deafProof = true; r.go(150000); CHECK(!r.k.switched && r.k.count("passed-before") >= 9 && r.k.count("passed-before") <= 12); r.k.deafProof = false; r.go(14000); CHECK(r.keyboard()); }
  { group = "voltage came back"; Ready r; r.go(100000); r.k.backfeed = true; r.k.proved = false; r.k.cut = true; r.k.back("voltage"); r.go(500000); CHECK(!r.k.proof && r.k.setting == T30C_CABLE && r.k.why == "voltage-came-back" && r.k.devices == 1); r.k.user(T30C_AUTO); r.go(100000); CHECK(r.k.devices == 1 && !strcmp(r.k.told.why, "voltage-came-back")); }
  { group = "voltage came back, disk full"; Ready r; r.go(100000); r.k.diskGood = false; r.k.backfeed = true; r.k.proved = false; r.k.back("voltage"); r.go(3000); r.k.backfeed = false; r.k.proof = true; r.go(300000); CHECK(r.k.devices == 1 && !strcmp(r.k.told.why, "setting-not-written")); }
  { group = "cut"; Ready r; r.go(100000); r.k.cut = true; r.go(200); const size_t n = r.k.sent.size(); r.go(600000); CHECK(r.k.port == World::Cable && r.k.sent.size() == n && !strcmp(r.k.told.why, "cut-until-the-next-start")); r.restart(false); r.go(60000); CHECK(r.keyboard()); }
  { group = "no answer from the case"; Ready r; r.k.noCase = true; r.go(300000); CHECK(r.k.switched == 3 && !strcmp(r.k.told.why, "three-failures")); std::vector<uint64_t> at; for (auto &s : r.k.sent) if (s.second[0] == 'e') at.push_back(s.first); CHECK(at.size() == 3 && at[1] - at[0] >= 9900 && at[1] - at[0] < 11500 && at[2] - at[1] >= 17900 && at[2] - at[1] < 19500);
    r.k.noCase = false; r.go(300000); CHECK(r.k.switched == 3); r.k.put(false); r.go(1000); r.k.put(true); r.go(3000); CHECK(r.keyboard()); }
  { group = "lost three times"; Ready r; r.go(40000); for (int i = 0; i < 2; i++) { r.k.back("lost"); r.go(20000); CHECK(r.keyboard()); } r.k.fails = 0; r.k.back("lost"); r.go(300000); CHECK(!r.keyboard() && r.k.told.bad == 3); }
  { group = "good use clears the count"; Ready r; r.go(40000); for (int i = 0; i < 6; i++) { r.k.fails = 0; r.k.back("lost"); r.go(80000); CHECK(r.keyboard()); } CHECK(!r.k.told.bad); }
  { group = "the kernel refuses"; Ready r; r.k.proved = true; r.k.refuse = EPERM; r.go(630000); CHECK(!r.k.switched && r.k.count("everyday") >= 10 && r.k.count("everyday") <= 13 && !r.k.told.bad); r.k.refuse = 0; r.go(65000); CHECK(r.keyboard()); }
  { group = "renewing fails once"; Ready r; r.go(100000); r.k.refuse = EBUSY; r.go(25000); r.k.refuse = 0; r.go(100000); CHECK(r.keyboard() && !r.k.ended); }
  { group = "renewing fails always"; Ready r; r.go(100000); r.k.refuse = ETIMEDOUT; r.go(70000); CHECK(r.k.port == World::Cable && !r.k.told.bad); r.k.refuse = 0; r.go(65000); CHECK(r.keyboard()); }
  { group = "a kernel that can not look"; for (int i = 0; i < 2; i++) for (Thing x : {Charger, Mac}) { Ready r; (i ? r.k.stuckLook : r.k.noLook) = true; r.go(100000); r.k.plugIn(x); r.go(35000); CHECK(r.keyboard() == (x == Charger) && r.k.count("stop") == 1 && !r.k.told.bad); } }
  { group = "line not readable"; Ready r; r.go(100000); r.k.garbage = true; const size_t n = r.k.sent.size(); r.go(70000); CHECK(r.k.sent.size() == n && r.k.port == World::Cable); r.k.garbage = false; r.go(4000); CHECK(r.keyboard() && !r.k.told.bad); }
  { group = "old kernel"; Ready r; r.k.missing = true; r.go(1000000); CHECK(r.k.sent.empty() && r.k.told.state == T30C_S_NOTHING && !r.k.guardWrites); }
  { group = "trial by hand"; Ready r; r.k.user(T30C_CABLE); r.go(40000); r.k.hand(600); r.go(500000); CHECK(r.keyboard() && !r.k.count("stop") && r.k.told.state == T30C_S_HAND && r.k.count("renew") == 1); r.go(110000); CHECK(!r.keyboard() && !r.k.handStopped);
    Ready q(true, Charger); q.k.hand(300); q.go(200000); CHECK(q.keyboard() && !q.k.everyday && !q.k.count("stop") && !q.k.count("look") && q.k.count("renew") == 1); q.go(120000); CHECK(q.keyboard() && q.k.everyday && !q.k.told.bad); }
  { group = "a trial by hand in place of ours"; for (unsigned s : {30u, 300u}) for (Thing x : {Nothing, Charger, Mac}) { Ready r; r.go(100000); r.k.back("asked"); r.k.hand(s); r.k.plugIn(x); r.go(s * 1000 - 2000); CHECK(r.keyboard() && !r.k.everyday && !r.k.handStopped); r.go(70000); CHECK(r.k.port == (x == Mac ? World::Cable : World::Case)); } }
  { group = "cable not known"; Ready r; r.go(100000); r.k.unknown = true; r.go(9000); CHECK(!r.k.looks); r.k.unknown = false; r.go(5000); CHECK(!r.k.looks && r.keyboard()); r.k.unknown = true; r.go(60000); CHECK(r.k.looks == 1 && r.keyboard()); r.go(600000); CHECK(r.k.looks == 1); Ready q(true, Mac); q.k.unknown = true; q.go(200000); CHECK(!q.k.switched); }
  { group = "crash in the first minute"; Ready r; r.go(40000); CHECK(r.keyboard() && r.k.guard == T30C_G_TRYING); r.restart(true); r.go(600000); CHECK(r.k.switched == 1 && !strcmp(r.k.told.why, "crashed-last-time") && r.k.setting == T30C_AUTO && r.k.guard == T30C_G_NONE);
    r.kill(); r.begin(); r.go(100000); CHECK(r.k.switched == 1); r.restart(false); r.go(60000); CHECK(r.k.switched == 2 && r.keyboard()); r.restart(true); r.go(600000); CHECK(r.k.switched == 2 && r.k.setting == T30C_CABLE && r.k.why == "two-crashes"); r.restart(false); r.go(100000); CHECK(r.k.switched == 2); r.k.user(T30C_AUTO); r.go(5000); CHECK(r.keyboard()); }
  { group = "one crash, then good"; Ready r; for (int i = 0; i < 4; i++) { r.go(50000); CHECK(r.keyboard()); r.restart(true); r.go(100000); CHECK(r.k.setting == T30C_AUTO); r.restart(false); r.go(150000); CHECK(r.keyboard() && !r.k.crashes.early); r.restart(false); } }
  { group = "asking helps at once"; Ready r; r.go(40000); r.restart(true); r.go(100000); CHECK(r.k.switched == 1); r.k.user(T30C_AUTO); r.go(5000); CHECK(r.keyboard()); }
  { group = "later crashes"; Ready r; for (int i = 0; i < 3; i++) { r.go(3600000); CHECK(r.keyboard() && r.k.guard == T30C_G_GOOD); r.restart(true); } r.go(100000); CHECK(r.k.switched == 3 && r.k.setting == T30C_CABLE && r.k.why == "three-crashes-in-a-day");
    Ready q; for (int i = 0; i < 8; i++) { q.go(3600000); q.k.day += 11 * 3600 + 1800; q.restart(true); } q.go(100000); CHECK(q.k.setting == T30C_AUTO && q.keyboard()); }
  { group = "not a crash"; Ready r; for (int i = 0; i < 6; i++) { r.go(3600000); r.restart(false); } r.go(60000); CHECK(r.keyboard()); Ready q(true, Mac); for (int i = 0; i < 6; i++) { q.go(600000); q.restart(true); } CHECK(q.k.setting == T30C_AUTO && !q.k.crashes.n);
    Ready p; for (int i = 0; i < 6; i++) { p.go(100000); p.k.put(false); p.go(13000); p.restart(true); p.k.put(true); } CHECK(p.k.setting == T30C_AUTO); }
  { group = "good after a minute"; Ready r; r.k.percent = -1; r.go(89000); CHECK(r.k.guard == T30C_G_TRYING); r.go(5000); CHECK(r.k.guard == T30C_G_GOOD); }
  { group = "too many old devices"; Ready r; r.k.manyOld = true; r.go(600000); CHECK(r.k.port == World::Cable && r.k.switched == 1 && !strcmp(r.k.told.why, "too-many-old-devices") && r.k.told.state == T30C_S_BLOCKED && !r.k.told.bad); r.k.put(false); r.go(1000); r.k.put(true); r.go(100000); CHECK(r.k.switched == 2 && !strcmp(r.k.told.why, "too-many-old-devices")); r.k.user(T30C_AUTO); r.go(9000); CHECK(r.k.switched == 3); r.k.manyOld = false; r.k.put(false); r.go(1000); r.k.put(true); r.go(4000); CHECK(r.keyboard()); }
  { group = "fails while the look still runs"; Ready r; r.go(100000); r.k.plugIn(Charger); while (!r.k.looks) r.once(); r.k.deafBit = true; const unsigned was = r.k.switched; r.go(60000); CHECK(r.k.switched == was + 3 && !strcmp(r.k.told.why, "three-failures")); std::vector<uint64_t> at; for (auto &s : r.k.sent) if (s.second[0] == 'e') at.push_back(s.first); CHECK(at.size() == 4 && at[2] - at[1] >= 2000 && at[3] - at[2] >= 10000); }
  { group = "down in the first minute, again and again"; for (int p : {50, 5, 3, 0}) { Ready r; r.k.percent = p; unsigned ons = 0, row = 0; for (int i = 0; i < 20; i++) { const unsigned was = r.k.switched; r.go(50000); const bool on = r.k.switched > was; ons += on; row = on ? row + 1 : 0; CHECK(row < 2); r.restart(true); } if (p > 5) CHECK(ons == 2 && r.k.setting == T30C_CABLE); else CHECK(ons == 10 && r.k.setting == T30C_AUTO && !r.k.crashes.early); } }
  { group = "killed with a low battery"; Ready r; r.k.percent = 3; r.go(50000); CHECK(r.k.guard == T30C_G_LOW_TRYING); r.kill(); r.begin(); r.go(1000); CHECK(r.k.guard == T30C_G_LOW_TRYING); r.go(70000); CHECK(r.k.guard == T30C_G_LOW); r.kill(); r.begin(); r.go(20000); CHECK(r.k.guard == T30C_G_LOW && r.keyboard()); r.k.percent = 50; r.go(40000); CHECK(r.k.guard == T30C_G_GOOD); }
  { group = "a stop that does nothing"; Ready r; r.go(100000); r.k.deafStop = true; r.k.plugIn(Mac); r.go(8000); CHECK(!r.keyboard() && r.k.count("stop") <= 3 && r.k.told.answer == T30C_COMPUTER); r.go(9000); CHECK(r.k.port == World::Cable); }
  { group = "switching back goes wrong"; Ready r; r.go(50000); r.k.put(false); r.go(5000); CHECK(r.k.guard != T30C_G_NONE); }
  for (int p : {-1, 4, 8, 9, 60}) { group = "empty in the first minute, then charged or not"; Ready r; r.k.percent = 4; r.go(40000); CHECK(r.keyboard() && r.k.guard == T30C_G_LOW_TRYING); r.k.percent = p; r.restart(true); r.go(200000); CHECK(r.keyboard() == (p > 8) && !r.k.crashes.n && !r.k.crashes.early && r.k.setting == T30C_AUTO); r.restart(false); r.go(120000); CHECK(r.keyboard()); }
  { group = "empty battery"; Ready r; for (int i = 0; i < 5; i++) { r.k.percent = i % 2 ? 3 : 20; r.go(45000); r.k.percent = 2; r.go(i > 2 ? 300000 : 61000); CHECK(r.keyboard() && r.k.guard == T30C_G_LOW); r.restart(true); } r.k.percent = 40; r.go(200000); CHECK(r.keyboard() && !r.k.crashes.n && !r.k.crashes.early && r.k.guard == T30C_G_GOOD); }
  { group = "disk full"; Ready r; r.k.diskGood = false; r.go(100000); CHECK(!r.k.switched); r.k.diskGood = true; r.go(70000); CHECK(r.keyboard()); r.go(100000); r.k.put(false); r.go(20000); r.k.diskGood = false; r.k.put(true); r.go(3000); CHECK(r.keyboard()); }
  { group = "end in a look"; Ready r; r.go(100000); r.k.plugIn(Charger); while (r.k.port != World::Looking) r.once(); r.go(200); r.end(); CHECK(r.k.count("stop") == 1 && r.k.port == World::Cable && r.k.guard == T30C_G_NONE); }
  { group = "killed, back, ended at once"; Ready r; r.go(50000); r.kill(); r.begin(); r.end(); CHECK(r.k.guard == T30C_G_NONE); r.restart(true); r.go(50000); CHECK(r.keyboard()); }
  { group = "a crash and a full disk"; Ready r; r.go(40000); r.kill(); r.k.restart(); r.k.diskGood = false; r.begin(); r.go(100000); CHECK(r.k.switched == 1 && r.k.guard == T30C_G_TRYING); r.k.diskGood = true; r.go(20000); CHECK(r.k.guard == T30C_G_NONE && r.k.crashes.early == 1); r.restart(false); r.go(50000); CHECK(r.keyboard()); }
  { group = "end before anything"; Run r; r.begin(); r.end(); CHECK(r.k.sent.empty()); }
  { group = "the line"; t30c_line l; const char *good = "v1 seq=5 case=1 cable=unknown plug=3 setups=2 resets=1 port=looking left-ms=900 quiet-ms=12 proved=1 cut=0 last=told fails=2 backfeed=1 more=x";
    CHECK(t30c_parse(good, &l) && l.seq == 5 && l.there && l.cable == T30C_NOT_KNOWN && l.plug == 3 && l.setups == 2 && l.resets == 1 && l.port == T30C_P_LOOKING && l.left == 900 && l.quiet == 12 && l.proved && !l.cut && !strcmp(l.last, "told") && l.fails == 2 && l.backfeed);
    const std::string g = good; for (const char *f : {"seq", "case", "cable", "plug", "setups", "resets", "port", "left-ms", "quiet-ms", "proved", "cut", "last", "fails", "backfeed"}) { const size_t at = g.find(std::string(" ") + f + "="), to = g.find(' ', at + 1); CHECK(!t30c_parse((g.substr(0, at) + g.substr(to)).c_str(), &l)); CHECK(!t30c_parse((g.substr(0, g.find('=', at) + 1) + g.substr(to)).c_str(), &l)); }
    for (const char *b : {"", "v1", "v2 seq=1", "v1 seq=5 case=2 cable=0"}) CHECK(!t30c_parse(b, &l)); std::string s = g; s.replace(s.find("case=1"), 6, "case=2"); CHECK(!t30c_parse(s.c_str(), &l)); s = g; s.replace(s.find("port=looking"), 12, "port=lookin"); CHECK(!t30c_parse(s.c_str(), &l)); }
}

static void days(uint64_t seed, unsigned n)
{
  group = "days"; unsigned long long looks = 0, switched = 0, restarts = 0, kills = 0, settled = 0;
  for (unsigned d = 0; d < n; d++) {
    Ready r; World &k = r.k; k.seed = seed * 1000003 + d * 7919 + 1; k.rawCase = k.there = k.one(2);
    const bool calm = d % 4 == 0;      // a quarter of the days without faults: there the strict rules hold
    for (uint64_t end = 30000 + 24ull * 60 * 15 * 1000, used = 0; used < end;) {      // six hours each
      const uint64_t t = k.t; const int b = k.boot;
      switch (k.in(0, 15)) {
        case 0: case 1: k.put(!k.rawCase); break;
        case 2: case 3: k.plugIn(Charger); break;
        case 4: case 5: k.macReset = k.in(50, 2500); k.macSetup = k.macReset + k.in(50, 4500); k.plugIn(Mac); break;
        case 6: case 7: k.plugIn(Nothing); break;
        case 8: if (k.one(3)) k.user((t30c_setting)k.in(0, 2)); else k.user(T30C_AUTO); break;
        case 9: if (!calm && r.alive) k.killIn = (int)k.in(0, 30); break;
        case 10: if (k.one(3)) { restarts++; const bool hard = !calm && k.one(2); r.restart(hard); } break;
        case 11: if (!calm) { k.refuseOdds = k.one(2) ? (unsigned)k.in(1, 6) : 0; k.lateOdds = k.one(2) ? 3 : 0; k.garbageOdds = k.one(3) ? 4 : 0; k.sleepOdds = k.one(3) ? 2000 : 0; } break;
        case 12: if (!calm) { k.noCase = k.one(3); k.manyOld = k.one(8); k.deafBit = k.one(8); k.loseOdds = k.one(3) ? 3000 : 0; } break;
        case 13: if (!calm) { k.unknown = k.one(3); k.diskGood = !k.one(4); if (k.one(20)) k.cut = true; } break;
        case 14: if (k.port == World::Cable && k.there && k.t > 20000) k.hand((unsigned)k.in(10, 300)); break;
        case 15: if (!calm && k.one(8) && k.port == World::Case && k.everyday) { k.backfeed = true; k.proved = false; k.back("voltage"); } else if (!k.backfeed) k.proof = true; break;
      }
      for (uint64_t to = k.t + k.in(50, k.one(3) ? 200000 : 9000); k.t < to;) {
        if (k.one(40)) k.typed = k.t; r.once(); checks++;
        if (k.missing || k.handStopped) fail("a trial by hand was stopped", __LINE__), k.handStopped = 0;
        if (k.badGuard) fail("keyboard without the guard file", __LINE__), k.badGuard = false;
        if (k.badStart) fail("keyboard that nobody may have", __LINE__), k.badStart = false;
        if (k.badTyping && calm) fail("a look in the middle of typing", __LINE__), k.badTyping = false;
        if (!r.alive) { kills++; r.go(k.in(0, 15000)); if (k.one(6)) { r.go(62000); CHECK(k.port != World::Case || !k.everyday); } r.begin(); }
      }
      if (calm) { CHECK(!k.lapsed); CHECK(r.c.bad == 0); }
      if (k.one(6)) {      // all faults end, then what must be must be
        k.refuseOdds = k.lateOdds = k.loseOdds = k.garbageOdds = k.sleepOdds = 0; k.noCase = k.manyOld = k.deafBit = k.unknown = false; k.diskGood = true; k.killIn = -1; if (k.port != World::Cable && !k.everyday) k.back("asked");
        const bool fresh = k.one(2) && k.there && k.rawCase; if (fresh) { k.put(false); r.go(1000); k.put(true); }      // the case off once: no failure counts any more
        r.go(k.t < 60000 ? 130000 : 75000); settled++;
        const bool may = k.there && !k.cut && !k.backfeed && k.proof && k.setting != T30C_CABLE && !(k.crashes.skip && k.skipBoot == k.boot), win = k.setting == T30C_KEYBOARD && k.settingBoot == k.boot, mac = k.thing == Mac;
        if (!may || (mac && !win && k.setups)) CHECK(k.port == World::Cable);
        if (may && fresh && (!mac || win)) { CHECK(k.port == World::Case && k.everyday); CHECK(k.guard != T30C_G_NONE && k.guardBoot == k.boot); }
        if (!k.there || k.setting == T30C_CABLE) CHECK(k.guard == T30C_G_NONE);
        if (k.backfeed) CHECK(!k.proof);
      }
      used += k.boot == b && k.t > t ? k.t - t : 60000;
    }
    looks += k.looks; switched += k.switched;
  }
  printf("days %llu: %u days of 6 h, keyboard on %llu times, %llu looks, %llu restarts, %llu times killed, settled %llu times; %ld checks, %ld wrong\n", (unsigned long long)seed, n, switched, looks, restarts, kills, settled, checks, wrong);
}
int main(int argc, char **argv)
{
  setvbuf(stdout, nullptr, _IOLBF, 0);
  if (argc > 3 && !strcmp(argv[1], "days")) days(strtoull(argv[2], nullptr, 10), (unsigned)atoi(argv[3])); else { rules(); printf("rules: %ld checks, %ld wrong\n", checks, wrong); }
  return wrong != 0;
}
