// SPDX-License-Identifier: BSD-2-Clause-Patent
// The two halves of the speakers' driver together: what T30Audio.cpp calls struct Hardware, made of T30AudioHw.h (power, clocks, AFE, codec, amplifiers). T30Audio.cpp
// includes this file when it is built with T30_AUDIO_REAL. T30AudioBus.h is the way to the registers; the test tests/t30audio-whole.cpp puts the model of the chips there.
// Besides what T30AudioHw.h needs, a Bus has
//   bool open()                                      the registers can be reached; asked before every first use, nothing is mapped before a command. false: not to be had
//   uint32_t *openRing(uint64_t &physical)           ring 2: kRingBytes in one piece, uncached, all zero, never given back. nullptr: not to be had
#ifndef T30_AUDIO_REAL_H
#define T30_AUDIO_REAL_H
#include "T30AudioHw.h"
#include "T30AudioModel.h"
#ifndef T30_AUDIO_BUS
#define T30_AUDIO_BUS "T30AudioBus.h"
#endif
#include T30_AUDIO_BUS

namespace {
// The two halves have been written with their own numbers: they must mean the same ring, and macOS may not be louder than the step that every amplifier has played clean.
static_assert(t30audio::kOutFrames == t30audiohw::kRingFrames && t30audio::kLead <= t30audiohw::kLeadFrames);
static_assert(t30audio::kPeakPlay <= t30audiohw::kStepPeak[t30audiohw::kPlayStep] && t30audio::kLevels[0] == t30audio::kPeakPlay);      // the louder levels: T30Audio.cpp, one after the other

struct Hardware {
  static constexpr bool kLinked = true;
  static constexpr uint32_t kFifo = 0;           // stage 3 measures it ("ahead" in its outcome)
  Bus bus;
  t30audiohw::Hw<Bus> hw { bus };
  uint32_t *ring = nullptr;

  void stop(bool wanted) { hw.stop(wanted); }
  bool off() { return bus.open() && hw.off(); }
  bool mayPlay() { return hw.mayPlay(); }
  bool check(char *line, size_t size)            // the silent check of the daily start
  {
    using namespace t30audiohw;
    static Look l; static Answers a; Run r = {};      // too big for the stack; one command at a time
    if (!bus.open() || !needRing()) { snprintf(line, size, "no registers, or no ring"); return false; }
    hw.forgetLost(); const bool good = hw.check(l, a, r);
    const int n = snprintf(line, size, "ids %02x %02x %02x %02x, wrong %u %u %u %u, %u frames a second", a.id[0], a.id[1], a.id[2], a.id[3], a.wrong[0], a.wrong[1], a.wrong[2], a.wrong[3], r.rate);
    if (!good && n >= 0 && size_t(n) < size) snprintf(line + n, size - size_t(n), "; %s (%#x)", name(hw.fault()), hw.faultAt());
    return good;
  }
  bool begin(uint32_t *&to) { t30audiohw::Run r; if (!bus.open() || !needRing() || !hw.playStart(r)) return false; to = ring; return true; }
  bool loud() { return hw.playLoud(); }
  bool well() { t30audiohw::Run r = {}; return hw.playWell(r); }
  bool position(uint32_t &bytes) { uint32_t frame = 0; if (!hw.position(frame)) return false; bytes = frame * 4; return true; }
  void watch() { hw.watch(); }
  void ampsNow() { hw.ampsNow(); }
  void cut() { hw.lastCut(); }
  void lastCut() { hw.lastCut(); }

