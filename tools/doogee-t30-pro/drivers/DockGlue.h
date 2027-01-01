// SPDX-License-Identifier: BSD-2-Clause-Patent
// Between PogoDock.h / MusbHost.h and T30Usb: commands, the second timer, shutdown and panic, the readings, the keyboard's registers. No kernel calls: tests/glue.cpp runs it with real threads.
// NOTHING HAPPENS BY ITSELF: until the first command after a start no pin, no charger setting and no PHY bit is written and no timer runs. Only watch() looks at the port: it may choose a channel to measure (0x1a6).
// After watch() (T30Usb calls it at its start) the case's pins and what lies on the USB-C port are read too, all the time; that alone still switches nothing.
// A LOOK ("look 10", out of everyday use): is it a computer or a charger? The cable has the port, and whoever asked counts the requests to our gadget. The keyboard's devices stay with macOS until the next "everyday", at most so long.
// Every write: GPIO 0x10005114 (set) and 0x10005118 (clear), bits 9, 4, 2 = pins 41, 36, 34 (pinctrl-mt6789.ko; the order: extcon-mtk-usb.ko); PHY 0x11f4036c (musb_hdrc.ko, set_usb_phy_mode);
// the controller 0x11200000 (MusbHost.h, T30Usb::ready()); the charger's 0x150 bit 7 through T30Battery (DockSupply.h).
#pragma once
#include <stdarg.h>
#include <stddef.h>
#ifndef KERNEL
#include <stdio.h>
#endif
#include "PogoDock.h"
#include "MusbHost.h"
#include "DockKeys.h"
#include "DockPlug.h"

