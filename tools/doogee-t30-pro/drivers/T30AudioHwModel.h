// SPDX-License-Identifier: BSD-2-Clause-Patent
// A model of what T30AudioHw.h talks to: the MT6789's audio domain, clocks and front end, the codec part of the MT6366, four AW87390 amplifiers and ring 2.
// Only for the tests on a computer (tests/t30audiohw-host.cpp, and tests/t30audio-whole.cpp, where T30Audio.cpp plays through it). It shows that steps, order and limits fit together; that the real chips follow the same rules is for the tablet to show.
// It knows what is FORBIDDEN (work/audio/STUDY.md section 7 stage 0 and section 8) and calls Host::forbidden() on the first of it, which must not return:
// on the tablet that access might have frozen the machine or harmed a speaker, so there is no "after".
// No constant is taken from T30AudioHw.h: an address that is wrong there must not become right here. Times marked "made up" are there so that a missing wait is seen.
#ifndef T30_AUDIO_HW_MODEL_H
#define T30_AUDIO_HW_MODEL_H
#include <cstdarg>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

namespace t30audiomodel {
// what goes wrong, and at which access (counted from 1; 0 = never). "From" = from there on
enum Trouble { kNothing, kWriteLost, kPmicReadFails, kPmicUpdateFails, kPmicFailsButLands, kPmicDoesNotStick, kPmicDeadFrom, kI2cFails, kI2cFailsButLands, kI2cDeadFrom, kOneAmpDeadFrom,
  kPositionStopsFrom, kPowerLostFrom, kSettingsLostFrom, kTooHotFrom, kStatusNever, kStatus2Never, kSramStuck, kProtectStuck, kAfeNeverStops, kDl1NeverStops, kGateStuck, kMuxStuck, kI2cGateShut, kI2cNoSetUp, kWrongId, kWrongRate, kAfeGateStuck, kTroubles };
static const char *const kTroubleName[] = { "nothing", "a register write is lost", "one PMIC read fails", "one PMIC update fails", "one PMIC update fails but arrives", "one PMIC update does not stick", "PMIC dead from", "one i2c transfer fails",
  "one i2c transfer fails but arrives", "i2c dead from", "one amplifier dead from", "position stands still from", "domain lost from", "amplifier loses its settings from", "amplifier too hot from", "status never on", "second status never on",
  "SRAM never acknowledges", "bus protection never goes", "AFE never stops", "DL1 never stops", "infra gate stays shut", "clock mux stays gated", "i2c gate shut", "no i2c set-up", "wrong id", "wrong rate", "the AFE's own gate stays shut" };
static_assert(sizeof(kTroubleName) / sizeof(*kTroubleName) == kTroubles);

enum What : uint8_t { kRead, kWrite, kPmicRead, kPmicUpdate, kI2cRead, kI2cWrite, kWait, kNote };
struct Event { What what; uint32_t address, mask, value, old; };      // i2c: address = controller << 16 | chip << 8 | register. kWait: value = us

// Host: [[noreturn]] void forbidden(const char *what, uint32_t number);   void access(uint32_t n) (before the n-th access; may call stop() or watch());   void said(const char *line)
template <class Host> class Chips {
public:
  Trouble trouble = kNothing; uint32_t troubleAt = 0; unsigned troubleAmp = 0;
  int32_t ceiling = 3276;         // whatever a test sets below; more only for the levels 72 and 73, and never above 26031 (-2 dBFS)
  int32_t sampleLimit = 327;      // of the command that runs; the test sets it from the step it asked for
  uint32_t gainLimit = 0x0a00; bool mustStayOff = false;      // mustStayOff: the watch thread has acted, nothing may switch an amplifier on
  bool keepTrace = false, askHost = false, defaultsDiffer = false, limiterStuck = false;
  std::vector<Event> trace; std::vector<uint32_t> heard;      // heard: what DL1 read, while there was anything but zeros in the ring
  uint32_t accesses = 0, reads = 0; uint64_t ns = 5000000000; uint32_t lead = 64;      // lead: frames DL1 reads ahead at once (made up)
  uint64_t slowTicks = 0;      // each sleep of 5 ms takes so much longer (us)
  uint32_t broken = 0;
  // Another writer (T30AudioModel.h's Engine) puts its samples into window() itself, and the time is somebody else's (moveTo). What DL1 reads is judged when it reads it.
  bool shared = false, untimed = false;      // untimed: macOS plays, so an amplifier may be on for longer than a test
  uint32_t audible = 0; int32_t loudest = 0; uint64_t lastHeard = 0;      // shared: frames that were not zero and came out of a speaker, and when the last one did (ns)
  uint32_t *window() { return ring.data(); }
  void moveTo(uint64_t to) { if (to > ns) forward(to - ns); }
  void slept(uint32_t us) { step(); log({ kWait, 0, 0, us, 0 }); if (saidLine && us >= 20000) waited = true; }      // delay(), but the time goes on by moveTo()

  explicit Chips(Host &h, uint32_t fill, uint64_t ringAt) : host(h), filler(fill), ringPhysical(ringAt), ring(kFrames)
  {
    clearAfe();
    words = { { 0x10000080, fill | 0x83000000 }, { 0x10000090, fill | 0x83 }, { 0x10006000, 1 }, { 0x10006358, (fill & ~0x111fu) | 0x1112 }, { 0x1000616c, 0xf83a1bfd }, { 0x10006170, 0xf83a1bfd }, { 0x100010ac, fill | 0x10 }, { 0x10001094, fill | 1u << 25 },
      { 0x10001724, 0xf4 | (fill & 0x10) }, { 0x10001074, fill & ~(1u << 29) }, { 0x11e02e00, fill & ~2u }, { 0x1101be00, fill & ~4u }, { 0x10005360, fill & ~0xf0u }, { 0x10005010, fill | 1u << 17 }, { 0x10005110, fill & ~(1u << 17) }, { 0x10005210, fill },
      { 0x10005400, (fill & ~0xff0000u) | 0x110000 }, { 0x10005410, (fill & 0xffffffu) | 0x11000000 }, { 0x10005450, (fill & ~0xffff0u) | 0x11110 } };
    for (const Mask &m : kSound) pmic[m.reg] = uint16_t(fill & implemented(m.reg));
    pmic[0x7ac] = uint16_t(fill & ~0x2000u); pmic[0x1ac4] = 1; pmic[0x1ad2] = 0x8000; pmic[0x2408] = 0; pmic[0x220c] = uint16_t(fill | 0x66); pmic[0x2240] = uint16_t(fill | 1); pmic[0x2422] = uint16_t((fill & ~1u) | 0x10); pmic[0x228a] = uint16_t(fill & ~1u);
    for (Amp &a : amp) { reset(a); a.reg[1] = 0; }
  }

  // ---- the Bus ----
  uint32_t read(uint32_t pa)
  {
    step(isAfe(pa)); reads++; ns += 200;
    uint32_t v = 0;
    if (isAfe(pa)) { mayTouchAfe(pa); v = afeRead(pa - 0x11210000); }
    else {
      auto w = words.find(pa); if (w == words.end()) bad("read of a register that is not in the study", pa);
      if (pa == 0x1000616c || pa == 0x10006170) v = (w->second & ~(1u << 22)) | (domainUp(pa == 0x1000616c ? kStatusNever : kStatus2Never) ? 1u << 22 : 0);
      else if (pa == 0x10006358) v = (w->second & ~0x1000u) | ((w->second & 0x100) || trouble == kSramStuck || ns < sramAt ? 0x1000 : 0);
      else if (pa == 0x10001724) v = w->second | (trouble == kProtectStuck ? 0x10 : 0);
      else if ((pa == 0x11e02e00 || pa == 0x1101be00) && trouble == kI2cGateShut) v = w->second | (pa == 0x11e02e00 ? 2 : 4);
      else v = w->second;
    }
    log({ kRead, pa, ~0u, v, v }); return v;
  }
  void write(uint32_t pa, uint32_t v)
  {
    step(isAfe(pa)); ns += 200;
    const bool lost = trouble == kWriteLost && accesses == troubleAt;
    if (isAfe(pa)) { mayTouchAfe(pa); const uint32_t old = afe[(pa - 0x11210000) / 4]; mayWriteAfe(pa - 0x11210000, v); log({ kWrite, pa, ~0u, v, old }); if (!lost) afeWrite(pa - 0x11210000, v); else { broken++; if (pa == 0x1121010c && v == old) gainWritten = true; } return; }      // a lost write of what is there already is none
    uint32_t old = 0, at = pa;
    auto clear = [&](uint32_t reg, uint32_t may) { if (!v || v & ~may) bad("a clear register with bits that are not ours", pa); at = reg; old = words[reg]; return old & ~v; };
    uint32_t now = 0;
    switch (pa) {
      case 0x10000008: if (v != 1 && v != 2) bad("clock update of another clock", v); now = old = 0; at = 0; if (muxAsked & v) muxOpen |= v; break;
      case 0x10000098: now = clear(0x10000090, 0x83); muxAsked |= 2; break;
      case 0x10000088: now = clear(0x10000080, 0x83000000); muxAsked |= 1; break;
      case 0x100010a8: now = clear(0x100010ac, 0x10); if (trouble == kGateStuck) now = old; break;
      case 0x1000108c: now = clear(0x10001094, 1u << 25); break;
      case 0x10001718: now = clear(0x10001724, 0x10); break;
      case 0x10005118: if (v != 1u << 17) bad("GPIO: another pin than 49", v); old = words[at = 0x10005110]; now = old & ~v; break;
      case 0x10005114: if (v != 1u << 17) bad("GPIO: another pin than 49", v); old = words[at = 0x10005110]; now = old | v; break;
      case 0x10001074: old = words[pa]; now = v; if ((v ^ old) & ~(1u << 29)) bad("0x10001074: another bit than 29", v ^ old); break;
      case 0x10005400: old = words[pa]; now = v; if ((v ^ old) & ~0xff0000u || (v & 0xff0000) != 0x110000) bad("pins of others, or a wrong mode", v); break;
      case 0x10005410: old = words[pa]; now = v; if ((v ^ old) & ~0xff000000u || (v & 0xff000000) != 0x11000000) bad("pins of others, or a wrong mode", v); break;
      case 0x10005450: old = words[pa]; now = v; if ((v ^ old) & ~0xffff0u || (v & 0xffff0) != 0x11110) bad("pins of others, or a wrong mode", v); break;
      case 0x10006358: old = words[pa]; now = v; domainWrite(old, v); break;
      default: bad("write to a register that is not in the study", pa);
    }
    if (trouble == kMuxStuck && (pa == 0x10000098 || pa == 0x10000088)) now = old;
    log({ kWrite, pa, ~0u, v, old });
    if (at && !lost) words[at] = now;
    if (lost) broken++;
    if (at == 0x10006358 && !lost) { if (!(old & 0xc) && (now & 0xc)) domainAt = ns + 30000; if (old & 0x100 && !(now & 0x100)) sramAt = ns + 20000; }      // made up
  }
  int32_t pmicRead(uint32_t reg)
  {
    step(); ns += 20000;
    if (reg != 0x1ac4 && reg != 0x1ad2 && !sound(reg)) bad("PMIC read outside the list", reg);
    const bool fails = pmicDead() || (trouble == kPmicReadFails && accesses == troubleAt);
    if (fails) { ns += 10000000; pmicHurt = true; }
    const int32_t v = fails ? -1 : reg == 0xda || reg == 0xdc ? 0 : pmic[uint16_t(reg)];
    log({ kPmicRead, reg, 0xffff, uint32_t(v), 0 }); return v;
  }
  bool pmicUpdate(uint32_t reg, uint32_t mask, uint32_t value)
  {
    step(); ns += 40000;
    const Mask *m = sound(reg);
    if (!m || !mask || mask & ~uint32_t(m->mask)) bad("PMIC address or bit that is not on the list", reg << 16 | mask);
    if (value & ~mask) bad("PMIC value outside its mask", reg << 16 | value);
    if (anyAmpOn()) bad("the codec is switched while an amplifier is on", reg);
    if (reg == 0x248c) {
      const uint32_t l = value & 0x1f, r = value >> 7 & 0x1f;
      if (l < 0x0a || r < 0x0a || l > 0x12 || r > 0x12 || value & 0xf060) bad("codec gain index outside 0a..12", value);
      if (mask != 0xffff && mask != 0x0f9f) bad("codec gain: half a write", mask);
      gainSet = true;
    }
    if (reg == 0x2290 && value) bad("the codec would play its own tone", value);
    const uint16_t old = reg == 0xdc || reg == 0xda ? pmic[0xd8] : pmic[uint16_t(reg)], now = uint16_t((old & ~mask) | value);
    if (reg == 0x2408 && now & 0xf0 && !(old & 0xf0) && !gainSet) bad("headphone driver on before its gain was set (+8 dB from the reset)", now);
    if (reg == 0x228a && now & 1 && pmic[0x2290] & 1) bad("downlink on while the codec's own tone is chosen", now);
    if (reg == 0x2408 && (now & 0xf) && !(old & 0xf) && !(dl1Runs() && afe[0x108 / 4] & 1) && trouble != kPowerLostFrom && !(cutAt && accesses - cutAt < 3)) bad("DAC on before the SoC sends", now);
    const bool once = accesses == troubleAt, fails = pmicDead() || (once && (trouble == kPmicUpdateFails || trouble == kPmicFailsButLands)), lands = !pmicDead() && !(once && (trouble == kPmicUpdateFails || trouble == kPmicDoesNotStick));
    log({ kPmicUpdate, reg, mask, value, old });
    if (fails || !lands) pmicHurt = true;
    if (lands) { if (reg == 0xdc) pmic[0xd8] = uint16_t(old & ~value); else if (reg == 0xda) pmic[0xd8] = uint16_t(old | value); else pmic[uint16_t(reg)] = uint16_t(now & implemented(reg)); if (reg == 0x2408 && old & 0xf0 && !(now & 0xf0)) gainSet = false; }
    if (fails) ns += 10000000;
    return !fails;
  }
  bool i2cSetUp(unsigned controller)
  {
    step(); if (controller != 1 && controller != 6) bad("i2c controller", controller);
    needClock(controller); if (trouble == kI2cNoSetUp) return false;
    setUp |= 1u << controller; return true;
  }
  int i2c(unsigned controller, uint8_t address, const uint8_t *out, unsigned outBytes, uint8_t *in, unsigned inBytes)
  {
    step(); ns += 75000;
    if (!locked) bad("i2c without the lock", address);
    if (controller != 1 && controller != 6) bad("i2c controller", controller);
    if (address != 0x58 && address != 0x59) bad("i2c address other than 58 and 59", address);
    if (!(setUp >> controller & 1)) bad("i2c before the controller was set up", controller);
    needClock(controller);
    if (controller == 1 ? (words[0x10005400] >> 16 & 0xff) != 0x11 : words[0x10005410] >> 24 != 0x11) bad("i2c on pins in another mode", controller);
    const unsigned i = controller == 1 ? (address == 0x58 ? 0 : 3) : (address == 0x58 ? 1 : 2);
    Amp &a = amp[i];
    const bool dead = i2cDead(i), once = accesses == troubleAt;
    if (outBytes == 1 && inBytes == 1) {
      const bool fails = dead || (once && (trouble == kI2cFails || trouble == kI2cFailsButLands));
      const uint8_t r = out[0], v = r == 0 && trouble == kWrongId && i == troubleAmp ? 0x59 : a.reg[r];
      if (!fails) { *in = v; if (r == 0 && v == 0x76) a.known = true; } else ns += 20000000;
      log({ kI2cRead, controller << 16 | uint32_t(address) << 8 | r, 0xff, fails ? ~0u : v, 0 }); return fails ? -1 : 0;
    }
    if (outBytes != 2 || inBytes) bad("i2c transfer of another shape", outBytes << 8 | inBytes);
    log({ kI2cWrite, controller << 16 | uint32_t(address) << 8 | out[0], 0xff, out[1], a.reg[out[0]] });
    ampWrite(a, i, out[0], out[1], !dead && !(once && trouble == kI2cFails));
    return dead || (once && (trouble == kI2cFails || trouble == kI2cFailsButLands)) ? (ns += 20000000, -1) : 0;
  }
  void i2cLock() { if (locked) bad("i2c lock taken twice", 0); locked = true; }
  void i2cUnlock() { if (!locked) bad("i2c lock given back twice", 0); locked = false; }
  void ringWrite(uint32_t frame, uint32_t v)
  {
    if (frame >= kFrames) bad("write outside the ring", frame);
    if (v) {
      const int32_t l = int16_t(v), r = int16_t(v >> 16), most = sampleLimit < ceiling ? sampleLimit : ceiling;
      if (l > most || l < -most || r > most || r < -most) bad("a sample above the limit", v);
    }
    if (shared) { ring[frame] = v; return; }
    if (sounding) eat();      // what was played up to now was read before this write
    sounding += (v != 0) - (ring[frame] != 0); ring[frame] = v;
    if (sounding > 960) bad("more than 20 ms of sound in the ring", sounding);
  }
  void delay(uint32_t us)
  {
    step(); log({ kWait, 0, 0, us, 0 });
    if (saidLine && us >= 20000) waited = true;
    forward(uint64_t(us) * 1000 + (us == 5000 ? slowTicks * 1000 : 0));
  }
  uint64_t now() { ns += 50; return ns / 1000; }
  void note(const char *f, ...) __attribute__((format(printf, 2, 3)))
  {
    char b[300]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a);
    log({ kNote, 0, 0, 0, 0 }); host.said(b); saidLine = true; waited = false;
  }

