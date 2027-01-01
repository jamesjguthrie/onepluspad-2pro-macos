// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the fingers mean when two of them scroll (t30-touch-scroll=1): the first finger is the pointer with a button as ever, two fingers send wheel
// reports. No kernel calls: tests/t30touchscroll-host.cpp. All times in microseconds, all places in panel pixels as the desktop lies (x to the right,
// y down). One thread only.
//
// THE PRESS WAITS. The first finger lands a little before the second; pressed at once, every scroll would begin with a click. So the pointer goes to the
// finger at once with the button up, and the button goes down where the finger landed after `hold`, or once it has moved kMove but not before kEarly, or
// when it is lifted (a short tap still clicks). From the logs of real touches (29 landings of two fingers, 2026-12-19 to 27): 13 in one reading, 10 after
// 18-21 ms, then 38, 54, 56, 72, 74, 90 ms; in the first 40 ms the first finger had not moved at all. 130 taps: 18-218 ms, half
// of them over 100; nearly all moved 15 px at most, three 18, 24 and 28 px.
// A SECOND FINGER AFTER THE PRESS: if the first has moved it is a drag, which goes on, and the second is ignored. If it has not, the button is let go where it is
// (at worst the click that this finger alone would have made; keeping it down would drag or select whatever lies there) and the two scroll.
// FROM TWO FINGERS ON until all are up: no button, and the pointer stays in the middle between the two, where they landed.
// A TAP OF TWO FINGERS is a right click only if they are one hand's: landed together (kTogether) and close (kOneHand). Two thumbs that type overlap as well; further apart
// than one hand and not moved, the first of them clicks where it landed, as without scrolling (the second key is lost then as now). Real pairs in the logs (48, 2026-12-19 to 27):
// 37 within 21 ms; the ones that were clearly one hand 20-38 mm apart.
// A TAP THAT STOPS A RUN-OUT does not click while that is fast (`stopFast`): nobody aims at what flies past. Below it does: the list may have reached its end long ago, or the tap
// be meant for something else, which cannot be known here. A finger that stopped any run-out presses only after kStays, unless it moves or is lifted: often it is the first of the next
// flick (in the logs the second came 72 ms later once).
// EVEN STEPS. The chip reads every 9 ms, the panel shows every 17: most refreshes would get two readings and every tenth only one, half a step. So each report tells
// where the fingers were a fixed time before its refresh (`behindUs`), between two readings if need be, and the run-out goes on along the same line.
#pragma once
#include "T30TouchPace.h"

namespace t30touch {
constexpr unsigned kFingers = 10;
constexpr uint32_t kHoldMs = 60;            // default of `holdMs`
constexpr uint32_t kEarly = 30000;          // no press by movement before this: a flick's first finger is on its way when the second lands
constexpr int32_t kMove = 16;               // 1.5 mm: more is a drag, not a tap
constexpr int32_t kAnother = 40;            // a finger that is down and lands again further away than this: its "up" was lost
constexpr uint32_t kClick = 17000;          // a press lasts a refresh at least
constexpr int32_t kSlop = 8;                // the middle of two fingers has to move further than this before anything scrolls; then all of it counts
constexpr uint32_t kTap = 300000;           // two fingers down for less and not moved: a tap
constexpr uint32_t kTogether = 30000;       // the second finger of a right click lands this soon after the first: two readings, and the thread may be late
constexpr int32_t kOneHand = 430;           // 40 mm; further apart it is two hands
constexpr uint32_t kStays = 250000;         // a finger that stopped a run-out presses after this long
constexpr uint32_t kSpeedOver = 60000, kRested = 35000;      // a flick's speed is taken over this time; no reading for this long before the lift: the fingers rested
constexpr uint32_t kReading = 12000;        // two readings of moving fingers are never further apart
constexpr int32_t kFlick = 250, kFastest = 8000;             // pixels a second: slower ones do not run out, faster ones count as this
constexpr int32_t kRunEnds = 25;            // points a second: the run-out ends

struct Points { uint16_t down = 0, fresh = 0; uint16_t x[kFingers] = {}, y[kFingers] = {}; };      // bit n = finger n: is down; has just landed
struct Tune {      // may change at any time
  uint32_t holdMs = kHoldMs;
  uint32_t speed = 100;          // per cent; 100 = the content stays under the fingers
  uint32_t points = 1280;        // width of the desktop in points
  uint32_t flip = 0;             // 1: up and down the other way round, 2: left and right
  uint32_t runOutMs = 500;       // the speed falls to 1/e in this time (0.998 a millisecond); 0: no run-out
  uint32_t rightClick = 1;
  uint32_t behindUs = 9000;      // the place this long before the refresh is sent; 0: the newest reading
  uint32_t stopFast = 500;       // points a second: a tap that stops a faster run-out does not click; 0: every tap clicks
};
struct Refresh { uint64_t at, period; uint32_t phase; };      // T30TouchPace.h; at 0: no clock; phase 0: every reading at once

class Gesture {
public:
  struct Counts {
    unsigned moves, replaced, atOnce;      // pointer reports, as T30Touch's own
    unsigned presses, pairs, late, ignored, scrolls, reports, runs, stopped, swallowed, rightClicks, twoHands;
    unsigned lastGap, longestGap;      // ms from the first finger to the second
    int64_t wheel, pan;
  } counts = {};
  explicit Gesture(uint32_t across) : width(across) {}      // of the desktop, in panel pixels

