// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30: the panel's light. Every decision and every register access; no kernel in here, so the host test runs this very text.
// What drives the light: the MT6789's display PWM at 0x1100e000 (Android: leds-mtk-pwm on pwm-mtk-disp, led_mode 5; the bootloader: ddp_pwm.c).
// The other candidate, a light chip RT4831 at i2c 6-0011, did not answer the bootloader in any start of its log, and the light works without it.
//   +0x00 bit 0  on              +0x0c bit 0  1, then 0: take the new values over
//   +0x18        divider         +0x1c bits 0-12 period - 1, bits 16-28 length of the bright part
// Its clock: topckgen 0x100000a0 bit 23 and infracfg 0x100010ac bit 2, both 0 = running. Both words lie in blocks that are always on; they are
// read before every access, and with either bit set the PWM is not touched (a block without its clock can stop this chip). Clocks are never written.
// Looking and touching are two steps, so the look can not help against a clock that goes off in between. RULE: no driver may ever switch off these two bits
// (set 0x100010ac bit 2 through 0x100010a4, or 0x100000a0 bit 23 directly or through 0x100000a4). Today none does; drivers/tests/powerkey/backlight/test.sh looks for it.
// The display-on event needs macOS. If that hangs while the display is off, the power button lights the panel without it: press().
// Dark and lit are done in the bootloader's own order. The value put back is the one found at the start, or a lower one found later: never a brighter one.
#ifndef T30_LIGHT_H
#define T30_LIGHT_H
#include <stdint.h>