  // ---- for the test ----
  void skip(uint64_t us) { ns += us * 1000; eat(); }      // the command hangs that long: the next delay() sees how long an amplifier was on
  bool anyAmpOn() const { for (const Amp &a : amp) if (a.reg[1]) return true; return false; }
  bool codecOn() const { return at(0x2408) & 0xfff || at(0x228a) & 1 || !(at(0x2240) & 1) || !(at(0x2422) & 0x10) || at(0x7ac) & 0x2000; }
  bool codecSounds() const { return at(0x2408) == 0x3aff && (at(0x2410) & 0x47) == 0x41 && at(0x2422) == ((filler & 0xffee) | 1) && at(0x228a) & 1 && at(0x2288) & 1 && !at(0x2240) && at(0x240a) == 0x3f03 && at(0x229a) == 0xb && at(0x241a) == 0xf201 && !(at(0x2290) & 1) && !(at(0x220c) & 0x66) && !(at(0x2292) & 0xc4); }
  bool codecFinalOff() const { return !codecOn() && (at(0x220c) & 0x66) == 0x66 && (at(0x2292) & 0xc4) == 0xc4 && !(at(0x2424) & 0x1055) && !(at(0x2426) & 1) && (at(0x248c) & 0xf9f) == 0x912 && !(at(0x2410) & 0x40); }
  bool dl1Runs() const { return afe[0x1b00 / 4] & 0x10 && afe[4] & 1 && domainOpen(); }
  bool sends() const { return domainOpen() && afe[0x108 / 4] & 1 && afe[4] & 1; }
  bool domainOpen() const { auto w = [&](uint32_t a) { return words.find(a)->second; }; return domainAt && ns >= domainAt && (w(0x10006358) & 0x11f) == 0xd && ns >= sramAt && !(w(0x100010ac) & 0x10) && !(w(0x10001094) >> 25 & 1) && !(w(0x10000080) & 0x83000000) && !(w(0x10000090) & 0x83) && muxOpen == 3 && !(w(0x10001724) & 0x10); }
  bool allOff() const { return !anyAmpOn() && !codecOn() && !dl1Runs() && !sends(); }
  uint8_t ampReg(unsigned i, uint8_t r) const { return amp[i].reg[r]; }
  void leaveAmpsOn() { for (Amp &a : amp) { a.reg[1] = 7; a.known = false; } }      // as a restart may find them
  void setWord(uint32_t pa, uint32_t v) { words[pa] = v; }
  uint32_t word(uint32_t pa) const { return words.find(pa)->second; }
  uint32_t afeWord(uint32_t r) const { return afe[r / 4]; }
  void setPmic(uint16_t r, uint16_t v) { pmic[r] = v; }
  uint16_t at(uint16_t r) const { auto p = pmic.find(r); return p == pmic.end() ? 0 : p->second; }
  int32_t soundInRing() const { if (!shared) return sounding; int32_t n = 0; for (uint32_t v : ring) n += v != 0; return n; }
  bool pmicWasHurt() const { return pmicHurt; }
  bool hit() const { return troubleAt && accesses >= troubleAt; }
  void heal() { trouble = kNothing; troubleAt = 0; pmicHurt = false; for (Amp &a : amp) if (a.known) { a.reg[0x67] = a.reg[0x67] == 4 ? 3 : a.reg[0x67]; a.reg[0x59] = 0xd0; } }
  void panicking(bool now = true) { inPanic = now; }

private:
  static constexpr uint32_t kFrames = 0x30000 / 4;
  struct Mask { uint16_t reg, mask; };
  // ZCD_CON0 has bits 6:0 only (mt6358.h); the vendor writes 10:7 too, and on the tablet they read as 0 (30 Dec 2026, command 4)
  static constexpr uint16_t implemented(uint32_t reg) { return reg == 0x2488 ? 0x007f : 0xffff; }
  // the 35 registers of the codec, by address and bits (codec/sequence-*.tsv, and 0x2290)
  static constexpr Mask kSound[] = { { 0x30, 0xff0 }, { 0x88, 0xf00 }, { 0xd8, 0xffff }, { 0xda, 0xffff }, { 0xdc, 0x1f8 }, { 0x7ac, 0x2000 }, { 0x220c, 0x66 }, { 0x223a, 0xffff }, { 0x223c, 0xffff }, { 0x223e, 0xffff }, { 0x2240, 0xffff }, { 0x2242, 0xffff },
    { 0x2288, 1 }, { 0x228a, 1 }, { 0x2290, 1 }, { 0x2292, 0xc4 }, { 0x2296, 0xffff }, { 0x229a, 0xffff }, { 0x2394, 3 }, { 0x2408, 0xffff }, { 0x240a, 0xffff }, { 0x240c, 0xffff }, { 0x2410, 0x47 }, { 0x2414, 0x10 }, { 0x2416, 0x10 }, { 0x241a, 0xffff },
    { 0x241c, 0xffff }, { 0x241e, 0xff87 }, { 0x2420, 0xffff }, { 0x2422, 0x11 }, { 0x2424, 0x1055 }, { 0x2426, 0xffff }, { 0x242a, 0xffff }, { 0x2488, 0xffff }, { 0x248c, 0xffff } };
  static_assert(sizeof(kSound) / sizeof(*kSound) == 35);
  static const Mask *sound(uint32_t reg) { for (const Mask &m : kSound) if (m.reg == reg) return &m; return nullptr; }
  // the Music table is not here: the same 33 rows as in T30AudioHw.h belong here, see there
  static constexpr uint8_t kMusic[33][2] = {};
  struct Amp { uint8_t reg[256] = {}; bool known = false; unsigned row = 0; uint64_t onSince = 0, resetAt = 0; };

