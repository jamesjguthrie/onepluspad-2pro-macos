// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run by t30touch-loop.sh, which cuts the functions out of T30Touch.cpp. Compared with an old driver that sends every reading (`oracle`), on the same readings.
// The driver's own pass/sendHeld/moveDue/sendHID/take(head)/watch loop, under simulated time, interrupts, late timers, a jittering and gated clock.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <random>
#include <vector>
#include <deque>
#include <algorithm>
#include <string>
#include "T30TouchPace.h"
#ifdef SCROLL
#include "T30TouchScroll.h"
#endif
using std::vector;
typedef int IOReturn;
#define THREAD_UNINT 0
#define THREAD_WAITING 1
#define THREAD_CONTINUE_NULL 0
enum { kSecondScale = 1000000000, kMicrosecondScale = 1000 };
struct Done {};
static std::mt19937_64 rng;
static uint64_t pick(uint64_t a, uint64_t b) { return a + rng() % (b - a + 1); }
static uint64_t T;      // ns, true time; mach ticks at 13 MHz
struct Pulse { uint64_t at; vector<uint8_t> block; };
static std::deque<Pulse> pulses; static uint64_t endAt;
static vector<uint8_t> chip(61, 0);      // what a read gives now
static bool masked, latched; static uint64_t lostPulses, reissue;
static void (*isr)(); static bool woke, waiting; static uint64_t waitDeadline; static uint32_t cost = 0;
static uint64_t vsyncValue, vsyncNext, vsyncOffUntil; static bool vsyncLive; static uint64_t switchAt, switchTo, clockAt; static void (*onSwitch)(); static void (*onClock)();
static unsigned vjit; static bool dataLatched = true;
static unsigned garbage, disturbed; static uint64_t gOver, gCorner;      // one read in so many gives nonsense: all ones, or anything with 11 to 15 fingers. Never may that reach take()
static unsigned dropOne;      // one interrupt in so many never comes, though the chip has new data; 0: none
static void deliver()
{
  for (;;) {
    uint64_t t = UINT64_MAX; int what = -1;
    if (!pulses.empty() && pulses.front().at < t) t = pulses.front().at, what = 0;
    if (vsyncNext < t) t = vsyncNext, what = 1;
    if (switchAt < t) t = switchAt, what = 2;
    if (clockAt < t) t = clockAt, what = 3;
    if (t > T) return;
    if (what == 0) { chip = pulses.front().block; pulses.pop_front(); if (masked || (dropOne && pick(1, dropOne) == 1)) lostPulses++; else { latched = true; isr(); } }
    else if (what == 1) { if (vsyncNext >= vsyncOffUntil) vsyncValue = (vsyncNext + pick(0, vjit) * 1000) * 13 / 1000; vsyncNext += 17035923; }
    else if (what == 2) { switchAt = UINT64_MAX; onSwitch(); }
    else { clockAt = UINT64_MAX; onClock(); }
  }
}
static void pass_time(uint64_t ns) { T += ns; deliver(); }
static uint64_t mach_absolute_time() { pass_time(pick(0, 3000)); return T * 13 / 1000; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t * 1000 / 13; }
static uint64_t microseconds() { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000; }
static void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *d) { *d = mach_absolute_time() + uint64_t(n) * scale * 13 / 1000; }
static uint64_t blocks, wakesByTimer;
static int assert_wait_deadline(void *, int, uint64_t d) { waiting = true; woke = false; waitDeadline = d; pass_time(pick(0, 2000)); return THREAD_WAITING; }
static void thread_wakeup(void *) { if (waiting) woke = true; }
static unsigned coalesce;
static void thread_block(int)
{
  blocks++;
  const uint64_t dl = waitDeadline * 1000 / 13 + 77, late = pick(0, std::min<uint64_t>(coalesce * 1000ull, dl > T ? (dl - T) / 8 : 0)), at = dl + late;
  while (!woke) {
    uint64_t t = at; if (!pulses.empty()) t = std::min(t, pulses.front().at); t = std::min({t, vsyncNext, switchAt, clockAt});
    if (t > T) T = t; 
    deliver();
    if (!woke && T >= at) { wakesByTimer++; break; }
    if (pulses.empty() && T >= endAt) { waiting = false; throw Done{}; }
  }
  waiting = false; pass_time(pick(5000, 80000));      // until it runs
}
static void IOSleep(unsigned ms) { pass_time(ms * 1000000ull + pick(0, 1000000)); if (pulses.empty() && T >= endAt) throw Done{}; }
static void note(const char *, ...) {}
static uint64_t armcpu_spi_count(uint32_t) { return 0; }
constexpr uint32_t kIntid = 276, kPin = 1u << 9;
constexpr unsigned kWidth = 1600, kHeight = 2560, kContacts = 10, kReportBytes = 2 + 6 * kContacts, kPointerReportBytes = 6;
static uint32_t gTouchPace, gTouchScroll;
static uint64_t gSum = 14695981039346656037ull; static void sum(uint64_t v) { gSum = (gSum ^ v) * 1099511628211ull; }
struct Sent { uint64_t at; vector<uint8_t> bytes; unsigned tag; };
static unsigned gTag;
struct Hid { bool pointer = true, wheel = false; vector<Sent> *out; bool costs = true; IOReturn send(const uint8_t *b, unsigned n = kReportBytes) { out->push_back({T, vector<uint8_t>(b, b + n), gTag}); if (costs) pass_time(pick(10000, cost)); return 0; } };
struct Eint { void write(uint32_t r, uint32_t) { pass_time(pick(0, 1500)); if (r == 0x100) masked = false; if (r == 0xc0) masked = true; } };
struct Gpio { uint32_t read(uint32_t) { return lineLow() ? 0 : 1u << 9; } static bool lineLow(); };
static uint64_t lowUntil; bool Gpio::lineLow() { return rng() % 4 == 0; }
struct T30Touch {
  Eint eint; Gpio gpio; Hid *hid;
  struct Contact { bool on; uint16_t x, y; } contacts[kContacts] = {};
  uint32_t rotate = 90; uint16_t lastX = 0, lastY = 0; unsigned reports = 0;
  t30touch::Pace pace; const uint64_t *refresh = nullptr; uint64_t refreshPeriod = 17036; bool held = false;
  unsigned heldCount = 0, moves = 0, replaced = 0, atOnce = 0;
  static constexpr unsigned kBlock = 61, kReadAlways = 2; uint8_t last[kBlock] = {}, heldBytes[kBlock] = {};
  unsigned reads = 0; uint32_t pending = 0, irqs = 0, strays = 0; bool irqOn = true;
  vector<Sent> taken; T30Touch *oracle = nullptr; uint64_t heldSince = 0;
  void sendHID(const uint8_t *b, unsigned count) { gTag = b[5] | b[6] << 8; sendHID_(b, count); } void sendHID_(const uint8_t *b, unsigned count); void pass(const uint8_t *b, unsigned count); void sendHeld(); uint64_t moveDue();
  int readRegister(uint8_t reg, uint8_t *in, unsigned bytes)
  { static uint8_t snap[61]; if (reg == 2) std::copy(chip.begin(), chip.end(), snap); if (reg == 2 && garbage && pick(1, garbage) == 1) { disturbed++; const bool ones = pick(0, 1); for (uint8_t &v : snap) v = ones ? 0xff : uint8_t(rng()); snap[0] = ones ? 0xff : uint8_t(pick(11, 15)); } memcpy(in, snap + (reg - 2), bytes); pass_time(pick(300000, 600000) ); return reg == 2 && rng() % 200 == 0 ? -1 : 0; }
#ifdef SCROLL
  static constexpr unsigned kScrollReportBytes = 5; static constexpr uint32_t kSilent = 100000;
  bool gestures = false; t30touch::Gesture gesture{kHeight}; uint64_t readAt = 0; unsigned foundUp = 0; uint32_t playWanted = 0; void play(uint32_t) {}
  struct Out { T30Touch *touch; void pointer(uint8_t buttons, uint32_t x, uint32_t y); void scroll(int32_t wheel, int32_t pan); };
  bool choose(); void understand(const uint8_t *b, unsigned count); void gestureTick(); uint64_t gestureNext() const; t30touch::Refresh panel() const;
#endif
  struct Seen { uint64_t at; bool on[10] = {}, fresh[10] = {}; int x[10] = {}, y[10] = {}; }; vector<Seen> seen;      // what take() was told, read here a second time: places on the desktop
  void take(const uint8_t *b, unsigned count)      // the head of the driver's take()
  {
    if (!memcmp(b, last, sizeof(last))) return;
    memcpy(last, b, sizeof(last)); gOver += count > kContacts;
    if (oracle) { const uint64_t t = T; oracle->sendHID(b, count); T = t; }
    { Seen s{T}; bool twice[16] = {}; for (unsigned i = 0; i < count && i < 10; i++) { const uint8_t *p = b + 1 + 6 * i; const unsigned id = p[2] >> 4, ev = p[0] >> 6; if (id > 9 || ev == 3 || twice[id]) continue; twice[id] = true; if (ev == 1) continue;
      const int rx = (p[0] & 15) << 8 | p[1], ry = (p[2] & 15) << 8 | p[3]; s.on[id] = true; s.fresh[id] = ev == 0; s.x[id] = std::max(0, 2559 - ry); s.y[id] = 1599 - std::max(0, 1599 - rx); } seen.push_back(s); }
#ifdef SCROLL
    if (hid) { if (choose()) understand(b, count); else pass(b, count); }
#else
    if (hid) pass(b, count);
#endif
    pass_time(pick(0, 100000));
  }
  void loop()
  {
    unsigned errors = 0, again = 0, lows = 0, told = 0; uint64_t shown = microseconds();
#include "t30touch-loop.inc"
  }
};
#ifdef SCROLL
constexpr unsigned kScrollReportBytes = 5; static t30touch::Tune gTune;
#endif
#define sendHID_def 1
#include "t30touch-body.inc"
static T30Touch *D;
static void isrf() { if (!latched) return; D->eint.write(0xc0, 0); latched = false; D->irqs++; D->pending = 1; thread_wakeup(&D->pending); }

