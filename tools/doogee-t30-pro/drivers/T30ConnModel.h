// SPDX-License-Identifier: BSD-2-Clause-Patent
// A model of the MT6789's connsys block (radio MCU, its supplies, power domain, serial link) as T30Conn.h uses it: for the test on a computer
// (drivers/tests/t30conn-host.cpp). It implements the Bus that T30Conn.h asks for. It shows that the driver's steps, order and limits fit
// together; that the real chip follows the same rules is for the tablet to show.
// Where the facts come from: work/wifi/STUDY.md sections 3, 6 and 8, power/sequence-on.tsv, sequence-off.tsv, first-probe-adie-id.tsv, btif.txt.
// Times marked "made up" are only there so that a missing wait is seen.
// The model does not take one constant from T30Conn.h: an address that is wrong there must not become right here.
// It counts broken rules by itself (broken, firstBroken): things that on the tablet would hang the bus, cut a supply under load or write into a
// stranger's register, and steps that the driver's contract forbids.
#ifndef T30_CONN_MODEL_H
#define T30_CONN_MODEL_H
#include <stddef.h>
#include <stdint.h>

namespace t30connmodel {
enum : uint32_t {
  kConn = 0x7D000000, kConnBytes = 0x500000, kPool = 0xBF000000, kPoolBytes = 0x600000,
  kStatus1 = 0x1000616c, kStatus2 = 0x10006170, kDomain = 0x10006304, kSpmKey = 0x10006000, kReset = 0x10007018, kHeld = 1u << 12,
  kProtectSet = 0x100012a0, kProtectClear = 0x100012a4, kProtectState = 0x10001228, kProtect2Set = 0x100012a8, kProtect2Clear = 0x100012ac, kProtect2State = 0x10001258,
  kCcifOff = 0x100010c0, kCcifOn = 0x100010c4, kCcifState = 0x100010c8, kCcifBit = 1u << 28,
  kBtifOff = 0x10001080, kBtifOn = 0x10001084, kBtifState = 0x10001090, kBtifBit = 1u << 31,
  kRemapEmi = 0x10001380, kRemapPeri = 0x10001388, kCcifConfig = 0x10001c14, kPins = 0x10005460, kPins2 = 0x10005470, kDrive = 0x11ea0010, kCcifAck = 0x1024c014,
  kClockCheck = 0x18007000, kChipId = 0x180b1010, kConfigId = 0x180b101c, kHwId = 0x18002000, kFwId = 0x18002004, kReadyWord = 0x18002600, kMcuState = 0x1800216c, kCounter = 0x18007104, kWakeMcu = 0x1800701c,
  kEmiMode = 0x180c1168, kCrystal = 0x180c1240, kAdieOn = 0x180c1500, kAdieType = 0x180c1130, kSpiState = 0x180c6000, kSpiAddress = 0x180c6050, kSpiGo = 0x180c6054, kSpiData = 0x180c6058,
  kEntryBt = 0x18002504, kEntryWifi = 0x18002508, kBusTimeout = 0x18002440, kSleepDelay = 0x180c0284, kBtif = 0x1100c000,
  // 0x10006304, bits 4:0. The two ways through them are in sequence-on.tsv 10a-10d and sequence-off.tsv 2d.
  kDomainBits = 0x1f, kDomainOff = 0x12, kDomainOn = 0x0d,
};
enum What : uint8_t { kRegister, kPmic, kMemory };                       // an event: a write (memory: one event for writes that follow each other)
enum Trick : uint8_t { kNoTrick, kSilent, kWrongOp, kBadStatus, kBadLength, kSplit, kNoise, kForeign, kTooLong, kCutShort, kOtherTail, kNotAnEvent,
  kEndless, kNoStatus, kStray, kLongForeign, kSumHeader, kOddHeader, kFull, kOverFull };      // what is done to one answer

struct Faults {
  uint16_t volt18 = 0xc00;                                               // 0x1e8c bits 11:8
  uint32_t pmicFailAt = 0; bool pmicFailedWriteLands = false;            // the n-th PMIC call (from 1) fails; a failed write may still have reached the register
  bool pmicDead = false;                                                 // no PMIC call works any more and no write arrives
  uint16_t pmicStuck = 0, pmicNoState = 0;                               // a register that does not take what is written; a state word whose bit 15 never comes
  uint8_t statusNeverOn = 0, statusNeverOff = 0;                         // bit 0: 0x1000616c, bit 1: 0x10006170
  uint32_t clockCheck = 0x30000, chip = 0x100c0000, config = 1, hw = 0x8a00, fw = 0x8a00, adie = 0x6631;
  bool spiNeverIdle = false, spiNeverReads = false, ccifStuck = false, btifStuck = false, neverReady = false;
  uint32_t protectSilent = 0, protect2Silent = 0;                        // bits that do not come after a request
  bool protect2Stays = false;                                            // writes to 0x100012ac do nothing: the bus stays shut
  bool resetStuck = false, remapEmiStuck = false, remapPeriStuck = false;      // bit 12 can not be set; a window does not take its value
  uint8_t statusLost = 0;                                                // these status words read off whatever the domain does (bits as in statusNeverOn)
  uint32_t statusOnUs = 30, statusOffUs = 20, protectUs = 0, spiIdleUs = 0, spiAnswerUs = 300, btifUs = 0, chipAt = 1;      // made up; chipAt: the chip id is right from this read on
  uint32_t txEmptyFor = 0xffffffff;                                      // after so many bytes the transmitter never gets empty again
  uint32_t readyUs = 30000, calibrationUs = 1200000, answerUs = 2000;    // made up (STUDY: calibration takes over 1 s)
  uint32_t slowAt = 0xffffffff, slowUs = 0, slowFor = 1;                 // this command (from 0) and slowFor - 1 after it take so long
  Trick trick = kNoTrick; uint32_t trickAt = 0, trickFor = 1;            // which command (from 0), and how many from there on. A query sent again counts as a command
  uint32_t unasked = 0, unaskedAt = 0xffffffff;                          // so many frames that nobody asked for come right before the answer to this command (0xffffffff: before each)
  bool asleep = false, deaf = false;                                     // the MCU takes no byte before a pulse on +0x64; or never one, and does not answer the pulse either
  bool readyGone = false; uint32_t mcuState = 0x00000101;                // the ready word is lost while it runs; what 0x1800216c shows (made up)
  uint32_t logged[4] = { 0x120, 0x3450, 0x67, 0x89ab };                  // the firmware's own words: how far it has written into each ring of its log (made up)
  uint32_t memoryAt = 0, memoryOr = 0, memoryAnd = 0xffffffff;           // one word (0: all words) whose bits are stuck
  uint32_t addressLow = 0, addressHigh = 0;                              // address lines stuck at 0 or at 1
};

// Host: uint32_t *connMemory(), *poolMemory();  const uint32_t *expected() (the 5 MB as they must be when the reset is released; nullptr: it must stay held);
//       void did(What, uint32_t address, uint32_t value, uint32_t old);  void command(const uint8_t *wire, uint32_t bytes) (a whole frame as it went over the line);
//       void firstTouch(uint32_t address) (first access to a block of connsys, the serial link or PCCIF4); void waits() (at the end of each delay());
//       void say(const char *format, __builtin_va_list);
// The Wi-Fi core (T30WlanModel.h), if a test has one: its registers, its share of 0x18007000 (ownership), the time that passes, and what it must not be in the middle of.
struct CoreHook {
  void *self = nullptr;
  bool (*read)(void *, uint32_t, uint32_t &) = nullptr; bool (*write)(void *, uint32_t, uint32_t) = nullptr;      // false: not its register
  void (*tick)(void *, uint64_t ns, bool fenced) = nullptr; bool (*busy)(void *) = nullptr; void (*reset)(void *) = nullptr;
};

template <class Host> class Chip {
public:
  Faults fault;
  CoreHook wifi;
  void breakRule(const char *what, uint32_t number) { bad(what, number); }
  uint32_t broken = 0, brokenNumber = 0; const char *firstBroken = nullptr;
  uint32_t pmicCalls = 0, reads = 0, writes = 0, counterReads = 0, readyReads = 0, poolWrites = 0, commands = 0, lines = 0;
  uint32_t connUses = 0;                                                 // accesses to 0x18xxxxxx, also those that would have hung the bus
  uint64_t slept = 0, sleptForLog = 0;                                   // microseconds in delay(); those right after a line in the log are counted apart
  uint32_t pulses = 0, readyPolls = 0;                                   // since the reset was let go: pulses on +0x64, looks at 0x18002600 with the 5.5 ms between them
  uint64_t memoryUses = 0, memoryCallAt = 0;                             // reads and writes of the two ranges; after this one (from 1) Host's waits() is called, so that a test can do something just then
  bool keepsRegisters = false;                                           // connsys' registers outlive the domain (as in the reference traces)

  // registers that nobody described hold `fill` (0 or all ones)
  Chip(Host &h, uint32_t fill) : host(h), filler(fill)
  {
    put(kDomain, (fill & ~uint32_t(kDomainBits)) | kDomainOff);
    put(kReset, fill | kHeld);                                           // the boot loader leaves it so (layouts.txt)
    put(kCcifState, fill | kCcifBit); put(kBtifState, fill | kBtifBit);
    put(kProtectState, fill | kProtectAll); put(kProtect2State, fill | kProtect2All);
    pmic[at(0x1c66)] = pmic[at(0x1d2c)] = static_cast<uint16_t>(fill & 0x7fff);
    pmic[at(0x1e28)] = static_cast<uint16_t>(fill); pmic[at(0x1e8c)] = static_cast<uint16_t>(fill & 0xf0ff);
    pmic[at(0x1d88)] = 1; pmic[at(0x1d96)] = 0x8000;                     // the preloader has VCN28 on
  }
  void set(uint32_t address, uint32_t v) { put(address, v); }
  uint32_t get(uint32_t address) { return word(address); }
  void setPmic(uint16_t adr, uint16_t v) { pmic[at(adr)] = v; }
  uint16_t getPmic(uint16_t adr) { return pmic[at(adr)]; }

  // as a panic may leave it: everything on, the MCU perhaps still running
  void leftOn(bool mcuRuns, bool ccifClock)
  {
    put(kDomain, (word(kDomain) & ~uint32_t(kDomainBits)) | kDomainOn); wanted = true; since = 0; came[0] = came[1] = true; ns = 1000000000;
    put(kProtectState, word(kProtectState) & ~uint32_t(kProtectAll)); put(kProtect2State, word(kProtect2State) & ~uint32_t(kProtect2All));
    if (mcuRuns) { put(kReset, word(kReset) & ~uint32_t(kHeld)); put(kBtifState, word(kBtifState) & ~uint32_t(kBtifBit)); }
    if (ccifClock) put(kCcifState, word(kCcifState) & ~uint32_t(kCcifBit));
    pmic[at(0x1c58)] = pmic[at(0x1d1c)] = 1; pmic[at(0x1c5a)] = pmic[at(0x1d1e)] = 3; pmic[at(0x1c60)] = pmic[at(0x1d24)] = 2;
    pmic[at(0x1e28)] = static_cast<uint16_t>((pmic[at(0x1e28)] & ~0x300) | 0x100);
    foreign = true;
  }

  // What a finished off path leaves behind.
  bool domainOff() { return (word(kDomain) & kDomainBits) == kDomainOff && !status(0) && !status(1); }
  bool held() { return word(kReset) & kHeld; }
  bool protectedAll() { return (word(kProtectState) & kProtectAll) == kProtectAll && word(kProtect2State) & kProtect2All; }
  bool suppliesOff() { return !(pmic[at(0x1c58)] & 1) && !(pmic[at(0x1d1c)] & 1); }
  bool suppliesOn() { return pmic[at(0x1c58)] & 1 && pmic[at(0x1d1c)] & 1; }
  bool clocksOff() { return word(kCcifState) & kCcifBit && word(kBtifState) & kBtifBit; }
  bool allOff() { return domainOff() && held() && protectedAll() && suppliesOff() && clocksOff(); }
  bool running() { return mcu; }
  // The MCU says something by itself while it runs: these bytes now, or noise without an end.
  void speak(const uint8_t *p, uint32_t n) { if (taken == queued) taken = queued = answerEnd = 0; queueBytes(p, n, ns); }
  // A frame of any type, as the firmware sends it (type 5: the text of a failed assertion).
  void speakFrame(uint8_t type, const uint8_t *p, uint32_t n) { if (taken == queued) taken = queued = answerEnd = 0; queueFrame(type, p, n, ns); }
  // From now on the MCU says nothing more; what is already on the line still arrives.
  void hush() { while (queued > taken && due[queued - 1] > ns) queued--; if (queued < answerEnd) answerEnd = 0; fault.deaf = true; endless = false; }
  // The domain goes off by itself (bits as in statusLost). Both words: its MCU is gone too. Every access to 0x18xxxxxx is a broken rule from here on.
  void dies(uint8_t words) { fault.statusLost = words; if (words == 3) { hush(); if (wifi.self) wifi.reset(wifi.self); } }
  void babble(bool on) { endless = on; endlessBytes = 0; }
  uint32_t bytesWaiting() const { return queued - taken; }

  // ---- the Bus ----
  uint32_t read(uint32_t pa)
  {
    pass(200); reads++; memoryRun = justNoted = false;
    if (pa & 3) { bad("register address not aligned", pa); return filler; }
    if (pa >> 24 == 0x18) { connUses++; return connRead(pa); }
    if (pa >> 12 == kBtif >> 12) return btifRead(pa);
    if (pa >> 12 == kCcifAck >> 12) { if (!block(pa) || !ccif(pa)) return ~0u; return word(pa); }
    if (pa != kStatus1 && pa != kStatus2) noted = false;                 // the two status words may be looked at between the line and the access
    switch (pa) {
      case kStatus1: return (filler & ~2u) | (status(0) ? 2 : 0);
      case kStatus2: return (filler & ~2u) | (status(1) ? 2 : 0);
      case kProtectState: {
        if (open() && !clockAsked && ++idlePolls > 2) bad("0x10001228 polled while switching on: bits 14 and 18 stay 1", pa);
        const uint32_t v = (answered() ? word(pa) : word(pa) & ~uint32_t(kProtectAll)) | kProtectSticky; if (asked == 1 && (v & 0x42000) == 0x42000) seen = 1; if (asked == 2 && v & 0x4000) seen = 2; return v; }
      case kProtect2State: if (!answered()) return word(pa) & ~uint32_t(kProtect2All); if (asked == 3 && word(pa) & kProtect2All) seen = 3; return word(pa);
      case kBtifState: return btifRuns() ? word(pa) : word(pa) | kBtifBit;
      case kDomain: case kSpmKey: case kReset: case kCcifState: case kRemapEmi: case kRemapPeri: case kCcifConfig: case kDrive: return word(pa);
      default: break;
    }
    if (pa < 0x10005300 || pa >= 0x10005500) bad("read of a register that is not on the list", pa);      // there: the pins' modes
    return word(pa);
  }

  void write(uint32_t pa, uint32_t v)
  {
    pass(200); writes++; memoryRun = justNoted = false;
    if (pa & 3) { bad("register address not aligned", pa); return; }
    host.did(kRegister, pa, v, word(pa));
    if (pa >> 24 == 0x18) { connUses++; return connWrite(pa, v); }
    if (pa >> 12 == kBtif >> 12) return btifWrite(pa, v);
    if (pa >> 12 == kCcifAck >> 12) { if (!block(pa) || !ccif(pa)) return; if (pa != kCcifAck || v != 0xff) bad("PCCIF4: another register or value", pa); return; }
    noted = false;
    const uint32_t old = word(pa);
    switch (pa) {
      case kDomain: domain(old, v); return;
      case kReset: resetWrite(old, v); return;
      case kSpmKey: if (old & 1) bad("SPM key written although bit 0 is 1", old); if (v != ((old & 0xfffe) | 0x0b160001)) bad("SPM key: value", v); put(pa, v); return;
      case kProtectSet: protect(kProtectState, v, 0x42000, 0x4000, fault.protectSilent); return;
      case kProtect2Set: protect(kProtect2State, v, 0x400, 0x400, fault.protect2Silent); return;
      case kProtectClear: case kProtect2Clear: {
        const bool first = pa == kProtectClear;
        if (first ? v != 0x42000 && v != 0x4000 : v != 0x400) bad("bus protection: other bits than named", v);
        if ((word(kDomain) & kDomainBits) != kDomainOn) bad("bus protection opened before the domain is on", word(kDomain));
        const uint32_t s = first ? uint32_t(kProtectState) : uint32_t(kProtect2State); if (first || !fault.protect2Stays) put(s, word(s) & ~v); asked = seen = 0; idlePolls = 0; return; }
      case kCcifOff: case kCcifOn:
        if (v != kCcifBit) bad("clock gate: other bits than bit 28", v);
        if (pa == kCcifOn) { forget(); if (fault.ccifStuck) return; }
        put(kCcifState, pa == kCcifOn ? word(kCcifState) & ~v : word(kCcifState) | v); return;
      case kBtifOff: case kBtifOn:
        if (v != kBtifBit) bad("clock gate: other bits than bit 31", v);
        if (pa == kBtifOn && fault.btifStuck) return;
        if (pa == kBtifOn) btifSince = ns;
        put(kBtifState, pa == kBtifOn ? word(kBtifState) & ~v : word(kBtifState) | v); return;
      case kRemapEmi: only(pa, old, v, 0xfffff); if ((v & 0xfffff) != kConn >> 16) bad("connsys' window to a stranger's memory", v); fenced = false; if (fault.remapEmiStuck) return; break;
      case kRemapPeri: only(pa, old, v, 0xfffff); if ((v & 0xfffff) != 0x1000) bad("connsys' second window", v); fenced = false; if (fault.remapPeriStuck) return; break;
      case kPins: only(pa, old, v, 0x77777770); break;
      case kPins2: only(pa, old, v, 0x77); break;
      case kDrive: only(pa, old, v, 0x3ffffff8); break;      // (v & 0xC000000F) | 0x9048: bit 3 is set too
      case kCcifConfig: if (v) bad("0x10001c14 takes only 0", v); break;
      default: bad("write to a register that is not on the list", pa); return;
    }
    put(pa, v);
  }

  // The serial link's data register, and nothing else, goes by single bytes (btif.dis 0xf124, 0xf3e4); a word there is counted as a broken rule in btifRead() and btifWrite().
  uint8_t readByte(uint32_t pa)
  {
    pass(200); reads++; memoryRun = justNoted = false;
    if (pa != kBtif) { bad("a single byte read from another register than the serial link's data", pa); return static_cast<uint8_t>(filler); }
    if (!btifClock(pa)) return 0xff;
    block(pa);
    if (endless) { if (++endlessBytes > 100000) { bad("serial link: noise is read without an end", endlessBytes); endless = false; } return 0x55; }
    if (!dataWaits()) { bad("serial link: data read when there are none", pa); return static_cast<uint8_t>(filler); }
    if (++taken == answerEnd) answerRead = true;
    return queue[taken - 1];
  }
  void writeByte(uint32_t pa, uint8_t v)
  {
    pass(200); writes++; memoryRun = justNoted = false;
    host.did(kRegister, pa, v, 0);
    if (pa != kBtif) { bad("a single byte written to another register than the serial link's data", pa); return; }
    if (!btifClock(pa)) return;
    block(pa); sent(v);
  }

  int32_t pmicRead(uint16_t adr)
  {
    pass(20000); pmicCalls++; memoryRun = justNoted = false;
    if (fault.pmicDead || pmicCalls == fault.pmicFailAt) return -1;
    const uint32_t i = at(adr);
    if (i == kPmicCount) { bad("PMIC read of a register that is not on the list", adr); return 0; }
    uint16_t v = pmic[i];
    if (adr == 0x1e8c) v = static_cast<uint16_t>((v & 0xf0ff) | fault.volt18);
    if (adr == 0x1c66) v = state(v, 0x1c58, vcn18Since, adr);
    if (adr == 0x1d2c) v = state(v, 0x1d1c, vcn33Since, adr);
    return v;
  }

  bool pmicWrite(uint16_t adr, uint16_t v)
  {
    pass(20000); pmicCalls++; memoryRun = justNoted = false;
    const uint32_t i = at(adr); const uint16_t old = i < kPmicCount ? pmic[i] : 0;
    host.did(kPmic, adr, v, old);
    bool good = false;
    switch (adr) {
      case 0x1c58: case 0x1d1c: good = v <= 1; break;
      case 0x1c5a: case 0x1d1e: good = v == 3; break;
      case 0x1c60: case 0x1d24: good = v == 2; break;
      case 0x1e28: good = !((v ^ old) & ~0x300) && (v & 0x300) == 0x100; break;
      default: break;
    }
    if (adr >= 0x1d88 && adr <= 0x1d96) bad("VCN28 written", adr); else if (!good) bad("PMIC write that is not on the list", uint32_t(adr) << 16 | v);
    if (fault.pmicDead) return false;
    const bool fails = pmicCalls == fault.pmicFailAt;
    if (!good || (fails && !fault.pmicFailedWriteLands) || adr == fault.pmicStuck) return !fails;
    if ((adr == 0x1c58 || adr == 0x1d1c) && (v ^ old) & 1) {
      if (!(v & 1) && ((word(kDomain) & 0xc) || status(0) || status(1))) bad("supply cut while the domain is on", adr);
      if (!(v & 1) && adr == 0x1c58 && pmic[at(0x1d1c)] & 1) bad("VCN18 cut before VCN33", adr);
      (adr == 0x1c58 ? vcn18Since : vcn33Since) = ns;
    }
    pmic[i] = v;
    return !fails;
  }

  uint32_t memRead(uint32_t pa)
  {
    pass(20); uint32_t *w = cell(pa); if (!w) return ~0u;
    if (!memoryFenced) bad("memory read back without a barrier after the writes", pa);
    uint32_t v = damaged(pa, *w);
    if (mcu) for (uint32_t i = 0; i < 4; i++) if (pa == kConn + kLogWord[i]) v = fault.logged[i];      // written by the firmware, not by us
    used();
    return v;
  }
  void memWrite(uint32_t pa, uint32_t v)
  {
    pass(20); uint32_t *w = cell(pa); if (!w) return;
    if ((mcu || !held()) && !(wifi.self && (pa >= kPool || pa - kConn >= 0x2e0000))) bad("memory written while the MCU may run", pa);
    if (pa >= kPool) poolWrites++;
    if (!memoryRun) { host.did(kMemory, pa, v, 0); memoryRun = true; }
    *w = damaged(pa, v); memoryFenced = false; used();
  }
  void barrier() { fenced = memoryFenced = true; }
  void delay(uint32_t us) { pass(uint64_t(us) * 1000); if (wifi.self) wifi.tick(wifi.self, ns, memoryFenced); (justNoted ? sleptForLog : slept) += us; justNoted = false; host.waits(); }
  uint64_t now() { pass(30); return ns / 1000; }
  void note(const char *format, ...) __attribute__((format(printf, 2, 3)))
  {
    __builtin_va_list a; __builtin_va_start(a, format); host.say(format, a); __builtin_va_end(a);
    lines++; noted = justNoted = true; notedAt = ns;
  }

private:
  enum : uint32_t { kProtectAll = 0x46000, kProtectSticky = 0x44000, kProtect2All = 0x400, kSlots = 256, kPmicCount = 13, kRoom = 4096, kBlocks = 16 };
  Host &host; const uint32_t filler;
  uint64_t ns = 1000000;

  // the table of the firmware's log at +0x58000: four rings, each after a head of 0x40 bytes whose second word says how far it is written
  static constexpr uint32_t kLogWord[4] = { 0x58044, 0x5c084, 0x6c0c4, 0x7c104 };
  void used() { if (++memoryUses == memoryCallAt) host.waits(); }
  bool justNoted = false;                                                // a line was the last thing on the Bus
  void pass(uint64_t n) { ns += n; }
  void bad(const char *what, uint32_t number) { if (!broken++) { firstBroken = what; brokenNumber = number; } }

  // ---- words of registers, found by address ----
  uint32_t keys[kSlots] = {}, values[kSlots] = {};
  uint32_t slot(uint32_t pa) { uint32_t i = (pa >> 2 ^ pa >> 11 ^ pa >> 17) % kSlots; while (keys[i] && keys[i] != pa) i = (i + 1) % kSlots; return i; }
  uint32_t word(uint32_t pa) { const uint32_t i = slot(pa); return keys[i] ? values[i] : filler; }
  void put(uint32_t pa, uint32_t v) { const uint32_t i = slot(pa); keys[i] = pa; values[i] = v; }
  // a read-modify-write may change only the named bits
  void only(uint32_t pa, uint32_t old, uint32_t v, uint32_t mask) { if ((old ^ v) & ~mask) bad("other bits changed than the named ones", pa); }

  // ---- PMIC ----
  uint16_t pmic[kPmicCount + 1] = {}; uint64_t vcn18Since = 0, vcn33Since = 0;
  static uint32_t at(uint16_t adr)
  {
    constexpr uint16_t all[kPmicCount] = { 0x1c58, 0x1c5a, 0x1c60, 0x1c66, 0x1d1c, 0x1d1e, 0x1d24, 0x1d2c, 0x1e28, 0x1e8c, 0x1d88, 0x1d96, 0x1e14 };      // the reads of check-plan/first-steps.tsv and the writes of STUDY 6.2
    uint32_t i = 0; while (i < kPmicCount && all[i] != adr) i++;
    return i;
  }
  // bit 15 follows the enable bit after the ramp (device tree: 270 us)
  uint16_t state(uint16_t v, uint16_t enable, uint64_t changed, uint16_t adr)
  {
    const bool up = pmic[at(enable)] & 1 && (foreign || ns - changed >= 270000) && adr != fault.pmicNoState;
    return static_cast<uint16_t>((v & 0x7fff) | (up ? 0x8000 : 0));
  }

  // ---- power domain ----
  bool wanted = false, foreign = false, came[2] = {}; uint64_t since = 0;
  uint32_t asked = 0, seen = 0, idlePolls = 0; uint64_t askedAt = 0;     // bus protection: step asked for, step whose answer was read
  bool answered() { return !asked || ns - askedAt >= uint64_t(fault.protectUs) * 1000; }
  // the two status words follow the two switches, the second a little later (times made up)
  bool status(uint32_t n)
  {
    const uint64_t us = (ns - since) / 1000;
    if (fault.statusLost >> n & 1) return false;
    if (wanted) { if (us >= fault.statusOnUs + (n ? 30u : 0u) && !(fault.statusNeverOn >> n & 1)) came[n] = true; return came[n]; }
    if (came[n] && us >= fault.statusOffUs + (n ? 20u : 0u) && !(fault.statusNeverOff >> n & 1)) came[n] = false;
    return came[n];
  }
  bool open() { return (word(kDomain) & kDomainBits) == kDomainOn && status(0) && status(1) && !(word(kProtectState) & kProtectAll) && !(word(kProtect2State) & kProtect2All); }
  void domain(uint32_t old, uint32_t v)
  {
    only(kDomain, old, v, kDomainBits);
    const uint32_t from = old & kDomainBits, to = v & kDomainBits;
    status(0); status(1);
    if (from != to) {
      // on: 12 16 1e | 0e 0c 0d; off: 0d 0f 0e 1e 1a 12; taken back before the domain was used: 0c 0e, 1e 16 12
      static constexpr uint8_t good[][2] = { { 0x12, 0x16 }, { 0x16, 0x1e }, { 0x1e, 0x0e }, { 0x0e, 0x0c }, { 0x0c, 0x0d }, { 0x0d, 0x0f }, { 0x0f, 0x0e }, { 0x0e, 0x1e }, { 0x1e, 0x1a }, { 0x1a, 0x12 }, { 0x0c, 0x0e }, { 0x1e, 0x16 }, { 0x16, 0x12 } };
      bool known = false; for (auto &g : good) known |= g[0] == from && g[1] == to;
      if (!known) bad("power domain switched in the wrong order", from << 8 | to);
      if (from == 0x12) {
        if (!((state(0, 0x1c58, vcn18Since, 0xffff) & 0x8000) && (state(0, 0x1d1c, vcn33Since, 0xffff) & 0x8000))) bad("domain switched on without its supplies", v);
        if (!fenced) bad("no barrier between the windows and the domain", v);
      }
      if (from == 0x1e && to == 0x0e && !(status(0) && status(1) && ns - since >= (fault.statusOnUs + 130ull) * 1000)) bad("domain: did not wait for both status words and 100 us", v);
      if (from == 0x0d) {
        if (seen != 3 && (status(0) || status(1))) bad("domain switched off before the bus protection answered", seen);
        if (!held() && holdTries < 2) bad("domain switched off with the reset released", word(kReset));
      }
      const bool want = (to & 0xc) == 0xc; if (want != wanted) { wanted = want; since = ns; }
      if (to == kDomainOff || to == kDomainOn) { mcu = false; clockAsked = spiSince = 0; chipReads = 0; clockChecked = false; if (to == kDomainOff) foreign = false; if (to == kDomainOff && !keepsRegisters) loseRegisters(); }
    }
    put(kDomain, v);
  }
  void protect(uint32_t s, uint32_t v, uint32_t first, uint32_t second, uint32_t silent)
  {
    if (v != first && v != second) bad("bus protection: other bits than named", v);
    const uint32_t step = s == kProtect2State ? 3 : v == 0x42000 ? 1 : 2;
    if (step != 1 && seen != step - 1 && (status(0) || status(1))) bad("bus protection: did not wait for the step before", step);
    if (step == 1 && !held() && holdTries < 2) bad("bus protection asked for with the reset released", word(kReset));
    asked = step; askedAt = ns; put(s, word(s) | (v & ~silent)); if (v & silent) put(s, word(s) & ~(v & silent)); idlePolls = 0;
  }
  void loseRegisters() { for (uint32_t i = 0; i < kSlots; i++) if (keys[i] >> 24 == 0x18) values[i] = filler; }

  // ---- reset and MCU ----
  bool mcu = false, fenced = false, memoryFenced = true, memoryRun = false; uint64_t released = 0; uint32_t holdTries = 0;      // tries to hold the reset since it was let go
  void resetWrite(uint32_t old, uint32_t v)
  {
    if (v >> 24 != 0x88) { bad("0x10007018 without its key", v); return; }
    if ((old ^ v) & 0xffffff & ~uint32_t(kHeld)) bad("0x10007018: another bit than 12 changed", v);
    if (old & kHeld && !(v & kHeld)) {
      if (!open()) bad("reset released while the domain is off", v);
      const uint32_t *want = host.expected(); const uint32_t *have = host.connMemory(); uint32_t wrong = 0;
      if (!want) bad("reset released where it must stay held", v);
      else for (uint32_t i = 0; i < kConnBytes / 4; i++) if (want[i] != have[i]) { wrong++; bad("reset released before the memory is right, at", kConn + i * 4); break; }
      if (!memoryFenced) bad("reset released without a barrier after the copy", v);
      const bool set = word(kEntryBt) == 0xf0170000 && word(kEntryWifi) == 0xf02a0000 && (word(kRemapEmi) & 0xfffff) == kConn >> 16 && (word(kRemapPeri) & 0xfffff) == 0x1000
        && word(kEmiMode) & 1 && !(word(kCrystal) & 0x80) && word(kAdieType) & 0x100 && word(kBusTimeout) == 0x90000002 && (word(kSleepDelay) >> 16 & 0xf) == 4;
      if (!set) bad("reset released before entry addresses, windows and settings are right", word(kEntryWifi));
      mcu = want && !wrong && set && open(); released = ns; readyReads = readyPolls = 0; readyLast = 0; readySeen = false;
      queued = taken = got = 0; endless = false; woken = false; wakeLow = 0; pulses = 0; pulseAt = 0; queryOut = answerRead = false; answerEnd = 0;
    }
    if (v & kHeld) holdTries++; else holdTries = 0;
    if (v & kHeld && !(old & kHeld) && wifi.self && wifi.busy(wifi.self)) bad("radio switched off while the Wi-Fi core's DMA is on", v);
    if (v & kHeld && !(old & kHeld) && fault.resetStuck) return;
    if (v & kHeld) { mcu = false; if (wifi.self && !(old & kHeld)) wifi.reset(wifi.self); }
    put(kReset, v);
  }
  uint64_t readyLast = 0; bool readySeen = false;
  // While it is waited for: 41 looks, 5.5 ms apart (D9), and one more right after them for the log. Once it was seen: as often as one likes.
  uint32_t readyWord()
  {
    if (ready()) readySeen = true;
    if (readySeen) return fault.readyGone || !ready() ? filler : 0x1d1e;
    readyReads++; if (!readyLast || ns - readyLast >= 5000000) readyPolls++;
    if (readyPolls > 41) bad("0x18002600 polled more than 41 times", readyPolls);
    if (readyReads - readyPolls > 1) bad("0x18002600 read without the wait in between", readyReads);
    readyLast = ns; return filler;
  }
  bool ready() { return mcu && !fault.neverReady && word(kWakeMcu) & 0x80 && ns - released >= uint64_t(fault.readyUs) * 1000; }

  // ---- a line in the log before each new block of 4 KB, then 20 ms ----
  uint32_t blocks[kBlocks] = {}, blockCount = 0; bool noted = false; uint64_t notedAt = 0;
  void forget() { blockCount = 0; }
  bool block(uint32_t pa)
  {
    const uint32_t b = pa >> 12; bool known = false;
    for (uint32_t i = 0; i < blockCount; i++) known |= blocks[i] == b;
    if (!known) {
      host.firstTouch(pa);
      if (!noted || ns - notedAt < 20000000) bad("no line in the log, or no 20 ms, before the first access to a block", pa);
      if (blockCount < kBlocks) blocks[blockCount++] = b;
    }
    noted = false;
    return true;
  }
  bool ccif(uint32_t pa) { if (!(word(kCcifState) & kCcifBit)) return true; bad("PCCIF4 touched without its clock", pa); return false; }

  // ---- connsys' registers ----
  uint64_t clockAsked = 0, spiSince = 0, spiOn = 0; uint32_t chipReads = 0; bool clockChecked = false;
  bool connOpen(uint32_t pa)
  {
    if (foreign) { bad("connsys touched although the domain is not ours", pa); return false; }
    if (!open()) { bad("connsys touched with the domain off or its bus protection on", pa); return false; }
    block(pa);
    if (!clockChecked && pa != kClockCheck) { bad("connsys touched before the clock check", pa); clockChecked = true; }
    return true;
  }
  // the idle time counts from the first look at the state, so that the 20 ms for the log in front of it do not hide it
  bool spiBusy() const { return fault.spiNeverIdle || ns - spiOn < fault.spiIdleUs * 1000ull; }
  uint32_t connRead(uint32_t pa)
  {
    if (!connOpen(pa)) return ~0u;
    if (uint32_t v = 0; wifi.self && mcu) { wifi.tick(wifi.self, ns, memoryFenced); if (wifi.read(wifi.self, pa, v)) return pa == kClockCheck ? v | 0x30000 : v; }
    switch (pa) {
      case kClockCheck: { const bool in = clockAsked && ns - clockAsked >= 200000; if (in && fault.clockCheck == 0x30000) clockChecked = true; return (filler & ~0x30000u) | (in ? fault.clockCheck : 0); }
      case kChipId: return ++chipReads < fault.chipAt ? 0 : fault.chip;
      case kConfigId: return (filler & ~0xfu) | fault.config;
      case kHwId: return (filler & 0xffff0000) | fault.hw;
      case kFwId: return (filler & 0xffff0000) | fault.fw;
      case kSpiState: if (!spiOn) spiOn = ns; return (filler & ~0x21u) | (spiBusy() ? 1 : 0) | (spiSince && (fault.spiNeverReads || ns - spiSince < fault.spiAnswerUs * 1000ull) ? 0x20 : 0);
      case kSpiData:
        if (!spiSince || ns - spiSince < fault.spiAnswerUs * 1000ull || fault.spiNeverReads) { bad("A-die answer read too early", pa); return filler; }
        return fault.adie << 16 | (filler & 0xffff);
      case kReadyWord: return readyWord();
      case kMcuState: if (!mcu) bad("0x1800216c read although the MCU does not run", pa); return fault.mcuState;
      case kCounter: counterReads++; return 0x00012340 + counterReads * 4;
      case kWakeMcu: case kEmiMode: case kCrystal: case kAdieOn: case kAdieType: case kEntryBt: case kEntryWifi: case kBusTimeout: case kSleepDelay: return word(pa);
      default: bad("connsys register that is not on the list", pa); return filler;
    }
  }
  void connWrite(uint32_t pa, uint32_t v)
  {
    if (!connOpen(pa)) return;
    if (wifi.self && mcu) { wifi.tick(wifi.self, ns, memoryFenced); if (wifi.write(wifi.self, pa, v)) return; }
    const uint32_t old = word(pa);
    switch (pa) {
      case kClockCheck: if (v != 0x30000) bad("clock check: value", v); clockAsked = ns; return;
      case kEmiMode: case kAdieOn: only(pa, old, v, 1); if (pa == kEmiMode && !(v & 1)) bad("0x180c1168 bit 0 cleared", v); if (pa == kAdieOn && v & 1) spiOn = spiSince = 0; break;
      case kCrystal: only(pa, old, v, 0x80); if (v & 0x80) bad("0x180c1240 bit 7 set", v); break;
      case kAdieType: only(pa, old, v, 0x100); if (!(v & 0x100)) bad("0x180c1130 bit 8 cleared", v); break;
      case kWakeMcu: only(pa, old, v, 0x80); break;
      case kSleepDelay: only(pa, old, v, 0xf0000); break;
      case kEntryBt: if (v != 0xf0170000) bad("entry address", v); break;
      case kEntryWifi: if (v != 0xf02a0000) bad("entry address", v); break;
      case kBusTimeout: if (v != 0x90000002) bad("bus time-out", v); break;
      case kSpiAddress: if (v != 0xb024) bad("A-die register", v); break;
      case kSpiGo:
        if (v || word(kSpiAddress) != 0xb024 || !(word(kEmiMode) & 1) || word(kCrystal) & 0x80 || !(word(kAdieOn) & 1)) bad("A-die read started without its preparation", v);
        if (spiBusy()) bad("A-die read started while the SPI is busy", v);
        spiSince = ns; return;
      default: bad("connsys register that is not on the list", pa); return;
    }
    put(pa, v);
  }

  // ---- the serial link: a UART whose other end is the MCU ----
  bool woken = false; uint64_t wakeLow = 0, pulseAt = 0, txFree = 0; uint32_t txBytes = 0;
  // The last command was the query; where its answer ends in the queue (0: there is none that counts); it was read. An answer behind more than 16 other frames, or later
  // than 2 s, does not count (contract, stage 3): the driver has given up by then and may drop it unread.
  bool queryOut = false, answerRead = false; uint32_t answerEnd = 0;
  bool unanswered() const { return queryOut && !answerRead; }
  void answerQueued(uint64_t asked, uint32_t before) { if (queryOut && before <= 16 && due[queued - 1] - asked <= 2000000000) answerEnd = queued; }
  // +0x64. The vendor leaves it alone before the first command and pulses it for an MCU that sleeps (opfunc_pwr_sv 0x2cc54), which answers 02 03 02 00 00 03.
  // Ours: once, after a query without an answer, and nowhere else.
  void wake(uint32_t old, uint32_t v)
  {
    if (!unanswered()) bad("serial link: +0x64 written although no query is without its answer", v);
    if (pulses) bad("serial link: a second pulse", pulses);
    if (!(v & 1)) { if (!wakeLow || old & 1) wakeLow = ns; return; }
    if (!wakeLow || ns - wakeLow < 128000) { bad("serial link: the pulse is shorter than 128 us", v); return; }      // btif.txt: low for 128-160 us
    pulses++; pulseAt = ns; woken = true;
    static constexpr uint8_t event[] = { 0x02, 0x03, 0x02, 0x00, 0x00, 0x03 };
    if (mcu && !fault.deaf) { queueFrame(4, event, sizeof event, ns + uint64_t(fault.answerUs) * 1000); }
  }
  uint8_t frame[2048] = {}; uint32_t got = 0;
  uint8_t large[1025] = {}, queue[kRoom] = {}; uint64_t due[kRoom] = {}; uint32_t queued = 0, taken = 0;
  uint64_t btifSince = 0; bool endless = false; uint32_t endlessBytes = 0;
  bool btifRuns() { return !(word(kBtifState) & kBtifBit) && ns - btifSince >= fault.btifUs * 1000ull; }
  bool btifClock(uint32_t pa) { if (btifRuns()) return true; bad("serial link touched without its clock", pa); return false; }
  bool dataWaits() { return endless || (taken < queued && ns >= due[taken]); }
  uint32_t btifRead(uint32_t pa)
  {
    if (!btifClock(pa)) return ~0u;
    block(pa);
    switch (pa - kBtif) {
      case 0x00: bad("serial link: the data register read by a word", pa); return filler;
      case 0x14: return (filler & ~0x41u) | (ns >= txFree && txBytes < fault.txEmptyFor ? 0x40 : 0) | (dataWaits() ? 1 : 0);
      case 0x04: case 0x08: case 0x0c: case 0x4c: case 0x60: case 0x64: case 0x6c: return word(pa);
      default: bad("serial link: register that is not on the list", pa); return filler;
    }
  }
  void btifWrite(uint32_t pa, uint32_t v)
  {
    if (!btifClock(pa)) return;
    block(pa);
    switch (pa - kBtif) {
      case 0x00: bad("serial link: the data register written by a word", v); return;
      // btif.txt: all but 0x00, 0x0c and the first write of 0x60 are read-modify-writes of the named bits. The vendor clears the two bits one after the
      // other, so only setting one is wrong; sent() wants both clear.
      case 0x04: only(pa, word(pa), v, 3); if (v & 3 & ~word(pa)) bad("serial link: interrupts switched on", v); break;
      case 0x4c: only(pa, word(pa), v, 7); if (v & 3 & ~word(pa)) bad("serial link: DMA switched on", v); break;
      case 0x64: only(pa, word(pa), v, 1); wake(word(pa), v); break;
      case 0x08: only(pa, word(pa), v, 6); break;
      case 0x6c: only(pa, word(pa), v, 1); break;
      case 0x0c: case 0x60: break;
      default: bad("serial link: register that is not on the list", pa); return;
    }
    put(pa, v);
  }
  void sent(uint8_t v)
  {
    if (ns < txFree || txBytes >= fault.txEmptyFor) bad("serial link: sent while the transmitter is not empty", txBytes);
    if (word(kBtif + 0x60) != 0x18 || !(word(kBtif + 0x4c) & 4) || word(kBtif + 0x4c) & 3 || word(kBtif + 0x04) & 3 || !(word(kBtif + 0x6c) & 1) || word(kBtif + 0x0c) || word(kBtif + 0x08) & 6) bad("serial link: used before it is set up", word(kBtif + 0x60));
    if (pulseAt && ns - pulseAt < 20000000) bad("serial link: sent less than 20 ms after the pulse", txBytes);
    if (!ready()) bad("serial link: sent before the MCU is ready", txBytes);
    txBytes++; txFree = ns + 3000;                                       // made up
    if (got >= sizeof frame) { bad("serial link: frame without an end", got); got = 0; }
    frame[got++] = v;
    if (got == 1 && frame[0] != 0x80) { bad("frame does not begin with 0x80", v); got = 0; return; }
    if (got < 4) return;
    const uint32_t n = uint32_t(frame[1] & 0xf) << 8 | frame[2];
    if (got == 4 && (frame[1] >> 4 != 4 || frame[3] || !n || n > 64)) { bad("frame header", uint32_t(frame[1]) << 16 | uint32_t(frame[2]) << 8 | frame[3]); got = 0; return; }
    if (got < n + 6) return;
    if (frame[n + 4] || frame[n + 5]) bad("frame does not end with two zeros", got);
    host.command(frame, got); got = 0;
    reply(frame + 4, n);
  }

  void queueBytes(const uint8_t *p, uint32_t n, uint64_t when)       // one after the other: what was said before is on the line before
  {
    if (queued > taken && when < due[queued - 1] + 1000) when = due[queued - 1] + 1000;
    if (n > kRoom - queued) bad("the model's queue is too small", n);
    for (uint32_t i = 0; i < n && queued < kRoom; i++) { queue[queued] = p[i]; due[queued++] = when + i * 1000; }
  }
  void queueFrame(uint8_t type, const uint8_t *p, uint32_t n, uint64_t when, uint32_t gapAfter = 0, uint64_t gap = 0)
  {
    const uint8_t head[4] = { 0x80, static_cast<uint8_t>(type << 4 | n >> 8), static_cast<uint8_t>(n), 0 }, tail[2] = {}; const uint32_t start = queued;
    queueBytes(head, 4, when); queueBytes(p, n, when + 4000); queueBytes(tail, 2, when + (4 + n) * uint64_t(1000));
    if (gap) for (uint32_t i = start + gapAfter; i < queued; i++) due[i] += gap;
  }
  void reply(const uint8_t *c, uint32_t n)
  {
    const uint32_t number = commands++; const Trick t = number >= fault.trickAt && number - fault.trickAt < fault.trickFor ? fault.trick : kNoTrick;
    if (taken == queued) taken = queued = 0;
    queryOut = c[1] == 4; answerRead = false; answerEnd = 0; const uint64_t sentAt = ns;
    if (fault.deaf || (fault.asleep && !woken)) return;
    if (n < 5 || c[0] != 1 || uint32_t(c[2] | c[3] << 8) + 4 != n) { bad("command header", n); return; }
    if (c[1] == 3 || (c[1] == 4 && c[2] != 1)) { bad("forbidden command (sleep, set STP)", uint32_t(c[1]) << 8 | c[4]); return; }
    // wmt-commands.tsv 2, 8, 10, 12 and STUDY section 3 for 13
    uint8_t a[16] = { 2, c[1], 1, 0, 0 }; uint32_t size = 5; uint64_t when = ns + uint64_t(fault.answerUs) * 1000;
    switch (c[1]) {
      case 0x04: { const uint8_t tail[5] = { 4, 0x11, 0, 0, 0 }; for (uint32_t i = 0; i < 5; i++) a[5 + i] = tail[i]; a[2] = 6; size = 10; break; }
      case 0x02: case 0x10: break;
      case 0x14: a[5] = c[4]; a[2] = 2; size = 6; when = ns + uint64_t(fault.calibrationUs) * 1000; break;
      case 0x05: a[5] = 2; a[2] = 2; size = 6; break;
      default: bad("unknown command", c[1]); return;
    }
    if (number >= fault.slowAt && number - fault.slowAt < fault.slowFor) when = ns + uint64_t(fault.slowUs) * 1000;
    const uint32_t before = fault.unaskedAt == 0xffffffff || fault.unaskedAt == number ? fault.unasked : 0;
    for (uint32_t i = 0; i < before; i++) {
      // an event of the firmware; a single byte; the command itself sent back; an event about something else
      static constexpr uint8_t event[] = { 0x02, 0x03, 0x02, 0x00, 0x00, 0x03 }, other[] = { 0x02, 0x55, 0x01, 0x00, 0x00 };
      if (i % 4 == 0) queueFrame(4, event, sizeof event, when); else if (i % 4 == 1) queueFrame(4, event, 1, when); else if (i % 4 == 2) queueFrame(4, c, n, when); else queueFrame(4, other, sizeof other, when);
    }
    static constexpr uint8_t junk[] = { 0x00, 0x00, 0xff, 0x02, 0x04, 0x7f, 0x55 }, stranger[] = { 0x02, 0x04, 0x80, 0x40, 0x05, 0x00, 0x02 };
    switch (t) {
      case kSilent: return;
      case kEndless: endless = true; return;
      case kNoStatus: a[2] = 0; size = 4; break;
      // a lone 0x80; type 4 with bit 7; length 0; length 2000; a header that breaks off
      case kStray: { static constexpr uint8_t s[] = { 0x80, 0x80, 0xc1, 0x05, 0x00, 0x80, 0x40, 0x00, 0x00, 0x80, 0x47, 0xd0, 0x00, 0x80, 0x10 }; queueBytes(s, sizeof s, when); when += 100000; break; }
      case kLongForeign: { for (uint32_t i = 0; i < 1000; i++) large[i] = static_cast<uint8_t>(i); queueFrame(1, large, 1000, when); when += 1100000; break; }      // holds 0x80 and more that looks like a frame
      case kSumHeader: queueFrame(4, a, size, when); queue[queued - size - 3] = static_cast<uint8_t>(0x80 + 0x40 + size); answerQueued(sentAt, before); return;
      case kOddHeader: queueFrame(4, a, size, when); queue[queued - size - 3] = 0x33; when += 100000; break;      // not taken; the same again with 0 follows
      case kFull: case kOverFull: { const uint32_t n = t == kFull ? 1024 : 1025; for (uint32_t i = 0; i < n; i++) large[i] = i < size ? a[i] : 0; large[2] = (n - 4) & 0xff; large[3] = (n - 4) >> 8; queueFrame(4, large, n, when); if (t == kFull) answerQueued(sentAt, before); return; }
      case kWrongOp: a[1] ^= 0x20; break;
      case kNotAnEvent: a[0] = 1; break;
      case kBadStatus: a[4] = 1; break;
      case kBadLength: a[2] = static_cast<uint8_t>(a[2] + 9); break;     // says more than the frame holds
      case kOtherTail: if (size > 5) a[size - 1] ^= 0x5a; break;
      case kNoise: queueBytes(junk, sizeof junk, when); when += 100000; break;
      case kForeign: queueFrame(1, stranger, sizeof stranger, when); queueFrame(6, stranger, 1, when + 50000); when += 100000; break;      // its payload looks like the start of a frame. Not type 5: that is the text of a crash
      case kSplit: queueFrame(4, a, size, when, 6, 200000000); answerQueued(sentAt, before); return;    // 200 ms in the middle
      case kCutShort: queueFrame(4, a, size, when); queued -= 4; return;
      case kTooLong: {
        static constexpr uint32_t kLong = 1500; const uint8_t head[4] = { 0x80, 4 << 4 | kLong >> 8, kLong & 0xff, 0 }, zero = 0;
        a[2] = (kLong - 4) & 0xff; a[3] = (kLong - 4) >> 8; queueBytes(head, 4, when); queueBytes(a, 5, when + 4000);
        for (uint32_t i = 5; i < kLong + 2; i++) queueBytes(&zero, 1, when + 4000 + i * 1000);
        return; }
      default: break;
    }
    queueFrame(4, a, size, when);
    if (t != kWrongOp && t != kNotAnEvent) answerQueued(sentAt, before);
  }

  // ---- the two ranges of memory ----
  uint32_t *cell(uint32_t pa)
  {
    const bool conn = pa >= kConn && pa - kConn < kConnBytes, pool = pa >= kPool && pa - kPool < kPoolBytes;
    if (pa & 3 || (!conn && !pool)) { bad("memory outside the two ranges, or not aligned", pa); return nullptr; }
    uint32_t offset = ((pa - (conn ? uint32_t(kConn) : uint32_t(kPool))) & ~fault.addressLow) | fault.addressHigh;
    if (offset >= (conn ? uint32_t(kConnBytes) : uint32_t(kPoolBytes))) offset &= 0x3fffff;
    return (conn ? host.connMemory() : host.poolMemory()) + offset / 4;
  }
  uint32_t damaged(uint32_t pa, uint32_t v) const { return !fault.memoryAt || fault.memoryAt == pa ? (v | fault.memoryOr) & fault.memoryAnd : v; }
};
}
#endif
