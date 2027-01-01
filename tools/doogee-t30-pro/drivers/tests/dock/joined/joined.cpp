// SPDX-License-Identifier: BSD-2-Clause-Patent
// joined.cpp   both halves of everyday use together, in made-up time (clock.h), without the tablet.
//   REAL: DockGlue.h, PogoDock.h, DockPlug.h, DockSupply.h, DockKeys.h, MusbHost.h of ../tree; dockRun() and dockWait() of its T30Usb.cpp (cut out by run.sh); t30case.h; command() and ask() of t30case.c (user.c)
//   MADE UP: the controller and the case (../musb-model.h, with the real case's descriptors), macOS's HID side (mac-model.h), the charger chip, the Mac on the cable, the disk, launchd, the sysctl's outer part.
//   How CC and the voltage move when a cable is pulled, and how fast a Mac asks, is a guess or one measurement. MusbGadget.h does not run here: its two counters are made up
//   joined               how many cases; joined N: one of them; joined days SEED N: N invented days of 3 hours
#include "bench.h"
#include "mac-model.h"
#include "../DockGlue.h"
#include "clock.h"
#include "t30case.h"
#include <cstdarg>
#undef CHECK
static std::function<void()> tellMore;
#define CHECK(x) do { if (!(x)) { printf("JOINED: FAILED, line %d: %s\n", __LINE__, #x); if (tellMore) tellMore(); fflush(stdout); _Exit(1); } } while (0)
extern "C" { int user_command(const char *); const char *user_ask(uint64_t, uint32_t, char *, size_t); int joined_sysctl(const char *, void *, size_t *, void *, size_t); }
static Clock S;
struct Killed {};
enum Thing { Nothing, Wall, Mac };

struct Outside {      // what no restart changes: the cable, the case, the charger chip
  Thing thing = Nothing; bool attached = false, ccSleeps = false, comesBack = false, wallResets = false, deadCase = false; uint64_t since = 0 /* the cable's last change */, fallUs = 5000000, faultUs = 1200000; unsigned macReset = 160, macSetup = 240; uint8_t bc12 = 0xa0, channel = 0; unsigned writes = 0;
  unsigned mv(bool ours) const { const uint64_t t = S.us - since; const unsigned v = thing != Nothing ? 4830 : since && t < fallUs ? unsigned(4830 - 4830 * t / fallUs) : 0; return comesBack && ours && v < 4800 ? 4800 : v; }
};
struct Disk { t30c_setting setting = T30C_AUTO; int settingBoot = 1; uint64_t stamp = 1; std::string why = "-"; bool proof = true; t30c_guard guard = T30C_G_NONE; int guardBoot = 0; t30c_memory crashes = {}; int skipBoot = 0; };