namespace t30light {

constexpr uint32_t kMux = 0x100000a0, kGate = 0x100010ac, kPwm = 0x1100e000, kOn = kPwm, kCommit = kPwm + 0xc, kDivider = kPwm + 0x18, kDuty = kPwm + 0x1c;
constexpr uint32_t kMuxOff = 1u << 23, kGateOff = 1u << 2, kPeriod = 0x1fff, kBright = 0x1fff0000;
constexpr uint64_t kMs = 1000000;
constexpr uint64_t kSettle = 40 * kMs;         // after a new picture is handed over: two refreshes, so that all of it is on the panel
constexpr uint64_t kLatest = 2000 * kMs;       // display on and no new picture: light all the same; and as long after lighting the registers are looked at once more
constexpr uint64_t kBlink = 2000 * kMs;        // the trial: dark this long with the display on
constexpr uint64_t kAgain = 100 * kMs;         // lighting did not work: again
constexpr uint64_t kAnswer = 2000 * kMs;       // after the button in the dark: macOS should have switched the display on by then
constexpr uint64_t kPressLit = 10000 * kMs;    // it has not: dark again this long after the (last) press
constexpr unsigned kTries = 3;                 // so many darkenings in a row did not work: given up

struct Words { uint32_t mux = 0, gate = 0, on = 0, commit = 0, divider = 0, duty = 0; };
enum class Look { Good, NoClock, Dark, Strange };
constexpr uint32_t bright(uint32_t duty) { return (duty & kBright) >> 16; }

// Io: uint32_t read(uint32_t address); void write(uint32_t address, uint32_t value);
template <class Io> class Block {
 public:
  Io io;
  Words words;                                 // the last reading
  uint32_t found = 0, back = 0;                // the duty word found at the start; the one to put back
  bool dark() const { return __atomic_load_n(&isDark, __ATOMIC_ACQUIRE); }

  bool clock() { words.mux = io.read(kMux); words.gate = io.read(kGate); return !(words.mux & kMuxOff) && !(words.gate & kGateOff); }
  Look look()
  {
    if (!clock()) return Look::NoClock;
    words.on = io.read(kOn); words.commit = io.read(kCommit); words.divider = io.read(kDivider); words.duty = io.read(kDuty);
    if (!(words.on & 1) || !bright(words.duty)) return Look::Dark;
    if ((words.duty & ~(kPeriod | kBright)) || !(words.duty & kPeriod) || bright(words.duty) > (words.duty & kPeriod) + 1) return Look::Strange;
    return Look::Good;
  }
  bool darken()
  {
    if (look() != Look::Good || !found) return false;
    const bool lower = (words.duty & kPeriod) == (found & kPeriod) && bright(words.duty) < bright(found);
    back = lower ? words.duty : found;
    __atomic_store_n(&isDark, true, __ATOMIC_RELEASE);      // before the first write: a panic from here on lights again
    put(back & ~kBright, false);
    return look() == Look::Dark;
  }
  bool lighten()
  {
    if (!clock()) return false;
    put(back, true);
    if (look() != Look::Good) return false;
    __atomic_store_n(&isDark, false, __ATOMIC_RELEASE);
    return true;
  }
  void lost() { __atomic_store_n(&isDark, true, __ATOMIC_RELEASE); }      // found dark though it should be lit
  // At a panic: no lock, no log, whatever the others were at.
  void last() { if (dark() && back && clock()) put(back, true); }

 private:
  bool isDark = false;
  void put(uint32_t duty, bool on)
  {
    io.write(kCommit, 0); io.write(kDuty, duty);
    const uint32_t was = io.read(kOn); io.write(kOn, on ? was | 1 : was & ~1u);
    io.write(kCommit, 1); io.write(kCommit, 0);
  }
};

enum class Say : uint8_t { Nothing, WouldDarken, WouldLight, WouldLightLate, Darkened, Lit, LitLate, NotDark, NotLit, WasDark, NoClock, GivenUp, LitPress, NoAnswer };
constexpr const char *kSay[] = { "", "display off: would go dark", "first new picture: would light", "no new picture for 2 s: would light", "dark", "lit",
  "lit: no new picture for 2 s", "NOT dark: lit again, next try at the next display off", "NOT lit yet, trying again", "was dark with the display on: lighting again", "the PWM's clock is off: not touched",
  "NOT dark, the third time in a row: given up, only looking from now on", "lit by the button, the display is still off",
  "2 s after the button macOS has not switched the display on: dark again 10 s after the press" };

// All calls under the owner's lock, except epoch(), picture()'s first line and last(). now: ns, any start, never 0.
template <class Io> class Light {
 public:
  Block<Io> block;
  int mode = 0;                                // 0 nothing, 1 look and log, 2 work
  bool display = true, stopped = false;
  uint32_t darkened = 0, lit = 0, late = 0, failures = 0, pictures = 0, presses = 0, unanswered = 0;
  uint64_t waitedNs = 0;                       // display on to light, the last time

  enum Answer { Done, Refused, Busy };         // Refused: the clock is off or the block does not look as the bootloader leaves it
  Answer setMode(int want, uint64_t now)       // 3: one trial, dark for 2 s with the display on, the mode stays
  {
    if (want && !block.dark()) {
      const Look l = block.look();
      if (l != Look::Good) return Refused;
      if (!block.found) block.found = block.back = block.words.duty;
    }
    if (want == 3) { if (!display || waiting() || stopped || block.dark()) return Busy; blinkEnd = now + kBlink; }
    else {
      if (want != mode) pressEnd = answerAt = 0;      // the same mode again does not end what the button did
      mode = want; leaveLit = false; inRow = 0;
    }
    return Done;
  }
  void setDisplay(bool on, uint64_t now)
  {
    if (on == display) return;
    display = on; pictureAt = 0; blinkEnd = 0; onAt = now; pressEnd = answerAt = 0; leaveLit = false;
    __atomic_add_fetch(&count, 1, __ATOMIC_ACQ_REL);
    __atomic_store_n(&wait, on, __ATOMIC_RELEASE);
    edge = !on;
  }
  uint32_t epoch() const { return __atomic_load_n(&count, __ATOMIC_ACQUIRE); }
  bool waiting() const { return __atomic_load_n(&wait, __ATOMIC_ACQUIRE); }
  // A new picture is on its way to the panel; its drawing began in epoch `began`. True: step() has to run.
  bool picture(uint32_t began, uint64_t now)
  {
    if (!waiting() || began != epoch() || pictureAt) return false;
    pictures++; pictureAt = now;
    return true;
  }
  // The button was pressed and the display is off: light at once, without waiting for macOS. If the display comes on it simply stays lit; if not, dark again after
  // kPressLit. Pressed again meanwhile: the time starts anew. True: step() has to run.
  bool press(uint64_t now)
  {
    if (mode != 2 || display || stopped || !(block.dark() || pressEnd)) return false;
    presses++; pressEnd = now + kPressLit; answerAt = now + kAnswer;
    return true;
  }
  void stop() { stopped = true; }              // shutdown or restart: light, and never dark again

  // Does what is due. Returns when to come back (0: not before the next event). At most one thing to say a call.
  uint64_t step(uint64_t now, Say *say)
  {
    *say = Say::Nothing;
    bool inTime = true, ended = false;
    if (waiting() && ((pictureAt && now >= pictureAt + kSettle) || now >= onAt + kLatest)) {
      inTime = pictureAt && now >= pictureAt + kSettle; ended = true; waitedNs = now - onAt; if (!inTime) late++;
      __atomic_store_n(&wait, false, __ATOMIC_RELEASE);
    }
    if (blinkEnd && now >= blinkEnd) blinkEnd = 0;
    if (answerAt && now >= answerAt) { answerAt = 0; unanswered++; *say = Say::NoAnswer; }
    if (pressEnd && now >= pressEnd) { pressEnd = 0; againAt = 0; }
    if (mode == 1 && !block.dark()) {
      if (edge) *say = block.look() == Look::NoClock ? Say::NoClock : Say::WouldDarken;
      else if (ended) *say = block.look() == Look::NoClock ? Say::NoClock : inTime ? Say::WouldLight : Say::WouldLightLate;
    }
    edge = false;
    if (wantDark() && !block.dark()) {
      checkAt = 0;
      if (block.darken()) { darkened++; inRow = 0; *say = Say::Darkened; }
      else {
        failures++; blinkEnd = 0; leaveLit = true; *say = Say::NotDark;
        if (mode == 2 && ++inRow >= kTries) { mode = 1; *say = Say::GivenUp; }
        if (block.dark()) light(now);
      }
    } else if (!wantDark() && block.dark() && now >= againAt) {
      const bool first = !againAt;
      if (light(now)) *say = pressEnd ? Say::LitPress : inTime ? Say::Lit : Say::LitLate;
      else { failures++; if (first) *say = Say::NotLit; }
    } else if (checkAt && now >= checkAt) {
      checkAt = 0;
      if (!block.dark() && block.look() == Look::Dark) { block.lost(); failures++; light(now); *say = Say::WasDark; }
    }
    uint64_t next = 0;
    const auto at = [&](uint64_t t) { if (t && (!next || t < next)) next = t; };
    if (waiting()) at(pictureAt ? pictureAt + kSettle < onAt + kLatest ? pictureAt + kSettle : onAt + kLatest : onAt + kLatest);
    at(blinkEnd); at(checkAt); at(answerAt); at(pressEnd);
    if (block.dark() && !wantDark()) at(againAt > now ? againAt : now + kAgain);
    return next;
  }

 private:
  uint64_t onAt = 0, pictureAt = 0, blinkEnd = 0, againAt = 0, checkAt = 0, pressEnd = 0, answerAt = 0;
  uint32_t count = 0;
  unsigned inRow = 0;                          // darkenings that did not work, one after the other
  bool wait = false, edge = false, leaveLit = false;      // leaveLit: this display-off stays lit, the darkening did not work
  bool wantDark() const { return !stopped && (blinkEnd || (mode == 2 && !leaveLit && (display ? waiting() && block.dark() : !pressEnd))); }
  bool light(uint64_t now)
  {
    if (block.lighten()) { lit++; againAt = 0; checkAt = now + kLatest; return true; }
    againAt = now + kAgain;
    return false;
  }
};

}  // namespace t30light
#endif