  // A reading that differs from the last. Out: pointer(buttons, x, y) and scroll(wheel, pan)
  template <class Out> void reading(const Points &p, uint64_t now, const Tune &t, const Refresh &r, Out &out)
  {
    uint16_t stay = on & p.down;
    for (unsigned id = 0; id < kFingers; id++) if (stay & p.fresh & 1u << id && apart(p.x[id] - x[id], p.y[id] - y[id], kAnother)) stay = static_cast<uint16_t>(stay & ~(1u << id));
    if (stay) moved(p, stay, now);
    if (stay != on) lifted(stay, now, t, out);
    if (p.down != stay) landed(p, now, t, out);
    tick(now, t, r, out);
  }
  // Whatever is due. Afterwards next() lies in the future, or is 0
  template <class Out> void tick(uint64_t now, const Tune &t, const Refresh &r, Out &out)
  {
    if (releaseAt && now >= releaseAt) release(out);
    if (state == kWaits && now >= pressDue(t)) { press(now, out); state = kPressed; }
    if (state == kPressed && moveWaits && now >= moveDue(r)) move(now, out);
    if (running || waits()) {      // each step belongs to the refresh it is for, not to the moment this thread woke up
      const uint64_t due = scrollDue(r), at = due && now - due < r.period ? due : now, behind = r.phase ? t.behindUs : 0;
      if (now >= due) { advance(at > behind ? at - behind : 0, t); send(t, out); paceScroll.sent = now; }
    }
  }
  uint64_t next(const Tune &t, const Refresh &r) const
  {
    uint64_t at = 0; const auto also = [&](uint64_t due) { if (!due) due = 1; if (!at || due < at) at = due; };
    if (releaseAt) also(releaseAt);
    if (state == kWaits) also(pressDue(t));
    if (state == kPressed && moveWaits) also(moveDue(r));
    if (running || waits()) also(scrollDue(r));
    return at;
  }
  bool fingers() const { return on; }
  bool idle() const { return !on && !releaseAt && !running && !waits(); }
  bool pressed() const { return buttons; }
  void stopRun() { running = false; for (int i = 0; i < 2; i++) gone[i] = way[i], rest[i] = 0; }      // and nothing of it comes later

private:
  enum State : uint8_t { kNone, kWaits, kPressed, kScrolls, kOver } state = kNone;      // kOver: fingers left over from a drag, ignored until all are up
  uint32_t width;
  uint16_t on = 0, x[kFingers] = {}, y[kFingers] = {}, landX[kFingers] = {}, landY[kFingers] = {};
  uint8_t buttons = 0;
  uint16_t shownX = 0, shownY = 0;      // the pointer
  // one finger
  unsigned lead = 0; uint64_t landedAt = 0, pressedAt = 0, releaseAt = 0;
  bool moveWaits = false, dragged = false, stoppedRun = false, onlyStops = false;
  Pace paceMove, paceScroll;
  // two fingers: `way` = the way of their middle since they landed, in half pixels, of which `gone` is done; `rest` = less than a point, for the next report, `run` =
  // what the run-out has still to go, both in half pixels x points x per cent, of which unit() make a point
  int a = -1, b = -1; bool started = false, running = false;
  enum Tap : uint8_t { kNoTap, kRight, kFirst } tap = kNoTap;      // what it is if they are lifted soon and have not moved: nothing, a right click, the click of the first finger
  int64_t way[2] = {}, gone[2] = {}, rest[2] = {}, run[2] = {}; uint64_t ranAt = 0;
  struct Sample { uint64_t at; int64_t way[2]; } samples[16] = {}; unsigned sampled = 0;