struct T30Usb : MacModel {      // one start of the tablet's kernel. The name is the one dockRun() and dockWait() use
  Outside &o; const uint64_t from = S.us - 5000000; World w; std::unique_ptr<Fake> theCase; uint32_t phy = 0x3f11, setups = 0, resets = 0; uint64_t joinedAt = 0; bool reset1 = false, setup1 = false; Desk theDesk; unsigned percent = 60;
  DockGlue<T30Usb> *dock = nullptr; int lock = 0, *waitLock = &lock; Keys<T30Usb> *keys = nullptr; Host<DockGlue<T30Usb>> *host = nullptr; std::vector<Task *> tasks; Task *driver = nullptr; bool freeze = false, typing = false, stuckBit = false /* the charger's BC1.2 bit does not change */; uint64_t typedAt = 0, offAt = 0; std::vector<std::string> log;
  explicit T30Usb(Outside &out) : o(out) {
    theCase = std::make_unique<Fake>(); theCase->packet = 64; theCase->faces.push_back({1, 1, 1, 8, BYTES(kCaseKeyboard)}); theCase->faces.push_back({0, 2, 2, 16, BYTES(kCaseMouse)}); w.device = o.deadCase ? nullptr : theCase.get(); w.attached = o.attached; w.gadget = true; dock = new DockGlue<T30Usb>(*this); dock->watch();      // as dockCommands()
    driver = task([this] { for (;;) { dock->run(); sleep(1); } });
    task([this] { Charger<T30Usb> c(*this); for (;;) { c.serve(theDesk, uint8_t(percent), true); S.sleep(80000); } });      // T30Battery::dockRest()
    task([this] { for (;;) { around(); S.sleep(5000); } }); }
  ~T30Usb() { for (Task *t : tasks) S.end(t); delete keys; delete host; delete dock; }
  Task *task(std::function<void()> f) { tasks.push_back(S.spawn(f)); return tasks.back(); }
  bool high() const { return w.out1 & kAllBits; } bool on() const { return w.powered() && w.out1 & kSwitchBit && !w.gadget; }
  void around()      // the Mac or the charger on the cable, the fingers, and what must always be true
  {
    w.attached = o.attached; w.device = o.deadCase ? nullptr : theCase.get();
    if (o.thing == Nothing || !w.gadget) joinedAt = 0; else if (!joinedAt) { joinedAt = S.us; reset1 = setup1 = false; }
    const uint64_t ms = joinedAt ? (S.us - joinedAt) / 1000 : 0; if (joinedAt && (o.thing == Mac || o.wallResets) && ms >= o.macReset && !reset1) { reset1 = true; resets++; } if (joinedAt && o.thing == Mac && ms >= o.macSetup && (!setup1 || ms < o.macSetup + 200)) { setup1 = true; setups++; }
    if (typing && on() && theCase->configured && S.us - typedAt > 90000) { typedAt = S.us; theCase->faces[0].out.push_back({0, 0, 4, 0, 0, 0, 0, 0}); theCase->faces[0].out.push_back(V(8)); }
    offAt = o.attached ? 0 : offAt ? offAt : S.us; if (high() && offAt && !freeze) CHECK(S.us - offAt < 250000);      // 5 V without a case
    if (o.comesBack && !freeze && dock->dock.ownVoltage()) CHECK(!high());
  }
  // --- DockGlue.h's Port
  uint64_t now() { return S.us - from; }
  void sleep(unsigned ms) { S.sleep(ms * 1000ull); while (freeze && S.cur == driver) S.sleep(5000); }
  void spin(unsigned n) { S.us += n; }
  bool fake() { return false; } bool madeUp() { return false; }
  template <class F> auto in(F f) { w.us = now(); struct Back { T30Usb &t; uint64_t was; ~Back() { S.us += t.w.us - was; } } b{*this, w.us}; return f(); }      // the model's time is ours, and goes on with each register
  uint32_t gpio(uint32_t a) { return in([&] { const PinWords p = w.pins(); return a == 0x010 ? p.dir1 : a == 0x110 ? p.out1 : a == 0x200 ? p.in0 : a == 0x210 ? p.in1 : 0u; }); }
  void gpioWrite(uint32_t a, uint32_t v) { CHECK(a == 0x114 || a == 0x118); in([&] { w.set(v, a == 0x114); return 0; }); }
  uint32_t phyRead() { return phy; }
  void phyChange(uint32_t c, uint32_t s) { phy = (phy & ~c) | s; const bool h = (phy & 0x3f) == 0x2d; if (h != w.phyHost) in([&] { w.phy(h); return 0; }); }
  uint8_t rd8(uint32_t a) { CHECK(!w.gadget); return in([&] { return w.rd8(a); }); } uint16_t rd16(uint32_t a) { CHECK(!w.gadget); return in([&] { return w.rd16(a); }); } uint32_t rd32(uint32_t a) { CHECK(!w.gadget); return in([&] { return w.rd32(a); }); }
  void wr8(uint32_t a, uint32_t v) { CHECK(!w.gadget); in([&] { w.wr8(a, v); return 0; }); } void wr16(uint32_t a, uint32_t v) { CHECK(!w.gadget); in([&] { w.wr16(a, v); return 0; }); } void wr32(uint32_t a, uint32_t v) { CHECK(!w.gadget); in([&] { w.wr32(a, v); return 0; }); }
  bool reset() { in([&] { w.restart(); return 0; }); return true; }
  bool ready() { CHECK(!w.session() && (phy & 0x3f) == 0x11); return true; }
  void gadget(bool on) { if (on) CHECK(!(w.out1 & kSwitchBit)); w.gadget = on; if (!on) joinedAt = 0; }
  Desk *desk() { return &theDesk; }
  bool timer() { task([this] { for (;;) { S.sleep(kTickMs * 1000); dock->tick(); } }); return true; }
  void vnote(const char *f, va_list a) { char l[300], t[340]; vsnprintf(l, sizeof l, f, a); snprintf(t, sizeof t, "%9.3f kernel  %s", double(now()) / 1e6, l); log.push_back(t); }
  __attribute__((format(printf, 2, 3))) void note(const char *f, ...) { va_list a; va_start(a, f); vnote(f, a); va_end(a); }
  bool said(const char *t) const { for (auto &l : log) if (l.find(t) != std::string::npos) return true; return false; }
  Host<DockGlue<T30Usb>> *make(DockGlue<T30Usb> &g) { return host = new Host<DockGlue<T30Usb>>(g); }
  Keys<T30Usb> *courier() { keys = new Keys<T30Usb>(*this); task([this] { for (;;) S.sleep(keys->step() ? 1000 : 20000); }); return keys; }
  void asked(uint32_t &s, uint32_t &r) { s = setups; r = resets; }
  void wake() { S.wake(&waitLock); }
  // --- DockSupply.h's Bus
  int read(uint16_t r, uint8_t *to, unsigned n)
  {
    const unsigned v = o.mv(w.powered()); *to = 0;
    if (r == 0x01d) { if (o.ccSleeps && o.thing == Nothing) return -1; *to = o.thing == Nothing ? 0x10 : o.thing == Wall ? 0x1f : 0x1a; return 0; }
    if (r == 0x134) { *to = o.thing != Nothing ? 4 : v && o.since && S.us - o.since < o.faultUs ? 8 : 0; return 0; }      // 8 for a moment when it begins to fall: less than about 1.2 s (tablet, 2027-01-01), another time not at all
    if (r == 0x1e0) { *to = v > 3900; return 0; } if (r == 0x1a4) { *to = 0x80; return 0; } if (r == 0x150) { *to = o.bc12; return 0; } if (r == 0x1a6) return 0;
    CHECK(n == 2 && r == 0x1aa + 2 * (o.channel - 1)); const unsigned x = o.channel == 1 ? v * 4 / 25 : o.channel == 4 ? 3200 : 400; to[0] = uint8_t(x >> 8); to[1] = uint8_t(x); return 0;
  }
  int write(uint16_t r, uint8_t v) { CHECK(r == 0x1a6 || r == 0x150); if (r == 0x1a6) o.channel = v >> 4; else if (!stuckBit) o.bc12 = v; return 0; }
  void wait(unsigned us) { S.sleep(us); }
};

// ---- what dockRun() and dockWait() need of the kernel ----
static T30Usb *dockOwner; static bool isRoot = true;
struct sysctl_oid {}; struct sysctl_req { void *oldptr; size_t oldlen, oldidx; const void *newptr; size_t newlen; };
static int SYSCTL_IN(sysctl_req *q, void *to, size_t n) { memcpy(to, q->newptr, n); return 0; }
static int SYSCTL_OUT(sysctl_req *q, const void *from, size_t n) { if (q->oldptr) { if (q->oldidx + n > q->oldlen) return ENOMEM; memcpy(static_cast<char *>(q->oldptr) + q->oldidx, from, n); } q->oldidx += n; return 0; }
static int sysctl_handle_string(sysctl_oid *, void *line, size_t room, sysctl_req *q)
{
  if (q->oldptr) if (const int e = SYSCTL_OUT(q, line, strlen(static_cast<char *>(line)) + 1)) return e;
  if (!q->newptr) return 0;
  if (q->newlen >= room) return EINVAL;
  memcpy(line, q->newptr, q->newlen); static_cast<char *>(line)[q->newlen] = 0; return 0;
}
static int kauth_cred_get() { return 0; } static bool kauth_cred_issuser(int) { return isRoot; }
static bool locked; static void IOLockLock(int *) { CHECK(!locked); locked = true; } static void IOLockUnlock(int *) { CHECK(locked); locked = false; }
enum { kMillisecondScale = 1000, THREAD_ABORTSAFE, THREAD_TIMED_OUT, THREAD_AWAKENED, THREAD_INTERRUPTED };
static void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *to) { *to = S.us + uint64_t(n) * scale; }
struct Process { bool killed = false, ending = false; Task *task = nullptr; } *process;      // the service's
static int IOLockSleepDeadline(int *, void *channel, uint64_t until, int)
{
  const bool service = process && S.cur == process->task; if (service && (process->killed || process->ending)) return THREAD_INTERRUPTED;
  IOLockUnlock(nullptr); const bool woken = S.wait(channel, until); IOLockLock(nullptr); return service && (process->killed || process->ending) ? THREAD_INTERRUPTED : woken ? THREAD_AWAKENED : THREAD_TIMED_OUT;
}
#include "sysctls.inc"

