// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of T30TouchScroll.h: random fingers (up to 10, slots changing, "up"s lost, landings lost), readings every ~9 ms, a refresh clock that jitters, is missing or stops.
// c++ -std=c++20 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -o /tmp/scroll drivers/tests/t30touchscroll-host.cpp && /tmp/scroll
#include "../T30TouchScroll.h"
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>
using namespace t30touch;
static std::mt19937_64 rng;
static uint64_t pick(uint64_t a, uint64_t b) { return a + rng() % (b - a + 1); }
struct Report { uint64_t at; bool scroll; int a, b, c; };      // scroll: wheel, pan; pointer: x, y, buttons
struct Out { std::vector<Report> all; uint64_t now = 0; void pointer(uint8_t b, uint32_t x, uint32_t y) { all.push_back({now, false, int(x), int(y), b}); } void scroll(int32_t w, int32_t p) { all.push_back({now, true, w, p, 0}); } };
static unsigned bad, told;
#define CHECK(ok, ...) do { if (!(ok)) { bad++; if (told++ < 12) { printf("%s:%d run %llu: ", __func__, __LINE__, static_cast<unsigned long long>(gRun)); printf(__VA_ARGS__); puts(""); } } } while (0)
static uint64_t gRun;
constexpr uint64_t kPeriod = 17036;

struct World {      // the time, the panel, the thread that sleeps until next()
  Gesture g{2560}; Tune tune; Out out; uint64_t now, refresh, stamp; bool clock = true; uint32_t phase = kPhase; unsigned late = 300, jitter = 300;
  uint64_t slot = 0; unsigned twice = 0, spins = 0;
  explicit World(uint64_t at) : now(at), refresh(at > 20000 ? at - pick(0, 17000) : at), stamp(refresh) {}
  Refresh panel() const { return {clock ? stamp : 0, kPeriod, phase}; }
  void pass(uint64_t to) { while (refresh + kPeriod + jitter <= to) { refresh += kPeriod; stamp = refresh + pick(0, jitter); } now = to; out.now = to; }
  void until(uint64_t end)      // wakes for what is due, a little late as a thread does
  {
    for (;;) {
      const uint64_t at = g.next(tune, panel());
      if (!at || at > end) break;
      const uint64_t from = now; pass(std::max(now, std::min(end, at + pick(0, late)))); g.tick(now, tune, panel(), out);
      const uint64_t then = g.next(tune, panel()); CHECK(!then || then > now, "due at %llu, but it is %llu", static_cast<unsigned long long>(then), static_cast<unsigned long long>(now));
      if (now == from && ++spins > 1000) { CHECK(false, "no progress"); break; }
      if (now != from) spins = 0;
    }
    pass(std::max(now, end));
  }
  void read(const Points &p) { g.reading(p, now, tune, panel(), out); const uint64_t then = g.next(tune, panel()); CHECK(!then || then > now, "after a reading: due at %llu, now %llu", static_cast<unsigned long long>(then), static_cast<unsigned long long>(now)); }
};
// Did both fall into one refresh, as the driver counts them (T30TouchPace.h)? `refresh`: the panel's own time, without the jitter of its stamps
static bool sameRefresh(const World &w, uint64_t first, uint64_t second)
{
  const uint64_t from = w.refresh % kPeriod + kPeriod;      // a report just before the edge belongs to either side, as its refresh was stamped late or not
  for (uint64_t edge : {uint64_t(kJitter), uint64_t(kJitter - w.jitter)}) if (slotStart(from, kPeriod, w.phase, first + edge) != slotStart(from, kPeriod, w.phase, second + edge)) return false;
  return true;
}
struct Finger { bool on = false, fresh = false; int x = 0, y = 0; };
static Points points(const Finger (&f)[kFingers]) { Points p; for (unsigned i = 0; i < kFingers; i++) if (f[i].on) { p.down = uint16_t(p.down | 1u << i); if (f[i].fresh) p.fresh = uint16_t(p.fresh | 1u << i); p.x[i] = uint16_t(f[i].x); p.y[i] = uint16_t(f[i].y); } return p; }
static int within(int v, int most) { return v < 0 ? 0 : v > most ? most : v; }
static void setUp(World &w)
{
  w.clock = pick(0, 7); w.phase = pick(0, 9) ? uint32_t(pick(1, 15999)) : 0; w.late = pick(0, 1) ? 300 : 3000; w.jitter = pick(0, 1) ? 300 : 0;
  if (pick(0, 2) == 0) { static const unsigned sizes[] = {960, 1280, 1920}; w.tune.points = sizes[pick(0, 2)]; w.tune.speed = uint32_t(pick(10, 400)); w.tune.flip = uint32_t(pick(0, 3)); w.tune.holdMs = uint32_t(pick(0, 3) ? pick(0, 120) : 0); w.tune.runOutMs = uint32_t(pick(0, 3) ? pick(1, 3000) : 0); w.tune.rightClick = pick(0, 1); w.tune.stopFast = uint32_t(pick(0, 3) ? pick(0, 3000) : 0); }
}