  static int64_t size(int64_t v) { return v < 0 ? -v : v; }
  static bool apart(int32_t dx, int32_t dy, int32_t limit) { return dx * dx + dy * dy > limit * limit; }
  int64_t unit() const { return 2ll * width * 100; }
  bool waits() const { return started && (way[0] != gone[0] || way[1] != gone[1] || size(rest[0]) >= unit() || size(rest[1]) >= unit()); }
  bool strayed() const { return apart(x[lead] - landX[lead], y[lead] - landY[lead], kMove); }
  uint64_t moveDue(const Refresh &r) const { return r.phase ? paceMove.due(r.at, r.period, r.phase) : 0; }
  uint64_t scrollDue(const Refresh &r) const { return r.phase ? paceScroll.due(r.at, r.period, r.phase) : running ? paceScroll.sent + r.period : 0; }
  uint64_t pressDue(const Tune &t) const
  {
    const uint64_t hold = t.holdMs * 1000ull;
    if (strayed()) return landedAt + (hold < kEarly ? hold : kEarly);
    return landedAt + (stoppedRun && hold < kStays ? kStays : hold);
  }

  template <class Out> void point(uint8_t button, uint32_t px, uint32_t py, Out &out) { buttons = button; shownX = static_cast<uint16_t>(px); shownY = static_cast<uint16_t>(py); out.pointer(button, px, py); }
  template <class Out> void release(Out &out) { releaseAt = 0; counts.atOnce++; point(0, shownX, shownY, out); }
  template <class Out> void press(uint64_t now, Out &out) { counts.presses++; counts.atOnce++; pressedAt = now; paceMove.sent = 0; dragged = strayed(); point(1, landX[lead], landY[lead], out); }
  template <class Out> void move(uint64_t now, Out &out) { moveWaits = false; counts.moves++; paceMove.sent = now; point(1, x[lead], y[lead], out); }
  template <class Out> void releaseSoon(uint64_t now, Out &out) { releaseAt = pressedAt + kClick; if (now >= releaseAt) release(out); }

  void moved(const Points &p, uint16_t stay, uint64_t now)
  {
    const bool pair = state == kScrolls && a >= 0 && stay >> a & 1 && stay >> b & 1;
    int64_t d[2] = {};
    if (pair) d[0] = p.x[a] - x[a] + p.x[b] - x[b], d[1] = p.y[a] - y[a] + p.y[b] - y[b];
    for (unsigned id = 0; id < kFingers; id++) if (stay >> id & 1) {
      x[id] = p.x[id]; y[id] = p.y[id];
      if (apart(x[id] - landX[id], y[id] - landY[id], kMove)) tap = kNoTap;
    }
    if ((state == kWaits || state == kPressed) && stay >> lead & 1) { counts.replaced += moveWaits; moveWaits = true; dragged |= strayed(); }
    if (!pair) return;
    for (int i = 0; i < 2; i++) way[i] += d[i];
    if (!started && apart(static_cast<int32_t>(way[0]), static_cast<int32_t>(way[1]), 2 * kSlop)) { started = true; tap = kNoTap; counts.scrolls++; }
    sample(now);
  }
  void sample(uint64_t now) { samples[sampled++ % 16] = {now, {way[0], way[1]}}; }

