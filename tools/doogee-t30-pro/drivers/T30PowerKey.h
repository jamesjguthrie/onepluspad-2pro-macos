// SPDX-License-Identifier: BSD-2-Clause-Patent
// The power button: what a press means. No hardware and no kernel in here, so that drivers/tests/powerkey/test.cpp can run all of it on a Mac.
// Core decides, Desk (at the end) is what the driver, its sysctls and the helper share: the switch, the made-up press and the one request for the helper.
// The driver feeds sample() with the button's level (MT6366 register 0x28 bit 1, 0 = pressed, debounced by the chip) and the display's state, and does what it answers.
//   - display on, pressed and released within kShortMs: Sleep = DISPLAY sleep, which locks. Decided at the release: the start of a long hold does nothing.
//   - held longer: nothing at all. The chip's own forced restart after 15 to 20 s is not touched and not known here.
//   - display off (or not known): Wake, already when pressed; the rest of that press means nothing, so it can not put the tablet back to sleep.
//   - display still off kWakeAgainMs after that: WakeAgain, once (the driver then asks the helper as well).
//   - pressed again while the display is on its way off, or just after it came on, whatever switched it on (button, tap, helper; however long that took): ignored.
//   - a wake press wins over an older sleep request: one not yet taken is dropped (Desk::after), and if a slow pmset still darkens the display, it is lit again at once.
//     While the helper is busy with a sleep, further presses on a lit display are ignored: there is never a second pmset behind the first.
//   - the button counts only after it was seen released: it may still be held from switching the tablet on. The same after readings that failed or came too late.
//   - readings that keep failing never switch the button off, or a dark tablet could not be woken any more: it is only read less often until the chip answers again.
#ifndef T30_POWER_KEY_H
#define T30_POWER_KEY_H
#include <stdint.h>

namespace t30powerkey {
static constexpr uint16_t kLevelRegister = 0x28;
static constexpr uint32_t kPressedMask = 1u << 1;      // 0 = pressed
static constexpr uint32_t kIdleMs = 25, kEdgeMs = 8, kStuckMs = 30000, kStuckPauseMs = 250, kFailPauseMs = 2000;      // between two readings: normally, while a change waits for its second reading, after "pressed" for kStuckMs, and after kFailuresMax failures
static constexpr unsigned kSame = 2;      // so many equal readings make a change
static constexpr uint32_t kGapMs = 500;      // no good reading for so long: what the button did meanwhile is not known
static constexpr uint32_t kShortMs = 1500, kGoingDarkMs = 3000, kJustLitMs = 2800, kWakeAgainMs = 1000;
static constexpr unsigned kFailuresMax = 20;      // in a row (each can take 10 ms of the wrapper's lock)
static constexpr uint32_t kStaleMs = 2000, kWakeStaleMs = 25000;      // a request nobody took for so long is dropped. A wake waits longer than the helper's longest pmset (22 s), but only while the display is not on
static constexpr uint32_t kSettleMs = 1500, kBusyMs = 30000;      // after pmset has ended the display may still go dark for kSettleMs; a helper that never came back counts as busy for kBusyMs
static constexpr unsigned kPlayed = 6;      // readings of a made-up press, about 130 ms

enum class Level : int8_t { Unreadable = -1, Up = 0, Down = 1 };
enum class Display : int8_t { Unknown = -1, Off = 0, On = 1 };
enum class Act : uint8_t { None, Sleep, Wake, WakeAgain };
enum class Said : uint8_t { Nothing, Pressed, Short, Long, WakePress, Repeated, DarkMeanwhile, LateSleep, Stuck, Failing, Working };      // for the log: what the newest change was

static inline Level level(int32_t reg) { return reg < 0 ? Level::Unreadable : reg & int32_t(kPressedMask) ? Level::Up : Level::Down; }

struct Core {
  uint32_t presses = 0, sleeps = 0, wakes = 0, wakesAgain = 0, longs = 0, ignored = 0, gaps = 0, relit = 0, outages = 0;      // since the start
  unsigned failures = 0;      // in a row
  uint32_t heldMs = 0;      // the last press that ended
  Said said = Said::Nothing;
  bool down() const { return armed && isDown; }
  bool ready() const { return armed; }
  uint32_t pause() const { return broken() ? kFailPauseMs : changing ? kEdgeMs : stuck ? kStuckPauseMs : kIdleMs; }
  bool broken() const { return failures >= kFailuresMax; }