static std::vector<std::pair<uint64_t, std::string>> sent; static std::vector<std::string> gLog; static unsigned long lines;
int joined_sysctl(const char *name, void *old, size_t *oldlen, void *neu, size_t newlen)
{
  const bool run = !strcmp(name, "kern.t30_dock_run"); CHECK(run || !strcmp(name, "kern.t30_dock_wait")); if (!dockOwner) { errno = ENOENT; return -1; }
  sysctl_oid oid; sysctl_req q = {old, oldlen ? *oldlen : 0, 0, neu, newlen};
  if (run && S.cur == process->task) sent.push_back({dockOwner->now() / 1000, static_cast<char *>(neu)});
  const int e = run ? dockRun(&oid, nullptr, 0, &q) : dockWait(&oid, nullptr, 0, &q); if (oldlen) *oldlen = q.oldidx;
  if (process && S.cur == process->task && process->killed) throw Killed();      // a process that is killed leaves the kernel first
  CHECK(e != EINVAL);      // not one word of the other side is unknown
  if (!run && !e && old) { t30c_line l; CHECK(t30c_parse(static_cast<char *>(old), &l)); lines++; }
  errno = e; return e ? -1 : 0;
}

struct House {      // the tablet with its service, over several starts
  Outside o; Disk d; int boot = 1; std::unique_ptr<T30Usb> k; Process p; t30c c = {}; t30c_status told = {}; bool alive = false; uint64_t readyAt = 0;
  explicit House(bool on = true, Thing x = Nothing) { sent.clear(); gLog.clear(); S.us += 1000000; o.attached = on; o.thing = x; tellMore = [this] { for (size_t n = gLog.size(), i = n > 45 ? n - 45 : 0; i < n; i++) puts(gLog[i].c_str()); if (k) { char b[256]; k->dock->waitLine(b, sizeof b); printf("   now %llu ms: %s; %s\n", (unsigned long long)k->now() / 1000, b, t30c_states[told.state]); for (size_t n = k->log.size(), i = n > 25 ? n - 25 : 0; i < n; i++) puts(k->log[i].c_str()); } }; power(); go(20000); begin(); }
  ~House() { kill(); dockOwner = nullptr; k.reset(); process = nullptr; tellMore = nullptr; }
  void power() { k = std::make_unique<T30Usb>(o); dockOwner = k.get(); }
  uint64_t ms() { return k->now() / 1000; }
  static House &h(void *m) { return *static_cast<House *>(m); }
  t30c_sys sys()
  {
    return { this, [](void *m) { return h(m).ms(); }, [](void *, const char *t) { return user_command(t); },
      [](void *m, uint64_t *s, char y[24]) { Disk &d = h(m).d; *s = d.stamp; snprintf(y, 24, "%s", d.why.c_str()); return d.setting == T30C_KEYBOARD && d.settingBoot != h(m).boot ? T30C_AUTO : d.setting; },
      [](void *m, const char *y) { Disk &d = h(m).d; d.setting = T30C_CABLE; d.why = y; d.stamp++; return true; }, [](void *m) { return h(m).d.proof; }, [](void *m) { h(m).d.proof = false; },
      [](void *m, bool *ours) { Disk &d = h(m).d; *ours = d.guard && d.guardBoot == h(m).boot; return d.guard; }, [](void *m, t30c_guard g) { h(m).d.guard = g; h(m).d.guardBoot = h(m).boot; return true; }, [](void *m) { h(m).d.guard = T30C_G_NONE; },
      [](void *m, t30c_memory *to) { Disk &d = h(m).d; *to = d.crashes; to->skip = d.crashes.skip && d.skipBoot == h(m).boot; }, [](void *m, const t30c_memory *f) { h(m).d.crashes = *f; h(m).d.skipBoot = h(m).boot; return true; },
      [](void *m) { return int(h(m).k->percent); }, [](void *) { return int64_t(1800000000 + S.us / 1000000); }, [](void *m, const t30c_status *s) { h(m).told = *s; },
      [](void *m, const char *l) { char b[300]; snprintf(b, sizeof b, "%9.3f service %s", double(h(m).ms()) / 1000, l); gLog.push_back(b); h(m).k->log.push_back(b); } };
  }
  void nap(uint64_t n) { for (const uint64_t to = S.us + n * 1000; S.us < to && !p.ending;) { S.sleep(std::min<uint64_t>(to - S.us, 5000)); if (p.killed) throw Killed(); } }
  void begin()      // launchd; then the loop of t30case.c's service()
  {
    p = Process(); process = &p; alive = true; p.task = S.spawn([this] { try {
      const t30c_sys s = sys(); char line[1024]; uint32_t wait = 1; t30c_init(&c, &s, T30C_START_AFTER);
      while (!p.ending) { const uint64_t from = ms(); const char *l = user_ask(c.l.seq, wait, line, sizeof line); if (p.ending) break; wait = t30c_tick(&c, l); if (!l || !*l) nap(wait); else if (ms() - from < 20) nap(20); }
      t30c_end(&c);
    } catch (Killed) {} }); }
  void leave() { if (!alive) return; S.wake(&k->waitLock); while (!p.task->done) S.sleep(1000); S.end(p.task); p.task = nullptr; alive = false; }
  void kill() { p.killed = true; leave(); } void term() { p.ending = true; leave(); }
  void restart(bool hard) { if (hard) kill(); else { term(); CHECK(d.guard == T30C_G_NONE || d.guardBoot != boot); k->dock->shutdown(); CHECK(!k->high() && k->w.gadget && o.bc12 == 0xa0); go(500); CHECK(!k->high() && !k->present()); } dockOwner = nullptr; k.reset(); o.bc12 = 0xa0; boot++; power(); go(20000); begin(); }
  void go(uint64_t n) { S.sleep(n * 1000); }
  uint64_t until(std::function<bool()> what, uint64_t most, int line) { const uint64_t t = S.us; while (!what()) { if (S.us - t > most * 1000) { printf("waited %llu ms in line %d\n", (unsigned long long)most, line); CHECK(!"it never came"); } S.sleep(2000); } return (S.us - t) / 1000; }
  void plug(Thing x) { if (x == o.thing) return; o.thing = x; o.since = S.us; } void put(bool on) { o.attached = on; }
  void user(t30c_setting s) { if (s != T30C_CABLE) { if (d.guardBoot != boot) d.guard = T30C_G_NONE; d.crashes = {}; } d.setting = s; d.settingBoot = boot; d.stamp++; d.why = "-"; }
  bool on() const { return k->on() && k->present() == 2; } bool cable() const { return !k->high() && k->w.gadget; }
  std::string line() { char b[256]; k->dock->waitLine(b, sizeof b); return b; } bool has(const char *t) { return line().find(t) != std::string::npos; }
  unsigned count(const char *w) { unsigned n = 0; for (auto &s : sent) n += !s.second.compare(0, strlen(w), w); return n; }
  bool typed() { const unsigned n = k->taken(); k->typing = true; go(1000); k->typing = false; go(50); return k->taken() >= n + 10; }
  bool why(const char *w) const { return !strcmp(told.why, w); }
};
#define UNTIL(h, what, most) (h).until([&] { return bool(what); }, most, __LINE__)
static void say(const char *what, uint64_t ms) { printf("  %-58s %6llu ms\n", what, (unsigned long long)ms); }