// 1. Anything at all. What must hold for every sequence of readings, judged from the readings and the reports only.
static uint64_t anything(unsigned runs)
{
  uint64_t readings = 0, swallowed = 0, hands = 0, rights = 0;
  for (gRun = 0; gRun < runs; gRun++) {
    rng.seed(gRun); World w(pick(0, 3) ? pick(1000000, 1ull << 42) : pick(1, 50000)); setUp(w);
    Finger f[kFingers]; uint64_t noneSince = w.now; const unsigned most = unsigned(pick(1, 10)); bool several = false; int px = -1, py = -1; size_t seen = 0; int vx = 0, vy = 0; int buttons = 0;
    int64_t halfX = 0, halfY = 0, sentWheel = 0, sentPan = 0; bool counting = true; (void)halfX; (void)halfY; (void)counting;
    for (unsigned n = unsigned(pick(20, 200)); n--;) {
      const uint64_t to = w.now + (pick(0, 30) ? pick(7000, 11000) : pick(10000, 2500000)); w.until(to); readings++;
      if (pick(0, 40) == 0) setUp(w);      // the switches turned meanwhile
      if (pick(0, 12) == 0) vx = int(pick(0, 60)) - 30, vy = int(pick(0, 60)) - 30;
      bool any = false, stays = false;      // stays: at least one finger is still the same touch; if not, this is a new one
      for (unsigned i = 0; i < kFingers; i++) {
        Finger &g = f[i]; const Finger was = g; g.fresh = false;
        if (!g.on && i < most && pick(0, 14) == 0) g = {true, pick(0, 20) != 0, int(pick(0, 2559)), int(pick(0, 1599))};      // now and then its "down" is lost
        else if (g.on && pick(0, 14) == 0) { if (pick(0, 5) == 0) g = {true, true, int(pick(0, 2559)), int(pick(0, 1599))}; else g.on = false; }      // or its "up"
        else if (g.on) g.x = within(g.x + vx + int(pick(0, 4)) - 2, 2559), g.y = within(g.y + vy + int(pick(0, 4)) - 2, 1599), g.fresh = pick(0, 60) == 0;      // a "down" repeated
        any |= g.on; stays |= was.on && g.on && !(g.fresh && (g.x - was.x) * (g.x - was.x) + (g.y - was.y) * (g.y - was.y) > kAnother * kAnother);
      }
      if (pick(0, 25) == 0) { for (Finger &g : f) g.on = false; any = stays = false; }
      unsigned down = 0; for (Finger &g : f) down += g.on;
      if (!stays) { CHECK(!several || [&] { for (size_t i = seen; i < w.out.all.size(); i++) if (!w.out.all[i].scroll && !(w.out.all[i].c == 2)) return false; return true; }(), "a pointer report before the new touch"); several = false; }
      const bool before = several; const size_t from = w.out.all.size();
      w.read(points(f));
      // what came out up to here, in the order it came
      for (; seen < w.out.all.size(); seen++) {
        const Report &r = w.out.all[seen]; const bool now = seen >= from;      // sent by this reading, not by the time before it
        if (r.scroll) { CHECK(r.a || r.b, "an empty scroll report"); CHECK(!buttons, "scrolls with a button down"); CHECK(std::abs(r.a) <= 32767 && std::abs(r.b) <= 32767, "too much"); sentWheel += r.a; sentPan += r.b; continue; }
        CHECK(r.a >= 0 && r.a < 2560 && r.b >= 0 && r.b < 1600, "outside: %d,%d", r.a, r.b);
        if (r.c && !buttons) CHECK(px == r.a && py == r.b, "pressed at %d,%d, but the pointer was at %d,%d", r.a, r.b, px, py);
        if (!r.c && buttons) CHECK(px == r.a && py == r.b, "let go at %d,%d instead of %d,%d", r.a, r.b, px, py);
        CHECK(!(buttons && r.c && buttons != r.c), "from one button to the other");
        if (before && several && !now) CHECK(false, "a pointer report while two fingers are down or left over");
        px = r.a; py = r.b; buttons = r.c;
      }
      if (!any) { several = false; } else if (down > 1) several = several || !w.g.pressed();      // two fingers that are no drag: from now on nothing but scrolling until all are up
      CHECK(stays || !any || !w.g.pressed() || !w.tune.holdMs, "the button stays down though its finger was lifted and another landed");
      if (any) noneSince = 0; else if (!noneSince) noneSince = w.now;
      CHECK(!noneSince || w.now <= noneSince + kClick || !w.g.pressed(), "no finger, but a button is down");
      if (several) CHECK(!w.g.pressed(), "a button is down while two fingers scroll");
    }
    for (Finger &g : f) g.on = false;
    w.until(w.now + 9000); w.read(points(f)); w.until(w.now + 60000); CHECK(!w.g.pressed() && !w.g.fingers(), "the button stays down at the end");
    w.until(w.now + 40000000); CHECK(w.g.idle(), "never comes to rest"); CHECK(!w.g.next(w.tune, w.panel()), "still wants the time");
    CHECK(w.out.all.empty() || w.out.all.back().scroll || !w.out.all.back().c, "the last report has a button down");
    CHECK(w.g.counts.wheel == sentWheel + [&] { int64_t s = 0; for (; seen < w.out.all.size(); seen++) if (w.out.all[seen].scroll) s += w.out.all[seen].a; return s; }(), "the count of the wheel is wrong"); (void)sentPan;
    swallowed += w.g.counts.swallowed; hands += w.g.counts.twoHands; rights += w.g.counts.rightClicks;
  }
  printf("anything: %llu taps that only stopped a run-out, %llu clicks of two hands, %llu right clicks\n", static_cast<unsigned long long>(swallowed), static_cast<unsigned long long>(hands), static_cast<unsigned long long>(rights));
  return readings;
}