  template <class Out> void lifted(uint16_t stay, uint64_t now, const Tune &t, Out &out)
  {
    on = stay;
    if (state == kWaits) {      // before its press: a tap, or a very quick drag
      state = kNone;
      if (onlyStops && !strayed() && now < landedAt + kStays) { counts.swallowed++; moveWaits = false; return; }
      press(now, out);
      if (moveWaits) move(now, out);
      releaseSoon(now, out);
    } else if (state == kPressed && !(stay >> lead & 1)) {
      if (moveWaits) move(now, out);
      releaseSoon(now, out); state = stay ? kOver : kNone;
    } else if (state == kScrolls) {
      if (a >= 0 && !(stay >> a & 1 && stay >> b & 1) && !pick()) runOut(now, t);
      if (stay) return;
      state = kNone;
      if (tap == kNoTap || now - landedAt > kTap) return;
      if (tap == kFirst) { counts.twoHands++; counts.atOnce++; point(0, landX[lead], landY[lead], out); press(now, out); releaseSoon(now, out); }
      else if (t.rightClick) { counts.rightClicks++; counts.atOnce++; pressedAt = now; point(2, shownX, shownY, out); releaseSoon(now, out); }
    } else if (!stay) state = kNone;
  }

  template <class Out> void landed(const Points &p, uint64_t now, const Tune &t, Out &out)
  {
    const bool ran = running, fast = ran && t.stopFast && faster(static_cast<int32_t>(t.stopFast), t);
    if (ran) { counts.stopped++; if (state == kNone) stopRun(); else running = false; }      // at once
    else if (state == kNone && waits()) advance(now, t), send(t, out);      // what the fingers themselves have moved goes out before the pointer leaves
    if (releaseAt) release(out);
    unsigned n = 0, first = kFingers;
    for (unsigned id = 0; id < kFingers; id++) if (p.down >> id & 1) {
      n++;
      if (on >> id & 1) continue;
      x[id] = landX[id] = p.x[id]; y[id] = landY[id] = p.y[id]; if (first == kFingers) first = id;
    }
    const State was = state; on = p.down;
    if (was == kNone) {
      landedAt = now; stoppedRun = ran; onlyStops = fast; moveWaits = dragged = false; lead = first;
      if (n == 1) { state = kWaits; counts.atOnce++; point(0, x[lead], y[lead], out); return; }
      twoFingers(now, n == 2 && !ran, out);
    } else if (was == kWaits) twoFingers(now, n == 2 && !stoppedRun, out);
    else if (was == kPressed && !dragged) { counts.late++; release(out); twoFingers(now, false, out); }
    else if (was == kPressed) counts.ignored++;
    else if (was == kScrolls) { tap = kNoTap; if (a < 0 && pick()) sampled = 0, sample(now); }
  }

  template <class Out> void twoFingers(uint64_t now, bool mayTap, Out &out)
  {
    state = kScrolls; counts.pairs++; counts.lastGap = static_cast<unsigned>((now - landedAt) / 1000); if (counts.lastGap > counts.longestGap) counts.longestGap = counts.lastGap;
    a = b = -1; pick(); moveWaits = started = false; sampled = 0;
    for (int i = 0; i < 2; i++) way[i] = gone[i] = rest[i] = 0;
    sample(now);
    tap = !mayTap ? kNoTap : apart(x[a] - x[b], y[a] - y[b], kOneHand) ? kFirst : now - landedAt <= kTogether ? kRight : kNoTap;
    counts.atOnce++; point(0, (x[a] + x[b]) / 2u, (y[a] + y[b]) / 2u, out);
  }
  bool pick()      // the two fingers that count: those that did, then the lowest
  {
    int c[2] = {-1, -1}; unsigned n = 0;
    if (a >= 0 && on >> a & 1) c[n++] = a;
    if (b >= 0 && on >> b & 1) c[n++] = b;
    for (int id = 0; id < static_cast<int>(kFingers) && n < 2; id++) if (on >> id & 1 && id != c[0]) c[n++] = id;
    a = n == 2 ? c[0] : -1; b = n == 2 ? c[1] : -1;
    return n == 2;
  }