static void start() {      // nothing before 60 s, then the keyboard; an hour; orderly restart: the same again
  House h; h.go(60000 - h.ms() - 30); CHECK(sent.empty() && h.cable() && !h.k->w.sets); const uint64_t t = h.ms(); UNTIL(h, h.on(), 4000); say("start: keyboard after the service's 60 s", h.ms() - 60000); CHECK(t < 60000 && sent[0].second == "passed-before" && sent[1].second == "everyday 60" && sent.size() == 2); CHECK(h.typed());
  h.go(900000); CHECK(h.on() && h.typed() && h.k->shown() == 2 && !h.k->gone() && h.d.guard == T30C_G_GOOD && h.count("renew 60") >= 44 && h.count("renew 60") <= 47 && !h.k->said("during") && !h.k->said("CUT")); h.restart(false); CHECK(h.boot == 2 && h.cable() && h.has("proved=0")); h.go(60000); CHECK(h.on() && h.typed()); }
static void charger() {      // one pause, the same devices; out again: nothing happens
  House h; h.go(60000); CHECK(h.on()); h.go(70000); for (unsigned i = 1; i <= 3; i++) { h.k->typing = false; h.go(2000); h.plug(Wall); const uint64_t seen = UNTIL(h, h.cable(), 5000), gone = UNTIL(h, h.on(), 6000); if (i == 1) { say("charger in: until the keyboard is away", seen); say("charger in: keyboard away for", gone); } CHECK(gone < 5000 && h.k->shown() == 2 && !h.k->gone()); CHECK(h.typed() && h.told.answer == T30C_CHARGER);
    h.go(200000); CHECK(h.on() && h.count("look") == i); h.plug(Nothing); h.go(70000); CHECK(h.on() && h.typed() && h.has("cable=0") && h.count("everyday") == 1 + i && !h.count("stop")); } CHECK(h.has("fails=0") && !h.told.bad && !h.k->said("charger reports a fault")); }
static void mac() {      // a computer wins until it is out, and gets its port with no keyboard left in macOS
  House h; h.go(130000); CHECK(h.on()); h.plug(Mac); const uint64_t a = UNTIL(h, h.cable() && h.k->setups, 5000); say("Mac in: until its first request is answered", a); UNTIL(h, !h.k->present() && h.has("port=cable"), 1500); CHECK(h.told.answer == T30C_COMPUTER && h.count("stop") == 1); h.go(1200000); CHECK(h.cable() && h.count("everyday") == 1 && h.why("a-computer-is-on-the-cable") && h.d.guard == T30C_G_NONE);
  h.plug(Nothing); const uint64_t b = UNTIL(h, h.on(), 8000); say("Mac out: until the keyboard is back", b); CHECK(h.typed()); h.plug(Wall); h.go(9000); CHECK(h.on()); h.plug(Nothing); h.go(8000); h.plug(Mac); h.go(6000); CHECK(h.cable() && h.told.answer == T30C_COMPUTER); CHECK(h.has("fails=0") && !h.told.bad && h.has("cut=0") && h.has("cable=1 plug=3")); }
static void startWith() {      // things that are in at the start
  { House h(true, Mac); h.go(300000); CHECK(sent.empty() && h.cable() && h.told.answer == T30C_COMPUTER); h.plug(Nothing); UNTIL(h, h.on(), 6000); } { House h(true, Wall); h.go(50000); CHECK(h.on() && !h.count("look") && h.told.answer == T30C_CHARGER); h.go(200000); CHECK(!h.count("look") && h.on()); }
  { House h(false, Mac); h.go(60000); h.put(true); h.go(20000); CHECK(sent.empty() && h.cable()); } }