// 2. One finger: today's reports (down at the landing, moves, up where the last move was) behind one report that only takes the pointer there
static uint64_t oneFinger(unsigned runs)
{
  uint64_t touches = 0, latest = 0;
  for (gRun = 0; gRun < runs; gRun++) {
    rng.seed(gRun + 1000000); World w(pick(1000000, 1ull << 40)); setUp(w); w.phase = pick(0, 3) ? w.phase : 0; if (pick(0, 1)) w.tune.holdMs = kHoldMs;
    const unsigned id = unsigned(pick(0, 9));
    for (unsigned touch = 0; touch < 6; touch++, touches++) {
      w.until(w.now + pick(30000, 400000)); w.out.all.clear();
      Finger f[kFingers]; Finger &g = f[id]; g = {true, true, int(pick(0, 2559)), int(pick(0, 1599))}; const int x0 = g.x, y0 = g.y; const uint64_t landed = w.now;
      const bool still = pick(0, 1); int vx = int(pick(0, 40)) - 20, vy = int(pick(0, 40)) - 20; w.read(points(f)); g.fresh = false;
      CHECK(w.out.all.size() >= 1 && !w.out.all[0].scroll && !w.out.all[0].c && w.out.all[0].a == x0 && w.out.all[0].b == y0 && w.out.all[0].at == landed, "the pointer does not come at once");
      std::vector<std::pair<int, int>> way{{x0, y0}}; uint64_t strayedAt = 0;
      for (unsigned n = unsigned(pick(0, 40)); n--;) {
        w.until(w.now + pick(8000, 10500)); if (!still) g.x = within(g.x + vx, 2559), g.y = within(g.y + vy, 1599); else if (pick(0, 3) == 0) g.x = within(x0 + int(pick(0, 8)) - 4, 2559);
        way.push_back({g.x, g.y}); w.read(points(f)); if (!strayedAt && (g.x - x0) * (g.x - x0) + (g.y - y0) * (g.y - y0) > kMove * kMove) strayedAt = w.now;
      }
      w.until(w.now + pick(8000, 10500)); const uint64_t lift = w.now; g.on = false; w.read(points(f)); w.until(lift + 25000);
      auto &r = w.out.all; size_t down = 0, up = 0; unsigned presses = 0; for (size_t i = 0; i < r.size(); i++) { CHECK(!r[i].scroll, "one finger scrolls"); if (r[i].c && (!i || !r[i - 1].c)) down = i, presses++; if (!r[i].c && i && r[i - 1].c) up = i; }
      CHECK(presses == 1 && down == 1 && up == r.size() - 1, "%u presses, down is report %zu, up %zu of %zu", presses, down, up, r.size()); if (presses != 1 || !up) continue;
      CHECK(r[1].a == x0 && r[1].b == y0, "pressed elsewhere");
      const uint64_t hold = w.tune.holdMs * 1000ull, due = std::min({landed + hold, lift, strayedAt ? std::max(strayedAt, landed + std::min<uint64_t>(hold, kEarly)) : UINT64_MAX}); latest = std::max(latest, r[1].at - landed);
      CHECK(r[1].at >= std::min(lift, landed + std::min<uint64_t>(hold, kEarly)) && r[1].at <= due + w.late, "pressed after %llu us, due after %llu", static_cast<unsigned long long>(r[1].at - landed), static_cast<unsigned long long>(due - landed));
      CHECK(r[up].a == r[up - 1].a && r[up].b == r[up - 1].b && r[up].c == 0, "the up is elsewhere"); CHECK(r[up].at <= std::max(lift, r[1].at + kClick) + w.late, "the up is late");
      if (way.size() > 1) CHECK(r[up].a == way.back().first && r[up].b == way.back().second, "ends at %d,%d, the finger at %d,%d", r[up].a, r[up].b, way.back().first, way.back().second);
      size_t k = 0; for (size_t i = 2; i < up; i++) { while (k < way.size() && (way[k].first != r[i].a || way[k].second != r[i].b)) k++; CHECK(k < way.size() && r[i].c == 1, "a move to where the finger was not, or out of order"); }
      if (w.phase && w.clock) for (size_t i = 3; i + 1 < up; i++) CHECK(!sameRefresh(w, r[i - 1].at, r[i].at), "two moves in one refresh, %llu us apart", static_cast<unsigned long long>(r[i].at - r[i - 1].at));
    }
  }
  printf("one finger: %llu touches, pressed %llu us after the landing at the latest\n", static_cast<unsigned long long>(touches), static_cast<unsigned long long>(latest));
  return touches;
}