  void reset()      // the counts stay
  {
    disarm(); failures = 0; seen = false; sleepAsked = wakeAsked = lit = guard = holding = stuck = false; displayWas = Display::Unknown;
  }

  Act sample(uint64_t ms, Level now, Display display, bool sleeping)      // sleeping: Desk::sleeping, a pmset may still darken the display
  {
    said = Said::Nothing;
    const bool wentDark = displayWas == Display::On && display == Display::Off;
    watch(ms, display);
    Act later = again(ms, display);
    if (guard && wentDark) { guard = false; relit++; wakeAsked = true; wakeAt = ms; said = Said::LateSleep; later = Act::Wake; }
    if (!sleeping) guard = false;
    if (now == Level::Unreadable) { if (++failures == kFailuresMax) { outages++; said = Said::Failing; } return later; }
    if (broken() && said == Said::Nothing) said = Said::Working;
    failures = 0;
    if (seen && ms - goodAt > kGapMs) { gaps++; disarm(); }
    seen = true; goodAt = ms;
    const bool d = now == Level::Down;
    if (!d) holding = stuck = false;
    else if (!holding) { holding = true; holdAt = ms; }
    else if (!stuck && ms - holdAt >= kStuckMs) { stuck = true; if (said == Said::Nothing) said = Said::Stuck; }
    if (d == isDown) { changing = 0; return later; }
    if (!changing) changeAt = ms;
    if (++changing < kSame) return later;
    changing = 0; isDown = d;
    if (!armed) { armed = true; return later; }      // disarmed counts as down, so this is the first "released"
    const Act act = d ? pressed(ms, display, sleeping) : released(display);
    return act == Act::None ? later : act;
  }

private:
  bool armed = false, isDown = true, seen = false;
  unsigned changing = 0;
  uint64_t changeAt = 0, goodAt = 0, downAt = 0;
  bool mayLock = false;      // this press puts the display to sleep if it is short
  bool sleepAsked = false, wakeAsked = false, lit = false;
  bool guard = false;      // woken while a sleep was still under way
  bool holding = false, stuck = false;      // the readings say "pressed", counted or not; for kStuckMs
  uint64_t sleepAt = 0, wakeAt = 0, litAt = 0, holdAt = 0;
  Display displayWas = Display::Unknown;

  void disarm() { armed = false; isDown = true; changing = 0; mayLock = false; }

  void watch(uint64_t ms, Display display)
  {
    if (display == Display::Off) sleepAsked = false;      // it is dark: the next press wakes
    if (display == Display::On && displayWas != Display::On && seen) { lit = true; litAt = ms; }      // it came on just now, through whatever
    if (display == Display::On) wakeAsked = false;
    displayWas = display;
  }

  Act again(uint64_t ms, Display display)
  {
    if (!wakeAsked || display == Display::On || ms - wakeAt < kWakeAgainMs) return Act::None;
    wakeAsked = false; wakesAgain++;
    return Act::WakeAgain;
  }

  Act pressed(uint64_t ms, Display display, bool sleeping)
  {
    downAt = changeAt; presses++; mayLock = false; said = Said::Pressed;
    if (display != Display::On) { wakes++; wakeAsked = true; wakeAt = ms; guard = sleeping; said = Said::WakePress; return Act::Wake; }
    if (sleeping || (sleepAsked && ms - sleepAt < kGoingDarkMs) || (lit && ms - litAt < kJustLitMs)) { ignored++; said = Said::Repeated; return Act::None; }
    mayLock = true;
    return Act::None;
  }