static void caseOff() {
  House h(false); h.go(70000); CHECK(sent.empty() && h.why("no-case") && h.has("case=0 cable=0")); h.put(true); say("case on: until the keyboard works", UNTIL(h, h.on(), 4000)); h.go(5000); for (unsigned i = 0; i < 4; i++) { h.k->typing = true; h.go(500); h.put(false); UNTIL(h, h.cable(), 400); UNTIL(h, !h.k->present() && h.has("case=0"), 400); CHECK(!h.k->endedHolding); h.k->typing = false; h.go(3000); CHECK(!h.told.bad && h.has("fails=0")); h.put(true); UNTIL(h, h.on(), 4000); CHECK(h.typed()); }
  h.put(false); h.go(1000); const unsigned n = h.count("everyday"); for (unsigned i = 0; i < 5; i++) { h.put(true); h.go(600); h.put(false); h.go(200); } CHECK(h.count("everyday") == n); h.plug(Mac); h.go(5000); h.put(true); h.go(10000); CHECK(h.count("everyday") == n && h.cable()); h.plug(Nothing); UNTIL(h, h.on(), 8000);      // the contact bounces; a Mac that came while it was off
  h.plug(Wall); UNTIL(h, h.has("port=looking"), 5000); h.go(500); h.put(false); UNTIL(h, !h.k->present() && h.has("port=cable"), 400); h.go(5000); h.put(true); UNTIL(h, h.on(), 4000); CHECK(h.count("look") == 1); }      // off in the middle of a look: the answer is found all the same
static void dies() {
  { House h; h.go(130000); h.kill(); const uint64_t t = UNTIL(h, h.cable(), 61000); say("service dead: until the cable has the port", t); UNTIL(h, !h.k->present() && h.has("port=cable left-ms=0") && h.has("last=time"), 300); h.plug(Mac); h.go(5000); CHECK(h.k->setups); h.go(60000); CHECK(h.cable()); h.plug(Nothing); h.go(10000); h.begin(); UNTIL(h, h.on(), 5000); CHECK(!h.told.bad); }
  { House h; h.go(130000); h.kill(); h.go(10000); h.begin(); h.go(120000); CHECK(h.on() && h.k->shown() == 2 && !h.k->gone() && h.count("everyday") == 1 && h.told.state == T30C_S_KEYBOARD); h.term(); UNTIL(h, h.cable() && !h.k->present(), 400); CHECK(h.has("last=asked") && h.d.guard == T30C_G_NONE); }      // back in time: nobody notices; ended in order: at once
  { House h; h.go(130000); h.plug(Wall); UNTIL(h, h.has("port=looking"), 5000); h.kill(); h.go(8500); CHECK(h.k->present() == 2); UNTIL(h, !h.k->present() && h.has("port=cable"), 2500); CHECK(h.cable()); h.begin(); UNTIL(h, h.on(), 6000); CHECK(h.k->shown() == 4); }      // dead in a look: the kernel ends it
  for (uint64_t at = 0; at < 4500; at += 290) { House h; h.go(130000); h.plug(at & 1 ? Mac : Wall); h.go(at); h.kill(); h.go(700); h.begin(); h.go(20000); CHECK(h.on() == (h.o.thing == Wall) && h.cable() == (h.o.thing == Mac) && !h.told.bad); } }      // killed and back at any moment of a plug
static void noRenewal() {      // the service stands still (not dead) for longer than the lease, then goes on: no failure, and the keyboard is back
  House h; h.go(130000); h.p.task->at = ~0ull; h.p.task->channel = nullptr; UNTIL(h, h.cable(), 61000); CHECK(h.has("last=time")); h.p.task->at = S.us; UNTIL(h, h.on(), 5000); CHECK(!h.told.bad && h.has("fails=0")); }
static void shutdowns() {
  { House h; h.go(130000); h.k->dock->shutdown(); CHECK(!h.k->high() && h.k->w.gadget && h.o.bc12 == 0xa0); h.go(5000); CHECK(h.why("cut-until-the-next-start") && !h.k->present() && h.has("cut=1")); const size_t n = sent.size(); h.go(60000); CHECK(h.cable() && sent.size() == n); h.restart(false); h.go(50000); CHECK(h.on()); }      // the kernel's shutdown without an end of the service
  { House h; h.go(130000); CHECK(h.k->dock->panicked() && !h.k->high()); h.go(3000); CHECK(h.cable()); }
  for (uint64_t at = 0; at < 5200; at += 410) { House h; h.go(100000); h.plug(at & 2 ? Mac : Wall); h.go(at); h.restart(false); h.go(55000); CHECK(h.on() == (h.o.thing == Wall)); CHECK(!h.d.crashes.early && !h.d.crashes.n); }      // in order, at any moment of a plug
  { House h; h.go(42000); CHECK(h.on() && h.d.guard == T30C_G_TRYING); h.restart(true); h.go(100000); CHECK(h.cable() && h.why("crashed-last-time") && h.count("everyday") == 1); h.restart(false); h.go(60000); CHECK(h.on()); h.restart(true); h.go(60000); CHECK(h.d.setting == T30C_CABLE && h.d.why == "two-crashes" && h.cable()); } }
static void hang() {      // the driver's thread stands still: the second timer cuts, and the service says what to do
  House h; h.go(130000); h.k->freeze = true; const uint64_t t = UNTIL(h, !h.k->high(), 4000); say("driver's thread hangs: 5 V off after", t); h.go(2500); CHECK(h.has("cut=1") && h.why("cut-until-the-next-start")); h.k->freeze = false; h.go(3000); CHECK(h.cable() && h.has("last=cut") && !h.k->present()); const size_t n = sent.size(); h.put(false); h.go(3000); h.put(true); h.go(60000); CHECK(h.cable() && sent.size() == n); h.restart(false); h.go(50000); CHECK(h.on()); }
static void ownVoltage() {
  House h; h.go(30000); h.o.comesBack = true; UNTIL(h, h.has("backfeed=1"), 15000); h.go(3000); CHECK(h.cable() && h.has("proved=0 cut=1 last=voltage") && !h.d.proof && h.d.setting == T30C_CABLE && h.d.why == "voltage-came-back" && h.why("voltage-came-back")); h.o.comesBack = false; h.d.proof = true; h.user(T30C_AUTO); h.go(60000); CHECK(h.cable() && h.count("everyday") == 1); h.restart(false); h.go(60000); CHECK(!h.d.proof || h.on()); }