// 3. Two fingers (others may join and leave): no button, the pointer still, the way of the middle comes out whole, at most one report a refresh, the run-out as it should be
static void twoFingers(unsigned runs)
{
  uint64_t gestures = 0, runsOut = 0, reports = 0, oldest = 0, taps = 0; double worst = 0;
  for (gRun = 0; gRun < runs; gRun++) {
    rng.seed(gRun + 2000000); World w(pick(1000000, 1ull << 40)); setUp(w); w.clock = pick(0, 9); if (!w.phase) w.phase = kPhase; w.late = 300; if (w.tune.holdMs < 25) w.tune.holdMs = kHoldMs;
    unsigned ids[kFingers]; for (unsigned i = 0; i < kFingers; i++) ids[i] = i; for (unsigned i = 9; i; i--) std::swap(ids[i], ids[pick(0, i)]);
    Finger f[kFingers]; Finger &A = f[ids[0]], &B = f[ids[1]]; const int x0 = int(pick(800, 1700)), y0 = int(pick(500, 1100));
    A = {true, true, x0, y0}; w.read(points(f)); A.fresh = false; const uint64_t landed = w.now;
    if (pick(0, 1)) w.until(w.now + pick(8000, 22000)); else { w.out.all.clear(); }      // in the same reading, or up to 22 ms later
    if (w.now == landed) { w.g = Gesture(2560); f[ids[0]].fresh = true; }
    B = {true, true, x0 + int(pick(150, 380)), y0 + int(pick(0, 200)) - 100}; w.read(points(f)); A.fresh = B.fresh = false; const int bx0 = B.x, by0 = B.y;
    const int midX = (x0 + bx0) / 2, midY = (y0 + by0) / 2; CHECK(!w.out.all.empty() && !w.out.all.back().scroll && w.out.all.back().a == midX && w.out.all.back().b == midY && !w.out.all.back().c, "the pointer is not between the fingers");
    const size_t from = w.out.all.size(); int64_t hx = 0, hy = 0; const bool rests = pick(0, 1), still = pick(0, 7) == 0; double vx = still ? 0 : double(pick(0, 50)) - 25, vy = still ? 0 : double(pick(0, 50)) - 25;
    const unsigned n = unsigned(still ? pick(2, 12) : pick(8, 60)); bool third = false; std::vector<std::pair<uint64_t, std::pair<int64_t, int64_t>>> trail{{w.now, {0, 0}}};
    for (unsigned i = 0; i < n; i++) {
      w.until(w.now + pick(8000, 10000)); const int ax = A.x, ay = A.y, bx = B.x, by = B.y; const double part = double(pick(80, 120)) / 100;
      A.x = within(A.x + int(vx * part), 2559); A.y = within(A.y + int(vy * part), 1599); B.x = within(B.x + int(vx), 2559); B.y = within(B.y + int(vy * part), 1599); hx += A.x - ax + B.x - bx; hy += A.y - ay + B.y - by;
      if (!still && pick(0, 15) == 0) { Finger &C = f[ids[2]]; third = true; if (C.on) C.on = false; else C = {true, true, int(pick(0, 2559)), int(pick(0, 1599))}; }      // the hand touches too
      w.read(points(f)); f[ids[2]].fresh = false; trail.push_back({w.now, {hx, hy}});
    }
    if (rests) for (unsigned i = 0; i < 6; i++) w.until(w.now + 9000); else w.until(w.now + pick(8000, 10000));
    const uint64_t lift = w.now; const bool together = pick(0, 1); f[ids[2]].on = false; if (together) A.on = B.on = false; else (pick(0, 1) ? A : B).on = false;
    w.read(points(f)); const bool ran = w.g.counts.runs; const size_t atLift = w.out.all.size(); (void)atLift;
    uint64_t end = lift; if (!together) { const unsigned m = unsigned(pick(1, 5)); for (unsigned i = 0; i < m; i++) { w.until(w.now + 9000); for (Finger *g : {&A, &B}) if (g->on && !still) g->x = within(g->x + 30, 2559); w.read(points(f)); } A.on = B.on = false; w.until(w.now + 9000); w.read(points(f)); end = w.now; }
    const bool stops = ran && pick(0, 2) == 0; uint64_t stopAt = 0; size_t atStop = 0;
    if (stops) { w.until(end + pick(20000, 400000)); if (!w.g.idle()) { stopAt = w.now; atStop = w.out.all.size(); Finger t[kFingers]; t[ids[0]] = {true, true, 100, 100}; w.read(points(t)); w.until(w.now + 20000); t[ids[0]].on = false; w.read(points(t)); } }
    w.until(w.now + 30000000); CHECK(w.g.idle(), "not at rest"); gestures++;
    // the fingers' way in counts, rounded towards the start
    const auto count = [&](int64_t half) { return half * w.tune.points * w.tune.speed / (2ll * 2560 * 100); };
    int64_t wheel = 0, pan = 0, rights = 0; uint64_t before = 0; int64_t runWheel = 0, runPan = 0; std::vector<double> steps;
    for (size_t i = from; i < w.out.all.size(); i++) {
      const Report &r = w.out.all[i];
      if (!r.scroll) { if (stopAt && i >= atStop) continue; if (r.c == 2 || (rights && !r.c)) { rights += r.c == 2; CHECK(r.a == midX && r.b == midY, "the right click is elsewhere"); continue; } CHECK(false, "a pointer report (%d,%d buttons %d) with two fingers", r.a, r.b, r.c); continue; }
      CHECK(!stopAt || i < atStop, "scrolls on under a new finger"); reports++;
      wheel += r.a; pan += r.b; if (r.at > lift) runWheel += r.a, runPan += r.b;
      if (before) { if (w.clock) CHECK(!sameRefresh(w, before, r.at), "two reports in one refresh, %llu us apart", static_cast<unsigned long long>(r.at - before)); else CHECK(r.at - before >= kPeriod, "two reports %llu us apart without a clock", static_cast<unsigned long long>(r.at - before)); }
      before = r.at;
    }
    const int64_t sx = w.tune.flip & 2 ? -1 : 1, sy = w.tune.flip & 1 ? 1 : -1; const bool started = w.g.counts.scrolls;
    if (still) { const bool click = w.tune.rightClick && w.now && !third; CHECK(!started && !wheel && !pan, "still fingers scroll"); const uint64_t held = end - landed; if (click && held + 20000 < kTap) { CHECK(rights == 1, "no right click after %llu us", static_cast<unsigned long long>(held)); taps++; } if (held > kTap || !w.tune.rightClick) CHECK(!rights, "a right click after %llu us", static_cast<unsigned long long>(held)); continue; }
    CHECK(!rights || !started, "a right click after scrolling");
    if (!started) { CHECK(!wheel && !pan, "scrolls, but never began"); continue; }
    if (!ran) { CHECK(wheel == sy * count(hy) && pan == sx * count(hx), "sent wheel %lld pan %lld, the fingers went %lld %lld", static_cast<long long>(wheel), static_cast<long long>(pan), static_cast<long long>(sy * count(hy)), static_cast<long long>(sx * count(hx))); }
    if (rests) CHECK(!ran, "a run-out though the fingers rested");
    if (!ran) continue;
    runsOut++;
    // speed over the last 60 ms before the last reading, as the driver should have taken it
    size_t k = trail.size() - 1; while (k && trail.back().first - trail[k - 1].first <= kSpeedOver) k--;
    const double dt = double(trail.back().first - trail[k].first); double v[2] = {double(trail.back().second.first - trail[k].second.first) / dt * 1e6, double(trail.back().second.second - trail[k].second.second) / dt * 1e6};
    for (double &q : v) q = std::max(-2.0 * kFastest, std::min(2.0 * kFastest, q));
    const double per = double(w.tune.points) * w.tune.speed / (2.0 * 2560 * 100), tau = w.tune.runOutMs / 1000.0, wantX = double(sx) * (double(count(hx)) + v[0] * per * tau), wantY = double(sy) * (double(count(hy)) + v[1] * per * tau);
    if (!stopAt) { const double left = kRunEnds * tau + 0.06 * tau * std::hypot(v[0], v[1]) * per + 3, off = std::max(std::fabs(double(pan) - wantX), std::fabs(double(wheel) - wantY)); worst = std::max(worst, off / left); CHECK(off <= left, "ran to %lld,%lld instead of %.0f,%.0f", static_cast<long long>(pan), static_cast<long long>(wheel), wantX, wantY); }
    if (std::fabs(v[1]) > 600 && std::fabs(double(runWheel)) > 3) CHECK((runWheel > 0) == (double(sy) * v[1] > 0), "runs the wrong way");
    if (before > lift) oldest = std::max(oldest, before - lift);
  }
  printf("two fingers: %llu gestures, %llu scroll reports, %llu run-outs (the longest %llu ms), %llu right clicks; run-out off by %.2f of what is allowed at most\n", static_cast<unsigned long long>(gestures), static_cast<unsigned long long>(reports), static_cast<unsigned long long>(runsOut), static_cast<unsigned long long>(oldest / 1000), static_cast<unsigned long long>(taps), worst);
}

