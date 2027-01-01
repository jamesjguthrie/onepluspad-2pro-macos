// SPDX-License-Identifier: BSD-2-Clause-Patent
// test.cpp   the Wi-Fi service's tests, on a Mac, without the tablet (build.sh test runs all):
//   test rules            each sentence of work/wifi/stage6/CONTRACT.md's service part, one after the other, against an invented driver and an invented clock
//   test days SEED N      N invented days with everything going wrong at any moment; the invariants are checked all the time
//   test live DIR BINARY  the real binary in its dry mode, in DIR: signals, children, files, log rotation. This program is then also the invented driver, supplicant, ipconfig, ping
#include "t30wifid.h"
#include <fcntl.h>
#include <libproc.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>
#include <functional>
#include <string>
#include <vector>

static long checks, wrong;
static const char *group = "";
static std::function<void()> tellMore;
static void fail(const char *what, int line) { if (++wrong <= 15) { printf("  WRONG (%s, line %d): %s\n", group, line, what); if (tellMore) tellMore(); } }
#define CHECK(X) do { checks++; if (!(X)) fail(#X, __LINE__); } while (0)

struct Killed {}; struct Froze {};
struct World {
  // chance
  uint64_t seed = 1;
  uint64_t chance() { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return seed; }
  uint64_t in(uint64_t a, uint64_t b) { return a + chance() % (b - a + 1); }
  bool one(uint32_t of) { return of && chance() % of == 0; }      // 0: never

  // the driver, after the contract and T30Conn.cpp's refusals
  t30w_radio st = T30W_R_OFF; bool memory = false, chip = false, there = true;      // there: this kernel has the new part
  uint64_t t = 1000, offAt = 0, keysAt = 0, busyUntil = 0; int mins = 120, boot = 1;
  uint64_t gen = 0, lost = 0, reason = 0, inBase = 0, inAt = 0; bool stalled = false, quiet = false;      // stalled: dead; quiet: nobody sends anything, but the router answers
  bool network = true, protection = true, rightPassword = true, refuses = false, shut = false;      // shut: it says ready and yet takes no 6
  uint32_t busyOdds = 0, faultOdds = 0, freezeOdds = 0, stuckOdds = 0;
  // the rest of the tablet
  bool want = false, stored = true, address = true, router = true, routerAnswers = true, readable = true, diskGood = true, supplicantStarts = true;
  uint64_t stamp = 1, profile = 7; int temperature = 2500, trying = 0, childIs = 0; t30w_memory saved = {}; int savedBoot = 0;
  // what was seen
  std::vector<std::pair<uint64_t, int>> sent; bool keep = true; uint64_t commands = 0, count[12] = {}, lines = 0, published = 0, commandTime = 0, dhcps = 0, pinged = 0, childStarts = 0; int refusedLast = -1, killIn = -1;
  bool powered3 = false; bool guardAtCommand = true;
  t30w_status told = {}; std::string last, said;
  std::function<void(int)> before;

  static World &w(void *p) { World &a = *static_cast<World *>(p); if (a.killIn >= 0 && a.killIn-- == 0) throw Killed(); return a; }
  uint64_t input() const { return st == T30W_R_CONNECTED && !stalled && !quiet ? inBase + (t - inAt) / 700 : inBase; }
  void fixInput() { inBase = input(); inAt = t; }
  bool comingUp = false;                                                  // from 3 until a connection has held for a minute: in it a freeze must be remembered
  uint64_t heldAt = 0, panicAt = 0; uint32_t panicOdds = 0;                // heldAt: then it has held; panicAt: the connection brings macOS down before that
  void set(t30w_radio s) { fixInput(); st = s; keysAt = heldAt = panicAt = 0; if (s == T30W_R_CONNECTED && comingUp) { heldAt = t + 60000; if (one(panicOdds)) panicAt = t + in(0, 59000); } }
  void end(uint64_t why) { set(T30W_R_READY); lost++; reason = why; }      // the network went
  void broke() { const bool up = st >= T30W_R_ASSOCIATED; set(T30W_R_OFF); chip = false; offAt = 0; if (up) lost++, reason = 0; }
  void pass(uint64_t ms)
  {
    const uint64_t to = t + ms;
    for (;;) {
      uint64_t next = to; if (offAt) next = std::min(next, offAt); if (keysAt) next = std::min(next, keysAt); if (heldAt) next = std::min(next, heldAt); if (panicAt) next = std::min(next, panicAt);
      t = std::max(t, next);
      if (panicAt && t >= panicAt) { panicAt = 0; throw Froze(); }
      if (heldAt && t >= heldAt) { heldAt = 0; comingUp = false; continue; }
      if (keysAt && t >= keysAt) { if (rightPassword) set(T30W_R_CONNECTED); else end(15); continue; }
      if (offAt && t >= offAt) { if (st >= T30W_R_ASSOCIATED) expired++; set(T30W_R_OFF); offAt = 0; continue; }
      break;
    }
  }
  uint64_t expired = 0, stuckAt = 0;                                       // stuckAt: 0 failed the last time; it is asked again only after a pause of up to a minute
  bool stuck() const { return stuckAt && t - stuckAt < 62000; }
  void meetSupplicant() { if (st == T30W_R_ASSOCIATED && childIs && !keysAt) keysAt = t + (rightPassword ? 800 : 4000); }

