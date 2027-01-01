// SPDX-License-Identifier: BSD-2-Clause-Patent
// The keyboard case and the charger: what T30Battery measures for T30Usb, and the charger's BC1.2 bit. Included by both drivers. No kernel calls: tests/glue.cpp.
// The desk lies in T30Battery; T30Usb gets its address once with callPlatformFunction(kT30DockDesk, p1 = Desk **). Nobody holds a lock: the second timer reads it too, whatever hangs.
// Nothing is measured or written until T30Usb asks for it.
// Registers of the MT6375 (mt6375-charger.c, mt6375-adc.c; the enable bit also read in this tablet's mt6375-charger.ko): 0x1e0 bit 0 power ready, 0x134 state (8 fault, 15 its own 5 V output is on),
// 0x01d the port controller's CC_STATUS (read only, only while Desk::watch), 0x1a4 bit 7 converter on, 0x1a6 bits 4-7 channel to convert (0 again when it has ended), 0x1aa + 2 * (channel - 1) result, 0x150 bit 7 BC1.2 detection on.
#pragma once
#include <stdint.h>
#define kT30DockDesk "t30-dock-desk"

namespace t30usb {

// The charger's states that count here (0x134, bits 0-3). kFault also shows for a moment while the input falls: on the tablet it ended a trial when the Mac's cable was pulled (2027-01-01, for less than about 1.2 s).
// So its time is added up, and it counts at kFaultUs. Below kThereMv the input is falling or gone: there only a part of it counts, lowPart() (10 s instead of 3). Any other state takes only a quarter of its own time off again, backPart(): a fault that comes
// back again and again is found too, when it is there for more than a fifth of the time (below kThereMv: more than about 45 %). kThereMv: by CHGVIN alone, because with too high a voltage the power-ready bit may be off
constexpr uint8_t kFault = 8, kOwnOutput = 15, kNotRead = 255; constexpr uint64_t kFaultUs = 3000000; constexpr uint32_t kThereMv = 4400;
constexpr uint64_t lowPart(uint64_t us) { return us * 3 / 10; }
constexpr uint64_t backPart(uint64_t us) { return us / 4; }
constexpr uint32_t kOften = 1, kSeldom = 2;      // Desk::fast: a reading every 100 ms; about two a second, in everyday use once the 5 V has been on for a while
constexpr uint64_t kSeldomUs = 450000, kLineUs = 950000;      // a little less than 0.5 and 1 s, because serve() comes about every 100 ms
constexpr uint8_t kNoCc = 255; constexpr uint32_t kGoneMv = 1000;
constexpr uint64_t kPercentUs = 30000000;      // the oldest percent that counts: T30Battery's rounds are 10 s, so one or two of them may fail
// The charger's last readings (MT6375: power-ready bit, CHGVIN, IBUS, state), `at`: when they were begun. fault: kOwnOutput, or kFault for so long that it counts; state: as read, without any delay.
// failed: the last try did not work. Then power, mv, ma, battery and `at` are those of the last good one (known: there was one), and only fault and state are new. Or only the percent is an old one: then all the rest is new
struct Supply { bool known, power, fault, failed; uint32_t mv, ma; uint8_t battery /* percent */, state; uint64_t at; uint8_t cc = kNoCc /* as Line's, only while Desk::watch */; };

// What lies on the USB-C port, in one word, so that no lock is needed: the offer on CC (MT6375's port controller, 0x01d) and the power-ready bit. The voltage alone can not say that a cable is out: it falls for up to a minute
struct Line {
  uint8_t cc = kNoCc /* what the cable offers: 0 nothing, 1 default, 2 1.5 A, 3 3 A; kNoCc: no answer, it may sleep when nothing is there */; bool power = false, low = false /* the voltage was read and is below kGoneMv; looked at only when CC does not answer */; uint64_t at = 0;
  uint64_t word() const { return at << 8 | uint64_t(low) << 4 | uint64_t(power) << 3 | (cc == kNoCc ? 4u : cc & 3u); }
  static Line of(uint64_t w) { Line l; l.cc = w & 4 ? kNoCc : w & 3; l.power = w >> 3 & 1; l.low = w >> 4 & 1; l.at = w >> 8; return l; }
};

class Desk {
public:
  uint32_t fast = 0;                   // T30Usb: readings, please: kOften or kSeldom
  uint32_t watch = 0;                  // T30Usb: the port's Line too, with every reading, or once a second by itself
  uint64_t line = 0;                   // Line::word(), from T30Battery; 0: none yet
  uint32_t wish = 0, answer = 0;       // BC1.2. wish: running number * 2 + (1: put back, 0: off), from T30Usb; answer: the wish done * 2 + (1: worked), from T30Battery
  uint32_t powerKeys = 0;              // how often the case's power or sleep key went down, from T30Usb. T30Battery's keyRun() takes each change for a press of the power button
  void put(const Supply &s)            // T30Battery's thread alone
  {
    uint64_t w[kWords] = {}; __builtin_memcpy(w, &s, sizeof(s));
    const uint32_t t = __atomic_load_n(&turn, __ATOMIC_RELAXED); __atomic_store_n(&turn, t + 1, __ATOMIC_SEQ_CST);
    for (unsigned i = 0; i < kWords; i++) __atomic_store_n(&word[i], w[i], __ATOMIC_RELEASE);
    __atomic_store_n(&turn, t + 2, __ATOMIC_RELEASE);
  }
  bool look(Supply &s) const           // any thread, never waits. false: none yet, or it was being written: `s` stays as it is, and its age tells
  {
    for (unsigned n = 0; n < 8; n++) {
      uint64_t w[kWords]; const uint32_t t = __atomic_load_n(&turn, __ATOMIC_ACQUIRE); if (!t) return false;
      for (unsigned i = 0; i < kWords; i++) w[i] = __atomic_load_n(&word[i], __ATOMIC_ACQUIRE);
      if (!(t & 1) && __atomic_load_n(&turn, __ATOMIC_RELAXED) == t) { __builtin_memcpy(&s, w, sizeof(s)); return true; }
    }
    return false;
  }
private:
  static constexpr unsigned kWords = (sizeof(Supply) + 7) / 8;
  uint32_t turn = 0; uint64_t word[kWords] = {};      // turn is odd while it is being written
};

// Bus: read(register, to, bytes) and write(register, value) -> 0 when it worked, wait(us); now() -> us; note(format, ...); fake() -> bool: the emulator, no charger.
// From T30Battery's thread only
template <class Bus> class Charger {
public:
  explicit Charger(Bus &bus) : b(bus) {}
  // About ten times a second. percent, good: from T30Battery's last round, whether it was read. While T30Usb asks for nothing this only looks at two words of memory
  void serve(Desk &d, uint8_t percent, bool good)
  {
    const uint64_t now = b.now();      // the time before the reading: never younger than it is
    const uint32_t wish = __atomic_load_n(&d.wish, __ATOMIC_ACQUIRE); const bool fresh = wish != __atomic_load_n(&d.answer, __ATOMIC_RELAXED) >> 1;
    if (fresh) tries = 0;
    if (fresh || (owed && now >= againAt)) {      // a "put back" that failed is tried again every second without end, or until the next wish
      const bool worked = b.fake() || detection(wish & 1); owed = wish & 1 && !worked; againAt = now + 1000000;
      if (worked || tries % 60 == 0) b.note("dock: BC1.2 detection %s: %s, try %u", wish & 1 ? "put back" : "off", worked ? "done" : "FAILED", tries + 1);
      tries++; __atomic_store_n(&d.answer, wish << 1 | worked, __ATOMIC_RELEASE);
    }
    const uint32_t fast = __atomic_load_n(&d.fast, __ATOMIC_ACQUIRE); const bool watch = __atomic_load_n(&d.watch, __ATOMIC_ACQUIRE);
    if (!fast && watch && (!lineAt || now - lineAt >= kLineUs)) { lineAt = now; look(d); }
    if (!fast) { fullAt = 0; heat = 0; before = shown = kNotRead; lines = failLines = 0; failing = false; kept = Supply(); percentAt = kNever; return; }      // nobody looks: a fault of an old trial must not count in the next one
    if (fast == kSeldom && fullAt && now - fullAt < kSeldomUs) return;
    fullAt = now; Supply s = {}; s.at = b.now(); s.battery = percent; if (good) percentAt = s.at;
    if (b.fake()) { s.known = s.power = true; s.mv = 5000; s.ma = 1200; } else s.known = measure(s);
    tell(s); tellFailed(s);
    const uint8_t cc = watch ? offer() : kNoCc; if (watch && s.known) { Line l; l.cc = cc; l.power = s.power; l.low = s.mv < kGoneMv; l.at = s.at; __atomic_store_n(&d.line, l.word(), __ATOMIC_RELEASE); }
    if (s.known && percentAt != kNever && s.at - percentAt <= kPercentUs) { s.failed = !good; kept = s; }
    else { const Supply n = s; s = kept; s.failed = true; s.fault = n.fault; s.state = n.state; }
    s.cc = cc;
    d.put(s);
  }
  // Fills power, fault, state, mv, ma; s.at is set before. false when any part failed: then nothing of it counts, but the state, if that was read. T30Battery::adc() is not used, because it takes a conversion that never ends for a good one, and
  // measure() leaves 0 mV when one fails. The battery's voltage is converted too: a converter that gives 0 for everything must not pass for "no voltage at USB-C"
  bool measure(Supply &s)
  {
    uint8_t on = 0, ready = 0, state = 0; uint32_t vin = 0, current = 0, battery = 0; s.fault = false; s.state = kNotRead;
    if (!get(0x1a4, &on, 1)) return false;
    if (!(on & 0x80)) { bad = 0x1a4; return false; }
    if (!get(0x1e0, &ready, 1) || !get(0x134, &state, 1)) return false;      // a state that was not read changes nothing: the time up to the next one goes to the last one read
    s.state = state & 15; addUp(s);
    if (!convert(1, vin) || !convert(5, current) || !convert(4, battery)) return false;
    battery = battery * 5 / 4; if (battery < 2800 || battery > 4700) { bad = 0x1b0; return false; }
    s.power = ready & 1; s.mv = vin * 25 / 4; s.ma = current * 5 / 2; low = s.mv < kThereMv;
    return true;
  }
  // false: note the enable bit and clear it; true: put back what was noted. No other bit is changed; read back each time
  bool detection(bool on)
  {
    uint8_t v = 0; if (on && !noted) return true;
    if (b.read(0x150, &v, 1)) return false;
    if (!noted) { was = v & 0x80; noted = true; }
    const uint8_t to = static_cast<uint8_t>((v & 0x7f) | (on ? was : 0));
    if (to != v && b.write(0x150, to)) return false;
    if (b.read(0x150, &v, 1) || (v & 0x80) != (to & 0x80)) return false;
    if (on) noted = false;
    return true;
  }
private:
  uint8_t offer()      // as T30Battery::measure(): it counts only while we present Rd and are not still looking
  {
    if (b.fake()) return 3;
    uint8_t c = 0; if (b.read(0x01d, &c, 1)) return kNoCc;
    const uint8_t one = c & 3, two = c >> 2 & 3; return !(c & 0x10) || c & 0x20 ? 0 : one > two ? one : two;
  }
  void look(Desk &d)      // the port alone: two registers, and a whole reading only when CC does not answer. A part that failed: no new word, and the old one's age tells
  {
    Line l; l.at = b.now(); uint8_t ready = 1; if (!b.fake() && b.read(0x1e0, &ready, 1)) return;
    l.power = ready & 1; l.cc = offer();
    if (l.cc == kNoCc) { Supply s = {}; s.at = l.at; l.low = measure(s) && s.mv < kGoneMv; }      // what it adds to the fault's time is thrown away right after this
    __atomic_store_n(&d.line, l.word(), __ATOMIC_RELEASE);
  }
  Bus &b; uint64_t lineAt = 0, fullAt = 0; bool noted = false, owed = false; uint8_t was = 0; unsigned tries = 0; uint64_t againAt = 0;
  static constexpr uint64_t kNever = ~0ull; static constexpr unsigned kLinesMost = 40;
  uint64_t heat = 0 /* the time of kFault, added up */, beforeAt = 0, shownAt = 0, failingAt = 0, percentAt = kNever; uint8_t before = kNotRead /* the last state read */, shown = kNotRead /* the same for the log */;
  bool low = false /* its voltage: below kThereMv; not read: no */, failing = false; uint16_t bad = 0 /* the register that failed */; unsigned lines = 0, failLines = 0; Supply kept = {} /* the last good reading */;
  void addUp(Supply &s)      // the time between two readings goes to the state at its beginning. A fault is told only while it is there
  {
    if (before != kNotRead) { const uint64_t us = s.at - beforeAt, back = backPart(us); if (before == kFault) heat += low ? lowPart(us) : us; else heat -= back < heat ? back : heat; }
    if (heat > 2 * kFaultUs) heat = 2 * kFaultUs;      // not kFaultUs itself: the good time before the next kFault would always take it below again
    before = s.state; beforeAt = s.at; low = false; s.fault = s.state == kOwnOutput || (s.state == kFault && heat >= kFaultUs);
  }
  bool get(uint16_t reg, uint8_t *to, unsigned n) { if (!b.read(reg, to, n)) return true; bad = reg; return false; }
  void tellFailed(const Supply &s)      // one line when readings begin to fail, with the register, and one when they work again
  {
    if (s.known == !failing) return;
    failing = !s.known; if (failLines >= kLinesMost) return;
    failLines++; if (failing) { failingAt = s.at; b.note("dock: READING THE CHARGER FAILED at register %#x", bad); } else b.note("dock: the charger is read again after %u ms", static_cast<unsigned>((s.at - failingAt) / 1000));
  }
  // One line when the state changes to or from kFault or kOwnOutput, with how long the state before it was seen (255: none was read yet)
  void tell(const Supply &s)
  {
    const uint8_t old = shown; if (s.state == kNotRead || s.state == old) return;
    const unsigned ms = old == kNotRead ? 0 : static_cast<unsigned>((s.at - shownAt) / 1000); shown = s.state; shownAt = s.at;
    if ((old != kFault && old != kOwnOutput && s.state != kFault && s.state != kOwnOutput) || lines >= kLinesMost) return;
    lines++; b.note("dock: charger state %u -> %u after %u ms, input %s %u mV%s%s", old, s.state, ms, s.power ? "on" : "off", s.mv, s.known ? "" : " (NOT READ)", lines == kLinesMost ? "; no more such lines" : "");
  }
  bool convert(unsigned channel, uint32_t &raw)      // as mt6375_adc_read_channel, but it must have ended
  {
    if (b.write(0x1a6, static_cast<uint8_t>(channel << 4))) { bad = 0x1a6; return false; }
    b.wait(4400);
    uint8_t busy = 0xf0, r[2] = {}; for (unsigned i = 0; i < 10; i++) { if (!get(0x1a6, &busy, 1)) return false; if (!(busy & 0xf0)) break; b.wait(100); }
    if (busy & 0xf0) { bad = 0x1a6; return false; }
    if (!get(static_cast<uint16_t>(0x1aa + (channel - 1) * 2), r, 2)) return false;
    raw = static_cast<uint32_t>(r[0]) << 8 | r[1]; return true;
  }
};

}  // namespace t30usb