struct Finger { bool on = false; unsigned id, x, y; bool fresh; };
#ifdef SCROLL
// t30-touch-scroll=1: judged from the readings the driver took and the reports it sent. kind 2: one finger, 3: two that move together, 0 and 1: anything
static uint64_t gTouches, gScrolled, gDrags, gLate, gLifts, gRunOuts, gSwitched, gHole;
static uint64_t judge(const T30Touch &d, const vector<Sent> &got, const vector<Sent> &all, int kind, unsigned long long run, bool switched)
{
  uint64_t bad = 0; static unsigned said; const auto wrong = [&](const char *what, long long a = 0, long long b = 0) { bad++; if (said++ < 6) printf("run %llu: %s (%lld, %lld)\n", run, what, a, b); };
  const auto word = [](const Sent &s, int i) { return int(int16_t(s.bytes[i] | s.bytes[i + 1] << 8)); };
  if (switched) {      // the switch turned while it ran: nothing may be left down, whichever way was on
    if (!d.gestures && dropOne) { gHole += !got.empty() && got.back().bytes[0] == 2 && got.back().bytes[1]; return 0; }      // the old way does not notice when the interrupt of the lift never came, and is to stay as it was
    for (const auto &c : d.contacts) if (c.on) wrong("a finger of the old way is down at the end"); if (d.gesture.fingers() || d.gesture.pressed()) wrong("a finger or button of the new way is down at the end");
    int down = 0; for (const Sent &s : got) if (s.bytes[0] == 2) down = s.bytes[1]; else if (down) wrong("scrolls with a button down"); if (down) wrong("the button is down at the end"); gSwitched++; return bad;
  }
  int buttons = 0, x = -1, y = -1; int64_t wheel = 0, pan = 0; struct Touch { int x0, y0, x1, y1; }; vector<Touch> mine, old;
  for (const Sent &s : got) {
    if (s.bytes[0] == 3) { if (s.bytes.size() != 5) wrong("length of a scroll report"); if (buttons) wrong("scrolls with a button down"); wheel += word(s, 1); pan += word(s, 3); continue; }
    if (s.bytes.size() != 6 || s.bytes[0] != 2) { wrong("an unknown report"); continue; }
    const int b = s.bytes[1], nx = word(s, 2), ny = word(s, 4); if ((b != 0) != (buttons != 0) && (nx != x || ny != y)) wrong("the button changes away from the pointer", nx, x);
    if (b == 1 && !buttons) mine.push_back({nx, ny, nx, ny}); if (b == 1) mine.back().x1 = nx, mine.back().y1 = ny; buttons = b; x = nx; y = ny;
  }
  if (buttons) wrong("the button is down at the end"); if (d.gestures && d.gesture.fingers()) wrong("a finger is down at the end");
  gLate += d.gesture.counts.late; gLifts += d.foundUp; gRunOuts += d.gesture.counts.runs;
  bool landedAgain = false; for (size_t i = 1; i < d.seen.size(); i++) for (int f = 0; f < 10; f++) if (d.seen[i].on[f] && d.seen[i - 1].on[f] && d.seen[i].fresh[f]) landedAgain = true;      // its "up" was lost: the old way drags on
  if (kind == 2 && !landedAgain) {      // the same touches as the old way: pressed, let go and dragged between the same places
    int down = 0; for (const Sent &s : all) { const int nx = word(s, 2), ny = word(s, 4); if (s.bytes[1] && !down) old.push_back({nx, ny, nx, ny}); if (s.bytes[1]) old.back().x1 = nx, old.back().y1 = ny; down = s.bytes[1]; }
    if (wheel || pan) wrong("one finger scrolls"); if (old.size() != mine.size()) wrong("touches", (long long)mine.size(), (long long)old.size());
    else for (size_t i = 0; i < old.size(); i++) { gTouches++; if (memcmp(&old[i], &mine[i], sizeof(Touch))) wrong("a touch between other places", mine[i].x0 - old[i].x0, mine[i].x1 - old[i].x1); }
  }
  if (kind == 3) for (size_t i = 0, r = 0; i < d.seen.size();) {      // gesture by gesture: what was sent is the way of the middle, to less than a point; nothing if the first finger was dragging already
    size_t e = i; double hx = 0, hy = 0; bool started = false, again = false; const auto both = [&](size_t k) { return d.seen[k].on[0] && d.seen[k].on[1]; }; const uint64_t from = d.seen[i].at;
    for (; e < d.seen.size() && (d.seen[e].on[0] || d.seen[e].on[1]); e++) {
      const auto &s = d.seen[e]; const auto &q = d.seen[e ? e - 1 : 0]; if (e > i) for (int f : {0, 1}) again |= s.on[f] && q.on[f] && s.fresh[f];
      if (e > i && both(e) && both(e - 1)) { for (int f : {0, 1}) hx += s.x[f] - q.x[f], hy += s.y[f] - q.y[f]; if (hx * hx + hy * hy > 256) started = true; }
    }
    if (e == i) { i++; continue; }
    size_t n = e; while (n < d.seen.size() && !d.seen[n].on[0] && !d.seen[n].on[1]) n++; const uint64_t until = n < d.seen.size() ? d.seen[n].at : UINT64_MAX;      // the next one begins
    int64_t w = 0, p = 0; int down = 0, px = 0, py = 0; bool dragged = false, clicked = false;
    (void)from; for (; r < got.size() && (got[r].at < until || got[r].bytes[0] == 3); r++) {      // the last of the way goes out when the next finger lands, before the pointer leaves
      const Sent &s = got[r]; if (s.bytes[0] == 3) { w += word(s, 1), p += word(s, 3); continue; }
      const int nx = word(s, 2) * 2559 / 32767, ny = word(s, 4) * 1599 / 32767; if (s.bytes[1] == 1 && !down) px = nx, py = ny, clicked = true; if (s.bytes[1] == 1 && (nx - px) * (nx - px) + (ny - py) * (ny - py) > 230) dragged = true; down = s.bytes[1];
    }
    bool pairs = false; for (size_t k = i; k < e; k++) pairs |= both(k); i = n; if (again) continue;
    if (dragged) { gDrags++; if (w || p) wrong("a drag that scrolls", w, p); continue; }
    if (pairs && clicked && !d.gesture.counts.late) wrong("a click"); if (!pairs) continue;
    if (!started) { if (w || p) wrong("scrolls before the fingers have moved", w, p); continue; }
    gScrolled++; if (gTune.runOutMs) continue; const double per = double(gTune.points) * gTune.speed / 512000;
    if (std::abs(p - hx * per) >= 1 || std::abs(w + hy * per) >= 1) wrong("the fingers' way and the wheel", (long long)(-hy * per), w);
  }
  return bad;
}
#endif
int main(int argc, char **argv)
{
  const int kind = argc > 1 ? atoi(argv[1]) : 0;      // 1: also odd readings (repeated downs, ghosts, double ids)
  const bool pointer = argc > 2 ? atoi(argv[2]) != 0 : true, poll = argc > 3 && atoi(argv[3]), scroll = argc > 4 && atoi(argv[4]); garbage = argc > 5 && atoi(argv[5]) ? 40 : 0;
#ifndef SCROLL
  if (scroll) return 2;
#endif
  uint64_t bad = 0, readings = 0, movesSent = 0, replacedAll = 0, atOnceAll = 0, maxAge = 0, runs = 3000, worstBlocks = 0, setLoss = 0, heldEnd = 0, stuck = 0, stuckDown = 0, oldDown = 0, wrongBytes = 0, twice = 0, slots = 0;
  for (uint64_t run = 0; run < runs; run++) {
    rng.seed(run * 7919 + 13 * kind); T = pick(1, 4) == 1 ? pick(1000, 40000000) : pick(1000000000ull, 400000000000ull); const uint64_t t0 = T;
    pulses.clear(); std::fill(chip.begin(), chip.end(), 0); masked = latched = false; waiting = woke = false; cost = 10000 + unsigned(pick(0, 3) * 400000); coalesce = unsigned(pick(0, 1000)); vjit = unsigned(pick(0, 2) * 60);
    vsyncNext = T + pick(0, 17000000); vsyncValue = run % 5 == 0 ? 0 : (T > 200000000000ull && run % 3 == 0 ? (T - pick(1000000000ull, 190000000000ull)) : T) * 13 / 1000; vsyncOffUntil = run % 3 == 0 ? T + pick(0, 1500000000) : 0;
    Finger f[4]; for (unsigned i = 0; i < 4; i++) f[i].id = i;
    uint64_t t = T + 3000000; const unsigned n = unsigned(pick(20, 150));
    for (unsigned k = 0; k < n + 6; k++) {
      const bool ending = k >= n;
      if (kind == 3) {      // two fingers: the second up to two readings after the first, they move together, one lifts up to two readings before the other
        static int at, length, first, last, vx, vy; if (k == 0) at = -int(pick(1, 5)), length = 0;
        for (auto &g : f) g.fresh = false;
        if (at == length) at = -int(pick(2, 12)), length = 0;
        if (++at == 0) { length = int(pick(6, 40)); first = int(pick(0, 2)); last = int(pick(0, 2)); vx = int(pick(0, 50)) - 25; vy = int(pick(0, 50)) - 25; f[0] = {true, 0, unsigned(pick(500, 1100)), unsigned(pick(700, 1800)), true}; f[1] = {false, 1, f[0].x + unsigned(pick(0, 100)), f[0].y + unsigned(pick(150, 380)), false}; }
        if (at >= 0) { if (at == first) f[1].on = f[1].fresh = true; const bool moves = at > first && at < length - last; if (moves) for (int i : {0, 1}) f[i].x = unsigned(std::clamp(int(f[i].x) + vx + int(pick(0, 2)), 0, 1599)), f[i].y = unsigned(std::clamp(int(f[i].y) + vy + int(pick(0, 2)), 0, 2559));
          if (at == length - last && last) f[1].on = false, f[1].fresh = true; if (at == length || ending) for (int i : {0, 1}) if (f[i].on) f[i].on = false, f[i].fresh = true; if (ending) at = length; }
      } else for (auto &g : f) { if (kind == 2 && g.id) break; g.fresh = false; if (!g.on && !ending && pick(0, g.id ? 40 : 12) == 0) g = {true, g.id, unsigned(pick(0, 1599)), unsigned(pick(0, 2559)), true}; else if (g.on && (ending || pick(0, 25) == 0)) g.on = false, g.fresh = true; else if (g.on && pick(0, 9)) { g.x = std::min(1599u, g.x + unsigned(pick(0, 9))); g.y = std::min(2559u, g.y + unsigned(pick(0, 9))); } }
      vector<uint8_t> b(61, 0xff); unsigned c = 0, at = 1; auto put = [&](unsigned ev, unsigned id, unsigned x, unsigned y) { if (at + 6 > 61) return; b[at] = uint8_t(ev << 6 | x >> 8); b[at + 1] = x & 255; b[at + 2] = uint8_t(id << 4 | y >> 8); b[at + 3] = y & 255; b[at + 4] = 20; b[at + 5] = 0x10; at += 6; };
      for (auto &g : f) if (g.on) { unsigned ev = g.fresh ? 0 : 2; if (kind == 1 && pick(0, 15) == 0) ev = 0; if (kind == 1 && pick(0, 60) == 0) ev = 3; put(ev, g.id, g.x, g.y); c++; }
      for (auto &g : f) if (!g.on && g.fresh) put(1, g.id, g.x, g.y);
      if (kind == 1 && pick(0, 30) == 0 && c) { put(2, unsigned(pick(0, 11)), 5, 5); c++; }
      if (kind == 1 && c > 1 && pick(0, 30) == 0) b[1 + 2] = b[7 + 2];
      b[0] = uint8_t(c); { static vector<uint8_t> was; static unsigned tag; b[5] = b[6] = 0; if (k == 0) was.clear(), tag = 0; if (b != was) was = b, tag++; b[5] = tag & 255; b[6] = uint8_t(tag >> 8); }
      if (c <= 2) std::fill(b.begin() + 13, b.end(), uint8_t(0));      // the driver reads 13 bytes only
      { bool any = c; for (auto &g : f) any |= g.fresh; if (!any) { t += 9000000; continue; } }
      pulses.push_back({t, b}); t += pick(8000000, 11000000); if (pick(0, 40) == 0) t += pick(0, 400000000);
    }
    endAt = t + (scroll ? 900000000 : 100000000);
#ifdef SCROLL
    gTouchScroll = scroll; gTune = {}; if (scroll && rng() % 2) { gTune.runOutMs = rng() % 3 ? 0 : unsigned(pick(1, 3000)); gTune.speed = unsigned(pick(10, 300)); gTune.points = rng() % 2 ? 960 : 1920; gTune.holdMs = kind == 3 ? 60 : unsigned(pick(0, 120)); gTune.behindUs = rng() % 2 ? 9000 : unsigned(pick(0, 30000)); } if (scroll && kind == 3) gTune.runOutMs = rng() % 4 ? 0 : gTune.runOutMs;
#endif
    vector<Sent> got, all; Hid h{pointer, scroll, &got, true}, o{pointer, false, &all, false}; T30Touch d, old; d.hid = &h; old.hid = &o; d.oracle = &old; D = &d; isr = isrf; d.irqOn = !poll; if (poll) for (auto &p : pulses) (void)p;
    gTouchPace = unsigned(pick(0, 5) ? 12000 : pick(1, 15999)); switchAt = run % 4 == 1 ? T + pick(0, 900000000) : UINT64_MAX; onSwitch = [] { gTouchPace = pick(0, 1) ? 0 : unsigned(pick(1, 15999)); };
    static uint64_t *cell; cell = &vsyncValue; clockAt = run % 5 == 1 ? T + pick(0, 900000000) : UINT64_MAX; onClock = [] { D->refreshPeriod = 17035; D->refresh = cell; };
    if (run % 5 > 1) onClock();
    dropOne = scroll && run % 3 == 2 ? 25 : 0; const bool switched = scroll && run % 4 == 3; if (switched) { switchAt = T + pick(0, 300000000); onSwitch = [] { gTouchScroll = !gTouchScroll; switchAt = T + pick(1000000, 300000000); if (T > endAt - 600000000) switchAt = UINT64_MAX; }; }
    blocks = 0; try { d.loop(); } catch (Done) {}
    if (d.held) heldEnd++, bad++;
    for (const Sent &s : got) { sum(s.at); for (uint8_t v : s.bytes) sum(v); } for (size_t i = 1; pointer && i < got.size(); i++) if (got[i].bytes[0] == 2 && got[i].bytes[1] && !got[i - 1].bytes[1] && got[i].bytes[2] == 0xff && got[i].bytes[3] == 0x7f && !got[i].bytes[4] && !got[i].bytes[5]) gCorner++;
#ifdef SCROLL
    if (scroll) {
      bad += judge(d, got, all, kind, run, switched); readings += d.seen.size(); movesSent += d.gesture.counts.moves; replacedAll += d.gesture.counts.replaced; atOnceAll += d.gesture.counts.atOnce; worstBlocks = std::max(worstBlocks, blocks * 1000 / ((T - t0) / 1000000 + 1));
      if (!got.empty() && got.back().bytes[0] == 2 && got.back().bytes[1] && !(switched && !d.gestures && dropOne)) stuckDown++; if (!all.empty() && all.back().bytes[1] & 1) oldDown++; continue;
    }
#endif
    // `got` must be `all` without some moves: same downs, ups and set changes, same order, and before each of them the last place before it
    size_t j = 0; auto same = [](const Sent &a, const Sent &b) { return a.tag == b.tag; }; auto set = [&](const Sent &s) { std::string r; if (pointer) { r.push_back(char(s.bytes[1])); return r; } for (unsigned i = 0; i < s.bytes[61]; i++) { r.push_back(char(s.bytes[1 + 6 * i])); r.push_back(char(s.bytes[2 + 6 * i])); } return r; };
    for (size_t i = 0; i < all.size(); i++) {
      const bool change = i && set(all[i]) != set(all[i - 1]), before = i + 1 < all.size() && set(all[i + 1]) != set(all[i]), lastOne = i + 1 == all.size();
      if (j < got.size() && same(all[i], got[j])) { if (all[i].bytes != got[j].bytes) wrongBytes++; maxAge = std::max(maxAge, got[j].at - all[i].at); j++; continue; }
      if (change || before || lastOne || i == 0) { if (setLoss++ < 3) printf("run %llu: report %zu of %zu missing (change %d, last before a change %d)\n", (unsigned long long)run, i, all.size(), change, before); bad++; }
    }
    if (j != got.size()) { bad++; if (stuck++ < 3) printf("run %llu: %zu reports out of order\n", (unsigned long long)run, got.size() - j); }
    if (!got.empty() && got.back().bytes[1] & 1 && pointer) { static unsigned said; stuckDown++; if (all.back().bytes[1] & 1) oldDown++; if (said++ < 2) printf("run %llu: the button is DOWN at the end, at %u,%u (old way: %s)\n", (unsigned long long)run, got.back().bytes[2] | got.back().bytes[3] << 8, got.back().bytes[4] | got.back().bytes[5] << 8, all.back().bytes[1] & 1 ? "down too" : "up"); }
    readings += all.size(); movesSent += d.moves; replacedAll += d.replaced; atOnceAll += d.atOnce; worstBlocks = std::max(worstBlocks, blocks * 1000 / ((T - t0) / 1000000 + 1));
    (void)twice; (void)slots;
  }
  printf("kind %d %s %s: %llu changes, moves sent %llu, replaced %llu, at once %llu; oldest %llu us; most blocks/s %llu; pulses lost %llu; held at the end %llu; button down at the end %llu (old way %llu); other contents %llu; sum %016llx; %llu BAD\n", kind, pointer ? "pointer" : "touch", poll ? "poll" : "irq",
         (unsigned long long)readings, (unsigned long long)movesSent, (unsigned long long)replacedAll, (unsigned long long)atOnceAll, (unsigned long long)maxAge / 1000, (unsigned long long)worstBlocks, (unsigned long long)lostPulses, (unsigned long long)heldEnd, (unsigned long long)stuckDown, (unsigned long long)oldDown, (unsigned long long)wrongBytes, (unsigned long long)gSum, (unsigned long long)bad);
  if (garbage) printf("  disturbed reads %u, taken for fingers %llu, presses in the top right corner %llu: %llu BAD\n", disturbed, (unsigned long long)gOver, (unsigned long long)gCorner, (unsigned long long)(gOver + gCorner));
#ifdef SCROLL
  if (scroll) printf("  two fingers scroll: %llu touches of one finger as the old way, %llu scrolls summed up, %llu drags with a late second finger, %llu second fingers after the press, %llu run-outs, %llu lifts found by looking, %llu runs with the switch turned (%llu ended the old way with the interrupt of the lift lost: button down)\n", (unsigned long long)gTouches, (unsigned long long)gScrolled, (unsigned long long)gDrags, (unsigned long long)gLate, (unsigned long long)gRunOuts, (unsigned long long)gLifts, (unsigned long long)gSwitched, (unsigned long long)gHole);
#endif
}