  template <class Out> void send(const Tune &t, Out &out)
  {
    int32_t n[2];
    for (int i = 0; i < 2; i++) { const int64_t v = rest[i] / unit(); n[i] = static_cast<int32_t>(v > 32767 ? 32767 : v < -32767 ? -32767 : v); rest[i] -= n[i] * unit(); }
    if (!n[0] && !n[1]) return;
    // With macOS's natural scrolling (its default) the content follows the fingers; the kernel turns AC Pan round once more
    const int32_t wheel = t.flip & 1 ? n[1] : -n[1], pan = t.flip & 2 ? -n[0] : n[0];
    counts.reports++; counts.wheel += wheel; counts.pan += pan;
    out.scroll(wheel, pan);
  }

  void advance(uint64_t to, const Tune &t)      // to where the fingers, or their run-out, were at `to`
  {
    const Sample *after = nullptr, *before = nullptr;
    for (unsigned i = 1; i <= sampled && i <= 16; i++) { const Sample &s = samples[(sampled - i) % 16]; if (s.at <= to) { before = &s; break; } after = &s; }
    for (int i = 0; i < 2; i++) {
      int64_t at = way[i];
      if (after) {      // a finger at rest is not reported here: what comes after it began a reading before
        const uint64_t from = before && before->at + kReading > after->at ? before->at : after->at - kReading; const int64_t old = before ? before->way[i] : after->way[i];
        at = to <= from ? old : old + (after->way[i] - old) * static_cast<int64_t>(to - from) / static_cast<int64_t>(after->at - from);
      }
      rest[i] += (at - gone[i]) * t.points * t.speed; gone[i] = at;
    }
    if (running) coast(to, t);
  }

  // ---- the run-out: what is left to go shrinks by the same part in the same time, and so does the speed ----
  bool faster(int32_t pointsASecond, const Tune &t) const { const int64_t most = size(run[0]) > size(run[1]) ? size(run[0]) : size(run[1]); return most * 1000 >= pointsASecond * unit() * (t.runOutMs ? t.runOutMs : 1); }
  void runOut(uint64_t now, const Tune &t)
  {
    if (!started || !t.runOutMs || !sampled) return;
    const Sample &last = samples[(sampled - 1) % 16], *base = &last;
    for (unsigned i = 2; i <= sampled && i <= 16; i++) { const Sample &s = samples[(sampled - i) % 16]; if (last.at - s.at > kSpeedOver) break; base = &s; }
    if (now - last.at > kRested || last.at - base->at < 8000) return;
    int64_t v[2];      // half pixels a second
    for (int i = 0; i < 2; i++) { v[i] = (last.way[i] - base->way[i]) * 1000000 / static_cast<int64_t>(last.at - base->at); if (size(v[i]) > 2 * kFastest) v[i] = v[i] < 0 ? -2 * kFastest : 2 * kFastest; }
    if (!apart(static_cast<int32_t>(v[0]), static_cast<int32_t>(v[1]), 2 * kFlick)) return;
    for (int i = 0; i < 2; i++) run[i] = v[i] * t.points * t.speed * t.runOutMs / 1000;
    running = true; ranAt = last.at; counts.runs++;      // from the last place that was read: no pause at the lift
  }
  void coast(uint64_t now, const Tune &t)
  {
    if (!t.runOutMs) { stopRun(); return; }
    if (now <= ranAt) return;
    constexpr int64_t kOne = 1 << 20;
    const int64_t dt = static_cast<int64_t>(now - ranAt > 100000 ? 100000 : now - ranAt), v = dt * kOne / (t.runOutMs * 1000ll);      // late by more: slower, no jump
    const int64_t grown = kOne + v + v * v / (2 * kOne) + v * v / kOne * v / (6 * kOne), left = kOne * kOne / grown;      // e^-v
    for (int i = 0; i < 2; i++) { const int64_t to = run[i] * left / kOne; rest[i] += run[i] - to; run[i] = to; }
    ranAt = now;
    if (!faster(kRunEnds, t)) running = false;
  }
};
}