  int obey(int what)
  {
    if (what == 8) { if (st < T30W_R_ASSOCIATED) return EPERM; offAt = t + uint64_t(mins) * 60000; return 0; }
    static const uint32_t takes[] = { 130, 200, 130, 1200, 2400, 5000, 3500, 30 };
    if (t < busyUntil) { pass(500); return -EBUSY; }
    if (one(busyOdds)) { pass(500); return -EBUSY; }
    if (what == 4 && st < T30W_R_RADIO) return EPERM;
    if (what == 4 && st > T30W_R_RADIO) return EBUSY;
    if (what >= 5 && what <= 7 && st < T30W_R_FIRMWARE) return EPERM;
    if (what == 7 && st == T30W_R_FIRMWARE) return EPERM;
    if (what == 5 && st > T30W_R_READY) return EBUSY;
    if (what == 6 && (st != T30W_R_READY || shut)) return EPERM;
    if (st != T30W_R_OFF && (what == 11 || what == 2 || what == 3)) return EBUSY;
    if (what == 3 && !(memory && chip)) return EPERM;
    if (what == 2 && !memory) return EPERM;
    if (what == 6 && !stored) return ENOENT;
    const uint64_t ms = what == 11 ? (one(2) ? 600 : 20600) : takes[what]; commandTime += ms;
    if (what >= 2 && what <= 6 && (what < 6 || comingUp) && one(freezeOdds)) { pass(ms / 2); throw Froze(); }
    const bool bad = what && one(faultOdds);
    if (what == 0 && one(stuckOdds)) { pass(ms); stuckAt = t; return EIO; }
    const uint64_t timer = offAt; offAt = 0; pass(ms); offAt = timer;      // the command holds the driver's lock
    if (bad) { if (what == 11) { memory = chip = false; return EIO; } broke(); return EIO; }
    switch (what) {
      case 0: set(T30W_R_OFF); offAt = 0; break;
      case 11: memory = true; chip = false; break;
      case 2: chip = true; break;
      case 3: set(T30W_R_RADIO); comingUp = true; offAt = t + 300000; break;
      case 4: set(T30W_R_FIRMWARE); offAt = t + 300000; break;
      case 5: set(T30W_R_READY); offAt = t + 300000; break;
      case 6:
        offAt = t + 300000;
        if (!network) return ENETUNREACH;
        if (!protection) return EPROTONOSUPPORT;
        if (refuses) return ECONNREFUSED;
        set(T30W_R_ASSOCIATED); gen++; offAt = t + uint64_t(mins) * 60000; meetSupplicant(); break;
      case 7: set(T30W_R_READY); offAt = t + 300000; break;
    }
    return 0;
  }
  int command(int what)
  {
    if (before) before(what);
    commands++; count[what]++; if (keep) sent.push_back({ t, what });
    if (what && what != 8 && what != 6 && what != 7) guardAtCommand = guardAtCommand && trying == boot;
    int e = obey(what);
    if (e == EPERM || e == EBUSY) { if (refusedLast == what) fail("a command was refused twice in a row", __LINE__); refusedLast = what; checks++; }
    else if (!e || e == EIO) refusedLast = -1;
    return e < 0 ? -e : e;
  }
  static char *number(char *p, const char *key, uint64_t v) { while (*key) *p++ = *key++; char b[24]; int n = 0; do b[n++] = char('0' + v % 10); while (v /= 10); while (n) *p++ = b[--n]; return p; }
  bool link(char *to, size_t size)
  {
    static const char *const name[] = { "off", "radio", "firmware", "ready", "associated", "connected" };
    if (!there || size < 220) return false;
    char *p = to; memcpy(p, "v1 ", 3); p += 3; for (const char *n = name[st]; *n;) *p++ = *n++;
    p = number(p, " gen=", gen); p = number(p, " lost=", lost); p = number(p, " reason=", reason); p = number(p, " in=", input());
    const char *mid = " out=7 freed=7 dropped=0 undec=0 nack=0 chan=44 dbm=-45"; while (*mid) *p++ = *mid++;
    p = number(p, " left=", offAt > t ? (offAt - t) / 1000 : 0); p = number(p, " busy=", t < busyUntil); *p = 0;
    return true;
  }
  t30w_sys sys()
  {
    t30w_sys s = {}; s.me = this;
    s.now = [](void *m) { return static_cast<World *>(m)->t; };
    s.link = [](void *m, char *to, size_t n) { return w(m).link(to, n); };
    s.command = [](void *m, int c) { return w(m).command(c); };
    s.minutes = [](void *m, int v) { w(m).mins = v; };
    s.wanted = [](void *m, uint64_t *stamp, uint64_t *network) { World &a = w(m); *stamp = a.stamp ^ a.profile << 32; *network = a.stored ? a.profile : 0; return a.want; };
    s.guard = [](void *m) { World &a = w(m); return !a.trying ? 0 : a.trying < 0 ? 3 : a.trying == a.boot ? 1 : 2; };
    s.guardSet = [](void *m) { World &a = w(m); if (a.diskGood) a.trying = a.boot; a.pass(20); return a.diskGood; };
    s.guardClear = [](void *m) { w(m).trying = 0; };
    s.guardEnded = [](void *m) { w(m).trying = -1; };
    s.load = [](void *m, t30w_memory *to) { World &a = w(m); *to = a.savedBoot == a.boot ? a.saved : t30w_memory{}; };
    s.save = [](void *m, const t30w_memory *from) { World &a = w(m); a.saved = *from; a.savedBoot = a.boot; };
    s.child = [](void *m) { return w(m).childIs; };
    s.childStart = [](void *m) { World &a = w(m); a.childStarts++; a.childIs = a.supplicantStarts ? 1 : 0; a.meetSupplicant(); return a.supplicantStarts; };
    s.childStop = [](void *m) { World &a = w(m); a.childIs = 0; };
    s.address = [](void *m) { World &a = w(m); return a.address && a.st == T30W_R_CONNECTED; };
    s.dhcp = [](void *m) { w(m).dhcps++; };
    s.ping = [](void *m) { World &a = w(m); a.pinged++; if (!a.router) return -1; if (a.routerAnswers && !a.stalled) return 1; a.pass(1000); return 0; };
    s.temperature = [](void *m, int *v) { World &a = w(m); *v = a.temperature; return a.readable; };
    s.publish = [](void *m, const t30w_status *s) { World &a = w(m); a.published++; a.told = *s; };
    s.log = [](void *m, const char *line) { World &a = w(m); a.lines++; if (a.keep) { a.last = line; a.said += std::string(line) + "\n"; } };
    return s;
  }
};