namespace t30usb {

constexpr uint64_t kTickMs = 250, kTickLateUs = kSecond, kOrderUs = 2 * kSecond, kDetectionUs = 2 * kSecond;
constexpr uint32_t kTaken = 1u << 23;      // in the order: the driver's thread has it now, nobody can take it back any more
enum class Do : uint8_t { Nothing, Power, PowerCable, Keyboard, PassedBefore, Stop, Hang, Everyday, Renew, Look };
constexpr unsigned kMostLook = 15; constexpr uint32_t kMostWaitMs = 60000;
constexpr unsigned kKeyboardSeconds = 20;      // "keyboard" without a number
struct Order { Do what = Do::Nothing; uint16_t seconds = 0; uint8_t after = 0; };

// "power 25 15" (seconds, seconds to wait first), "power-cable 25", "keyboard 20" (up to 600; without a number 20), "passed-before", "stop"; for the service: "everyday 60", "renew 60", "look 10"; "hang" only in the emulator. Anything else is refused as a whole
inline bool parse(const char *t, Order &o)
{
  static constexpr struct { const char *word; Do what; unsigned times /* how many numbers it may have */, most; } all[] = {{"power", Do::Power, 2, kMostSeconds}, {"power-cable", Do::PowerCable, 2, kMostSeconds}, {"keyboard", Do::Keyboard, 2, kMostKeyboard},
    {"everyday", Do::Everyday, 1, kMostSeconds}, {"renew", Do::Renew, 1, kMostSeconds}, {"look", Do::Look, 1, kMostLook}, {"passed-before", Do::PassedBefore, 0, 0}, {"stop", Do::Stop, 0, 0}, {"hang", Do::Hang, 0, 0}};
  o = Order();
  for (const auto &a : all) {
    const char *p = t, *w = a.word; while (*w && *p == *w) { p++; w++; }
    if (*w || (*p && *p != ' ')) continue;
    unsigned n[2] = {}, k = 0;
    for (; *p == ' ' && k < a.times; k++) { unsigned digits = 0; for (p++; *p >= '0' && *p <= '9' && digits < 3; p++, digits++) n[k] = n[k] * 10 + static_cast<unsigned>(*p - '0'); if (!digits) return false; }
    if (!k && a.what == Do::Keyboard) n[0] = kKeyboardSeconds;
    if (*p || (a.times && (!n[0] || n[0] > a.most || n[1] > kMostWait))) return false;
    o.what = a.what; o.seconds = static_cast<uint16_t>(n[0]); o.after = static_cast<uint8_t>(n[1]); return true;
  }
  return false;
}

// "17 20000": the last seen number and the longest wait in ms, for waitLine()
inline bool parseWait(const char *t, uint32_t &seq, uint32_t &ms)
{
  uint64_t n[2] = {}; for (unsigned k = 0; k < 2; k++) { unsigned digits = 0; for (; *t >= '0' && *t <= '9' && digits < 10; t++, digits++) n[k] = n[k] * 10 + static_cast<unsigned>(*t - '0'); if (!digits || *t != (k ? 0 : ' ')) return false; if (!k) t++; }
  if (n[0] > 0xffffffff || n[1] > kMostWaitMs) return false;
  seq = static_cast<uint32_t>(n[0]); ms = static_cast<uint32_t>(n[1]); return true;
}

// Port: rd8 .. wr32 as for Gadget; now() -> us; sleep(ms); spin(us); gpio(offset); gpioWrite(offset, value): dsb sy before and after it, callable from anywhere; phyRead(), phyChange(clear, set): 0x36c;
//       reset() -> bool: the controller's reset; ready() -> bool: PHY and controller as device; gadget(on); desk() -> Desk * or null; timer() -> bool: from now on tick() every kTickMs, from a thread
//       of its own; fake() -> bool; vnote(format, list); make(glue) -> Host * or null; courier() -> Keys<Port> * or null: the way to macOS, its step() from now on called by a thread of its own (DockKeys.h says what
//       that needs of Port); asked(setups, resets): how often the gadget was, since the start; wake(): sequence() has changed; madeUp() -> bool: the emulator's case (DockFake.h) instead of the controller's
template <class Port> class DockGlue {
public:
  explicit DockGlue(Port &port) : p(port), dock(*this) {}

  // --- the driver's thread, once a millisecond. false: the controller is the cable's
  bool run()
  {
    const uint32_t o = __atomic_load_n(&order, __ATOMIC_ACQUIRE); const Do what = doing(o);
    if (what == Do::Everyday) watch();      // its own rule needs CC
    const bool watched = __atomic_load_n(&watching, __ATOMIC_ACQUIRE);
    if (!__atomic_load_n(&armed, __ATOMIC_RELAXED)) { if (o) arm(); else if (!watched) return false; else if (!desk && p.now() >= deskAt) { deskAt = p.now() + kSecond; desk = p.desk(); } }
    if (hung) for (;;) p.sleep(1000);      // the emulator's test of the timer
    if (o != askedFor) { askedFor = o; askedAt = p.now(); }
    if (desk) {
      const bool often = (o && what != Do::Renew) || (dock.measuring() && !dock.calm());
      __atomic_store_n(&desk->watch, watched, __ATOMIC_RELEASE); __atomic_store_n(&desk->fast, often ? kOften : dock.measuring() || plug.unsure() ? kSeldom : 0, __ATOMIC_RELEASE);
    }
    dock.poll();
    if (o) take(o);
    looking(); if (watched) tell();
    return !__atomic_load_n(&cableOn, __ATOMIC_RELAXED);
  }

  // --- the sysctl's thread
  enum class Given : uint8_t { Done, Unknown, Busy, Refused, NoAnswer };
  Given command(const char *text)      // waits for the driver's answer, about 4 s
  {
    Order o; if (!parse(text, o) || (o.what == Do::Hang && !p.fake())) return Given::Unknown;
    if (o.what == Do::Stop) {      // first the order that still waits, then the mark: whichever way the driver's thread runs between them, it meets one of the two
      uint32_t is = __atomic_load_n(&order, __ATOMIC_ACQUIRE); while (is && !(is & kTaken) && !__atomic_compare_exchange_n(&order, &is, 0, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {}
      __atomic_store_n(&stopped, true, __ATOMIC_RELEASE); dock.stop(); if (is && !(is & kTaken)) note("dock: stopped before it began");
      return Given::Done;
    }
    uint32_t is = __atomic_load_n(&order, __ATOMIC_ACQUIRE); if (is) return Given::Busy;      // before a number is used up: whoever waits for an answer keeps his
    const uint32_t own = __atomic_add_fetch(&number, 1, __ATOMIC_RELAXED) & 0xff, asks = own << 24 | static_cast<uint32_t>(o.what) << 16 | static_cast<uint32_t>(o.after) << 10 | o.seconds;
    __atomic_store_n(&answers[own], 0, __ATOMIC_RELAXED);
    if (!__atomic_compare_exchange_n(&order, &is, asks, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return Given::Busy;
    for (unsigned i = 0; i < 500; i++) {
      p.sleep(10); is = __atomic_load_n(&order, __ATOMIC_ACQUIRE);
      if (is == asks && i >= 400 && __atomic_compare_exchange_n(&order, &is, 0, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return Given::NoAnswer;      // taken back: it can not come true later
      if ((is & ~kTaken) == asks) continue;
      return __atomic_load_n(&answers[own], __ATOMIC_ACQUIRE) == 1 ? Given::Done : Given::Refused;      // 0, no answer: `stop` took it back
    }
    return Given::NoAnswer;
  }
  void state(char *to, size_t room)      // only to look at: read while the thread may change it, each is one word
  {
    const Keys<Port> *const k = __atomic_load_n(&keys, __ATOMIC_ACQUIRE); const typename Keys<Port>::Count c = k ? k->counts() : typename Keys<Port>::Count();
    Supply s = {}; const bool some = __atomic_load_n(&armed, __ATOMIC_ACQUIRE) && desk && desk->look(s); const uint64_t now = p.now();
    snprintf(to, room, "state: %s; trial: %s, %u s left; last end: %s; last answer: %s; 5 V alone passed: %s; cut: %s; cable owed: %s; case reports: %u, to macOS %u, sleep keys taken out %u, short %u, unknown %u, lost %u, devices %u; input: %s %u mV %u mA, battery %u %%, read %u ms ago",
             text(dock.state), text(dock.trial), static_cast<unsigned>(dock.leftUs() / kSecond), text(dock.last), text(static_cast<Answer>(__atomic_load_n(&answered, __ATOMIC_RELAXED))), dock.isProved() ? "yes" : "no",
             dock.wasCut() ? "YES, nothing more until the next start" : "no", dock.cableOwed() ? "YES" : "no", __atomic_load_n(&reports, __ATOMIC_RELAXED), c.given, c.held, c.brief, c.unknown, c.refused + c.lost, k ? p.living() : 0, !some || !s.known ? "not known" : s.power ? "on" : "off", s.mv, s.ma, s.battery, some && now > s.at ? static_cast<unsigned>((now - s.at) / 1000) : 0);
  }

  // --- the service's: any thread. What sequence() counts is written before it, and waitLine() reads it first: a change is never missed, at worst told twice
  void watch() { __atomic_store_n(&watching, true, __ATOMIC_RELEASE); }      // until the next start
  uint32_t sequence() const { return __atomic_load_n(&seq, __ATOMIC_ACQUIRE); }
  void waitLine(char *to, size_t room)
  {
    static constexpr const char *cables[] = {"unknown", "0", "1", "?"}, *ports[] = {"cable", "case", "looking", "?"};
    const uint32_t n = sequence(); const uint64_t k = __atomic_load_n(&shown, __ATOMIC_ACQUIRE), now = p.now(), at = __atomic_load_n(&reportAt, __ATOMIC_ACQUIRE), l = __atomic_load_n(&lookUntil, __ATOMIC_ACQUIRE), left = (k >> 3 & 3) == 2 ? l > now ? l - now : 0 : dock.leftUs();
    snprintf(to, room, "v1 seq=%u case=%u cable=%s plug=%u setups=%u resets=%u port=%s left-ms=%llu quiet-ms=%llu proved=%u cut=%u last=%s fails=%u backfeed=%u", n, static_cast<unsigned>(k & 1), cables[k >> 1 & 3], static_cast<unsigned>(k >> 32), __atomic_load_n(&setups, __ATOMIC_RELAXED), __atomic_load_n(&resets, __ATOMIC_RELAXED),
             ports[k >> 3 & 3], static_cast<unsigned long long>(left / 1000), static_cast<unsigned long long>(now > at ? (now - at) / 1000 : 0), static_cast<unsigned>(k >> 5 & 1), dock.wasCut() ? 1u : 0u /* not out of k: the thread that writes it may hang */, word(static_cast<End>(k >> 16 & 0xff)), static_cast<unsigned>(k >> 24 & 0xff), static_cast<unsigned>(k >> 6 & 1));
  }

  // --- the second timer, a thread of its own: no lock, no waiting; the write comes before any word about it
  void tick()
  {
    const uint64_t now = p.now(); __atomic_store_n(&tickedAt, now, __ATOMIC_RELEASE); __atomic_add_fetch(&ticks, 1, __ATOMIC_ACQ_REL);
    if (dock.wasCut()) letGo();      // again and again: the driver's thread may have been just about to open it
    if (desk) desk->look(timers);
    if (!dock.overdue(now, timers, pins())) return;
    dock.cut(); letGo();
    if (!cutSaid) { cutSaid = true; note("dock: THE SECOND TIMER HAS CUT the 5 V: output word %#x, input %u mV", p.gpio(0x110), timers.mv); }
  }

  // --- shutdown and restart: cut, then up to 1 s for the driver's thread to give the port and the charger's bit back. Before the first command only the mark, as at a panic: a command that comes now is refused
  void shutdown()
  {
    dock.never(); if (!__atomic_load_n(&armed, __ATOMIC_SEQ_CST)) return;
    dock.cut(); letGo();
    for (unsigned i = 0; i < 100 && !(ended() && __atomic_load_n(&cableOn, __ATOMIC_ACQUIRE) && atRest(pins())); i++) p.sleep(10);
    note("dock: shutdown: cut, output word %#x, the port is %s", p.gpio(0x110), __atomic_load_n(&cableOn, __ATOMIC_ACQUIRE) ? "the cable's" : "NOT BACK");
  }
  // --- a panic, at each of its callouts: the mark and one write, nothing else (macOS's keys end with macOS). true: a pin was high
  bool panicked()
  {
    dock.never(); if (!__atomic_load_n(&armed, __ATOMIC_SEQ_CST)) return false;
    const bool high = p.gpio(0x110) & kAllBits; dock.cut(); return high;
  }

  // --- PogoDock.h's Board
  uint64_t now() { return p.now(); }
  PinWords pins() { return readPins([this](uint32_t o) { return p.gpio(o); }); }
  void set(uint32_t bits, bool on) { p.gpioWrite(on ? 0x114 : 0x118, bits & kAllBits); }
  void wait(unsigned ms) { p.sleep(ms); }
  Supply supply() { if (desk) desk->look(mine); return mine; }
  bool guarded() { const uint64_t t = __atomic_load_n(&tickedAt, __ATOMIC_ACQUIRE), n = p.now(); return __atomic_load_n(&ticks, __ATOMIC_ACQUIRE) >= 2 && (n < t || n - t < kTickLateUs); }
  bool detection(bool on)
  {
    if (!desk) return false;
    const uint32_t w = ((__atomic_load_n(&desk->wish, __ATOMIC_RELAXED) >> 1) + 1) << 1 | on; __atomic_store_n(&desk->wish, w, __ATOMIC_RELEASE);
    for (const uint64_t until = p.now() + kDetectionUs; p.now() < until; p.sleep(5)) if (const uint32_t a = __atomic_load_n(&desk->answer, __ATOMIC_ACQUIRE); a >> 1 == (w & 0x7fffffff)) return a & 1;
    return false;      // a later wish replaces this one, so "put back" still undoes it
  }
  bool cable(bool on)
  {
    if (!on) { __atomic_store_n(&cableOn, false, __ATOMIC_RELEASE); p.gadget(false); return true; }
    if (!p.ready()) return false;
    p.gadget(true); __atomic_store_n(&cableOn, true, __ATOMIC_RELEASE); return true;
  }
  int host(bool on)
  {
    if (!keyboard) return kFailed;
    if (on) { __atomic_store_n(&reports, 0, __ATOMIC_RELAXED); opened = false; lightFails = lights = 0; hostAt = p.now(); played = 0; return p.madeUp() ? keyboard->pretend() : keyboard->start(); }
    keyboard->stop(); note("dock: %u reports came from the case, its lights were set %u times", reports, lights); return 0;
  }
  End hostPoll()
  {
    if (keys && !opened) opened = keys->open(*keyboard);      // not in attach(): the last trial's devices may still be going
    uint8_t b[2]; unsigned i = 0;
    if (const unsigned n = keys && opened ? keys->takeLight(i, b) : 0; n && lightFails < 3) {      // a light is no reason to end a trial; after three failures it stays as it is. Not before this trial is open: until then only an earlier trial's device can have asked
      const int r = p.madeUp() ? 1 : keyboard->setReport(i, Kind::Output, b, n);
      if (r >= 0) lights++; else if (r != kLeave) { lightFails++; note("hid: the case did not take its lights: %s", keyboard->why); }
    }
    if (const uint32_t l = keys && opened && dock.trial == Trial::Everyday ? keys->lacks() : 0; l) return l == Keys<Port>::kTooMany ? End::Full : End::NothingFound;      // nobody looks at the log in everyday use: a keyboard that can not type must not keep the port and the 5 V. By hand as before
    if (!p.madeUp()) return keyboard->poll() ? End::None : End::Lost;
    for (; played < kFakeCount && p.now() - hostAt >= 2 * kSecond + played * kSecond / 10; played++) report(kFakeReports[played].face, kFakeReports[played].bytes, kFakeReports[played].n);
    return End::None;
  }

  // --- MusbHost.h's Hal
  uint8_t rd8(uint32_t a) { return p.rd8(a); }
  uint16_t rd16(uint32_t a) { return p.rd16(a); }
  uint32_t rd32(uint32_t a) { return p.rd32(a); }
  void wr8(uint32_t a, uint32_t v) { p.wr8(a, v); }
  void wr16(uint32_t a, uint32_t v) { p.wr16(a, v); }
  void wr32(uint32_t a, uint32_t v) { p.wr32(a, v); }
  void phy(bool host) { if (host) { p.phyChange(0x12, 0); p.phyChange(0, 0x2d); } else { p.phyChange(0, 0x11); p.phyChange(0x2e, 0); } p.phyChange(0, 0x3f00); }
  uint32_t phyWord() { return p.phyRead(); }
  void restart() { p.reset(); }
  bool pause(uint32_t us)      // in pieces: the core looks at pins, input and time after each
  {
    if (us < 1000) { if (++shorts % 16) p.spin(us); else p.sleep(1); return dock.mayGoOn(); }
    for (uint32_t ms = (us + 999) / 1000; ms;) { const uint32_t n = ms < 20 ? ms : 20; p.sleep(n); ms -= n; if (!dock.mayGoOn()) return false; }
    return true;
  }
  void attach(unsigned, const Interface &) {}
  void report(unsigned i, const uint8_t *bytes, unsigned n) { __atomic_add_fetch(&reports, 1, __ATOMIC_RELAXED); __atomic_store_n(&reportAt, p.now(), __ATOMIC_RELEASE); if (keys && opened) keys->put(i, bytes, n); }      // never logged
  void detach(unsigned) { if (keeping) keys->pause(); else letGo(); }
  __attribute__((format(printf, 2, 3))) void note(const char *format, ...) { va_list list; va_start(list, format); p.vnote(format, list); va_end(list); }

private:
  Port &p;
public:
  Dock<DockGlue> dock;
private:
  Keys<Port> *keys = nullptr; bool opened = false; unsigned lightFails = 0, lights = 0, played = 0; uint64_t hostAt = 0;      // keys: from the first keyboard command on; the others are the driver's thread's alone
  Host<DockGlue> *keyboard = nullptr; Desk *desk = nullptr; Supply mine = {}, timers = {};      // each thread's last whole reading
  bool armed = false, cableOn = true, hung = false, cutSaid = false; uint32_t order = 0, askedFor = 0, number = 0, answered = 0 /* the last answer, for state() */, ticks = 0, reports = 0, shorts = 0; uint64_t askedAt = 0, tickedAt = 0;
  uint8_t answers[256] = {};      // by the order's number: 0 none yet, else 1 + Answer

  // For waitLine() and the looks; all but `stopped` and `watching` are written by the driver's thread
  Plug plug; uint64_t lineSeen = 0, deskAt = 0, lookUntil = 0 /* a look is on, or the trial after it has not taken over the devices yet; 0: no */, reportAt = 0, shown = 0; uint32_t seq = 1, setups = 0, resets = 0; bool watching = false, stopped = false, keeping = false;
  static Do doing(uint32_t o) { return static_cast<Do>(o >> 16 & 0x7f); }
  static bool typing(Do d) { return d == Do::Keyboard || d == Do::Everyday; }
  void setLook(uint64_t t) { __atomic_store_n(&lookUntil, t, __ATOMIC_RELEASE); }

  Answer look(unsigned seconds)
  {
    uint32_t s = 0, r = 0; p.asked(s, r);      // the gadget is not polled before this thread is done here
    keeping = keys && opened; const Answer a = dock.look(); keeping = false; if (a != Answer::Ok) return a;
    plug.from(s, r); setLook(p.now() + seconds * kSecond); return a;
  }
  void looking()      // when it is over: the devices go, unless the next everyday trial has them
  {
    const bool stop = __atomic_exchange_n(&stopped, false, __ATOMIC_ACQ_REL); if (!lookUntil) return;
    const State s = dock.state; const bool next = s == State::Waiting || s == State::On || doing(__atomic_load_n(&order, __ATOMIC_ACQUIRE)) == Do::Everyday;
    if (s == State::On && opened) setLook(0);
    else if (stop || dock.wasCut() || s == State::Stuck || !dock.caseThere() || (!next && p.now() >= lookUntil)) { setLook(0); letGo(); }
  }
  void tell()
  {
    uint32_t s = 0, r = 0; p.asked(s, r);
    if (const uint64_t w = desk ? __atomic_load_n(&desk->line, __ATOMIC_ACQUIRE) : 0; w && w != lineSeen) { lineSeen = w; if (plug.see(Line::of(w), s, r)) dock.cableOut(); }
    const uint64_t now = p.now(), at = Line::of(lineSeen).at; const State t = dock.state; const bool old = !lineSeen || (now > at && now - at > kOldUs), away = !__atomic_load_n(&cableOn, __ATOMIC_RELAXED) || ((t == State::Waiting || t == State::On) && withKeys(dock.trial));
    s -= plug.setups; r -= plug.resets; __atomic_store_n(&setups, s, __ATOMIC_RELAXED); __atomic_store_n(&resets, r, __ATOMIC_RELAXED);
    const uint64_t k = uint64_t(plug.count) << 32 | uint64_t(dock.failures < 255 ? dock.failures : 255) << 24 | uint64_t(static_cast<uint8_t>(static_cast<End>(dock.last))) << 16 | uint64_t(r != 0) << 9 | uint64_t(s != 0) << 8 | uint64_t(dock.wasCut()) << 7 | uint64_t(dock.ownVoltage()) << 6 | uint64_t(dock.isProved()) << 5 |
                       (away ? 1u : lookUntil ? 2u : 0u) << 3 | (old || !plug.known ? 0u : plug.in ? 2u : 1u) << 1 | (dock.caseThere() ? 1u : 0u);
    if (k == shown) return;
    __atomic_store_n(&shown, k, __ATOMIC_RELEASE); __atomic_add_fetch(&seq, 1, __ATOMIC_ACQ_REL); p.wake();
  }

  void letGo() { if (Keys<Port> *k = __atomic_load_n(&keys, __ATOMIC_ACQUIRE)) k->close(); }      // any thread, never waits
  bool ended() const { const State s = dock.state; return s != State::Waiting && s != State::On; }      // looked at before cableOn: the thread may be just about to give the port away

  void arm()      // the first command since the start
  {
    if (!desk) desk = p.desk();
    keyboard = p.make(*this); const bool timer = p.timer();
    note("dock: first command: readings %s, second timer %s", desk ? "there" : "MISSING", timer ? "started" : "MISSING");
    __atomic_store_n(&armed, true, __ATOMIC_SEQ_CST);
  }
  void take(uint32_t o)
  {
    const Do what = doing(o); Answer a = Answer::Ok;
    if (what != Do::PassedBefore && what != Do::Hang && what != Do::Renew && what != Do::Look) {      // a new reading, two ticks of the timer and a steady look at the case first; after 2 s the core says what is missing
      const Supply r = supply(); if (!(r.known && r.at >= askedAt && dock.caseThere() && guarded()) && p.now() - askedAt < kOrderUs) return;
    }
    uint32_t is = o; if (!__atomic_compare_exchange_n(&order, &is, o | kTaken, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;      // taken back since run() read it: poll() may have needed seconds
    if (typing(what) && !keys) __atomic_store_n(&keys, p.courier(), __ATOMIC_RELEASE);
    if (what == Do::PassedBefore) a = dock.passedBefore();
    else if (what == Do::Hang) hung = true;
    else if (what == Do::Renew) a = dock.state == State::On && dock.trial != Trial::Everyday ? Answer::NotOn : dock.renew(o & 0x3ff);
    else if (what == Do::Look) a = look(o & 0x3ff);
    else {
      a = typing(what) && (!keyboard || !keys) ? Answer::Busy : dock.start(what == Do::Power ? Trial::Power : what == Do::PowerCable ? Trial::PowerCable : what == Do::Keyboard ? Trial::Keyboard : Trial::Everyday, o & 0x3ff, o >> 10 & 0x3f);
      if (a == Answer::Ok && what != Do::Everyday && lookUntil) { setLook(0); letGo(); }      // a trial by hand has devices of its own
    }
    if (a != Answer::Ok) note("dock: refused: %s", text(a));
    __atomic_store_n(&answered, static_cast<uint32_t>(a), __ATOMIC_RELAXED); __atomic_store_n(&answers[o >> 24], static_cast<uint8_t>(1 + static_cast<unsigned>(a)), __ATOMIC_RELEASE); __atomic_store_n(&order, 0, __ATOMIC_RELEASE);
  }
};

}  // namespace t30usb