// 4. One finger at any time after a flick, anywhere: judged by the run-out's own law, speed = first speed * e^(-t / runOutMs). Below the limit, a finger that stays, one that moves off
// and one that comes after the end are one finger as ever: pressed once, where it landed (one that stays: after kStays). Only a short tap into a faster run-out gives nothing. The run-out
// ends at once in any case.
static void afterFlick(unsigned runs)
{
  uint64_t dropped = 0, clicked = 0, stayed = 0, close = 0; uint64_t latest = 0;
  for (gRun = 0; gRun < runs; gRun++) {
    rng.seed(gRun + 3000000); World w(pick(1000000, 1ull << 40)); w.late = pick(0, 1) ? 300 : 3000; const bool usual = pick(0, 1);
    if (!usual) { w.tune.stopFast = uint32_t(pick(0, 4) ? pick(30, 3000) : 0); w.tune.runOutMs = uint32_t(pick(100, 1500)); w.tune.points = pick(0, 1) ? 960 : 1920; w.tune.speed = uint32_t(pick(50, 200)); }
    Finger f[kFingers]; f[2] = {true, true, 900, 1500}; f[5] = {true, true, 1200, 1480}; w.read(points(f)); f[2].fresh = f[5].fresh = false; const int step = int(pick(6, 70)); uint64_t at = w.now;
    for (int i = 0; i < 12; i++) { w.until(w.now + 9000); f[2].y -= step; f[5].y -= step; w.read(points(f)); at = w.now; }
    w.until(w.now + 9000); f[2].on = f[5].on = false; w.read(points(f)); CHECK(w.g.counts.runs == 1, "no run-out"); w.until(w.now + pick(10000, pick(0, 1) ? 1000000 : 4000000));
    const bool running = !w.g.idle(); const double speed = step / 0.009 * w.tune.points * w.tune.speed / (2560.0 * 100) * std::exp(-double(w.now - at) / (w.tune.runOutMs * 1000.0)), limit = w.tune.stopFast;
    const uint64_t landed = w.now; const size_t from = w.out.all.size(); const int x0 = int(pick(100, 2400)), y0 = int(pick(100, 1500)), kind = int(pick(0, 3)); f[2] = {true, true, x0, y0}; w.read(points(f)); f[2].fresh = false;      // kind 0, 1: a tap; 2: stays; 3: a drag
    uint64_t lift = landed + (kind < 2 ? pick(9000, 230000) : pick(300000, 900000)); if (kind == 3) while (w.now + 9000 < lift) { w.until(w.now + 9000); f[2].x = within(f[2].x + 12, 2559); w.read(points(f)); }
    w.until(lift); f[2].on = false; w.read(points(f)); w.until(w.now + 5000000);
    unsigned presses = 0; uint64_t pressed = 0; int px = 0, py = 0, was = 0; bool scrolls = false; for (size_t i = from; i < w.out.all.size(); i++) { const Report &r = w.out.all[i]; if (r.scroll) { scrolls = true; continue; } if (r.c && !was) presses++, pressed = r.at, px = r.a, py = r.b; CHECK(r.c != 2, "a right click"); was = r.c; }
    CHECK(!scrolls && w.g.idle() && !was, "the run-out goes on under a finger, or something stays down");
    if (presses) CHECK(px == x0 && py == y0, "pressed at %d,%d instead of %d,%d", px, py, x0, y0);
    const double shown = speed * std::exp((kPeriod + w.tune.behindUs + w.late + w.jitter) / (w.tune.runOutMs * 1000.0));      // the driver knows the run-out as it was last sent: a refresh and `behindUs` ago at most
    if (limit && running && limit > 0.98 * speed - 5 && limit < 1.02 * shown + 5) { close++; CHECK(presses <= 1, "%u presses", presses); continue; }
    const bool fast = running && limit && speed > limit;
    if (kind < 2 && fast) { dropped++; if (usual) latest = std::max(latest, landed - at); CHECK(!presses && w.g.counts.swallowed == 1, "a tap into %.0f points a second clicks (the limit is %.0f)", speed, limit); continue; }
    CHECK(presses == 1 && !w.g.counts.swallowed, "%u presses, %s of %.0f points a second (the limit is %.0f), kind %d", presses, running ? "in a run-out" : "after a run-out", speed, limit, kind); clicked++;
    const uint64_t due = kind == 3 ? landed + w.tune.holdMs * 1000 : std::min(lift, landed + (running ? kStays : w.tune.holdMs * 1000)); stayed += kind == 2 && running;
    CHECK(pressed <= due + w.late && (kind == 3 || pressed >= due), "pressed %llu us after the landing, due after %llu", static_cast<unsigned long long>(pressed - landed), static_cast<unsigned long long>(due - landed));
  }
  printf("one finger after a flick: %llu taps only stopped the run-out (as set at the start: up to %llu ms after the fingers), %llu clicked or dragged as ever, %llu of them pressed because they stayed; %llu too close to the limit to say\n",
         static_cast<unsigned long long>(dropped), static_cast<unsigned long long>(latest / 1000), static_cast<unsigned long long>(clicked), static_cast<unsigned long long>(stayed), static_cast<unsigned long long>(close));
}