// ---- the sentences of the contract ----
struct Case : World {
  t30w s; uint32_t wait = 0;
  explicit Case(const char *name, bool on = true, uint64_t after = 120000) { group = name; want = on; t30w_sys y = sys(); t30w_init(&s, &y, after); }
  void begin() { t30w_sys y = sys(); t30w_init(&s, &y, 120000); }      // the service anew
  void restart(bool atWork = false) { t30w_end(&s, atWork); hard(); }
  void hard() { boot++; t = 1000; st = T30W_R_OFF; memory = chip = false; offAt = keysAt = busyUntil = heldAt = panicAt = 0; comingUp = false; gen = lost = reason = 0; childIs = 0; inBase = inAt = stuckAt = 0; mins = 120; sent.clear(); begin(); }
  void go(uint64_t ms) { const uint64_t end = t + ms; while (t < end) { const uint32_t n = t30w_tick(&s); pass(std::min<uint64_t>(n, end > t ? end - t : 0)); } }
  bool until(std::function<bool()> f, uint64_t most) { const uint64_t end = t + most; while (t < end) { if (f()) return true; pass(t30w_tick(&s)); } return f(); }
  bool connect() { return until([&] { return st == T30W_R_CONNECTED && told.state == T30W_CONNECTED; }, 400000); }
  void user(bool on) { want = on; stamp++; }
  std::string order() const { std::string o; for (auto &c : sent) if (c.second != 8) o += std::to_string(c.second) + " "; return o; }
  std::vector<uint64_t> times(int what) const { std::vector<uint64_t> v; for (auto &c : sent) if (c.second == what) v.push_back(c.first); return v; }
  bool state(t30w_state x) const { return told.state == x; }
};