static void ownVoltageHidden() {      // the same right after the Mac was pulled: its voltage is still there when our 5 V comes on, so nothing rises. It never falls either, and that gives it away. A slow fall alone does nothing
  for (bool back : {true, false}) { House h(true, Mac); h.o.fallUs = 60000000; h.go(70000); h.o.comesBack = back; h.plug(Nothing); UNTIL(h, h.on(), 8000); h.go(170000); CHECK(h.on() && h.has("backfeed=0")); if (!back) { h.go(600000); CHECK(h.on() && h.has("backfeed=0")); continue; }
    say("our own 5 V behind the Mac's old voltage: off after", 170000 + UNTIL(h, h.cable(), 20000)); h.go(3000); CHECK(h.has("proved=0 cut=1 last=voltage") && h.has("backfeed=1") && !h.d.proof && h.d.setting == T30C_CABLE && h.why("voltage-came-back")); } }
static void ownVoltageOldOffer() {      // a charger was in during the keyboard, then pulled with the case off; CC says so and falls asleep; our 5 V come back behind the falling voltage: the old charger must not excuse them. A new charger must be excused, also when CC falls asleep with it in
  { House h; h.o.fallUs = 60000000; h.go(130000); h.plug(Wall); h.go(20000); CHECK(h.on()); h.put(false); h.go(3000); h.plug(Nothing); h.go(5000); CHECK(h.has("cable=0")); h.o.ccSleeps = true; h.go(1000); h.o.comesBack = true; h.put(true); h.go(240000); CHECK(h.cable() && h.has("backfeed=1") && h.has("cut=1")); }
  { House h; h.o.fallUs = 60000000; h.go(130000); h.plug(Wall); h.go(20000); h.plug(Nothing); h.go(70000); h.plug(Wall); h.go(20000); h.o.ccSleeps = true; h.go(900000); CHECK(h.on() && h.has("backfeed=0")); } }
static void oldDevices() {      // macOS keeps the keyboard of every session, as measured: at 64 the service says it, gives the port back and does not try for ever. After a restart all is well
  House h; h.k->keepsKeyboard = true; h.go(60000); unsigned n = 1; for (; n < 80 && h.on(); n++) { CHECK(!n || h.k->present() == 2); h.put(false); h.go(1500); h.put(true); h.go(4000); } CHECK(n == 64 && h.cable() && h.why("too-many-old-devices") && h.told.state == T30C_S_BLOCKED && h.has("last=full fails=0") && !h.told.bad); const unsigned e = h.count("everyday"); h.go(600000); CHECK(h.cable() && h.count("everyday") == e && !h.k->present());
  h.put(false); h.go(1500); h.put(true); h.go(60000); CHECK(h.cable() && h.why("too-many-old-devices") && h.count("everyday") == e + 1); h.restart(false); h.go(50000); CHECK(h.on() && h.typed()); }
static void failsAfterLook() {      // a charger is in, and the "everyday" after the look fails while the look's time still runs: pauses and three tries, as after every failure
  House h; h.go(130000); h.plug(Wall); UNTIL(h, h.has("port=looking"), 5000); h.k->stuckBit = true; const unsigned e = h.count("everyday"); h.go(60000); CHECK(h.count("everyday") == e + 3 && h.why("three-failures") && h.has("last=detection") && h.cable() && !h.k->present()); uint64_t at[3] = {}; for (size_t i = 0, k = 0; i < sent.size(); i++) if (!sent[i].second.compare(0, 8, "everyday") && ++k > e) at[k - e - 1] = sent[i].first; CHECK(at[1] - at[0] >= 2000 && at[2] - at[1] >= 10000);
  h.k->stuckBit = false; h.put(false); h.go(1500); h.put(true); UNTIL(h, h.on(), 5000); CHECK(h.typed()); }
static void earlySwap() {      // the Mac is in at the start and pulled before the service begins, then a charger: the Mac's requests are not the charger's
  for (unsigned after : {0u, 5000u, 60000u}) { House h(true, Mac); h.term(); h.k->dock->shutdown(); dockOwner = nullptr; h.k.reset(); h.boot++; h.power(); h.go(6000); CHECK(h.k->setups); h.plug(Nothing); h.go(4000); h.plug(Wall); h.go(after); h.begin(); h.go(70000); CHECK(h.on() && h.told.answer == T30C_CHARGER && h.has("plug=2 setups=0")); } }
static void nobody() {      // no answer: three tries, then not before the case was off once; and a kernel that is busy for 8 s does not confuse the service
  House h; h.o.deadCase = true; h.go(150000); CHECK(h.count("everyday") == 3 && h.why("three-failures") && h.has("last=not-found fails=3") && h.cable()); h.o.deadCase = false; h.go(100000); CHECK(h.count("everyday") == 3); h.put(false); h.go(1000); h.put(true); UNTIL(h, h.on(), 4000); CHECK(!h.told.bad);
  h.go(61000); h.o.deadCase = true; UNTIL(h, h.cable(), 3000); h.o.deadCase = false; UNTIL(h, h.on(), 6000); CHECK(h.told.bad <= 1); h.go(61000); CHECK(!h.told.bad); }      // lost once, and back by itself
static void typing() {      // a look waits for a pause in the typing, at most 10 s; nothing stays pressed
  House h; h.go(130000); h.k->typing = true; h.go(500); const size_t told = gLog.size(); h.plug(Wall); h.go(9000); CHECK(gLog.size() == told && h.on()); const uint64_t t = 9000 + UNTIL(h, h.cable(), 4000); say("charger in while typing without a pause: look after", t); CHECK(t >= 9500 && t < 12000); UNTIL(h, h.on(), 6000); h.k->typing = false; h.go(300); CHECK(h.k->shown() == 2 && !h.k->endedHolding); for (auto &d : h.k->open) CHECK(!d.second->now.anything());
  h.plug(Nothing); h.go(8000); h.k->theCase->faces[0].out.push_back({2, 0, 4, 0, 0, 0, 0, 0}); h.go(1200); const auto held = [&] { bool a = false; for (auto &d : h.k->open) a |= d.second->now.anything(); return a; }; CHECK(held()); h.plug(Wall); UNTIL(h, h.has("port=looking"), 4000); h.go(60); CHECK(!held() && h.k->present() == 2); UNTIL(h, h.on(), 6000); h.plug(Nothing); h.go(8000);      // held when the look begins: let go, and it stays so
  h.k->typing = true; h.go(500); h.plug(Mac); h.go(3000); h.k->typing = false; CHECK(UNTIL(h, h.cable(), 2000) < 1700); }