// 5. Two fingers that only tap: two thumbs that type, or one hand. No right click between two keys; the first key as without scrolling; never two clicks
static void pairs(unsigned runs)
{
  uint64_t firsts = 0, rights = 0, nothing = 0, late = 0;
  for (gRun = 0; gRun < runs; gRun++) {
    rng.seed(gRun + 4000000); World w(pick(1000000, 1ull << 40)); w.late = 300; w.tune.rightClick = pick(0, 3) != 0;
    const unsigned A = unsigned(pick(0, 9)), B = (A + unsigned(pick(1, 9))) % 10; Finger f[kFingers]; const uint64_t landed = w.now, gap = pick(0, 3) ? pick(8000, 110000) : 0, up1 = pick(60000, 160000), up2 = gap + pick(60000, 160000);
    const int ax = int(pick(100, 2400)), ay = int(pick(100, 1500)), bx = within(ax + int(pick(0, 2000)) - 1000, 2559), by = within(ay + int(pick(0, 600)) - 300, 1599), d2 = (ax - bx) * (ax - bx) + (ay - by) * (ay - by);
    if (d2 < 150 * 150) continue;
    f[A] = {true, true, ax, ay}; if (!gap) f[B] = {true, true, bx, by}; w.read(points(f)); f[A].fresh = f[B].fresh = false; bool second = !gap;
    for (uint64_t at : {gap, std::min(up1, up2), std::max(up1, up2)}) { if (!at || (at == gap && second)) continue; w.until(landed + at); if (at == gap) f[B] = {true, true, bx, by}, second = true; else { if (at >= up1) f[A].on = false; if (at >= up2) f[B].on = false; } if (at == gap && at >= up1) f[A].on = false; w.read(points(f)); f[B].fresh = false; f[A].x += f[A].on ? int(pick(0, 4)) - 2 : 0; }
    const bool overlap = gap < up1; w.until(w.now + 500000); unsigned left = 0, right = 0; int was = 0; std::vector<std::pair<int, int>> at; for (const Report &r : w.out.all) { CHECK(!r.scroll, "a tap scrolls"); if (r.c && !was) (r.c == 1 ? left : right)++, at.push_back({r.a, r.b}); was = r.c; }
    CHECK(!was && w.g.idle(), "something stays down"); if (!overlap || up1 <= gap + 1000) continue;
    const bool oneHand = d2 <= kOneHand * kOneHand; const int keyX = gap || A < B ? ax : bx, keyY = gap || A < B ? ay : by;      // both in one reading: the lower number, as without scrolling
    if (gap > w.tune.holdMs * 1000 + w.late) { late++; CHECK(left == 1 && !right && at[0] == std::make_pair(ax, ay), "a second finger after the press: %u left, %u right", left, right); continue; }
    if (gap + 1000 > w.tune.holdMs * 1000) continue;
    if (!oneHand) { firsts++; CHECK(left == 1 && !right && at[0] == std::make_pair(keyX, keyY), "two hands, the second after %llu us: %u left, %u right", static_cast<unsigned long long>(gap), left, right); }
    else if (gap <= kTogether && w.tune.rightClick) { rights++; CHECK(!left && right == 1 && at[0] == std::make_pair((ax + bx) / 2, (ay + by) / 2), "one hand: %u left, %u right", left, right); }
    else { nothing++; CHECK(!left && !right, "one hand, the second after %llu us: %u left, %u right", static_cast<unsigned long long>(gap), left, right); }
  }
  printf("two fingers that tap: %llu times the first of two hands clicked, %llu right clicks of one hand, %llu nothing, %llu a second finger after the press\n", static_cast<unsigned long long>(firsts), static_cast<unsigned long long>(rights), static_cast<unsigned long long>(nothing), static_cast<unsigned long long>(late));
}