static void rules()
{
  { Case c("start"); c.go(119000); CHECK(c.sent.empty()); CHECK(c.state(T30W_WAITING)); CHECK(c.told.next == 120000);
    CHECK(c.connect()); CHECK(c.order() == "11 2 3 4 5 6 "); CHECK(c.sent[0].first < 122000); CHECK(c.guardAtCommand); CHECK(c.trying); CHECK(c.mins == 20); CHECK(c.childStarts == 1);
    CHECK(c.told.address); c.go(3600000); CHECK(!c.trying); CHECK(c.order() == "11 2 3 4 5 6 "); const auto e = c.times(8); CHECK(e.size() >= 12 && e.size() <= 14); for (size_t i = 1; i < e.size(); i++) CHECK(e[i] - e[i - 1] >= 299000 && e[i] - e[i - 1] <= 302000);
    c.user(false); c.go(2000); CHECK(c.st == T30W_R_OFF); c.go(1000); CHECK(c.state(T30W_OFF)); CHECK(!c.told.want); CHECK(!c.childIs); c.go(3600000); CHECK(c.order() == "11 2 3 4 5 6 0 ");
    c.sent.clear(); c.user(true); CHECK(c.connect()); CHECK(c.order() == "2 3 4 5 6 "); }      // 11 once per start of macOS
  { Case c("start argument", true, 5000); c.go(8000); CHECK(!c.sent.empty() && c.sent[0].first >= 5000); }
  { Case c("not wanted", false); c.go(1000000); CHECK(c.sent.empty()); CHECK(c.state(T30W_OFF)); c.st = T30W_R_READY; c.go(2000); CHECK(c.st == T30W_R_OFF); }      // off, not only disconnected
  { Case c("no kernel part"); c.there = false; c.go(300000); CHECK(c.sent.empty() && c.state(T30W_TROUBLE)); }
  { Case c("no network stored"); c.stored = false; c.go(300000); CHECK(c.sent.empty() && c.state(T30W_TROUBLE)); c.stored = true; c.profile++; CHECK(c.connect()); }

  { Case c("freeze guard"); c.freezeOdds = 1; bool froze = false; try { c.go(300000); } catch (Froze &) { froze = true; } CHECK(froze && c.trying == 1); c.freezeOdds = 0; c.hard();
    c.go(3600000); CHECK(c.sent.empty()); CHECK(c.state(T30W_FROZEN)); c.restart(); c.go(3600000); CHECK(c.sent.empty()); CHECK(c.state(T30W_FROZEN));      // also at the start after that
    c.user(false); c.go(5000); CHECK(c.trying && c.state(T30W_OFF)); c.trying = 0; c.user(true);      // what `t30wifi on` does
    CHECK(c.connect()); c.go(62000); c.hard(); CHECK(c.connect()); }      // connected for a minute: no guard, so a panic later does not keep Wi-Fi away
  { Case c("guard, panic just after the link"); CHECK(c.connect()); c.go(5000); c.hard(); c.go(3600000); CHECK(c.sent.empty()); CHECK(c.state(T30W_FROZEN)); }      // else: start, connect, panic, without end
  { Case c("guard, a minute"); CHECK(c.connect()); const uint64_t from = c.t; CHECK(c.until([&] { return !c.trying; }, 70000)); CHECK(c.t - from >= 57000 && c.t - from <= 62000); }
  { Case c("guard, lost within the minute"); bool six = true; c.before = [&](int what) { if (what == 6) six = six && c.trying == c.boot; }; CHECK(c.connect()); c.go(20000); CHECK(c.trying); c.network = false; c.end(4); c.go(1000); CHECK(!c.trying); c.go(400000); CHECK(!c.trying);      // it only waits
    CHECK(c.count[6] > 4); c.network = true; CHECK(c.connect()); CHECK(six && c.trying); c.go(62000); CHECK(!c.trying); c.end(4); six = true; c.before = [&](int what) { if (what == 6) six = !c.trying; }; CHECK(c.connect()); CHECK(six && !c.trying); }
  { Case c("guard, power gone while the network is away"); c.network = false; c.go(3600000); CHECK(c.state(T30W_LOST)); CHECK(!c.trying); c.hard(); c.network = true; CHECK(c.connect()); }
  { Case c("guard, no keys"); c.supplicantStarts = true; c.until([&] { return c.st == T30W_R_ASSOCIATED; }, 300000); c.keysAt = 0; CHECK(c.trying); CHECK(c.until([&] { return c.st == T30W_R_READY; }, 30000)); CHECK(!c.trying); }
  { Case c("ended while a command was at work"); c.until([&] { return c.st == T30W_R_RADIO; }, 200000); CHECK(c.trying == 1); c.restart(true); CHECK(c.trying == -1); c.said.clear(); c.go(1000); CHECK(c.said.find("was at work") != std::string::npos); CHECK(!c.trying); CHECK(c.connect());
    c.restart(true); CHECK(c.connect()); c.go(62000); c.restart(true); CHECK(!c.trying); }
  { Case c("guard, clean restart"); c.until([&] { return c.st == T30W_R_FIRMWARE; }, 300000); CHECK(c.trying); c.restart(); c.network = true; CHECK(c.connect()); }
  { Case c("guard, service killed"); c.until([&] { return c.st == T30W_R_READY; }, 300000); CHECK(c.trying); c.sent.clear(); c.begin(); CHECK(c.connect()); CHECK(c.order() == "6 "); c.begin(); c.go(62000); CHECK(!c.trying); }
  { Case c("guard, disk full"); c.diskGood = false; c.go(400000); CHECK(c.sent.empty() && c.state(T30W_TROUBLE)); c.diskGood = true; CHECK(c.connect()); }
  { Case c("guard, off"); c.until([&] { return c.st == T30W_R_RADIO; }, 200000); CHECK(c.trying); c.user(false); c.go(3000); CHECK(!c.trying && c.st == T30W_R_OFF); }

  { Case c("supplicant"); c.childIs = 2; CHECK(c.connect()); CHECK(c.childIs == 1 && c.childStarts == 1); CHECK(c.until([&] { return !c.sent.empty() && c.sent.back().second != 6; }, 10000));
    c.childIs = 0; c.go(5000); CHECK(c.childIs == 1); c.go(100000);
    c.childStarts = 0; for (int i = 0; i < 3600; i++) { c.childIs = 0; c.go(1000); } CHECK(c.childStarts > 30 && c.childStarts < 100); }      // it dies at once: slower and slower
  { Case c("lost"); CHECK(c.connect()); c.go(61000); c.network = false; c.sent.clear(); c.end(4); uint64_t from = c.t; c.go(1500000); const auto six = c.times(6); static const uint64_t p[] = { 2, 5, 10, 20, 40, 60, 120, 280, 280 };
    CHECK(six.size() >= 9); for (size_t i = 0; i < 9 && i < six.size(); i++) { CHECK(six[i] - from >= p[i] * 1000 - (i > 6 ? 1600 : 100)); CHECK(six[i] - from <= p[i] * 1000 + (i > 6 ? 20600 : 1600)); from = six[i] + 3500; }
    CHECK(c.order().find_first_not_of("6 ") == std::string::npos); CHECK(c.state(T30W_LOST)); CHECK(!strcmp(c.told.why, "not-heard")); CHECK(c.told.next > c.t);      // the driver's 5-minute timer never came first
    c.network = true; CHECK(c.connect()); c.go(30000); c.sent.clear(); c.end(1); from = c.t; c.go(100000); CHECK(c.times(6).empty()); CHECK(c.connect());      // connected for 30 s only: the pauses go on
    c.go(61000); c.sent.clear(); c.end(1); from = c.t; c.go(5000); CHECK(c.times(6).size() == 1 && c.times(6)[0] - from >= 2000); }
  { Case c("password"); c.rightPassword = false; c.until([&] { return c.state(T30W_PASSWORD); }, 1000000); CHECK(c.state(T30W_PASSWORD)); CHECK(c.count[6] == 3); CHECK(c.st == T30W_R_OFF); c.sent.clear(); c.go(7200000); CHECK(c.sent.empty());
    c.begin(); c.go(100000); CHECK(c.sent.empty()); c.rightPassword = true; c.profile++; CHECK(c.connect());
    c.rightPassword = false; c.profile++; CHECK(c.until([&] { return c.state(T30W_PASSWORD); }, 1000000)); }      // that the one before was right says nothing of the new one
  // 15 also comes when a message gets lost at the edge of the range. Not in a row: not the password
  { Case c("reason 15 and not heard in turn"); c.rightPassword = false; for (int i = 0; i < 5; i++) { const uint64_t l = c.lost; CHECK(c.until([&] { return c.lost > l; }, 1000000)); c.network = false; const uint64_t n = c.count[6]; CHECK(c.until([&] { return c.count[6] > n; }, 1000000)); c.pass(t30w_tick(&c.s)); c.network = true; CHECK(!c.state(T30W_PASSWORD)); }
    c.rightPassword = true; CHECK(c.connect()); }
  for (int kind = 0; kind < 2; kind++) { Case c("refused in between"); c.rightPassword = false; for (int i = 0; i < 4; i++) { const uint64_t l = c.lost; CHECK(c.until([&] { return c.lost > l; }, 1000000)); (kind ? c.protection = false : c.refuses = true); const uint64_t n = c.count[6]; CHECK(c.until([&] { return c.count[6] > n; }, 1000000)); c.pass(t30w_tick(&c.s)); c.protection = true; c.refuses = false; } CHECK(!c.state(T30W_PASSWORD)); }
  // in a row, but the password was right once: slowly, never for good; also over a restart of the service and an off
  for (int how = 0; how < 3; how++) { Case c("a password that was right"); CHECK(c.connect()); c.go(3600000); if (how == 1) c.begin(); if (how == 2) { c.user(false); c.go(5000); c.user(true); CHECK(c.connect()); c.go(61000); } c.sent.clear(); c.rightPassword = false; c.end(4); c.go(7200000); CHECK(!c.state(T30W_PASSWORD)); CHECK(c.told.want && !strcmp(c.told.why, "keys"));
    const auto six = c.times(6); CHECK(six.size() > 15 && six.size() < 30); for (size_t i = 4; i < six.size(); i++) CHECK(six[i] - six[i - 1] > 270000); c.rightPassword = true; CHECK(c.connect()); }
  { Case c("reason 15 between good ones"); c.connect(); for (int i = 0; i < 6; i++) { c.end(15); CHECK(c.until([&] { return c.st == T30W_R_CONNECTED; }, 330000)); c.go(3000); } CHECK(c.state(T30W_CONNECTED)); }
  { Case c("no keys"); c.supplicantStarts = true; c.connect(); c.go(61000); c.end(4); c.until([&] { return c.st == T30W_R_ASSOCIATED; }, 10000); c.keysAt = 0; c.sent.clear(); c.go(23000); CHECK(c.order().substr(0, 2) == "7 "); CHECK(c.connect()); }

  { Case c("faults"); CHECK(c.connect()); c.go(100000); const uint64_t from = c.sent[0].first; c.sent.clear(); c.faultOdds = 1; c.broke(); c.go(1500000); auto two = c.times(2); CHECK(two.size() == 2);      // with the first one three in 30 minutes
    CHECK(c.state(T30W_TROUBLE)); CHECK(c.told.next); c.go(7200000); two = c.times(2); CHECK(two.size() >= 5 && two.size() <= 7); for (size_t i = 3; i < two.size(); i++) CHECK(two[i] - two[i - 1] >= 1800000 && two[i] - two[i - 1] < 1810000); CHECK(two[2] - from >= 1800000);
    c.faultOdds = 0; CHECK(c.until([&] { return c.state(T30W_CONNECTED); }, 1900000)); c.go(3600000); c.sent.clear(); c.broke(); CHECK(c.connect()); CHECK(c.order() == "2 3 4 5 6 "); }
  { Case c("faults, service killed each time"); c.faultOdds = 1; for (int i = 0; i < 200; i++) { c.go(60000); c.begin(); } CHECK(c.count[11] <= 3 + 200 / 30 + 1); }
  { Case c("on again after faults"); c.faultOdds = 1; c.go(1000000); CHECK(c.state(T30W_TROUBLE)); c.faultOdds = 0; c.stamp++; CHECK(c.connect()); }
  { Case c("off by itself while ready"); c.network = false; c.go(150000); c.offAt = 0; c.sent.clear(); c.st = T30W_R_OFF; c.network = true; CHECK(c.connect()); CHECK(c.order() == "2 3 4 5 6 "); CHECK(c.s.memory.n == 2); }
  { Case c("ready, but 6 is refused"); c.shut = true; c.go(300000); CHECK(c.count[6] == 3 && c.count[0] == 3); }      // off and a whole start-up, three times, not 6 again and again
  { Case c("busy"); c.busyUntil = 200000; c.go(195000); CHECK(c.sent.empty()); CHECK(c.connect()); }
  { Case c("not off"); c.connect(); c.stuckOdds = 1; c.user(false); c.go(100000); CHECK(c.count[0] >= 3 && c.count[0] <= 6); CHECK(c.state(T30W_TROUBLE)); c.stuckOdds = 0; c.go(61000); CHECK(c.state(T30W_OFF) && c.st == T30W_R_OFF); }

  { Case c("silent"); c.connect(); c.go(100000); c.fixInput(); c.stalled = true; c.sent.clear(); c.pinged = 0; const uint64_t from = c.t; CHECK(c.until([&] { return !c.times(7).empty(); }, 100000)); CHECK(c.times(7).at(0) - from >= 60000 && c.times(7).at(0) - from < 70000); CHECK(c.pinged == 3);
    c.go(5000); CHECK(!c.times(6).empty() && c.times(6)[0] - c.times(7)[0] < 1500); c.go(1000000); const auto seven = c.times(7); CHECK(seven.size() >= 3); for (size_t i = 1; i < seven.size(); i++) CHECK(seven[i] - seven[i - 1] >= 300000 && seven[i] - seven[i - 1] < 310000); CHECK(c.count[3] == 1); }
  { Case c("quiet, router answers"); c.connect(); c.fixInput(); c.quiet = true; c.go(1000000); CHECK(!c.count[7]); CHECK(c.pinged >= 10 && c.pinged < 20); }
  { Case c("quiet, no router"); c.connect(); c.fixInput(); c.stalled = true; c.router = false; c.go(1000000); CHECK(!c.count[7]); CHECK(c.pinged < 40); }

  { Case c("heat"); c.connect(); c.temperature = 4499; c.go(60000); CHECK(c.state(T30W_CONNECTED)); c.temperature = 4500; c.go(12000); CHECK(c.st == T30W_R_OFF); c.go(1000); CHECK(c.state(T30W_TOO_HOT)); c.temperature = 4000; c.go(60000); CHECK(c.state(T30W_TOO_HOT) && c.st == T30W_R_OFF);
    c.readable = false; c.go(300000); CHECK(c.state(T30W_TOO_HOT)); c.readable = true; c.temperature = 3999; CHECK(c.connect()); }
  { Case c("heat, the service anew"); c.connect(); c.temperature = 4600; c.go(12000); CHECK(c.state(T30W_TOO_HOT)); c.temperature = 4400; c.go(30000); t30w_end(&c.s, false); c.begin(); c.sent.clear(); c.go(600000); CHECK(c.state(T30W_TOO_HOT) && c.sent.empty());
    c.readable = false; c.begin(); c.go(500000); CHECK(c.state(T30W_TOO_HOT) && c.sent.empty()); c.readable = true; c.temperature = 3999; CHECK(c.connect()); c.temperature = 4400; c.begin(); c.go(60000); CHECK(c.state(T30W_CONNECTED)); }
  { Case c("another network while connected"); c.connect(); c.go(100000); c.sent.clear(); c.stamp++; c.go(10000); CHECK(c.order().empty()); c.profile++; const uint64_t from = c.t; c.go(8000); CHECK(c.order() == "7 6 "); CHECK(!c.times(7).empty() && c.times(7)[0] - from <= 2000); CHECK(c.connect()); c.begin(); c.go(600000); CHECK(c.order() == "7 6 ");      // on again changes nothing; once only
    c.busyUntil = c.t + 5000; c.sent.clear(); c.profile++; c.go(20000); CHECK(c.order() == "7 6 "); c.profile++; c.begin(); c.sent.clear(); c.go(20000); CHECK(c.order() == "7 6 "); CHECK(c.connect()); }      // also when it was stored while no service ran
  { Case c("temperature not readable"); c.readable = false; CHECK(c.connect()); CHECK(!c.told.temperatureKnown); }
  { Case c("address"); c.address = false; c.connect(); const uint64_t from = c.t; CHECK(c.until([&] { return c.dhcps == 1; }, 60000)); CHECK(c.t - from >= 15000 && c.t - from <= 19000); c.go(600000); CHECK(c.dhcps == 1); CHECK(!c.told.address); c.end(1); c.go(60000); CHECK(c.dhcps == 2); }
  { Case c("address there"); c.connect(); c.go(600000); CHECK(!c.dhcps); }
  { Case c("status and log"); c.connect(); c.go(61000); const uint64_t p = c.published, l = c.lines; c.go(3600000); CHECK(c.published - p >= 118 && c.published - p <= 122); CHECK(c.lines == l); CHECK(strstr(c.told.line, "v1 connected gen=1") == c.told.line); CHECK(c.told.since > 120000 && c.told.since < 160000); }
  { Case c("adopted"); c.connect(); c.childIs = 2; c.sent.clear(); c.begin(); c.go(100000); CHECK(c.order().empty()); CHECK(c.childIs == 2); CHECK(c.times(8).size() == 1); }
  { Case c("the service is gone"); c.connect(); c.pass(1201000); CHECK(c.st == T30W_R_OFF); }      // 20 minutes after it died
  { t30w_link l; CHECK(!t30w_parse("", &l)); CHECK(!t30w_parse("v2 off gen=1", &l)); CHECK(!t30w_parse("v1 offf gen=1", &l)); CHECK(!t30w_parse("v1 ", &l)); CHECK(t30w_parse("v1 connected gen=4 lost=2 reason=15 in=99999999999 out=1 freed=1 dropped=0 undec=0 nack=0 chan=44 dbm=-45 left=1199 busy=1", &l));
    CHECK(l.radio == T30W_R_CONNECTED && l.gen == 4 && l.lost == 2 && l.reason == 15 && l.in == 99999999999ull && l.left == 1199 && l.busy); }
}