static void slowOnes() {      // who asks late: within 3 s, or 8 s after a bus reset. A charger that causes resets: 8 s, then the keyboard, still before the kernel ends the look
  for (unsigned s : {2600u, 4000u, 7500u}) { House h; h.o.macReset = 1500; h.o.macSetup = s; h.go(130000); h.plug(Mac); h.go(14000); CHECK(h.cable() && h.told.answer == T30C_COMPUTER && h.count("everyday") == 1); }
  House h; h.o.wallResets = true; h.go(130000); h.plug(Wall); UNTIL(h, h.cable(), 3000); const uint64_t t = UNTIL(h, h.on(), 11000); say("a charger that causes a bus reset: keyboard away for", t); CHECK(h.k->shown() == 2 && !h.k->gone() && t > 8000); }
static void byHand() {      // a trial by hand has its battery limits and is left alone; everyday use has none
  House h; h.k->percent = 2; h.go(60000); CHECK(h.on()); h.k->percent = 0; h.go(600000); CHECK(h.on() && h.typed() && h.d.guard == T30C_G_LOW); h.user(T30C_CABLE); UNTIL(h, h.cable(), 4000); h.go(2000); const auto run = [&](const char *t) { int e = -1; Task *x = S.spawn([&] { char b[40]; strcpy(b, t); e = joined_sysctl("kern.t30_dock_run", nullptr, nullptr, b, strlen(b) + 1) ? errno : 0; }); while (!x->done) S.sleep(1000); S.end(x); return e; };
  CHECK(run("keyboard 60") == EPERM && h.k->said("below 30 %")); h.k->percent = 80; h.go(11000); CHECK(!run("keyboard 40")); h.go(20000); CHECK(h.on() && h.told.state == T30C_S_HAND && !h.count("look")); const unsigned n = h.count("stop"); h.go(25000); CHECK(h.cable() && h.has("last=time") && h.count("stop") == n); h.user(T30C_AUTO); UNTIL(h, h.on(), 5000); }
static void keyboardWins() { House h; h.user(T30C_KEYBOARD); h.go(60000); CHECK(h.on()); h.plug(Mac); h.go(60000); CHECK(h.on() && !h.count("look")); h.user(T30C_AUTO); h.go(8000); CHECK(h.cable() && h.told.answer == T30C_COMPUTER); h.user(T30C_KEYBOARD); UNTIL(h, h.on(), 5000); h.kill(); h.user(T30C_AUTO); h.begin(); UNTIL(h, h.has("port=looking"), 5000); CHECK(h.has("setups=0 resets=0")); h.go(5000); CHECK(h.cable()); h.user(T30C_KEYBOARD); UNTIL(h, h.on(), 5000); h.restart(false);      // a service that knows no answer yet looks; what was asked before the look does not count
  h.go(70000); CHECK(h.cable()); }
static void tapped() {      // KNOWN, and left so: a charger that touches the port for a moment within the first second of our 5 V looks like our own 5 V coming back (below 1 V before, then voltage without an offer on CC). It errs to the safe side: cut for good, proof away, setting cable
  unsigned alarms = 0; for (unsigned at = 0; at < 1500; at += 100) { House h; h.go(60000 - h.ms()); UNTIL(h, h.k->w.out1 & kPowerBit, 4000); h.go(at); h.plug(Wall); h.go(70); h.plug(Nothing); h.go(5000); const bool a = h.has("backfeed=1"); alarms += a; CHECK(a ? h.cable() && !h.d.proof && h.d.setting == T30C_CABLE && h.why("voltage-came-back") && h.has("cut=1") : h.on() || h.told.bad == 1); if (at >= 1100) CHECK(!a); }
  printf("  a charger touching the port for 70 ms, at 15 moments of the first 1.5 s: %u false alarms\n", alarms); CHECK(alarms); }
static void swaps() {      // the Mac's cable out and the charger's in: how short may the gap be? Below it is still "the Mac's cable", and the case stays off until the next pull (EVERYDAY.md: shorter gaps change nothing)
  uint64_t never = 0, always = 0; for (uint64_t gap = 500; gap <= 2600; gap += 100) { unsigned good = 0; for (unsigned phase = 0; phase < 5; phase++) { House h; h.go(60000); h.plug(Mac); h.go(10000 + phase * 210); CHECK(h.cable()); h.plug(Nothing); h.go(gap); h.plug(Wall); h.go(12000); good += h.on(); CHECK(h.on() || h.why("a-computer-is-on-the-cable")); } if (!good) never = gap; if (good < 5) always = gap + 100; }
  say("Mac's cable changed for the charger's: never seen up to", never); say("and always seen from", always); CHECK(always <= 2300); }
static void sleepyPort() {      // a port controller that does not answer when nothing is in: a pulled cable is seen when the voltage has fallen. In use it does no harm
  House h; h.o.ccSleeps = true; h.o.fallUs = 60000000; h.go(60000); CHECK(h.on()); h.plug(Mac); h.go(8000); CHECK(h.cable()); h.plug(Nothing); const uint64_t t = UNTIL(h, h.on(), 65000); say("Mac out, port controller silent, voltage falls in 60 s", t); h.go(20000); CHECK(h.on() && h.has("backfeed=0")); h.plug(Wall); h.go(9000); CHECK(h.on() && h.told.answer == T30C_CHARGER); }