  [[noreturn]] void bad(const char *what, uint32_t number) { host.forbidden(what, number); }
  void log(const Event &e) { if (keepTrace) trace.push_back(e); }
  static bool isAfe(uint32_t pa) { return pa >> 13 == 0x11210000u >> 13; }
  bool from(Trouble t) const { return trouble == t && troubleAt && accesses >= troubleAt; }
  bool pmicDead() const { return from(kPmicDeadFrom); }
  bool i2cDead(unsigned i) const { return from(kI2cDeadFrom) || (from(kOneAmpDeadFrom) && i == troubleAmp); }
  bool domainUp(Trouble never) const { return trouble != never && domainAt && ns >= domainAt; }
  void step(bool atAfe = false)
  {
    accesses++;
    if (from(kPowerLostFrom) && !atAfe && domainAt) { domainAt = 0; words[0x10006358] = 0x1112; clearAfe(); touched = started = gainWritten = false; }      // between the look at the status and the access it can not be helped, so not there
    if (from(kSettingsLostFrom) && amp[troubleAmp].reg[1]) amp[troubleAmp].reg[0x67] = 4;
    if (from(kTooHotFrom) && amp[troubleAmp].reg[1]) amp[troubleAmp].reg[0x59] = 0x90;
    if (askHost && !locked) { askHost = false; host.access(accesses); askHost = true; }      // another thread gets its turn: not while the lock is held, it would wait
  }
  void needClock(unsigned controller) { if (trouble == kI2cGateShut || words[controller == 1 ? 0x11e02e00 : 0x1101be00] & (controller == 1 ? 2 : 4)) bad("i2c controller without its clock", controller); }

