// SPDX-License-Identifier: BSD-2-Clause-Patent
// Who has the tablet's one USB controller: the cable (our log and shell) or the keyboard case. No kernel calls: tests/pogo-host.cpp.
//
// THE CABLE IS THE RULE. The 5 V and the USB switch are touched only after start(), an explicit command with a time limit of at most kMostSeconds (the keyboard kMostKeyboard). When the time is up everything goes
// back by itself; renew() is another command with another limit. Nothing here starts on its own: not at boot, not when the case is attached, not after a failure.
// THE WAY BACK is also taken when the case comes off, when no HID device answers within kFindUs, when the device is lost, and when told to.
// If the thread of poll() hangs, overdue() tells a second, independent timer to cut() with one plain register write: after 3 s, or 0.2 s when the input, the charger, the case or stop() says so. A cut is FINAL: it leaves a mark, on() looks at it before and after every
// write that raises a pin, and until the next start of the driver nothing is switched on again. The cable's side still comes back.
// THE 5 V AND THE CABLE'S 5 V: the first trial (Trial::Power) runs with no voltage at USB-C. It is not started while there is any, and ends at once when some appears.
// Until it has PASSED (kProofUs without voltage, ended by its time) every trial with a cable is refused, after every start of the driver anew; or passedBefore() says that it passed earlier.
// THE PINS ARE BELIEVED only when mode, direction, output word and the level at the pin itself agree, after switching and during the whole trial.
// THE CABLE'S SIDE IS OWED after every keyboard trial: cable(true) is tried every second without end until it works, and nothing else is started before.
// EVERYDAY USE is the same trial without battery limits, kept on by a service that renews it; if the service dies, the time runs out and the cable has the port again. Two rules more: comesBack() and stays().
// The order is Android's (extcon-mtk-usb.ko, do_docking_delay_work), in both directions: switch, 5 V, 50 ms, enable.
#pragma once
#include "DockPins.h"
#include "DockSupply.h"