  // The numbers are explained in T30Audio.cpp
  bool step(int what, char *line, size_t size)
  {
    using namespace t30audiohw;
    if (!bus.open()) { snprintf(line, size, "the registers can not be reached"); return false; }
    const int stage = what >= 5000 ? 5 : what >= 20 ? what / 10 : what;
    if (stage >= 3 && !needRing()) { snprintf(line, size, "no memory for the ring"); return false; }
    bool good = false; Run r = {}; int n = 0; hw.forgetLost();
    if (what == 1) {
      static Look l;                             // too big for the stack; only one step at a time
      good = hw.look(l);
      for (size_t i = 0; i < sizeof(kLookWords) / 4; i++) bus.note("look: %#x = %#x", kLookWords[i], l.word[i]);
      for (size_t i = 0; i < sizeof(kLookPmic) / 2; i++) bus.note("look: power chip %#x = %#x", kLookPmic[i], uint32_t(l.pmic[i]));
      n = snprintf(line, size, "domain %#x, status %#x %#x", l.at(kDomain), l.at(kStatus), l.at(kStatus2));
    } else if (what == 2) {
      static Answers a; good = hw.amplifiers(a);
      for (unsigned i = 0; i < kAmps; i++) { const uint8_t *v = a.value[i]; bus.note("amplifier %u: id %#x, wrong %u of %u, 01-0a after a reset: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x, 59 %02x, 67 %02x", i, a.id[i], a.wrong[i], a.reads, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], a.status[i], a.lost[i]); }
      n = snprintf(line, size, "ids %02x %02x %02x %02x, %u reads, wrong %u %u %u %u, %s", a.id[0], a.id[1], a.id[2], a.id[3], a.reads, a.wrong[0], a.wrong[1], a.wrong[2], a.wrong[3], a.known ? "registers as known: its own limits go to their lowest" : "other registers than known");
    } else if (what == 20) {
      uint8_t id[kAmps] = {}; good = hw.amplifiersWithPin(id);
      n = snprintf(line, size, "with GPIO 49 high: ids %02x %02x %02x %02x", id[0], id[1], id[2], id[3]);
    } else if (what == 21) {
      static Limiters l; good = hw.limiters(l);
      for (unsigned i = 0; i < kAmps; i++) {
        const uint8_t *s = l.slow[i], *f = l.fast[i];
        bus.note("amplifier %u: 06 was %02x, after 0 to f: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x", i, l.first[i][0], s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], s[8], s[9], s[10], s[11], s[12], s[13], s[14], s[15]);
        bus.note("amplifier %u: 08 was %02x, after 0 to 7: %02x %02x %02x %02x %02x %02x %02x %02x", i, l.first[i][1], f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7]);
      }
      n = snprintf(line, size, "limiters: after 00 is written, 06 reads %02x %02x %02x %02x and 08 reads %02x %02x %02x %02x", l.slow[0][0], l.slow[1][0], l.slow[2][0], l.slow[3][0], l.fast[0][0], l.fast[1][0], l.fast[2][0], l.fast[3][0]);
    } else if (stage == 3 || stage == 4) {
      good = stage == 3 ? hw.frontEnd(r, what == 30) : hw.codec(r);
      n = snprintf(line, size, "%llu frames in %llu ms, %u a second, first position %d, ahead %d, %u rounds, interrupt mask %#x", static_cast<unsigned long long>(r.frames), static_cast<unsigned long long>(r.us / 1000), r.rate, r.first, r.early, r.rounds, r.irqMask);
    } else if (what >= 5000) {
      const unsigned amp = unsigned(what / 100 % 10), side = unsigned(what / 10 % 10); const uint8_t loudness = uint8_t(what % 10);
      good = side ? hw.tone(amp, side == 1 ? Side::Left : Side::Right, loudness, r) : hw.silent(amp, r);
      n = snprintf(line, size, "amplifier %u, %s, loudness %u, status %#x, ring empty %u times, next left %u right %u%s", amp, side == 1 ? "left" : side ? "right" : "silence", loudness, r.ampStatus, r.late, hw.nextStep(amp, Side::Left), hw.nextStep(amp, Side::Right),
                   hw.mayPlay() ? "; 7 may play" : "");
    } else { snprintf(line, size, "which amplifier? 5AST, see T30Audio.cpp"); return false; }
    if (!good && n >= 0 && size_t(n) < size) snprintf(line + n, size - size_t(n), "; %s (%#x)", name(hw.fault()), hw.faultAt());
    if (const auto &d = hw.lastDump(); !good && d.count) for (unsigned r = 0; r < sizeof(d.value); r += 8) if (r < 0x10 || r >= 0x58) {
      const uint8_t *v = d.value + r; const unsigned left = unsigned(sizeof(d.value)) - r;
      bus.note("amplifier %u, %02x: %02x %02x %02x %02x %02x %02x %02x %02x (%u read)", d.amp, r, v[0], left > 1 ? v[1] : 0, left > 2 ? v[2] : 0, left > 3 ? v[3] : 0, left > 4 ? v[4] : 0, left > 5 ? v[5] : 0, left > 6 ? v[6] : 0, left > 7 ? v[7] : 0, d.count);
    }
    if (const auto l = hw.lostRow(); !good && l.reg) bus.note("power chip %#x: wrote %#x under mask %#x, reads %#x", l.reg, l.value, l.mask, uint32_t(l.is));
    return good;
  }

private:
  bool needRing()                                // once; T30AudioHw.h refuses memory that the hardware can not or must not read
  {
    if (ring) return true;
    uint64_t physical = 0; uint32_t *const words = bus.openRing(physical);
    if (!words || !hw.setRing(physical)) { bus.note("ring at %#llx: not usable", static_cast<unsigned long long>(physical)); return false; }
    ring = words; return true;
  }
};
}
#endif