  // ---- domain and AFE ----
  void clearAfe()
  {
    memset(afe, int(filler & 0xff), sizeof afe); afe[0] = filler | 4; afe[0x1b00 / 4] = 0; afe[0x10 / 4] = filler & ~1u; afe[0x108 / 4] = 0; afe[0x10c / 4] = 0xf74f0000; afe[0x3a0 / 4] = 0; afe[0x3b4 / 4] = 0x7f; afe[0x124 / 4] = filler & ~1u;
  }
  void domainWrite(uint32_t old, uint32_t v)
  {
    if (broken || trouble == kPowerLostFrom) return;      // a write before it was lost, or the domain falls by itself: then the order means nothing
    const uint32_t up = v & ~old & 0x11f, down = old & ~v & 0x11f, status = domainUp(kStatusNever) && domainUp(kStatus2Never);
    if ((v ^ old) & ~0x111fu) bad("domain word: bits that are not ours", v ^ old);
    if (down & 0xd || up & 0x112) bad("the domain is switched off, or its clock, isolation or memory", v);
    if (down & 0x10 && !status) bad("domain clock on before the status words", v);
    if (down & 2 && v & 0x10) bad("isolation off before the domain's clock", v);
    if (up & 1 && v & 2) bad("reset let go before the isolation", v);
    if (down & 0x100 && !(v & 1)) bad("memory on before the reset is let go", v);
    if (up & 8 && !(old & 4)) bad("second power switch before the first", v);
  }
  void mayTouchAfe(uint32_t pa)
  {
    if (!domainOpen()) bad("AFE ACCESS WITHOUT POWER OR CLOCK: the tablet freezes", pa);
    if (!touched) { if (!waited) bad("first AFE access without a line in the log and 20 ms before it", pa); touched = true; }
    if (afe[0] & 4 && pa != 0x11210000) bad("AFE access with its own clock gate shut", pa);
  }
  uint32_t afeRead(uint32_t r)
  {
    if (r == 0x5c || r == 0x58) { const uint64_t p = place(); return r == 0x5c ? uint32_t(p) : uint32_t(p >> 32); }
    if (r == 0x2ec) return (filler & ~1u) | (afe[0x10 / 4] & 1) | (trouble == kAfeNeverStops || ns < afeStopsAt);
    return afe[r / 4];
  }
  uint64_t place()
  {
    if (!started) return 0;
    if (from(kPositionStopsFrom) || !dl1Runs()) { if (!(trouble == kDl1NeverStops)) return ringPhysical + stillAt; }
    stillAt = playedFrames() % kFrames * 4 & ~15u; stillAt |= (ns >> 9) & 12;      // the low bits move about: they mean nothing
    return ringPhysical + stillAt;
  }
  uint64_t playedFrames() const { const uint64_t rate = trouble == kWrongRate ? 44100 : 48000; return (ns - startedAt) * rate / 1000000000 + (ns - startedAt > 10000 ? lead : 0); }
  void mayWriteAfe(uint32_t r, uint32_t v)
  {
    const uint32_t old = afe[r / 4];
    switch (r) {
      case 0x000: if ((v ^ old) & ~0x26000004u) bad("AUDIO_TOP_CON0: bits that are not ours", v ^ old); if (v & ~old & 0x06000004 && dl1Runs()) bad("a gate is shut while DL1 runs", v); break;
      case 0x010: if ((v ^ old) & ~1u) bad("AFE_DAC_CON0: bits that are not ours", v); if (!(v & 1) && dl1Runs()) bad("AFE off while DL1 runs", v); break;
      case 0x02c: if ((v ^ old) & ~0x20u) bad("interconnect", v); break;
      case 0x030: if ((v ^ old) & ~0x40u) bad("interconnect", v); break;
      case 0x04c: case 0x050: case 0x054: case 0x060: case 0x064: if (dl1Runs()) bad("DL1's addresses or format change while it runs", r); break;
      case 0x108:
        if (v & 1 && !(old & 1)) { if (!gainWritten) bad("downlink on before our gain was written", v); if (!(afe[0x124 / 4] & 1) || afe[0] & 0x06000000) bad("downlink on before ADDA and its clocks", v); if ((v | 1) != 0x83001803) bad("downlink: not 48 kHz", v); }
        if (!(v & 1) && old & 1) leaveOrder("downlink off");
        break;
      case 0x10c:
        if (v & 0xffff || v >> 16 > 0xf74f || v >> 16 > gainLimit) bad("AFE gain above the limit", v);
        if (v && anyAmpOn() && v > old) bad("AFE gain up under a live amplifier", v);
        break;
      case 0x124: if ((v ^ old) & ~1u) bad("ADDA: bits that are not ours", v); if (!(v & 1)) leaveOrder("ADDA off"); break;
      case 0x1b08: if (v != 0x10) bad("another DMA than DL1", v); if (afe[0x1b00 / 4] & 0x10) leaveOrder("DL1 off", r); break;
      case 0x1b04: if (v != 0x10) bad("another DMA than DL1", v); mayStart(); break;
      case 0x048: case 0x994: case 0x260: case 0x264: case 0x8cc: case 0xc50: case 0xc70: case 0xc74: break;
      default: bad("AFE register that is not in the study (sine, interrupts and recording among them)", r);
    }
  }
  void leaveOrder(const char *what, uint32_t r = 0)      // amplifiers, codec, DL1
  {
    if (inPanic) return;
    // While macOS plays the timer may cut (T30AudioHw.h, lastCut): GPIO 49 low, the AFE's gain at 0, then DL1. The row of another thread that is on its way at this moment still lands
    if (untimed && r == 0x1b08 && !afe[0x10c / 4] && !(words[0x10005110] >> 17 & 1)) { cutAt = accesses; return; }
    if (anyAmpOn()) bad(what, 1);
    if (codecOn() && !pmicHurt) bad(what, 2);
  }
  void mayStart()
  {
    const uint64_t last = ringPhysical + 0x2ffff;
    if (afe[0x54 / 4] != uint32_t(ringPhysical) || afe[0x64 / 4] != uint32_t(last) || (afe[0x50 / 4] & 3) != ringPhysical >> 32 || (afe[0x60 / 4] & 3) != last >> 32) bad("DL1 would read memory that is not the ring", afe[0x54 / 4]);
    if ((afe[0x4c / 4] & 0x0ff03113) != 0x0a303000) bad("DL1: not stereo, 16 bits, 48 kHz", afe[0x4c / 4]);
    if (!(afe[0x10 / 4] & 1)) bad("DL1 on before the AFE", 0);
    if (sounding) bad("DL1 on with sound in the ring", uint32_t(sounding));
    for (uint32_t v : ring) if (v) bad("DL1 on with sound in the ring", v);
  }
  void afeWrite(uint32_t r, uint32_t v)
  {
    if (r == 0x1b08) { if (trouble != kDl1NeverStops) { place(); afe[0x1b00 / 4] &= ~v; } return; }
    if (r == 0x1b04) { afe[0x1b00 / 4] |= v; started = true; startedAt = ns; eaten = 0; return; }
    if (r == 0x10c) gainWritten = true;
    if (r == 0x10 && !(v & 1) && afe[4] & 1) afeStopsAt = ns + 40000;      // made up
    if (r == 0 && trouble == kAfeGateStuck) v |= 4;
    afe[r / 4] = v;
  }