static void oldKernel() { House h; dockOwner = nullptr; h.go(100000); CHECK(h.told.state == T30C_S_NOTHING && sent.empty()); dockOwner = h.k.get(); h.go(8000); CHECK(h.on()); }
static void words() {      // every word the kernel can say is one the service can store and its status can show
  for (unsigned e = 0; e <= unsigned(End::Look); e++) { const std::string w = word(static_cast<End>(e)); CHECK(!w.empty() && w.size() < sizeof(t30c_line().last) && w.find(' ') == std::string::npos); }
  Order o; for (const std::string &t : {std::string("passed-before"), std::string("stop"), "everyday " + std::to_string(T30C_LEASE), "renew " + std::to_string(T30C_LEASE), std::string("renew 1"), "look " + std::to_string(T30C_LOOK_MOST)}) CHECK(parse(t.c_str(), o)); uint32_t a, b; CHECK(parseWait(("4294967295 " + std::to_string(T30C_WAIT_MOST)).c_str(), a, b)); CHECK(T30C_LOOK_LONG + 1500 <= T30C_LOOK_MOST * 1000);
  isRoot = false; char l[256], ask[] = "0 0"; size_t n = sizeof l; House h; h.go(3000); CHECK(h.told.state == T30C_S_WAIT || h.told.state == T30C_S_BLOCKED); CHECK(joined_sysctl("kern.t30_dock_wait", l, &n, ask, sizeof ask) && errno == EPERM); isRoot = true; h.go(50000); CHECK(h.on());
  uint64_t took = 0; std::string got; Task *t = S.spawn([&] {      // as sysctl(8) does it: written first, then read, and the service's own calls in between
    char wish[32]; snprintf(wish, sizeof wish, "%u 1500", h.k->dock->sequence()); CHECK(!joined_sysctl("kern.t30_dock_wait", nullptr, nullptr, wish, strlen(wish) + 1)); S.sleep(2500000); for (unsigned i = 0; i < 2; i++) { const uint64_t from = S.us; size_t m = sizeof l; CHECK(!joined_sysctl("kern.t30_dock_wait", l, &m, nullptr, 0)); if (!i) took = (S.us - from) / 1000; else CHECK(S.us - from < 5000); got = l; } });
  while (!t->done) S.sleep(1000); S.end(t); CHECK(took >= 1400 && took < 1700 && got.find("v1 seq=") == 0); }

static void days(uint64_t seed, unsigned n)      // everything that happens in a house, at any moment. After each quiet time it must be as the rules say
{
  uint64_t x = seed * 1000003 + 7; const auto chance = [&](uint64_t a, uint64_t b) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; return a + x % (b - a + 1); }; unsigned settled = 0, looks = 0, ons = 0, restarts = 0, kills = 0;
  for (unsigned d = 0; d < n; d++) {
    House h(chance(0, 1), static_cast<Thing>(chance(0, 2))); h.o.ccSleeps = chance(0, 3) == 0; h.o.fallUs = h.o.ccSleeps ? 5000000 : chance(1, 60) * 1000000; h.o.faultUs = chance(0, 1) * 1200000; bool lost = false;      // lost: the kernel may count three failures, because the case's contact went in the middle of a start
    for (const uint64_t end = S.us + 3ull * 3600 * 1000000; S.us < end;) {
      const unsigned what = unsigned(chance(0, 11)); if (what >= 3 && what <= 6) { if (h.o.thing != Nothing) h.plug(Nothing); const uint64_t gap = (chance(2300, 6000) + (h.o.ccSleeps ? 5000 : 0)) * 1000, was = S.us - h.o.since; if (h.o.since && was < gap) h.go((gap - was) / 1000); }      // another cable: for a moment there is none (swaps(): how long it must be)
      switch (what) { case 0: case 1: case 2: h.put(!h.o.attached); break; case 3: case 4: h.plug(Wall); break; case 5: case 6: h.o.macReset = unsigned(chance(50, 2000)); h.o.macSetup = h.o.macReset + unsigned(chance(50, 900)); h.plug(Mac); break; case 7: case 8: if (h.o.thing != Nothing && S.us - h.o.since < 1500000) h.go(1500); h.plug(Nothing); break;      // not sooner: tapped()
       
        case 9: if (h.alive) { h.kill(); kills++; h.go(chance(0, 15000)); if (chance(0, 5) == 0) { h.go(63000); CHECK(h.cable() && !h.k->present()); } h.begin(); } break; case 10: if (chance(0, 2) == 0) { h.restart(false); restarts++; lost = false; } break; case 11: h.k->typing = !h.k->typing; break; }
      h.go(chance(0, 2) ? chance(10, 6000) : chance(5000, 120000));
      if (chance(0, 3) == 0) { if (!h.o.attached) lost = false; h.k->typing = false; if (h.ms() < 60000) h.go(60000 - h.ms()); h.go(75000); settled++; const bool off = !h.o.attached || h.o.thing == Mac; CHECK(h.has("cut=0") && h.has("backfeed=0")); CHECK(off ? h.cable() && !h.k->present() : h.on() || (lost && h.why("three-failures"))); if (h.o.thing == Mac) CHECK(h.told.answer == T30C_COMPUTER); if (!off) CHECK(h.typed() && h.has("port=case")); CHECK(h.d.setting == T30C_AUTO && !h.d.crashes.early && !h.d.crashes.n); CHECK(!h.k->endedHolding && !h.k->sleepKeys); }
    }
    looks += h.count("look"); ons += h.count("everyday");
  }
  printf("joined, days %llu: %u of 3 h, keyboard on %u times, %u looks, %u restarts, service killed %u times, %u quiet times as they must be, %lu lines read: passed\n", (unsigned long long)seed, n, ons, looks, restarts, kills, settled, lines);
}
int main(int argc, char **argv)
{
  static const struct { const char *name; void (*run)(); } all[] = {{"words", words}, {"start", start}, {"charger", charger}, {"Mac", mac}, {"in at the start", startWith}, {"case off and on", caseOff}, {"service dies", dies}, {"service stands still", noRenewal}, {"shutdown", shutdowns}, {"driver hangs", hang}, {"our own 5 V", ownVoltage}, {"our own 5 V, hidden", ownVoltageHidden}, {"our own 5 V, an old offer", ownVoltageOldOffer}, {"old devices", oldDevices}, {"fails after a look", failsAfterLook}, {"changed before the service", earlySwap}, {"nobody answers", nobody},
    {"typing", typing}, {"slow ones", slowOnes}, {"by hand", byHand}, {"keyboard wins", keyboardWins}, {"cables changed", swaps}, {"a cable that only touches", tapped}, {"silent port controller", sleepyPort}, {"old kernel", oldKernel}};
  const unsigned n = sizeof(all) / sizeof(all[0]); if (argc < 2) { printf("%u\n", n); return 0; }
  if (argc > 3 && !strcmp(argv[1], "days")) { days(strtoull(argv[2], nullptr, 10), unsigned(atoi(argv[3]))); return 0; }
  const unsigned i = unsigned(atoi(argv[1])); CHECK(i < n); all[i].run(); printf("joined, %s: passed\n", all[i].name);
}