// ---- invented days ----
static int days(uint64_t seed, uint64_t number)
{
  Case w("days", true); w.seed = seed * 0x9e3779b97f4a7c15ull | 1; w.keep = false;
  const uint64_t all = number * 86400000ull; uint64_t gone = 0;      // gone: time in earlier starts of macOS
  uint64_t events = 0, tally[16] = {}, froze = 0, panics = 0, cleanStarts = 0, reconnects = 0, quick = 0, connectedMs = 0;
  // what the checks remember
  bool act = true, dead = false, expectBlock = false; uint64_t backAt = 0, aliveFrom = w.t, offFrom = 0, offWork = 0, goodFrom = 0, sixDue = 0, openFrom = 0, needFrom = 0; bool slowNow = false; std::vector<uint64_t> starts; int startStage = 0; uint64_t hotFrom = 0, readyFrom = 0;
  auto disturb = [&] { goodFrom = w.t; readyFrom = w.t; sixDue = 0; };
  w.before = [&](int what) {
    checks++;
    if (expectBlock) fail("a command although the guard of a freeze stands", __LINE__);
    if (what != 0 && what != 8 && w.t < 120000 && w.st != T30W_R_CONNECTED) fail("a command before 120 s", __LINE__);
    if (what != 0 && !w.want && w.t > offFrom + 60000 && offFrom) fail("a command although not wanted", __LINE__);
    if (what == 6) { if (w.childIs != 1) fail("6 without a supplicant", __LINE__); if (sixDue) { quick++; if (w.t < sixDue + 1900 || w.t > sixDue + 4100) fail("not again after 2 s", __LINE__); sixDue = 0; } if (w.mins != 20) fail("minutes", __LINE__); }
    if (what == 0 || (what >= 3 && what < 11)) startStage = 0;
    if ((what == 11 || what == 2) && !startStage) {      // a start-up begins
      if (!act) {
        long near = 0; for (uint64_t s : starts) near += s + 1800000 > w.t;
        if (near >= 3) fail("a fourth start-up within 30 minutes", __LINE__);
        if (slowNow && w.t < starts.back() + 1800000) fail("the slow pace was not kept", __LINE__);
      }
      starts.push_back(w.t); if (starts.size() > 8) starts.erase(starts.begin()); act = false; needFrom = 0;
    }
    if (what == 11 || what == 2) startStage = what;
  };
  uint64_t pace = 600000, nextEvent = w.t + pace, moodAt = 0, lineLimit = 100, stallEnd = 0;
  auto macOS = [&](bool freeze) {      // a new start; clean unless the tablet froze
    const bool guarded = w.trying > 0;
    w.killIn = -1; if (!freeze && !dead) t30w_end(&w.s, w.one(3));
    const bool standing = w.trying > 0 && w.trying != w.boot;      // an old guard nobody has answered yet
    const bool killedGap = !freeze && dead && guarded;         // macOS went down in the seconds in which launchd had not started the killed service again: known, see README
    gone += w.t; w.stalled = false; w.hard(); if (killedGap && !standing) w.trying = 0;
    expectBlock = w.trying > 0; if (freeze && !guarded && !standing) fail("a freeze in a start-up without the guard", __LINE__);
    if (!freeze && !standing) { cleanStarts++; checks++; if (expectBlock) fail("the guard stands after a clean start", __LINE__); }
    dead = false; aliveFrom = w.t; starts.clear(); startStage = 0; act = true; offFrom = 0; openFrom = 0; w.refusedLast = -1; w.killIn = -1; needFrom = 0; slowNow = false; hotFrom = 0; disturb(); nextEvent = w.t + w.in(1, 2 * pace); if (stallEnd) stallEnd = 0;
  };
  auto broken = [&] { froze++; const bool old = expectBlock; macOS(true); checks++; if (!old && !expectBlock) fail("a freeze and no guard", __LINE__); };
  while (gone + w.t < all) {
    if (gone + w.t >= moodAt) {      // some hours quiet, some wild
      static const uint64_t p[] = { 15000, 60000, 300000, 1800000, 7200000, 7200000 }; pace = p[w.chance() % 6]; moodAt = gone + w.t + w.in(3600000, 43200000);
      w.busyOdds = w.one(3) ? 10 : 0; w.faultOdds = w.one(3) ? uint32_t(w.in(2, 30)) : 0; w.freezeOdds = w.one(4) ? 60 : 0; w.panicOdds = w.freezeOdds ? 8 : 0; w.stuckOdds = w.one(6) ? 4 : 0; disturb();
      if (w.one(2)) { w.network = w.protection = w.rightPassword = w.want = w.readable = true; w.refuses = false; w.fixInput(); w.stalled = false; w.temperature = 2500; w.stamp++; act = true; if (w.trying && w.trying != w.boot) w.trying = 0; expectBlock = false; }
    }
    if (w.t >= nextEvent) {
      nextEvent = w.t + w.in(1, 2 * pace); events++; const int k = int(w.chance() % 16); tally[k]++; const uint64_t openFor = w.st == T30W_R_CONNECTED && openFrom ? w.t - openFrom : 0; disturb();
      switch (k) {
        case 0: case 1: if (w.st >= T30W_R_ASSOCIATED) { w.end(k ? 4 : w.in(1, 14)); if (openFor > 82000 && !dead && w.t - aliveFrom > 62000 && !w.busyOdds && w.childIs == 1 && w.want && w.stored && !hotFrom && w.temperature < 4500 && w.t >= w.busyUntil) sixDue = w.t; } break;
        case 2: if (!w.stalled) { w.fixInput(); w.stalled = true; } break;
        case 3: w.fixInput(); w.stalled = false; w.network = true; w.protection = true; w.refuses = false; break;
        case 4: (w.one(3) ? w.protection : w.one(2) ? w.network : w.network) = false; w.refuses = w.one(4); if (w.st >= T30W_R_ASSOCIATED) w.end(4); break;
        case 5: w.rightPassword = w.one(3); if (w.st >= T30W_R_ASSOCIATED && !w.rightPassword) w.end(2); w.profile++; act = true; break;
        case 6: w.rightPassword = true; w.profile++; act = true; break;
        case 7: w.childIs = 0; break;
        case 8: w.temperature = int(w.in(3500, 5000)); break;
        case 9: w.temperature = int(w.in(2000, 3900)); w.readable = true; break;
        case 10: w.readable = !w.one(4); break;
        case 11: w.want = false; w.stamp++; act = true; break;
        case 12: w.want = true; w.stamp++; act = true; if (w.trying && w.trying != w.boot) w.trying = 0; expectBlock = false; break;      // t30wifi on
        case 13: if (w.one(2)) { w.killIn = int(w.in(0, 12)); } else if (!dead) { w.killIn = -1; t30w_end(&w.s, w.one(3)); w.comingUp = false; w.heldAt = w.panicAt = 0; dead = true; backAt = w.t + w.in(100, 10000); w.childIs = w.one(2) ? 0 : w.childIs ? 2 : 0; } break;
        case 14: if (w.one(6)) { macOS(false); continue; } if (w.st != T30W_R_OFF) w.broke(); break;
        case 15: w.busyUntil = w.t + w.in(100, 20000); break;
      }
    }
    if (dead) { needFrom = 0; w.panicAt = 0; const uint32_t odds = w.panicOdds; w.panicOdds = 0; w.pass(std::min<uint64_t>(1000, backAt > w.t ? backAt - w.t : 0)); w.panicOdds = odds; if (w.t >= backAt) { dead = false; w.begin(); aliveFrom = w.t; startStage = 0; offFrom = 0; openFrom = 0; disturb(); } continue; }
    uint32_t wait = 0; const uint64_t cmd = w.commandTime, eBefore = w.expired;
    try { wait = t30w_tick(&w.s); }
    catch (Killed &) { w.killIn = -1; dead = true; backAt = w.t + w.in(100, 10000); w.childIs = w.one(2) ? 0 : w.childIs ? 2 : 0; w.refusedLast = -1; disturb(); offFrom = 0; continue; }
    catch (Froze &) { broken(); continue; }
    if (w.s.sys.me != &w || wait > 1000) fail("it sleeps too long", __LINE__);
    // off in time: 2 s, plus what a command under way took; errors we made up begin it anew
    if (w.temperature >= 4500 && w.readable) { if (!hotFrom) hotFrom = w.t; } else hotFrom = 0;
    const bool mustOff = !expectBlock && (!w.want || (hotFrom && w.t - hotFrom > 10500));
    if (mustOff && w.st != T30W_R_OFF && w.t >= w.busyUntil && !w.busyOdds && !w.stuck()) { if (!offFrom) { offFrom = w.t; offWork = cmd; } checks++; if (w.t - offFrom > 2000 + 550 + (w.commandTime - offWork)) { fail("the radio is still on", __LINE__); offFrom = w.t; offWork = w.commandTime; } }
    else if (!mustOff || w.st != T30W_R_OFF) offFrom = 0;
    // a fourth start-up needed for half a minute while three lie in the last 30 minutes: from then on one in 30 minutes, until it was connected for a minute
    if (w.st == T30W_R_OFF && w.want && w.stored && !act && w.rightPassword && w.temperature < 4000 && w.readable && !expectBlock && w.t >= w.busyUntil && !w.stuck() && w.t > 120000 && starts.size() >= 3 && w.t < starts[starts.size() - 3] + 1800000) { if (!needFrom) needFrom = w.t; if (w.t - needFrom > 30000) slowNow = true; } else needFrom = 0;
    if (w.st == T30W_R_CONNECTED) {
      if (!openFrom) openFrom = w.t;
      if (w.t - openFrom >= 59000) slowNow = false;
      if (w.t - std::max(openFrom, aliveFrom) > 330000 && w.t > w.busyUntil + 330000 && !expectBlock && !w.stuck()) { checks++; if (w.offAt < w.t + 840000) fail("command 8 came too late", __LINE__); }
      connectedMs += wait;
    } else openFrom = 0;
    // connected again within the stated pauses
    const bool good = w.want && w.stored && w.network && w.protection && !w.refuses && w.rightPassword && !w.stalled && w.temperature < 4000 && w.readable && !w.busyOdds && !w.faultOdds && !w.freezeOdds && !w.stuckOdds && !expectBlock && w.t >= w.busyUntil;
    if (!good || w.st == T30W_R_CONNECTED) { if (good && goodFrom && w.t - goodFrom > 1000) reconnects++; goodFrom = 0; readyFrom = 0; }
    else {
      if (!goodFrom) goodFrom = w.t;
      if (w.st != T30W_R_READY && w.st != T30W_R_ASSOCIATED) readyFrom = 0; else if (!readyFrom) readyFrom = w.t;
      checks++;
      if (w.t - goodFrom > 1800000 + 130000) { fail("not connected again within the longest pause", __LINE__); goodFrom = w.t; }
      if (readyFrom && w.t - readyFrom > 300000 + 62000) { fail("the radio is ready but not joined again within 300 s", __LINE__); readyFrom = w.t; }
    }
    try { w.pass(wait); } catch (Froze &) { panics++; broken(); continue; }
    if (w.expired != eBefore) { fail("the timer switched a live connection off", __LINE__); }
    lineLimit = 100 + 12 * (events + w.commands);
  }
  CHECK(w.lines < lineLimit); CHECK(w.published < all / 30000 + 12 * (events + w.commands)); CHECK(w.guardAtCommand);
  CHECK(number < 100 || (froze > 3 && panics > 0 && cleanStarts > 3 && reconnects > 100 && quick > 10));      // it did test something
  printf("days: seed %llu, %llu days, %llu events, %llu commands (%llu start-ups' 3, %llu joins), connected %.0f %%, %llu freezes, %llu clean starts, %llu reconnections, %llu of them after 2 s, %llu log lines; %ld checks, %ld wrong\n", (unsigned long long)seed, (unsigned long long)number, (unsigned long long)events, (unsigned long long)w.commands,
         (unsigned long long)w.count[3], (unsigned long long)w.count[6], 100.0 * double(connectedMs) / double(all), (unsigned long long)froze, (unsigned long long)cleanStarts, (unsigned long long)reconnects, (unsigned long long)quick, (unsigned long long)w.lines, checks, wrong);
  return wrong != 0;
}
#include "test-live.h"
int main(int argc, char **argv)
{
  const char *name = strrchr(argv[0], '/'); name = name ? name + 1 : argv[0];
  if (const int r = role(name, argc, argv); r >= 0) return r;
  if (argc == 2 && !strcmp(argv[1], "rules")) { rules(); printf("rules: %ld checks, %ld wrong\n", checks, wrong); return wrong != 0; }
  if (argc == 4 && !strcmp(argv[1], "days")) return days(strtoull(argv[2], nullptr, 10), strtoull(argv[3], nullptr, 10));
  if (argc == 4 && !strcmp(argv[1], "live")) return live(argv[2], argv[3]);
  puts("usage: test rules | days SEED N | live DIR BINARY"); return 64;
}