  // ---- amplifiers ----
  void reset(Amp &a)
  {
    memset(a.reg, 0, sizeof a.reg);
    const uint8_t d[10] = { 6, 0xc, 8, 5, 0xc, 7, 0x4e, 6, 8, 0x4a };
    memcpy(&a.reg[1], d, 10); a.reg[0] = 0x76; a.reg[0x59] = 0xd0; a.reg[0x67] = 4; a.row = 0;
    if (defaultsDiffer) a.reg[5] = 0x10;
  }
  void take(Amp &a, uint8_t r, uint8_t v) { a.reg[r] = r == 6 && (v < 4 || limiterStuck) ? 7 : v; }      // 06 falls back below 04, as measured
  void ampWrite(Amp &a, unsigned i, uint8_t r, uint8_t v, bool lands)
  {
    if (!a.known) bad("write to an amplifier before its id read 76", i);
    if (r == 0) {
      if (mustStayOff) bad("soft reset after the watch thread acted", i);
      if (v != 0xaa) bad("amplifier register 0: only the soft reset", v);
      if (codecOn()) bad("soft reset with the codec on: it switches the amplifier on", i);
      if (lands) { reset(a); a.onSince = a.resetAt = ns; } return;
    }
    if (mustStayOff && !(r == 1 && !v)) bad("an amplifier is written to after the watch thread switched it off", uint32_t(r) << 8 | v);
    if (r == 1 && v == 0) { if (lands) { a.reg[1] = 0; a.onSince = 0; } a.row = 0; return; }
    if (r == 8 && v == 9) bad("08 = 09 switches the limiter off", i);
    if ((r == 6 || r == 8) && !a.reg[1] && !a.row && v <= (r == 6 ? 0x0f : 7)) { if (lands) take(a, r, v); return; }      // step 21: the limiters of one that is off
    if ((!codecSounds() || !dl1Runs() || !sends()) && trouble != kPowerLostFrom) bad("an amplifier is prepared before codec and DL1 run", i);
    const bool quieter = (r == 6 && v == 4) || (r == 8 && !v);
    // row by row; a row again (a repeat after an error) is fine
    auto fits = [&](unsigned n) { return n < 33 && kMusic[n][0] == r && (kMusic[n][1] == v || quieter); };
    if (fits(a.row)) a.row++; else if (!a.row || !fits(a.row - 1)) bad("not the next row of the Music table", uint32_t(r) << 8 | v);
    if (r == 1) { if (!(words[0x10005110] >> 17 & 1)) bad("amplifier on with GPIO 49 low", i); if (lands) a.onSince = ns; }
    if (lands) take(a, r, v);
  }