// 6. Written out: the cases somebody decided on
static void cases()
{
  gRun = 0; rng.seed(5);
  const auto world = [] { World w(5000000); w.late = 0; w.jitter = 0; return w; };
  const auto one = [](World &w, Finger (&f)[kFingers], unsigned i, int x, int y) { f[i] = {true, true, x, y}; w.read(points(f)); f[i].fresh = false; };
  { World w = world(); Finger f[kFingers]; one(w, f, 0, 500, 500); w.until(w.now + 30000); f[0].on = false; w.read(points(f)); w.until(w.now + 100000);
    CHECK(w.out.all.size() == 3 && w.out.all[1].c == 1 && w.out.all[1].at == 5030000 && !w.out.all[2].c && w.out.all[2].at == 5030000 + kClick, "a tap of 30 ms does not click as it should"); }
  { World w = world(); Finger f[kFingers]; one(w, f, 0, 500, 500); w.until(w.now + 90000); CHECK(w.g.pressed() && w.out.all[1].at == 5060000, "not pressed after 60 ms"); one(w, f, 1, 800, 500);
    CHECK(!w.g.pressed() && w.g.counts.late == 1 && w.out.all.size() == 4 && w.out.all[2].a == 500 && w.out.all[3].a == 650, "a late second finger: let go where it was, then between the two");
    for (int i = 0; i < 20; i++) { w.until(w.now + 9000); f[0].y -= 10; f[1].y -= 10; w.read(points(f)); } w.until(w.now + 60000); f[0].on = f[1].on = false; w.read(points(f)); w.until(w.now + 100000); CHECK(w.g.counts.wheel == 100 && w.g.counts.pan == 0 && !w.g.counts.runs, "wheel %lld", static_cast<long long>(w.g.counts.wheel)); }
  { World w = world(); Finger f[kFingers]; one(w, f, 0, 500, 500); for (int i = 0; i < 20; i++) { w.until(w.now + 9000); f[0].x += 10; w.read(points(f)); } one(w, f, 1, 900, 900); w.until(w.now + 9000); f[0].x += 10; f[1].y += 50; w.read(points(f)); w.until(w.now + 30000);
    CHECK(w.g.pressed() && w.g.counts.ignored == 1 && !w.g.counts.pairs && w.out.all.back().a == 710, "a second finger ends a drag"); f[0].on = false; w.read(points(f)); w.until(w.now + 30000); const size_t n = w.out.all.size();
    CHECK(!w.g.pressed() && w.out.all.back().a == 710, "the drag does not end where its finger left"); for (int i = 0; i < 9; i++) { w.until(w.now + 9000); f[1].y += 9; w.read(points(f)); } f[1].on = false; w.read(points(f)); w.until(w.now + 30000); CHECK(w.out.all.size() == n, "the finger left over does something"); }
  { World w = world(); Finger f[kFingers]; one(w, f, 0, 500, 500); w.until(w.now + 90000); one(w, f, 0, 1500, 900);      // landed again without an "up"
    CHECK(!w.g.pressed() && w.out.all.size() == 4 && w.out.all[2].a == 500 && !w.out.all[2].c && w.out.all[3].a == 1500, "a lost up drags the pointer along"); w.until(w.now + 90000); CHECK(w.g.pressed() && w.out.all.back().a == 1500 && w.g.counts.presses == 2, "not pressed at the new place");
    f[0].fresh = true; f[0].x += 5; w.read(points(f)); CHECK(w.g.pressed() && w.g.counts.presses == 2, "a repeated down lets go"); f[0].on = false; w.read(points(f)); w.until(w.now + 30000); CHECK(!w.g.pressed(), "stays down"); }
  const auto flick = [&](World &w, Finger (&f)[kFingers]) { one(w, f, 0, 900, 1000); w.until(w.now + 18000); one(w, f, 1, 1200, 1000); for (int i = 0; i < 12; i++) { w.until(w.now + 9000); f[0].y -= 30; f[1].y -= 30; w.read(points(f)); } w.until(w.now + 9000); f[0].on = f[1].on = false; w.read(points(f)); };
  { World w = world(); Finger f[kFingers]; flick(w, f); CHECK(w.g.counts.runs == 1, "no run-out"); w.until(w.now + 100000); const size_t n = w.out.all.size(); one(w, f, 3, 700, 700); w.until(w.now + 80000); f[3].on = false; w.read(points(f)); w.until(w.now + 100000);
    CHECK(w.out.all.size() == n + 1 && w.g.counts.swallowed == 1 && !w.out.all.back().c, "the tap that stops a run-out clicks"); one(w, f, 3, 700, 700); w.until(w.now + 80000); f[3].on = false; w.read(points(f)); w.until(w.now + 100000); CHECK(w.g.counts.presses == 1, "the next tap does not click"); }
  { World w = world(); Finger f[kFingers]; flick(w, f); w.until(w.now + 1000000); const size_t n = w.out.all.size(); one(w, f, 3, 1800, 400); w.until(w.now + 100000); f[3].on = false; w.read(points(f)); w.until(w.now + 3000000);      // the wallpaper list stood still at its end long ago
    CHECK(w.g.counts.presses == 1 && w.g.counts.stopped == 1 && w.out.all.size() == n + 3 && w.out.all[n + 1].c == 1 && w.out.all[n + 1].a == 1800, "a tap 1 s after a flick does not click"); }
  { World w = world(); Finger f[kFingers]; flick(w, f); w.until(w.now + 100000); const uint64_t at = w.now; one(w, f, 3, 1800, 400); w.until(w.now + 1000000); CHECK(w.g.pressed() && w.out.all.back().at == at + kStays, "a finger that stays after stopping a run-out does not press"); f[3].on = false; w.read(points(f)); w.until(w.now + 100000); CHECK(!w.g.pressed(), "stays down"); }
  for (unsigned wait : {50, 700, 1300}) for (unsigned gap : {0, 20, 75, 90, 150, 240}) { World w = world(); Finger f[kFingers]; flick(w, f); w.until(w.now + wait * 1000); one(w, f, 4, 900, 1200); if (gap) w.until(w.now + gap * 1000); one(w, f, 6, 1150, 1200);      // the next flick while the last still runs out
    for (int i = 0; i < 12; i++) { w.until(w.now + 9000); f[4].y -= 30; f[6].y -= 30; w.read(points(f)); } w.until(w.now + 9000); f[4].on = f[6].on = false; w.read(points(f)); w.until(w.now + 9000000); bool button = false; for (const Report &r : w.out.all) button |= !r.scroll && r.c;
    CHECK(!button && w.g.counts.runs == 2, "a second flick %u ms after the first, its second finger %u ms late, clicks", wait, gap); }
  { World w = world(); Finger f[kFingers]; w.tune.holdMs = 400; flick(w, f); w.until(w.now + 50000); one(w, f, 3, 1800, 400); w.until(w.now + 300000); f[3].on = false; w.read(points(f)); w.until(w.now + 100000); CHECK(w.g.counts.presses == 1, "a finger that stayed 300 ms is no short tap"); }
  // in numbers, not by the header's: { pixels apart, ms later, left clicks, right clicks }
  for (const auto &[apart, gap, left, right] : std::vector<std::array<int, 4>>{{250, 0, 0, 1}, {350, 20, 0, 1}, {400, 20, 0, 1}, {350, 40, 0, 0}, {250, 55, 0, 0}, {500, 0, 1, 0}, {500, 20, 1, 0}, {500, 40, 1, 0}, {640, 55, 1, 0}, {800, 20, 1, 0}, {500, 90, 1, 0}, {250, 90, 1, 0}}) {
    World w = world(); Finger f[kFingers]; f[0] = {true, true, 700, 1300}; if (!gap) f[1] = {true, true, 700 + apart, 1300}; w.read(points(f)); f[0].fresh = f[1].fresh = false; if (gap) w.until(w.now + unsigned(gap) * 1000), one(w, f, 1, 700 + apart, 1300);
    w.until(5130000); f[0].on = false; w.read(points(f)); w.until(5130000 + unsigned(gap) * 1000 + 1); f[1].on = false; w.read(points(f)); w.until(w.now + 300000); int l = 0, r = 0, was = 0, x = 0; for (const Report &q : w.out.all) { if (q.c && !was) (q.c == 1 ? l : r)++, x = q.a; was = q.c; }
    CHECK(l == left && r == right && (!left || x == 700), "%d pixels apart, %d ms later: %d left at %d, %d right", apart, gap, l, x, r); }
  { World w = world(); Finger f[kFingers]; w.tune.stopFast = 0; flick(w, f); w.until(w.now + 20000); one(w, f, 3, 1800, 400); w.until(w.now + 40000); f[3].on = false; w.read(points(f)); w.until(w.now + 100000); CHECK(w.g.counts.presses == 1, "with 0 every tap clicks"); }
  { World w = world(); Finger f[kFingers]; one(w, f, 0, 500, 900); w.until(w.now + 40000); one(w, f, 1, 1200, 900); for (int i = 0; i < 20; i++) { w.until(w.now + 9000); f[0].y -= 10; f[1].y -= 10; w.read(points(f)); } w.until(w.now + 60000); f[0].on = f[1].on = false; w.read(points(f)); w.until(w.now + 100000);
    CHECK(w.g.counts.wheel == 100 && !w.g.counts.presses && !w.g.counts.twoHands, "fingers far apart that scroll click"); }
  { World w = world(); Finger f[kFingers]; flick(w, f); const uint64_t lift = w.now; const size_t from = w.out.all.size(); w.until(w.now + 9000000); int64_t s = 0; int previous = 1 << 30; unsigned grew = 0; for (size_t i = from; i < w.out.all.size(); i++) { s += w.out.all[i].a; grew += i > from + 2 && w.out.all[i].a > previous + 1; previous = w.out.all[i].a; }
    printf("a flick of 3333 pixels a second = 1667 points a second: %lld points more in %llu ms, first steps", static_cast<long long>(s), static_cast<unsigned long long>((w.out.all.back().at - lift) / 1000)); for (size_t i = from; i < from + 6; i++) printf(" %d", w.out.all[i].a); puts(" points"); CHECK(!grew, "the run-out gets faster"); }
  { World w = world(); Finger f[kFingers]; w.tune.points = 960; one(w, f, 0, 900, 1000); one(w, f, 1, 1200, 1000); for (int i = 0; i < 80; i++) { w.until(w.now + 9000); f[0].y -= 10; f[1].y -= 10; w.read(points(f)); } w.until(w.now + 60000); f[0].on = f[1].on = false; w.read(points(f)); w.until(w.now + 100000); CHECK(w.g.counts.wheel == 300, "960 points across: %lld for 800 pixels", static_cast<long long>(w.g.counts.wheel)); }
}

int main()
{
  const uint64_t readings = anything(20000); printf("anything: %llu readings in 20000 runs\n", static_cast<unsigned long long>(readings));
  oneFinger(20000); twoFingers(20000); afterFlick(20000); pairs(20000); cases();
  printf("%u bad\n%s\n", bad, bad ? "WRONG" : "ALL GOOD"); return bad != 0;
}