  Act released(Display display)
  {
    heldMs = uint32_t(changeAt - downAt);
    if (!mayLock) return Act::None;      // its meaning was said when it was pressed
    mayLock = false;
    if (heldMs >= kShortMs) { longs++; said = Said::Long; return Act::None; }
    if (display != Display::On) { ignored++; said = Said::DarkMeanwhile; return Act::None; }      // it went dark by itself while the button was held
    sleeps++; sleepAsked = true; sleepAt = goodAt; said = Said::Short;
    return Act::Sleep;
  }
};

// The driver holds its lock around each of these. One slot, the newest request wins; one waiter: a request goes to one caller, so a second one could swallow it.
enum Request : int { kNothing = 0, kSleepDisplay = 1, kWakeDisplay = 2 };
struct Desk {
  uint32_t mode = 0;      // 0 not read, 1 only logged, 2 working
  unsigned play = 0;      // readings still to be taken for "pressed" (a made-up press)
  int ask = kNothing;
  bool waiting = false;
  uint32_t taken = 0, stale = 0, cancelled = 0, lent = 0;      // lent: presses that came from the keyboard case

  bool set(int v)      // false: refused (a made-up press while off)
  {
    if (v == 3) { if (mode) play = kPlayed; return mode != 0; }
    mode = uint32_t(v); play = 0; ask = kNothing;
    return true;
  }

  // the keyboard case's power key: `count` is how often it went down since the start. A change becomes one made-up press, and all the rules above count for it as for the button itself.
  // While the switch is off, the button is not ready or a press is still being played, it means nothing, and is not made up for later
  bool lend(uint32_t count, bool ready)
  {
    if (count == lentSeen) return false;
    lentSeen = count;
    if (!mode || !ready || play) return false;
    play = kPlayed; lent++;
    return true;
  }

  // the driver's thread, once a reading
  int32_t reading(int32_t reg, bool ready) { if (!play || !ready) return reg; play--; return reg < 0 ? reg : reg & ~int32_t(kPressedMask); }
  bool after(Act act, uint64_t ms, Display display)      // true: the driver itself lights the panel and wakes the display now
  {
    if (mode < 2) return false;
    if (display == Display::On && ask == kWakeDisplay) ask = kNothing;      // it is on already
    if (act == Act::Wake && ask == kSleepDisplay) { ask = kNothing; cancelled++; }
    if (act == Act::Sleep || act == Act::WakeAgain) { ask = act == Act::Sleep ? kSleepDisplay : kWakeDisplay; askAt = ms; }
    return act == Act::Wake;
  }
  bool sleeping(uint64_t ms) const { return (ask == kSleepDisplay && ms <= askAt + kStaleMs) || (busy && ms < busyAt + kBusyMs) || (settling && ms < freeAt + kSettleMs); }

  // the helper: enter, take until there is something or its time is over, leave. It comes back when its command has ended
  bool enter(uint64_t ms)
  {
    if (waiting) return false;
    waiting = true;
    if (busy) { busy = false; settling = true; freeAt = ms; }
    return true;
  }
  int take(uint64_t ms)
  {
    if (ask && ms > askAt + (ask == kWakeDisplay ? kWakeStaleMs : kStaleMs)) { ask = kNothing; stale++; }
    const int what = ask;
    if (!what) return what;
    ask = kNothing; taken++;
    if (what == kSleepDisplay) { busy = true; busyAt = ms; }
    return what;
  }
  void leave() { waiting = false; }

private:
  uint32_t lentSeen = 0;
  bool busy = false, settling = false;      // the helper took a sleep and is not back; it is back
  uint64_t askAt = 0, busyAt = 0, freeAt = 0;
};
}
#endif