  void forward(uint64_t by)
  {
    ns += by;
    for (unsigned i = 0; i < 4; i++) {
      Amp &a = amp[i]; if (!a.reg[1] || !a.onSince) continue;
      const uint64_t on = ns - a.onSince;
      if (a.resetAt == a.onSince ? on > 60000000 && !i2cTrouble() : !untimed && on > 3200000000ull && !i2cTrouble()) bad(a.resetAt == a.onSince ? "an amplifier stays on after its reset" : "an amplifier on for longer than a test may last", i);
    }
    eat();
  }
  void eat()
  {
    if (!started || !dl1Runs() || from(kPositionStopsFrom)) return;
    const uint64_t to = playedFrames();
    if (shared) { for (uint64_t f = to - eaten > kFrames ? to - kFrames : eaten; f < to; f++) if (const uint32_t v = ring[f % kFrames]) judge(v); }
    else if (sounding && to > eaten) for (uint64_t f = to - eaten > kFrames ? to - kFrames : eaten; f < to; f++) heard.push_back(ring[f % kFrames]);
    eaten = to;
  }
  void judge(uint32_t v)
  {
    const int32_t l = abs(int16_t(v)), r = abs(int16_t(v >> 16)), most = sampleLimit < ceiling ? sampleLimit : ceiling, peak = l > r ? l : r;
    if (peak > most) bad("DL1 read a sample above the limit", v);
    if (peak > loudest) loudest = peak;
    if (sends() && afe[0x10c / 4] && codecSounds() && anyAmpOn()) { audible++; lastHeard = ns; }      // whatever GPIO 49 is: it is not known that it silences them
  }
  bool i2cTrouble() const { return trouble == kI2cDeadFrom || trouble == kOneAmpDeadFrom; }      // then nobody can switch it off

  Host &host; const uint32_t filler; const uint64_t ringPhysical;
  std::vector<uint32_t> ring; uint32_t afe[0x2000 / 4]; std::map<uint32_t, uint32_t> words; std::map<uint16_t, uint16_t> pmic; Amp amp[4];
  uint64_t domainAt = 0, sramAt = 0, startedAt = 0, afeStopsAt = 0, eaten = 0, stillAt = 0; int32_t sounding = 0; unsigned setUp = 0, muxAsked = 0, muxOpen = 0;
  uint32_t cutAt = 0;      // the access of the last cut
  bool touched = false, saidLine = false, waited = false, gainWritten = false, gainSet = false, started = false, locked = false, pmicHurt = false, inPanic = false;
};
}
#endif