namespace t30usb {

constexpr uint32_t kSwitchBit = 1u << (kSwitch - 32), kPowerBit = 1u << (kPower - 32), kEnableBit = 1u << (kEnable - 32), kAllBits = kSwitchBit | kPowerBit | kEnableBit;
constexpr unsigned kMostSeconds = 120, kMostKeyboard = 600, kMostWait = 60, kInputMv = 1000 /* above it there is voltage at USB-C */, kBatteryStart = 30, kBatteryStop = 25 /* percent */;
constexpr uint64_t kSecond = 1000000, kDockedUs = 300000, kOffUs = 52000, kFindUs = 8 * kSecond, kLateUs = 2 * kSecond, kHangUs = 3 * kSecond, kSlowUs = kSecond / 5, kProofUs = 20 * kSecond, kFirstUs = 2 * kSecond /* see judge() */, kTailUs = 60 * kSecond, kGoodUs = 60 * kSecond /* of everyday use: failures before it are forgotten */, kCalmUs = kSecond /* after kFirstUs: from then on fewer readings are enough */;
constexpr uint64_t kFreshUs = kSecond / 2, kFreshCableUs = 2 * kSecond;      // the oldest reading that counts: with no cable in, and with one
constexpr uint64_t kQuietUs = kSecond, kGoneUs = 180 * kSecond;      // no voltage for so long before the 5 V; waited for at most so long: after the cable is out it took 5 s once and about a minute another time (HANDOFF.md, 2026-12-20)
constexpr unsigned kStayMv = 3000;      // see stays(): far above what may be left of an old cable's voltage after kGoneUs, far below our 5 V

// One word that the driver's thread writes and any other may look at (DockGlue::state)
template <class T> class Word {
public:
  Word(T t) : v(t) {}
  operator T() const { T t; __atomic_load(&v, &t, __ATOMIC_ACQUIRE); return t; }
  Word &operator=(T t) { __atomic_store(&v, &t, __ATOMIC_RELEASE); return *this; }
private:
  T v;
};
enum class Trial : uint8_t { Power, PowerCable, Keyboard, Everyday };      // Power: only the 5 V, NO cable in. PowerCable: the same with the cable in. In both the switch and the controller stay with the cable. Everyday: Keyboard without battery limits and without a line every second; a service renews it
constexpr bool withKeys(Trial t) { return t >= Trial::Keyboard; }
constexpr unsigned most(Trial t) { return t == Trial::Keyboard ? kMostKeyboard : kMostSeconds; }
enum class State : uint8_t { Cable, Waiting, On, Stuck };
enum class End : uint8_t { None, Time, Asked, Off, NothingFound, Lost, SwitchFailed, Voltage, Blind, Fault, Battery, Detection, Cut, NoTimer, Look, Full };
enum class Answer : uint8_t { Ok, NoLimit, NotDocked, PinsNotAtRest, Busy, NotOn, TooManyFailures, Stuck, InputThere, NoReading, Fault, BatteryLow, CableOwed, VoltageSeen, NotProved, WasCut, NoTimer };

inline const char *text(Trial t) { static const char *const s[] = {"5 V only, no cable in", "5 V only, with the cable", "keyboard", "keyboard, everyday"}; return s[static_cast<unsigned>(t)]; }
inline const char *text(State s) { static const char *const t[] = {"cable", "waiting", "on", "STUCK"}; return t[static_cast<unsigned>(s)]; }
inline const char *text(End e) { static const char *const t[] = {"-", "the time is up", "told to", "the case came off", "no keyboard answered", "the keyboard was lost", "a pin did not follow", "VOLTAGE AT USB-C while our 5 V was on", "no fresh reading of the input", "the charger reports a fault", "the battery is low", "the charger's BC1.2 detection could not be switched off", "CUT by the second timer, a shutdown or a panic", "the second timer does not run", "a look at what the cable is", "macOS still has too many devices of earlier trials: only a restart helps"}; return t[static_cast<unsigned>(e)]; }
inline const char *word(End e) { static const char *const t[] = {"none", "time", "asked", "case-off", "not-found", "lost", "pin", "voltage", "blind", "fault", "battery", "detection", "cut", "no-timer", "look", "full"}; return t[static_cast<unsigned>(e)]; }      // for the service
inline const char *text(Answer a) { static const char *const t[] = {"ok", "a time limit of 1-120 s is needed (keyboard: 1-600)", "no case is attached", "the pins are not as the boot loader leaves them", "busy", "not on", "three failures: take the case off once", "stuck until the next start",
  "there is voltage at USB-C", "no fresh reading of the input", "the charger reports a fault", "the battery is below 30 %", "the cable's side does not work yet", "voltage was seen at USB-C: first 5 V alone, 20 s or more without it", "not proved since this start: first 5 V alone with no cable in, 20 s or more", "the pins were cut: nothing is switched until the next start", "the second timer does not run"}; return t[static_cast<unsigned>(a)]; }

// Board: now() -> us; pins() -> PinWords, the GPIO words fresh from the registers; set(bits, on): the output level through 0x10005114 / 0x10005118, only bits of kAllBits, one write, in order with
//        the memory accesses before and after it (dsb sy on both sides: cut() may run on another processor); wait(ms);
//        supply() -> Supply: at once, what another thread measured: every 100 ms while measuring(); guarded() -> bool: the second timer has run within the last second;
//        detection(on) -> bool: false: note the MT6375's BC1.2 enable bit and clear it; true: put back what was noted; if that fails the other side tries again by itself;
//        cable(on) -> bool: the gadget and the PHY as device; true: each time the whole reset of PHY and controller, true only if the registers answer (false when switching on: it did not work);
//        host(on) -> int: enumerate, HID interfaces found or below 0; off: end the session; hostPoll() -> End: None: go on; Lost: the device is gone; or why else the trial has to end; note(format, ...)
template <class Board> class Dock {
public:
  explicit Dock(Board &board) : b(board) {}
  Word<State> state = State::Cable; Word<End> last = End::None; Word<Trial> trial = Trial::Power; unsigned failures = 0, runs = 0;
  bool caseThere() const { return dock.known && dock.level; }
  bool cableOwed() const { return owed; }
  bool isProved() const { return proved; }
  bool ownVoltage() const { return backfeed; }
  bool calm() { return state == State::On && trial == Trial::Everyday && strictUntil != ~0ull && b.now() > strictUntil + kCalmUs; }
  bool wasCut() const { return __atomic_load_n(&dead, __ATOMIC_SEQ_CST); }
  bool measuring() const { return state != State::Cable || afterAt || tailUntil; }
  uint64_t leftUs() const { const uint64_t now = b.now(), u = __atomic_load_n(&until, __ATOMIC_ACQUIRE); return state == State::On && u > now ? u - now : 0; }

  // From the thread of poll() (a sysctl leaves its wish there). afterSeconds: time to pull the cable out first
  Answer start(Trial what, unsigned seconds, unsigned afterSeconds = 0)
  {
    if (state == State::Stuck) return Answer::Stuck;
    if (wasCut()) return Answer::WasCut;
    if (state != State::Cable) return Answer::Busy;
    if (owed) return Answer::CableOwed;
    if (!seconds || seconds > most(what) || afterSeconds > kMostWait) return Answer::NoLimit;
    if (failures >= 3) return Answer::TooManyFailures;
    if (!proved && what != Trial::Power) return joined ? Answer::VoltageSeen : Answer::NotProved;
    const Answer a = !afterSeconds && what == Trial::Power && input(b.supply()) ? Answer::InputThere : allowed(what, kFreshCableUs); if (a != Answer::Ok) return a;
    trial = what; __atomic_store_n(&kind, static_cast<uint32_t>(what), __ATOMIC_RELEASE); forUs = seconds * kSecond; from = b.now() + afterSeconds * kSecond; quietFrom = 0; told = false; state = State::Waiting;
    b.note("dock: %s for %u s, in %u s", text(what), seconds, afterSeconds);
    return Answer::Ok;
  }
  // A command of its own, never part of start(): the user says that Trial::Power has passed before this start of the driver. Refused once voltage was seen since: then only a new pass counts
  Answer passedBefore()
  {
    if (state == State::Stuck) return Answer::Stuck;
    if (state != State::Cable) return Answer::Busy;
    if (joined) return Answer::VoltageSeen;
    proved = true; b.note("dock: told that 5 V alone, with no cable in, has passed before"); return Answer::Ok;
  }
  Answer renew(unsigned seconds)      // from now on; never longer than one command may
  {
    if (state != State::On) return Answer::NotOn;
    if (wasCut()) return Answer::WasCut;
    if (!seconds || seconds > most(trial)) return Answer::NoLimit;
    setUntil(b.now() + seconds * kSecond); return Answer::Ok;
  }
  // Out of everyday use, back to the cable as at any other end; only its name is another. What stays of the keyboard meanwhile is DockGlue's
  Answer look() { if (state != State::On || trial != Trial::Everyday) return Answer::NotOn; off(End::Look); return Answer::Ok; }
  void cableOut() { offer = 0; }      // from the thread of poll(): the cable was found to be out, so what CC said of it says nothing about the next voltage (see stays())
  void stop() { __atomic_store_n(&asked, true, __ATOMIC_SEQ_CST); }      // any thread, also while on() or host() runs: no further pin is raised

  void poll()      // once a millisecond
  {
    const uint64_t now = b.now(); __atomic_store_n(&seen, now, __ATOMIC_RELEASE);
    const PinWords w = b.pins(); const bool there = docked(w);
    if (dock.see(there, now, there ? kDockedUs : kOffUs)) { b.note("dock: the case is %s", there ? "attached" : "off"); if (!there) failures = 0; }
    const bool wish = __atomic_exchange_n(&asked, false, __ATOMIC_ACQ_REL);
    if (afterAt && now >= afterAt) { afterAt = 0; if (state != State::On) line("after"); }
    if (tailUntil) { const uint8_t s = b.supply().state; if (now >= tailUntil || (s != kFault && s != kOwnOutput && s != kNotRead)) tailUntil = 0; }
    if (state == State::Waiting) { waiting(now, wish); return; }
    if (state != State::On) { if (owed && now >= retryAt) tryCable(1); return; }
    lines(now);
    const End bad = supplyEnd(now);
    if (bad == End::Voltage) off(bad);      // before everything else
    else if (wasCut()) off(End::Cut);      // before the time: a trial that was cut has not passed
    else if (wish) off(End::Asked);
    else if (!caseThere()) off(End::Off);
    else if (bad != End::None) off(bad);      // these before the time too: a trial whose last look was not good has not passed
    else if (wrong(w, high())) { say(w); off(End::SwitchFailed); }
    else if (!b.guarded()) off(End::NoTimer);
    else if (now >= until) off(End::Time);
    else if (const End e = withKeys(trial) ? b.hostPoll() : End::None; e != End::None) off(e);
  }
  // For whatever waits inside host(): false: come back at once
  bool mayGoOn()
  {
    const uint64_t now = b.now(); __atomic_store_n(&seen, now, __ATOMIC_RELEASE);
    if (state != State::On) return false;
    lines(now);
    const PinWords w = b.pins(); return !wasCut() && !__atomic_load_n(&asked, __ATOMIC_ACQUIRE) && b.guarded() && now < until && now < findUntil && docked(w) && !wrong(w, high()) && supplyEnd(now) == End::None;
  }

  // From an independent timer, any thread: true: poll() hangs or the time is long over. Then cut()
  bool overdue(uint64_t now) const
  {
    if (!__atomic_load_n(&live, __ATOMIC_ACQUIRE)) return false;
    const uint64_t s = __atomic_load_n(&seen, __ATOMIC_ACQUIRE), u = __atomic_load_n(&until, __ATOMIC_ACQUIRE);
    return (now > s && now - s > kHangUs) || now > u + kLateUs;
  }
  // The same with the timer's own look at stop(), the last reading and the pins. poll() sees these itself within a millisecond, so they count only when it is late
  bool overdue(uint64_t now, const Supply &r, const PinWords &w) const
  {
    if (overdue(now)) return true;
    const uint64_t s = __atomic_load_n(&seen, __ATOMIC_ACQUIRE);
    return __atomic_load_n(&live, __ATOMIC_ACQUIRE) && now > s && now - s > kSlowUs && (__atomic_load_n(&asked, __ATOMIC_ACQUIRE) || !docked(w) || judge(r, now, static_cast<Trial>(__atomic_load_n(&kind, __ATOMIC_ACQUIRE)), __atomic_load_n(&strictUntil, __ATOMIC_ACQUIRE)) != End::None);
  }
  void cut() { __atomic_store_n(&dead, true, __ATOMIC_SEQ_CST); b.set(kAllBits, false); }      // also at shutdown and at a panic: the mark, then one write, no lock
  void never() { __atomic_store_n(&dead, true, __ATOMIC_SEQ_CST); }      // the mark alone, before anything was ever switched

private:
  Board &b; Steady dock; bool asked = false, live = false, told = false, dead = false /* cut() was called; never taken back */;
  Word<bool> owed = false, proved = false /* Trial::Power passed since this start, or passedBefore() */; bool joined = false /* voltage was seen at USB-C during our 5 V; until the next pass */; Word<bool> backfeed = false /* see comesBack() and stays(); never taken back */; uint64_t backFrom = 0, backAt = 0, staysFrom = 0; uint8_t offer = 0 /* the last answer of CC */;
  uint64_t until = 0, from = 0, forUs = 0, seen = 0, findUntil = ~0ull, quietFrom = 0, onAt = 0, lineAt = 0, afterAt = 0, retryAt = 0, strictUntil = ~0ull /* see judge(); the second timer reads it too */, tailUntil = 0 /* after a fault: readings go on until it is over, at most so long, only for the log */; unsigned tries = 0; uint32_t kind = 0 /* `trial`, for the second timer */;
  void setUntil(uint64_t t) { __atomic_store_n(&until, t, __ATOMIC_RELEASE); }
  uint32_t high() const { return withKeys(trial) ? kAllBits : kPowerBit | kEnableBit; }

  // --- the input and the battery
  static uint64_t oldest(Trial t) { return t == Trial::Power ? kFreshUs : kFreshCableUs; }
  static bool recent(const Supply &s, uint64_t now, uint64_t most) { return s.known && (now < s.at || now - s.at <= most); }      // the last good one, whatever came after it
  static bool fresh(const Supply &s, uint64_t now, uint64_t most) { return !s.failed && recent(s, now, most); }
  static bool input(const Supply &s) { return s.power || s.mv > kInputMv; }
  static bool faulty(const Supply &s) { return s.fault || s.state == kFault; }      // at once, however short
  Answer allowed(Trial t, uint64_t most)      // most: how old the reading may be. That no voltage is there is waiting()'s and start()'s
  {
    const PinWords w = b.pins(); if (!caseThere() || !docked(w)) return Answer::NotDocked;
    if (!atRest(w)) return Answer::PinsNotAtRest;
    if (!b.guarded()) return Answer::NoTimer;
    const Supply s = b.supply(); if (!fresh(s, b.now(), most)) return Answer::NoReading;
    return faulty(s) ? Answer::Fault : t != Trial::Everyday && s.battery < kBatteryStart ? Answer::BatteryLow : Answer::Ok;
  }
  // Before `strict` a single reading with a fault, or a single one that failed, is enough: before the first pin, in the first kFirstUs of our 5 V (a fault that it causes itself), and in the whole of Trial::Power, where no cable is pulled and
  // which is the proof for all others. After it, with a cable: the fault must last (DockSupply.h), and the last good reading counts until it is too old
  static End judge(const Supply &s, uint64_t now, Trial t, uint64_t strict)
  {
    if (t == Trial::Power && s.known && input(s)) return End::Voltage;      // an old reading is enough for this
    return !(now < strict ? fresh(s, now, oldest(t)) : recent(s, now, oldest(t))) ? End::Blind : (now < strict ? faulty(s) : s.fault) ? End::Fault : t != Trial::Everyday && s.battery < kBatteryStop ? End::Battery : End::None;
  }
  // Everyday use only: a voltage that was below kInputMv before our 5 V and is above it within a second after, while CC shows no cable, is our own. Two readings in a row, because a cable may be put in at that very moment and CC be read too early.
  // CC that does not answer counts as no cable: it may sleep when there is none. A voltage that only falls after a cable was pulled never was below
  bool comesBack(const Supply &s)
  {
    if (!backFrom || s.failed || !s.known || s.at < backFrom || s.at == backAt) return false;
    if (!backAt && s.at - backFrom > kSecond) { backFrom = 0; return false; }
    const bool own = s.mv > kInputMv && (!s.cc || s.cc == kNoCc), again = own && backAt; backAt = own ? s.at : 0; return again;
  }
  // The same later, and the only one when an old cable's voltage was still there at the beginning, which is usual right after a cable was pulled: our 5 V may hold it up, and then it never falls. No cable on CC, and for longer than any fall
  // took a voltage that nobody else can give. CC that does not answer is taken for what it said last: it sleeps when nothing is in, and a cable with an offer must never end here. cableOut() forgets it
  bool stays(const Supply &s)
  {
    if (s.cc != kNoCc) offer = s.cc;
    if (trial != Trial::Everyday || s.failed || !s.known || s.at < onAt) return false;
    if (offer || s.mv <= kStayMv) { staysFrom = 0; return false; }
    if (!staysFrom) staysFrom = s.at;
    return s.at - staysFrom >= kGoneUs;
  }
  End supplyEnd(uint64_t now)
  {
    const Supply s = b.supply(); const bool stayed = stays(s); if (!backfeed && (comesBack(s) || stayed)) { backfeed = true; cut(); b.note("dock: OUR OWN 5 V COMES BACK at USB-C, %u mV and no cable: cut for good", s.mv); }
    return backfeed ? End::Voltage : judge(s, now, trial, strictUntil);
  }
  void setStrict(uint64_t t) { __atomic_store_n(&strictUntil, t, __ATOMIC_RELEASE); }
  // The proof of a trial: a line before, every second (for the first two minutes of a lasting use), and after. A trial without these lines has shown nothing
  void line(const char *when)
  {
    const Supply s = b.supply(); const uint64_t now = b.now(); lineAt = now;
    b.note("dock: %s: input %s %u mV %u mA, battery %u %%, charger %s, state %u; read %u ms ago%s", when, s.power ? "on" : "off", s.mv, s.ma, s.battery, s.fault ? "FAULT" : "ok", s.state, static_cast<unsigned>(now > s.at ? (now - s.at) / 1000 : 0), s.known && !s.failed ? "" : "; THE LAST READING FAILED");
  }
  void lines(uint64_t now) { if (trial != Trial::Everyday && now - lineAt >= kSecond && now - onAt <= kMostSeconds * kSecond) line("during"); }

  void waiting(uint64_t now, bool wish)
  {
    if (wish || !caseThere() || wasCut()) { state = State::Cable; last = wasCut() ? End::Cut : wish ? End::Asked : End::Off; b.note("dock: not started: %s", text(last)); return; }
    if (trial == Trial::Power) {      // the voltage at USB-C must have been gone for a while; it falls slowly after the cable is out
      const Supply s = b.supply();
      if (!fresh(s, now, kFreshUs) || input(s)) quietFrom = 0; else if (!quietFrom) quietFrom = now;
      if (now >= from && (!quietFrom || now - quietFrom < kQuietUs)) {
        if (now >= from + kGoneUs) { state = State::Cable; b.note("dock: not started: %s", text(input(s) ? Answer::InputThere : Answer::NoReading)); return; }
        if (!told && !quietFrom) { told = true; b.note("dock: waiting until there is no voltage at USB-C (%s, %u mV)", s.power ? "on" : "off", s.mv); }
        return;
      }
    }
    if (now < from) return;
    const Answer a = allowed(trial, oldest(trial)); if (a == Answer::Ok) on(); else { state = State::Cable; b.note("dock: not started: %s", text(a)); }
  }

  // --- the pins
  static uint32_t wrong(const PinWords &w, uint32_t up)      // those of the three that are not GPIO outputs, or not at the level told: in the output word and at the pin
  {
    uint32_t v = 0; static constexpr uint8_t three[] = {kEnable, kPower, kSwitch};
    for (uint8_t n : three) { const uint32_t bit = 1u << (n - 32); const Pin p = pin(w, n); const bool to = up & bit; if (p.mode || !p.output || p.out != to || p.in != to) v |= bit; }
    return v;
  }
  bool settled(uint32_t up) { for (unsigned i = 0; i < 4; i++) { b.wait(5); if (!wrong(b.pins(), up)) return true; } say(b.pins()); return false; }
  void say(const PinWords &w)
  {
    const Pin e = pin(w, kEnable), p = pin(w, kPower), s = pin(w, kSwitch);
    b.note("dock: pins as mode/output/out/in: 41 %u/%u/%u/%u, 36 %u/%u/%u/%u, 34 %u/%u/%u/%u", s.mode, s.output, s.out, s.in, p.mode, p.output, p.out, p.in, e.mode, e.output, e.out, e.in);
  }

  // Raise pins, unless stop() or cut() was called; then halted() says which. A cut may come from another processor between the look and the write: hence a second look. Its mark is set before its write, so whichever write is
  // the later one, the pins end up low
  bool raise(uint32_t bits)
  {
    if (wasCut() || __atomic_load_n(&asked, __ATOMIC_SEQ_CST)) return false;
    b.set(bits, true); if (!wasCut()) return true;
    b.set(kAllBits, false); return false;
  }
  End halted() const { return wasCut() ? End::Cut : End::Asked; }
  void watch() { __atomic_store_n(&seen, b.now(), __ATOMIC_RELEASE); __atomic_store_n(&live, true, __ATOMIC_RELEASE); }      // the second timer looks from here on: before the first pin, after the wait for the charger
  End waited()      // after the wait for the charger, before the first pin: what may have changed meanwhile. A cut and stop() are raise()'s
  {
    const uint64_t now = b.now(); if (!docked(b.pins())) return End::Off;
    const End bad = supplyEnd(now); return bad != End::None ? bad : !b.guarded() ? End::NoTimer : now >= until ? End::Time : End::None;
  }
  void on()
  {
    const bool keyboard = withKeys(trial);
    line("before"); onAt = b.now(); setStrict(~0ull);
    runs++; last = End::None; staysFrom = 0; setUntil(b.now() + forUs); findUntil = keyboard ? b.now() + kFindUs : ~0ull; state = State::On;
    if (keyboard) { b.cable(false); if (!b.detection(false)) { off(End::Detection); return; } if (const End e = waited(); e != End::None) { off(e); return; } } watch();
    if (keyboard) { if (!raise(kSwitchBit)) { off(halted()); return; } }
    if (trial == Trial::Everyday) { const Supply s = b.supply(); backAt = 0; backFrom = s.known && s.mv < kInputMv ? b.now() : 0; }
    if (!raise(kPowerBit)) { off(halted()); return; }
    if (trial != Trial::Power) setStrict(b.now() + kFirstUs);
    b.wait(50);
    if (const End e = supplyEnd(b.now()); e != End::None) { off(e); return; }
    if (!raise(kEnableBit)) { off(halted()); return; }
    if (!settled(high())) { off(wasCut() ? End::Cut : End::SwitchFailed); return; }
    if (!keyboard) { b.note("dock: 5 V on"); return; }
    if (!docked(b.pins())) { off(End::Off); return; }      // as Android: look again after switching
    const int found = b.host(true); const uint64_t now = b.now(); const End bad = supplyEnd(now); const PinWords w = b.pins();
    if (found > 0) { findUntil = ~0ull; b.note("dock: keyboard mode, %d HID interfaces", found); return; }
    off(wasCut() ? End::Cut : __atomic_load_n(&asked, __ATOMIC_ACQUIRE) ? End::Asked : !docked(w) ? End::Off : now >= until ? End::Time : bad != End::None ? bad : wrong(w, high()) ? End::SwitchFailed : !b.guarded() ? End::NoTimer : End::NothingFound); __atomic_store_n(&asked, false, __ATOMIC_RELEASE);
  }
  // The gadget again. After three tries at once, one every second from poll(), without end: without it there is no log and no shell until the next start
  void tryCable(unsigned times)
  {
    while (times--) { tries++; if (b.cable(true)) { owed = false; if (tries > 1) b.note("dock: the cable's side works again, try %u", tries); return; } }
    retryAt = b.now() + kSecond;
    if (tries == 3 || tries % 60 == 0) b.note("dock: THE CABLE'S SIDE DID NOT START after %u tries, again every second", tries);
  }
  void off(End why)
  {
    const bool keyboard = withKeys(trial); if (backfeed) why = End::Voltage; backFrom = 0; const uint64_t t = b.now(), lasted = t - onAt; __atomic_store_n(&seen, t, __ATOMIC_RELEASE);      // the thread is alive: a slow stop is no hang
    if (keyboard) { b.host(false); b.set(kSwitchBit, false); }
    b.set(kPowerBit, false); if (why == End::Voltage) b.set(kEnableBit, false); b.wait(50); b.set(kEnableBit, false);      // voltage at USB-C: all at once
    if (why == End::Voltage) { joined = true; proved = false; }
    const bool low = settled(0);
    if (!low) { state = State::Stuck; cut(); why = why == End::Time ? End::SwitchFailed : why; b.note("dock: A PIN STAYS HIGH OR IS NOT OURS: nothing more is switched until the next start"); }      // `live` stays: the timer goes on cutting
    else { __atomic_store_n(&live, false, __ATOMIC_RELEASE); state = State::Cable; }
    if (trial == Trial::Everyday && lasted >= kGoodUs) failures = 0;
    last = why; failures = why == End::NothingFound || why == End::Lost || why == End::SwitchFailed || why == End::Voltage ? failures + 1 : why == End::Time || why == End::Asked ? 0 : failures;
    if (why == End::Time && trial == Trial::Power && lasted >= kProofUs && !wasCut()) { joined = false; proved = true; b.note("dock: 5 V alone: %u s without voltage at USB-C: trials with the cable are allowed until the next start", static_cast<unsigned>(lasted / kSecond)); }      // only now: the pins are low again
    if (keyboard) { if (!b.detection(true)) b.note("dock: the charger's BC1.2 setting is not put back yet, T30Battery tries again every second"); owed = true; tries = 0; tryCable(3); }
    afterAt = b.now() + kSecond; if (why == End::Fault) tailUntil = b.now() + kTailUs;
    b.note("dock: back to the cable: %s", text(why));
  }
};

}  // namespace t30usb
