// SPDX-License-Identifier: BSD-2-Clause-Patent
// The MT6789's radio part ("connsys"): supplies, power domain, reset, its processor's code in memory, the serial link to it (BTIF) and the first
// commands ("WMT"). It ends where the Wi-Fi core begins (T30Wlan.h, which reaches it only through core() and setCore() here): nothing here sends a frame,
// there is no Bluetooth. The processor's own calibration may radiate for a moment.
// Addresses, values and order: work/wifi/power/sequence-on.tsv, sequence-off.tsv, first-probe-adie-id.tsv, btif.txt (the tablet's own modules, run in
// an emulator), with the corrections of work/wifi/STUDY.md sections 3 and 6; the switching of the domain also from mtk-scpsys's listing. Code is ours.
// The hardware is behind Bus, so that the same code runs against a model of the chip on a computer (drivers/tests/t30conn-host.cpp).
//   Bus: uint32_t read(pa); void write(pa, v); int32_t pmicRead(adr); bool pmicWrite(adr, v); uint32_t memRead(pa); void memWrite(pa, v);
//        uint8_t readByte(pa); void writeByte(pa, v) (the serial link's data register); void barrier(); void delay(us); uint64_t now() in us; void note(format, ...)
// Rules: every wait ends. An access to 0x18xxxxxx with the domain off or its bus closed stops the whole chip, so only get() and put() reach the bus
// and they refuse it. VCN28 is never written (the preloader has it on, others use it). Of the watchdog's block only bit 12 of 0x10007018 changes.
// A PMIC write goes through pmicSet() and its list. Whatever goes wrong, off() runs. If the bus does not close, the domain and the supplies stay on
// and nothing is started again until an off() works.
// ONE LOCK: the shell holds one lock around every public function, and its restart hook takes the same lock before off(). Two calls at a time would touch
// connsys while the other one switches it off. `busy` is only the net below that: a call that comes in while another is at work is refused and does not touch the Bus, not even for a line in the log (refusedCalls() counts them).
// stop() is the one function to call without the lock: what is at work then ends at its next wait and goes the way off. Restart hook: stop(), lock, off().
// An object holds a buffer of 1 KB: not for the stack.
#ifndef T30_CONN_H
#define T30_CONN_H
#include "T30ConnFw.h"

namespace t30conn {
static constexpr uint32_t kConnBase = 0x7D000000, kConnSize = 0x500000;      // the processor's memory; the chip sees it at 0xF0000000
static constexpr uint32_t kPoolBase = 0xBF000000, kPoolSize = 0x600000;      // for the rings and buffers of the Wi-Fi core, later
static_assert(kConnSize == kFwConnBytes);

enum : uint32_t {
  // always-on blocks
  kPins = 0x10005460, kPins2 = 0x10005470, kDrive = 0x11ea0010,        // GPIO 177-185 to the radio chip ("A-die")
  kPinsMask = 0x77777770, kPinsOn = 0x11111110, kPins2Mask = 0x77, kPins2On = 0x11, kDriveKeep = 0xC000000F, kDriveOn = 0x9048,
  kReset = 0x10007018, kResetKey = 0x88000000, kResetBit = 1u << 12,
  kSpmKey = 0x10006000, kDomain = 0x10006304, kStatus = 0x1000616c, kStatus2 = 0x10006170, kConnBit = 1u << 1,
  kPwrReset = 1u << 0, kPwrIso = 1u << 1, kPwrOn = 1u << 2, kPwrOn2 = 1u << 3, kPwrClockOff = 1u << 4,
  kProtectSet = 0x100012a0, kProtectClear = 0x100012a4, kProtectState = 0x10001228,
  kProtect2Set = 0x100012a8, kProtect2Clear = 0x100012ac, kProtect2State = 0x10001258,
  kRemapEmi = 0x10001380, kRemapPeri = 0x10001388, kRemapMask = 0xfffff,      // where the chip's 0xF0000000 and its way to our registers go, in 64 KB
  kCcifStop = 0x100010c0, kCcifRun = 0x100010c4, kCcifState = 0x100010c8, kCcifBit = 1u << 28,      // clock of the mailbox to the modem; state 0: on
  kBtifStop = 0x10001080, kBtifRun = 0x10001084, kBtifState = 0x10001090, kBtifBit = 1u << 31,
  kMailbox = 0x10001C14, kMailboxAck = 0x1024c014,
  // connsys, only with the domain on
  kHostClock = 0x18007000, kHostFlags = 0x1800701c, kHostRunning = 1u << 7, kProgram = 0x18007104, kMcuState = 0x1800216c,
  kHwVersion = 0x18002000, kFwVersion = 0x18002004, kBusLimit = 0x18002440, kBtEntry = 0x18002504, kWifiEntry = 0x18002508, kReady = 0x18002600,
  kChipId = 0x180b1010, kChipConfig = 0x180b101c,
  kMemoryDelay = 0x180c0284, kAdieType = 0x180c1130, kEmiAccess = 0x180c1168, kCrystal = 0x180c1240, kSpiClock = 0x180c1500,
  kSpiState = 0x180c6000, kSpiAddress = 0x180c6050, kSpiData = 0x180c6054, kSpiRead = 0x180c6058,
  // the serial link: like a UART, registers 4 bytes apart
  kBtif = 0x1100c000, kBtifHasData = 1u << 0, kBtifSent = 1u << 6,      // in +0x14; hal_btif_is_tx_complete 0xfc64-0xfc80 reads the same two
  // expected values
  kIdChip = 0x100C0000, kIdVersion = 0x8a00, kIdAdie = 0x6631, kReadyValue = 0x1D1E,
};
enum : uint16_t {      // PMIC
  kVcn18 = 0x1c58, kVcn18Op = 0x1c5a, kVcn18Cfg = 0x1c60, kVcn18State = 0x1c66, kVcn18Volt = 0x1e8c,      // the voltage field: STUDY.md section 3; the tablet's regulator module knows VCN18 only as fixed
  kVcn33 = 0x1d1c, kVcn33Op = 0x1d1e, kVcn33Cfg = 0x1d24, kVcn33State = 0x1d2c, kVcn33Volt = 0x1e28,
  kVcn28 = 0x1d88, kVcn28State = 0x1d96,      // read only
};

enum class Fault : uint8_t { None, Pmic, Supply18Volt, SupplyReadback, AlreadyOn, OffFailed, DomainOn, Clock, ChipId, Adie, File, Copy, NotReady, SerialSend, SerialReceive, Answer, Memory, Stopped, Crashed };
static inline const char *name(Fault f)
{
  constexpr const char *n[] = { "none", "PMIC access", "VCN18 is not set to 1.8 V", "a supply does not read back", "the domain was already on", "switching off failed", "the domain does not come on",
    "a clock is missing", "chip id", "A-die id", "firmware file", "memory copy differs", "the processor is not ready", "serial send", "serial receive", "answer", "memory", "stopped from outside", "the firmware has crashed" };
  static_assert(sizeof(n) / sizeof(*n) == size_t(Fault::Crashed) + 1);
  return size_t(f) < sizeof(n) / sizeof(*n) ? n[size_t(f)] : "?";
}

struct Look {
  uint32_t status, status2, domain, reset, protect, protect2, ccif, btif, remapEmi, remapPeri, pins, pins2, drive, spm;
  int32_t vcn18, vcn18State, vcn18Volt, vcn33, vcn33State, vcn33Volt, vcn28, vcn28State;      // -1: not read
  bool domainOff() const { return ((status | status2) & kConnBit) == 0; }
  bool resetHeld() const { return (reset & kResetBit) != 0; }
  bool volt18() const { return vcn18Volt >= 0 && (vcn18Volt & 0xf00) == 0xC00; }
};
struct Ids { uint32_t chip, config, hw, fw, adie; };
struct Files { const uint8_t *mcu, *bt, *wifi; size_t mcuSize, btSize, wifiSize; };

// The commands after the start (STUDY.md section 6): 01, command, length (2 bytes), data. The answer: 02, command, length, state (0 = good), data.
// want: the vendor's answer from the state on (power/wmt-commands.tsv); a difference after the state is only noted.
// Limits: the vendor's wmt_ctrl_rx (0x27d58, 0x27e6c-0x27fe8) waits 4 times 500 ms, and about 4 s more (0x28254) when bytes are under way. The calibration gets both.
// The last byte of the FM command: the vendor fills it in while it runs (0x3de00-0x3de28); 2 is STUDY.md section 3's value, where it comes from was not traced.
// needed: without a good answer the start has failed. The others are only noted, as the vendor does with its scripts (0x3dcd0-0x3dd04).
struct Command { const char *what; uint8_t bytes, send[8], wantBytes, want[6]; uint32_t limitMs; bool needed; };
static constexpr Command kCommands[] = {
  { "query of the serial format", 5, { 0x01, 0x04, 0x01, 0x00, 0x04 }, 6, { 0x00, 0x04, 0x11, 0x00, 0x00, 0x00 }, 2000, true },
  { "Bluetooth power loop", 8, { 0x01, 0x02, 0x04, 0x00, 0x10, 0x03, 0xc0, 0x0e }, 1, { 0x00 }, 2000, false },
  { "radio calibration", 5, { 0x01, 0x14, 0x01, 0x00, 0x01 }, 2, { 0x00, 0x01 }, 6000, true },
  { "sharing 1e", 8, { 0x01, 0x10, 0x04, 0x00, 0x1e, 0x00, 0x00, 0x00 }, 1, { 0x00 }, 2000, false },
  { "sharing 1f", 8, { 0x01, 0x10, 0x04, 0x00, 0x1f, 0x00, 0x00, 0x00 }, 1, { 0x00 }, 2000, false },
  { "sharing 20", 8, { 0x01, 0x10, 0x04, 0x00, 0x20, 0x00, 0x00, 0x00 }, 1, { 0x00 }, 2000, false },
  { "FM settings", 6, { 0x01, 0x05, 0x02, 0x00, 0x02, 0x02 }, 2, { 0x00, 0x02 }, 2000, false },
};
// A state of the calibration other than 0 ends the start: our choice, the vendor takes any (0x342f8-0x34300).
static constexpr uint32_t kQuery = 0, kCalibration = 2;      // their places in the list

// The table of the firmware's own log at +0x58000, which the vendor fills before every start (connsys_dedicated_log_path_apsoc_init, run in the emulator):
// four rings (offset from the table, size), 1 = the host is there, the mark "EMIFWLOG". The rings' own words are 0. The mcu file holds the address 0xF0058000 once.
struct Word { uint32_t at, value; };
static constexpr Word kLogTable[] = { { 0x58000, 0x40 }, { 0x58004, 0x4000 }, { 0x58008, 0x4080 }, { 0x5800c, 0x10000 }, { 0x58010, 0x140c0 }, { 0x58014, 0x10000 }, { 0x58018, 0x24100 }, { 0x5801c, 0x8000 },
                                      { 0x58020, 1 }, { 0x58038, 0x46494d45 }, { 0x5803c, 0x474f4c57 } };
static constexpr uint32_t kLogWritten[] = { 0x58044, 0x5c084, 0x6c0c4, 0x7c104 };      // how far the firmware has written, in each ring

// What a running processor shows. answers: to the query of the serial format, the only real sign of life. ready: 0x1D1E, written once at the start. program: two looks at the program counter. waiting: bytes that lay in the serial link, first: the first 16.
struct Alive { bool answers; uint32_t ready, state, program[2], remapEmi, remapPeri, logged[4], waiting; uint8_t first[16]; };

template <class Bus> class Conn {
public:
  explicit Conn(Bus &hardware) : bus(hardware) {}
  Fault fault() const { return first; }
  const char *where() const { return firstStep; }
  bool on() const { return __atomic_load_n(&running, __ATOMIC_ACQUIRE); }      // also without the lock
  uint32_t missed() const { return missing; }      // bits: the commands of the last start without a good answer
  uint32_t readyMs() const { return readyTime; }
  uint32_t calibrationMs() const { return calibrationTime; }
  bool supplied() const { return vcn18On || vcn33On; }      // after an off() that said yes: a supply could not be switched off, call off() again

  uint32_t refusedCalls() const { return __atomic_load_n(&turnedAway, __ATOMIC_RELAXED); }      // calls that came in while another was at work: the shell's lock is missing somewhere

  // Before a new command: its outcome shall not name the fault of an earlier one. off() keeps the reason of what went before.
  void forget() { const Turn t(*this); if (t.mine) { first = Fault::None; firstStep = ""; } }

  // Without the lock, from anywhere. As long as it is wanted, probe and start end with Fault::Stopped and none begins; off() works. stop(false) takes it back.
  void stop(bool wanted = true) { __atomic_store_n(&stopWanted, wanted, __ATOMIC_RELEASE); }

  // Reads only: always-on registers and the PMIC. Refused: l is not touched.
  bool look(Look &l) { const Turn t(*this); return t.mine && lookAll(l); }
  // Fills a part of the two reserved ranges with a pattern that differs from word to word, then with its opposite, then with 0. wrong: words that
  // did not read back. Only while the chip cannot use the memory.
  bool testMemory(uint32_t base, uint32_t size, uint32_t &wrong) { const Turn t(*this); wrong = 0; return t.mine && testRange(base, size, wrong); }
  // On, ids, off. The reset stays held: no code of the chip runs.
  bool probe(Ids &ids) { const Turn t(*this); ids = Ids{}; return t.mine && probeOnce(ids); }
  // Everything up to the end of the calibration. Stays on when it worked.
  bool start(const Files &files, Ids &ids) { const Turn t(*this); ids = Ids{}; return t.mine && startAll(files, ids); }
  // While it runs: is the firmware alive, are the two windows where they were. Empties the serial link. False: it does not run, or something is wrong.
  bool alive(Alive &a) { const Turn t(*this); a = Alive{}; return t.mine && aliveNow(a); }
  bool isStuck() const { return stuck; }      // the domain does not go off: more tries in a row bring nothing
  // For the Wi-Fi core (T30Wlan.h), only while the processor runs: its registers by the list in coreMay(), both status words looked at before each access; and the parts
  // of the Wi-Fi image that lie in the 5 MB. False: not done; the reason is in fault(), or another call was at work.
  bool core(uint32_t pa, uint32_t &v) { const Turn t(*this); v = 0; if (!t.mine || !coreOpen(pa, false, 0)) return false; v = get(pa); return true; }
  bool setCore(uint32_t pa, uint32_t v) { const Turn t(*this); if (!t.mine || !coreOpen(pa, true, v)) return false; put(pa, v); return true; }
  bool loadPart(uint32_t at, const uint8_t *p, uint32_t bytes) { const Turn t(*this); return t.mine && loadChecked(at, p, bytes); }
  bool stopAsked() const { return __atomic_load_n(&stopWanted, __ATOMIC_ACQUIRE); }
  // From any state, also twice. True: the domain is off (and the reset held). Only what was done is undone; what is found on without us (after a panic) goes the whole way.
  bool off() { const Turn t(*this); return t.mine && switchOff(); }

private:
  struct Turn {
    Conn &c; const bool mine;
    explicit Turn(Conn &conn) : c(conn), mine(!__atomic_exchange_n(&conn.busy, true, __ATOMIC_ACQUIRE)) { if (!mine) __atomic_fetch_add(&c.turnedAway, 1, __ATOMIC_RELAXED); }
    ~Turn() { if (mine) __atomic_store_n(&c.busy, false, __ATOMIC_RELEASE); }
    Turn(const Turn &) = delete; Turn &operator=(const Turn &) = delete;
  };

  bool lookAll(Look &l)
  {
    step = "look";
    l.status = get(kStatus); l.status2 = get(kStatus2); l.domain = get(kDomain); l.reset = get(kReset);
    l.protect = get(kProtectState); l.protect2 = get(kProtect2State); l.ccif = get(kCcifState); l.btif = get(kBtifState);
    l.remapEmi = get(kRemapEmi); l.remapPeri = get(kRemapPeri); l.pins = get(kPins); l.pins2 = get(kPins2); l.drive = get(kDrive); l.spm = get(kSpmKey);
    l.vcn18 = bus.pmicRead(kVcn18); l.vcn18State = bus.pmicRead(kVcn18State); l.vcn18Volt = bus.pmicRead(kVcn18Volt);
    l.vcn33 = bus.pmicRead(kVcn33); l.vcn33State = bus.pmicRead(kVcn33State); l.vcn33Volt = bus.pmicRead(kVcn33Volt);
    l.vcn28 = bus.pmicRead(kVcn28); l.vcn28State = bus.pmicRead(kVcn28State);
    const bool good = l.vcn18 >= 0 && l.vcn18State >= 0 && l.vcn18Volt >= 0 && l.vcn33 >= 0 && l.vcn33State >= 0 && l.vcn33Volt >= 0 && l.vcn28 >= 0 && l.vcn28State >= 0;
    return good || fail(Fault::Pmic);
  }

  bool testRange(uint32_t base, uint32_t size, uint32_t &wrong)
  {
    if (!running && !stuck) { first = Fault::None; firstStep = ""; }
    step = "memory test";
    if (size == 0 || (base | size) & 3 || !(within(base, size, kConnBase, kConnSize) || within(base, size, kPoolBase, kPoolSize))) {
      bus.note("connsys: memory test of %#x + %#x refused: not in the two ranges", base, size);
      return fail(Fault::Memory);
    }
    if (running || stuck || ((get(kStatus) | get(kStatus2)) & kConnBit) || !(get(kReset) & kResetBit)) {
      bus.note("connsys: memory test refused: the domain is on or the reset is not held");
      return fail(Fault::Memory);
    }
    for (uint32_t pass = 0; pass < 3; pass++) {
      if (!wanted()) return false;
      for (uint32_t i = 0; i < size; i += 4) { if (!breathe(i)) return false; bus.memWrite(base + i, pattern(base + i, pass)); }
      bus.barrier();
      for (uint32_t i = 0; i < size; i += 4) {
        if (!breathe(i)) return false;
        const uint32_t is = bus.memRead(base + i), want = pattern(base + i, pass);
        if (is != want && wrong++ < 4) bus.note("connsys: memory %#x: %#x instead of %#x", base + i, is, want);
      }
    }
    return wrong == 0 || fail(Fault::Memory);
  }

  bool probeOnce(Ids &ids)
  {
    if (!begin()) return false;
    if (!switchOn() || !identify(ids) || !adie(ids) || !wanted() || first != Fault::None) return undo();
    return switchOff() && first == Fault::None;
  }

  bool startAll(const Files &files, Ids &ids)
  {
    if (!begin()) return false;
    RamFile f[3];
    if (!open(files.mcu, files.mcuSize, kTypeMcu, "mcu", f[0]) || !open(files.bt, files.btSize, kTypeBt, "bt", f[1]) || !open(files.wifi, files.wifiSize, kTypeWifi, "wifi", f[2])) return undo();
    if (!switchOn() || !identify(ids) || !adie(ids) || !copy(f) || !configure() || !release() || !serial() || !commands() || !wanted() || first != Fault::None) {
      if (released) tellProcessor();
      return undo();
    }
    __atomic_store_n(&running, true, __ATOMIC_RELEASE);
    bus.note("connsys: runs; ready after %u ms, calibration %u ms", readyTime, calibrationTime);
    return true;
  }

  bool switchOff() { leaving = true; const bool good = wayOff(); leaving = false; return good; }
  bool wayOff()
  {
    step = "off";
    __atomic_store_n(&running, false, __ATOMIC_RELEASE);
    const uint32_t status = get(kStatus), status2 = get(kStatus2), state = status | status2;
    const bool found = domain == Domain::Untouched && (state & kConnBit);      // on, but not by this object
    const bool dead = domain == Domain::Up && !(state & kConnBit);              // ours, but it has gone off by itself
    if (!(status & status2 & kConnBit)) opened = false;                        // 0x18xxxxxx only while BOTH words say on
    if (found) {      // from here on as if it were ours (its bus stays shut for us): a second off() after a failed one must also cut pins, supplies and clock
      bus.note("connsys: the domain is on, not by us: switching it off");
      domain = Domain::Up; pinsOn = vcn33On = vcn18On = true;
      if (!(get(kBtifState) & kBtifBit)) btifOn = true;
    }
    if (opened && released) set(kHostFlags, kHostRunning, 0);                  // the bit is set only after the release, so there is nothing to clear before
    released = false;
    // If the reset does not hold: on with it all the same. Without its domain the processor stops too, and the vendor's own way off never holds it.
    const bool held = (domain == Domain::Untouched && (get(kReset) & kResetBit)) || holdReset();
    if (btifOn) { put(kBtifStop, kBtifBit); btifOn = false; }
    if (found && !ccifOn) { put(kCcifRun, kCcifBit); ccifOn = true; }          // needed for the mailbox below
    if (domain == Domain::Up) {
      opened = false;
      put(kMailbox, 0);
      if (!closeBus(dead)) {
        stuck = true;
        bus.note("connsys: the bus does not close: the domain and the supplies stay ON, the reset is %s, nothing is started until off works", held ? "held" : "NOT HELD");
        return fail(Fault::OffFailed);
      }
      uint32_t v = get(kDomain);                                               // order: scpsys_power_off 0x25bc-0x2628
      put(kDomain, v |= kPwrIso); put(kDomain, v &= ~kPwrReset); put(kDomain, v |= kPwrClockOff); put(kDomain, v &= ~kPwrOn); put(kDomain, v &= ~kPwrOn2);
      if (!wentOff()) return false;
      if (get(kCcifState) & kCcifBit) bus.note("connsys: the mailbox clock is off: not acknowledged");
      else put(kMailboxAck, 0xff);
    } else if (domain == Domain::Tried) {                                      // it never came up: its bus was never opened
      uint32_t v = get(kDomain);
      put(kDomain, v &= ~kPwrOn); put(kDomain, v &= ~kPwrOn2);
      if (!wentOff()) return false;
    }
    domain = Domain::Untouched; stuck = false;
    if (ccifOn) { put(kCcifStop, kCcifBit); ccifOn = false; }
    if (pinsOn) { set(kPins, kPinsMask, 0); set(kPins2, kPins2Mask, 0); pinsOn = false; }
    if (vcn33On && supplyOff(kVcn33)) { vcn33On = false; if (vcn18On) bus.delay(300); }
    if (vcn18On && !vcn33On && supplyOff(kVcn18)) vcn18On = false;            // never 3.3 V without 1.8 V
    if (supplied()) bus.note("connsys: the domain is off, but a supply is still ON (VCN33 %d, VCN18 %d): off has to be called again", vcn33On, vcn18On);
    seenBlocks = 0;
    return held || fail(Fault::OffFailed);
  }

  enum class Domain : uint8_t { Untouched, Tried, Up };
  enum Taken : uint8_t { kMore, kFrame, kTooLong };
  static constexpr uint32_t kMostPayload = 1024, kMostNoise = 16384;

  Bus &bus;
  Fault first = Fault::None;
  const char *firstStep = "", *step = "";
  // What was done, for off().
  Domain domain = Domain::Untouched;
  bool vcn18On = false, vcn33On = false, pinsOn = false, ccifOn = false, btifOn = false;
  bool opened = false;                  // the domain is on by us and its bus is open: 0x18xxxxxx may be touched
  bool released = false;                // the processor's reset has been let go by us
  bool running = false, stuck = false;
  bool leaving = false;                 // on the way off, which stop() does not shorten
  bool busy = false, stopWanted = false; uint32_t turnedAway = 0;      // only by atomic operations
  uint32_t readyTime = 0, calibrationTime = 0;
  uint32_t seenBlocks = 0, seen[16] = {};
  // The receiver.
  uint32_t missing = 0, textsTold = 0;
  uint64_t crashedAt = 0;
  bool crashed = false;
  uint8_t head[4] = {}, payload[kMostPayload] = {};
  uint32_t heads = 0, length = 0, taken = 0, headersTold = 0;

  bool fail(Fault f)
  {
    bus.note("connsys: FAULT: %s (%s)", name(f), step);
    if (first == Fault::None) { first = f; firstStep = step; }
    return false;
  }
  bool undo() { if (!stuck) switchOff(); return false; }
  bool wanted() { return !__atomic_load_n(&stopWanted, __ATOMIC_ACQUIRE) || fail(Fault::Stopped); }
  bool begin()
  {
    readyTime = calibrationTime = missing = 0; crashed = false; textsTold = 0;
    first = Fault::None; firstStep = ""; step = "begin";
    if (stuck) { bus.note("connsys: refused: an earlier switch-off did not work"); return fail(Fault::OffFailed); }
    if (running) { bus.note("connsys: refused: it runs"); return fail(Fault::AlreadyOn); }
    return wanted();
  }
  // In the long loops over the memory: a stop is seen every 64 KB, the processor is given away for a moment every 512 KB.
  bool breathe(uint32_t i)
  {
    if (i & 0xffff) return true;
    if (i && !(i & 0x7ffff)) bus.delay(1000);
    return wanted();
  }
  static bool within(uint32_t at, uint32_t size, uint32_t base, uint32_t all) { return at >= base && at - base <= all && size <= all - (at - base); }
  static uint32_t pattern(uint32_t at, uint32_t pass) { const uint32_t p = at * 0x9E3779B1u ^ at >> 7; return pass == 0 ? p : pass == 1 ? ~p : 0; }

  // ---- the only ways to registers and PMIC writes ----
  bool allowed(uint32_t pa)
  {
    const uint32_t block = pa & ~0xfffu;
    const bool chip = pa >> 24 == 0x18, link = block == kBtif, mailbox = block == (kMailboxAck & ~0xfffu);
    if (!chip && !link && !mailbox) return true;
    if (!(chip ? opened : link ? btifOn : ccifOn)) {
      bus.note("connsys: access to %#x refused: it is not switched on", pa);
      return fail(chip ? Fault::DomainOn : Fault::Clock);
    }
    for (uint32_t i = 0; i < seenBlocks; i++) if (seen[i] == block) return true;
    // If the bus hangs, this is the last line in the log. 20 ms for it to leave over USB.
    bus.note("connsys: next: the first access to block %#x (%#x)", block, pa);
    bus.delay(20000);
    if (seenBlocks < sizeof(seen) / sizeof(*seen)) seen[seenBlocks++] = block;
    return true;
  }
  uint32_t get(uint32_t pa) { return allowed(pa) ? bus.read(pa) : 0; }
  void put(uint32_t pa, uint32_t v) { if (allowed(pa)) bus.write(pa, v); }
  void set(uint32_t pa, uint32_t mask, uint32_t v) { if (allowed(pa)) bus.write(pa, (bus.read(pa) & ~mask) | v); }

  bool pmicSet(uint16_t adr, uint16_t v)
  {
    bool good = false;
    switch (adr) {
      case kVcn18: case kVcn33: good = v <= 1; break;
      case kVcn18Op: case kVcn33Op: good = v == 3; break;
      case kVcn18Cfg: case kVcn33Cfg: good = v == 2; break;
      case kVcn33Volt: {                                               // shared with others: only the two bits of the voltage, and only 3.3 V
        const int32_t is = bus.pmicRead(adr);
        if (is < 0) return fail(Fault::Pmic);
        good = ((uint32_t(is) ^ v) & ~0x300u) == 0 && (v & 0x300) == 0x100;
        break;
      }
      default: break;
    }
    if (!good) { bus.note("connsys: PMIC write %#x to %#x refused", unsigned(v), unsigned(adr)); return fail(Fault::Pmic); }
    return bus.pmicWrite(adr, v) || fail(Fault::Pmic);
  }

  // Looks up to `tries` times, `us` apart.
  template <class Ok> bool until(uint32_t us, uint32_t tries, Ok ok)
  {
    for (uint32_t n = 1;; n++) {
      if (ok()) return true;
      if (n >= tries || (!leaving && !wanted())) return false;
      bus.delay(us);
    }
  }

  // ---- on ----
  bool holdReset()
  {
    for (uint32_t n = 0; n < 2; n++) {
      put(kReset, (get(kReset) & 0x00ffefff) | kResetKey | kResetBit);
      if (get(kReset) & kResetBit) return true;
    }
    bus.note("connsys: the reset does not hold: %#x", get(kReset));
    return false;
  }

  bool switchOn()
  {
    step = "voltage of VCN18";
    const int32_t volt = bus.pmicRead(kVcn18Volt);
    if (volt < 0) return fail(Fault::Pmic);
    if ((volt & 0xf00) != 0xC00) { bus.note("connsys: 0x1e8c = %#x, not 1.8 V: nothing written", unsigned(volt)); return fail(Fault::Supply18Volt); }

    step = "state before";
    if ((get(kStatus) | get(kStatus2)) & kConnBit) {
      if (!switchOff()) { first = Fault::AlreadyOn; firstStep = "state before"; return false; }
      if (first != Fault::None) return false;
    }
    if (!(get(kReset) & kResetBit)) { bus.note("connsys: the reset was not held"); holdReset(); }
    if (!wanted() || !supplies()) return false;

    step = "pins and reset";
    pinsOn = true;
    set(kPins, kPinsMask, kPinsOn); set(kPins2, kPins2Mask, kPins2On);
    put(kDrive, (get(kDrive) & kDriveKeep) | kDriveOn);
    bus.delay(150);
    if (!holdReset()) return fail(Fault::DomainOn);
    const uint32_t key = get(kSpmKey);
    if (!(key & 1)) put(kSpmKey, (key & 0xfffe) | 0x0b160001);         // opens the block of the power domains

    step = "windows";
    set(kRemapEmi, kRemapMask, kConnBase >> 16); set(kRemapPeri, kRemapMask, 0x1000);
    bus.barrier();
    put(kCcifRun, kCcifBit); ccifOn = true;

    step = "domain on";                                                // order: scpsys_power_on 0x2d4c-0x2ed8, then its bus protection from the last to the first
    seenBlocks = 0;
    domain = Domain::Tried;
    uint32_t v = get(kDomain);
    put(kDomain, v |= kPwrOn); put(kDomain, v |= kPwrOn2);
    if (!until(10, 100000, [this] { return (get(kStatus) & get(kStatus2) & kConnBit) != 0; })) {
      bus.note("connsys: status %#x %#x", get(kStatus), get(kStatus2));
      return fail(Fault::DomainOn);
    }
    domain = Domain::Up;
    bus.delay(100);
    put(kDomain, v &= ~kPwrClockOff); put(kDomain, v &= ~kPwrIso); put(kDomain, v |= kPwrReset);
    put(kProtect2Clear, 0x400); put(kProtectClear, 0x4000); put(kProtectClear, 0x42000);      // no answer to wait for in 0x10001228: its bits 14 and 18 stay 1
    // 0x10001258 does answer: bit 10 is 1 at our start and 0 with Wi-Fi on (sequence-on.tsv 10e, both measured). Still 1: the first access would hang the bus.
    if (!until(10, 1000, [this] { return !(get(kProtect2State) & 0x400); })) { bus.note("connsys: the bus does not open: %#x", get(kProtect2State)); return fail(Fault::DomainOn); }
    opened = true;
    put(kMailbox, 0);
    bus.delay(5000); bus.delay(10);
    bus.note("connsys: bus protection %#x %#x (bit 13 of the first and bit 10 of the second should be 0)", get(kProtectState), get(kProtect2State));

    step = "connsys clock";                                            // consys_check_reg_readable
    put(kHostClock, 0x30000);
    bus.delay(200);
    const uint32_t clock = get(kHostClock);
    if ((clock & 0x30000) != 0x30000) { bus.note("connsys: clock check: %#x", clock); return fail(Fault::Clock); }
    return true;
  }

  bool supplies()
  {
    step = "supplies";
    vcn18On = true;
    if (!pmicSet(kVcn18, 1) || !pmicSet(kVcn18Op, 3) || !pmicSet(kVcn18Cfg, 2)) return false;
    const int32_t volt = bus.pmicRead(kVcn33Volt);
    if (volt < 0) return fail(Fault::Pmic);
    if (!pmicSet(kVcn33Volt, uint16_t((volt & ~0x300) | 0x100))) return false;
    vcn33On = true;
    if (!pmicSet(kVcn33, 1) || !pmicSet(kVcn33Op, 3) || !pmicSet(kVcn33Cfg, 2)) return false;
    bus.delay(300);
    return readBack("VCN18", kVcn18, kVcn18Op, kVcn18Cfg, kVcn18State, kVcn18Volt, 0xf00, 0xC00) &&
           readBack("VCN33", kVcn33, kVcn33Op, kVcn33Cfg, kVcn33State, kVcn33Volt, 0x300, 0x100);
  }
  bool supplyOff(uint16_t enable)
  {
    if (!pmicSet(enable, 0)) return false;
    const int32_t is = bus.pmicRead(enable);
    if (is < 0) return fail(Fault::Pmic);
    if (is & 1) { bus.note("connsys: PMIC %#x still says on: %#x", unsigned(enable), unsigned(is)); return fail(Fault::SupplyReadback); }
    return true;
  }
  bool readBack(const char *which, uint16_t enable, uint16_t op, uint16_t cfg, uint16_t state, uint16_t volt, int32_t mask, int32_t want)
  {
    const int32_t e = bus.pmicRead(enable), o = bus.pmicRead(op), c = bus.pmicRead(cfg), s = bus.pmicRead(state), v = bus.pmicRead(volt);
    if (e < 0 || o < 0 || c < 0 || s < 0 || v < 0) return fail(Fault::Pmic);
    bus.note("connsys: %s: %#x %#x %#x, state %#x, voltage %#x", which, unsigned(e), unsigned(o), unsigned(c), unsigned(s), unsigned(v));
    return ((e & 3) == 1 && o == 3 && c == 2 && (s & 0x8000) && (v & mask) == want) || fail(Fault::SupplyReadback);
  }

  bool identify(Ids &ids)
  {
    step = "chip id";
    const bool found = until(20000, 11, [&] { return (ids.chip = get(kChipId)) == kIdChip; });
    if (!found) { bus.note("connsys: chip id %#x", ids.chip); return fail(Fault::ChipId); }
    ids.config = get(kChipConfig); ids.hw = get(kHwVersion); ids.fw = get(kFwVersion);
    bus.note("connsys: chip %#x, configuration %#x, versions %#x %#x", ids.chip, ids.config, ids.hw, ids.fw);
    return ((ids.config & 0xf) == 1 && (ids.hw & 0xffff) == kIdVersion && (ids.fw & 0xffff) == kIdVersion) || fail(Fault::ChipId);
  }

  // The radio chip's id, over the chip's own serial bus. first-probe-adie-id.tsv 12-15.
  bool adie(Ids &ids)
  {
    step = "A-die id";
    set(kEmiAccess, 1, 1); set(kCrystal, 0x80, 0); set(kSpiClock, 1, 1);
    bool good = until(500, 10, [this] { return !(get(kSpiState) & 1u); });
    if (good) {
      put(kSpiAddress, 0xB024); put(kSpiData, 0);
      good = until(500, 10, [this] { return !(get(kSpiState) & 1u << 5); });
      if (good) ids.adie = get(kSpiRead) >> 16;
    }
    if (!good) bus.note("connsys: the A-die's bus does not answer: %#x", get(kSpiState));
    set(kSpiClock, 1, 0);
    bus.note("connsys: A-die %#x", ids.adie);
    return ids.adie == kIdAdie || fail(Fault::Adie);
  }

  // ---- the code of the processor ----
  bool open(const uint8_t *file, size_t size, uint32_t type, const char *which, RamFile &out)
  {
    step = "firmware files";
    const char *why = parseRamFile(file, size, out);
    if (!why && out.type != type) why = "this is another of the three files";
    if (why) { bus.note("connsys: firmware file %s: %s", which, why); return fail(Fault::File); }
    return true;
  }
  static uint32_t wordAt(const uint8_t *p, uint32_t bytes, uint32_t i)      // the last word is filled up with 0
  {
    uint32_t v = 0;
    for (uint32_t k = 0; k < 4 && i + k < bytes; k++) v |= uint32_t(p[i + k]) << 8 * k;
    return v;
  }
  void write(uint32_t at, const uint8_t *p, uint32_t bytes) { for (uint32_t i = 0; i < bytes; i += 4) bus.memWrite(kConnBase + at + i, wordAt(p, bytes, i)); }
  uint32_t differences(uint32_t at, const uint8_t *p, uint32_t bytes)
  {
    uint32_t n = 0;
    for (uint32_t i = 0; i < bytes; i += 4) if (bus.memRead(kConnBase + at + i) != wordAt(p, bytes, i) && n++ == 0) bus.note("connsys: first difference at %#x", kConnBase + at + i);
    return n;
  }
  bool copy(const RamFile (&f)[3])
  {
    step = "copy";
    static constexpr uint32_t dates[3] = { 0x88320, 0x88300, 0x88310 };      // mcu, bt, wifi
    uint8_t date[3][kDateBytes];                                       // the vendor sets the last byte to 0 before it copies them (mtk_wcn_soc_rom_patch_dwn 0x3a63c, 0x3a950)
    for (uint32_t k = 0; k < 3; k++) for (uint32_t i = 0; i < kDateBytes; i++) date[k][i] = i + 1 < kDateBytes ? f[k].date[i] : 0;
    if (!wanted()) return false;
    for (uint32_t i = 0; i < kConnSize; i += 4) { if (!breathe(i)) return false; bus.memWrite(kConnBase + i, 0); }
    for (uint32_t k = 0; k < 3; k++) { write(f[k].offset, f[k].payload, f[k].bytes); write(dates[k], date[k], kDateBytes); }
    for (const Word &w : kLogTable) bus.memWrite(kConnBase + w.at, w.value);
    bus.barrier();
    if (!wanted()) return false;
    uint32_t wrong = 0;
    for (const Word &w : kLogTable) wrong += bus.memRead(kConnBase + w.at) != w.value;
    for (uint32_t k = 0; k < 3; k++) wrong += differences(f[k].offset, f[k].payload, f[k].bytes) + differences(dates[k], date[k], kDateBytes);
    bus.note("connsys: firmware copied, %u + %u + %u bytes, %u words differ", f[0].bytes, f[1].bytes, f[2].bytes, wrong);
    return wrong == 0 || fail(Fault::Copy);
  }

  bool configure()
  {
    step = "settings before the release";
    if (!stillOn()) return fail(Fault::DomainOn);                      // the copy took a second or more
    set(kEmiAccess, 1, 1);
    put(kBtEntry, kFwWindow + kBtAt); put(kWifiEntry, kFwWindow + kWifiAt);
    set(kCrystal, 0x80, 0);
    set(kAdieType, 0x100, 0x100);
    put(kBusLimit, 0x90000002);
    set(kMemoryDelay, 0xf0000, 0x40000);
    const uint32_t emi = get(kRemapEmi), peri = get(kRemapPeri);       // a wrong window: the processor would run in macOS's memory
    if ((emi & kRemapMask) != kConnBase >> 16 || (peri & kRemapMask) != 0x1000) { bus.note("connsys: windows %#x %#x", emi, peri); return fail(Fault::Memory); }
    return first == Fault::None;
  }

  bool release()
  {
    step = "processor start";
    if (!wanted()) return false;
    bus.barrier();
    const uint64_t from = bus.now();
    released = true;
    put(kReset, (get(kReset) & 0x00ffefff) | kResetKey);
    set(kHostFlags, kHostRunning, kHostRunning);
    uint32_t v = 0;
    bool gone = false;
    const bool came = until(5500, 41, [&] { gone = !stillOn(); return gone || (v = get(kReady)) == kReadyValue; });
    if (gone) return fail(Fault::DomainOn);
    if (!came) {
      bus.note("connsys: 0x18002600 = %#x", v);
      return fail(Fault::NotReady);
    }
    readyTime = uint32_t((bus.now() - from) / 1000);
    bus.delay(20000);
    bus.note("connsys: 0x1D1E after %u ms", readyTime);
    return true;
  }

  // ---- the Wi-Fi core, for T30Wlan.h ----
  // DMA engine 0x4xxx, its scheduler 0x6xxx, ownership and interrupt switch 0x70xx, one word of the packet buffers, and (read only) the firmware's ready bits.
  // Ownership is only ever taken (2), never given back (1): the firmware could then sleep, and its registers may not be touched.
  static bool coreMay(uint32_t pa, bool writes, uint32_t v)
  {
    if (pa & 3) return false;
    switch (pa) {
      case 0x18007000: return !writes || v == 2;
      case 0x180c1140: return !writes;
      case 0x18004100: case 0x18004154: case 0x18004160: case 0x180041f4: case 0x18004200: case 0x18004204: case 0x18004208: case 0x1800420c: case 0x18004224: case 0x18004260: case 0x18004264:
      case 0x18006010: case 0x1800601c: case 0x180060d0: case 0x18007008: case 0x180080d0: return true;
      default: return (pa >= 0x18004300 && pa < 0x18004420) || (pa >= 0x18004500 && pa < 0x18004540) || (pa >= 0x18004580 && pa < 0x18004588) || (pa >= 0x18006020 && pa < 0x1800605c);
    }
  }
  bool coreOpen(uint32_t pa, bool writes, uint32_t v)
  {
    step = "Wi-Fi core";
    if (!coreMay(pa, writes, v)) { bus.note("connsys: Wi-Fi core: access to %#x refused: not on the list", pa); return fail(Fault::Memory); }
    // allowed() first: it waits 20 ms before the first access to a block, and the domain must be looked at after that wait.
    return (running && opened && allowed(pa) && stillOn()) || fail(Fault::DomainOn);
  }
  bool loadChecked(uint32_t at, const uint8_t *p, uint32_t bytes)
  {
    step = "Wi-Fi image";
    if (!running) return fail(Fault::DomainOn);
    if (!p || !bytes || at & 3 || !within(at, bytes, kImageLowest, kConnSize - kImageLowest)) return fail(Fault::Memory);
    write(at, p, bytes);
    bus.barrier();
    return differences(at, p, bytes) == 0 || fail(Fault::Copy);
  }

  // Before any 0x18xxxxxx access at a time when the domain may have gone off by itself: with it off the access would hang the bus and freeze the tablet.
  bool stillOn()
  {
    const uint32_t a = get(kStatus), b = get(kStatus2);
    if (a & b & kConnBit) return true;
    opened = false;
    bus.note("connsys: the domain has gone off by itself: %#x %#x", a, b);
    return false;
  }

  // Bytes from the chip as text, 120 to a line.
  void tellText(const char *what, const uint8_t *p, uint32_t n)
  {
    for (uint32_t i = 0; i < n; i += 120) {
      char line[121]; uint32_t k = 0;
      for (; k < 120 && i + k < n; k++) line[k] = p[i + k] >= 32 && p[i + k] < 127 ? char(p[i + k]) : '.';
      line[k] = 0;
      bus.note("connsys: %s: %s", what, line);
    }
  }
  // What a crashed firmware leaves at +0x88000 (all of it was 0 before the start): state, state of the pages, where its trace lies and how long it is, packets.
  // Plain memory. True: something is there.
  bool tellCrash()
  {
    const uint32_t at = kConnBase + 0x88000, v[5] = { bus.memRead(at), bus.memRead(at + 0x0c), bus.memRead(at + 0x1c), bus.memRead(at + 0x24), bus.memRead(at + 0x44) };
    if (!(v[0] | v[1] | v[2] | v[3] | v[4])) return false;
    bus.note("connsys: crash words %#x %#x, trace %#x + %#x, packets %#x", v[0], v[1], v[2], v[3], v[4]);
    const uint32_t trace = v[2] - kFwWindow;
    if (v[2] >= kFwWindow && trace >= 0x88000 && trace < 0x150000 - 240 && !(trace & 3)) {
      uint8_t text[240];
      for (uint32_t i = 0; i < sizeof(text); i += 4) { const uint32_t w = bus.memRead(kConnBase + trace + i); for (uint32_t k = 0; k < 4; k++) text[i + k] = uint8_t(w >> 8 * k); }
      tellText("trace", text, v[3] && v[3] < sizeof(text) ? v[3] : uint32_t(sizeof(text)));
    }
    return true;
  }

  // Before everything goes off after a failed start: what tells a dead processor from a dead serial link. A program counter that moves and no bytes:
  // the link. One that stands: the processor hangs, or idles. A few or doubled bytes: the way the data register is read.
  void tellProcessor()
  {
    if (first == Fault::Stopped) return;
    tellCrash();
    if (stillOn()) {
      uint32_t pc[5];
      const uint32_t ready = get(kReady), state = get(kMcuState);
      for (uint32_t &p : pc) { p = stillOn() ? get(kProgram) : 0; bus.delay(1000); }
      bus.note("connsys: processor: 0x18002600 %#x, 0x1800216c %#x, program counter %#x %#x %#x %#x %#x", ready, state, pc[0], pc[1], pc[2], pc[3], pc[4]);
    }
    bus.note("connsys: its log: %#x %#x %#x %#x bytes written", bus.memRead(kConnBase + kLogWritten[0]), bus.memRead(kConnBase + kLogWritten[1]), bus.memRead(kConnBase + kLogWritten[2]), bus.memRead(kConnBase + kLogWritten[3]));
    if (btifOn) bus.note("connsys: serial link: +08 %#x, +14 %#x, +64 %#x, +6c %#x; %u of a header, %u of %u data bytes there", get(kBtif + 0x08), get(kBtif + 0x14), get(kBtif + 0x64), get(kBtif + 0x6c), heads, heads == 4 ? taken : 0, heads == 4 ? length : 0);
  }

  bool aliveNow(Alive &a)
  {
    if (!running) return false;
    step = "running";
    if (!opened || !stillOn()) return fail(Fault::DomainOn);
    a.ready = get(kReady); a.state = get(kMcuState);
    a.program[0] = get(kProgram); bus.delay(1000);
    if (!stillOn()) return fail(Fault::DomainOn);
    a.program[1] = get(kProgram);
    a.remapEmi = get(kRemapEmi); a.remapPeri = get(kRemapPeri);
    for (uint32_t i = 0; i < 4; i++) a.logged[i] = bus.memRead(kConnBase + kLogWritten[i]);
    if ((a.remapEmi & kRemapMask) != kConnBase >> 16 || (a.remapPeri & kRemapMask) != 0x1000) return fail(Fault::Memory);
    a.waiting = drain(a.first, sizeof(a.first));
    tellCrash();      // only told: what a healthy firmware leaves there is not known yet. Its answer and its own last words decide
    if (crashed) return fail(Fault::Crashed);
    Command query = kCommands[kQuery];
    query.limitMs = 500;
    uint32_t ms = 0;
    a.answers = ask(query, ms) && !crashed;
    if (!a.answers) cutWords();
    heads = 0;
    if (crashed) return fail(Fault::Crashed);
    return a.answers && first == Fault::None;
  }

  // ---- the serial link, by the processor alone: no DMA, no interrupt ----
  bool serial()
  {
    step = "serial link";
    put(kBtifRun, kBtifBit); btifOn = true;
    if (!until(10, 100, [this] { return !(get(kBtifState) & kBtifBit); })) { btifOn = false; put(kBtifStop, kBtifBit); return fail(Fault::Clock); }
    put(kBtif + 0x0c, 0);
    set(kBtif + 0x6c, 1, 1);
    set(kBtif + 0x08, 2, 2); set(kBtif + 0x08, 2, 0); set(kBtif + 0x08, 4, 4); set(kBtif + 0x08, 4, 0);      // both queues emptied
    put(kBtif + 0x60, 0x18); set(kBtif + 0x60, 0x80, 0);               // levels; not looped back
    set(kBtif + 0x4c, 2, 0); set(kBtif + 0x4c, 1, 0); set(kBtif + 0x4c, 4, 4);      // bits 0, 1: DMA
    set(kBtif + 0x04, 3, 0);                                           // no interrupts
    bus.note("connsys: serial link: +64 %#x", get(kBtif + 0x64));          // the wake line. The vendor leaves it alone here
    heads = length = taken = headersTold = 0;
    return first == Fault::None;
  }

  // Only for a processor that does not answer. The vendor does it for one that sleeps (opfunc_pwr_sv 0x2cc54) and gets 02 03 02 00 00 03 back, which ask() passes over.
  void wake() { bus.note("connsys: no answer: waking the processor"); set(kBtif + 0x64, 1, 0); bus.delay(160); set(kBtif + 0x64, 1, 1); bus.delay(20000); }

  // The data register is read and written by single bytes, as the vendor does (0xf124, 0xf3e4); all others by words.
  uint8_t getData() { return allowed(kBtif) ? bus.readByte(kBtif) : 0; }
  bool sendByte(uint8_t b)
  {
    if (!until(10, 10000, [this] { return (get(kBtif + 0x14) & kBtifSent) != 0; })) return fail(Fault::SerialSend);
    if (allowed(kBtif)) bus.writeByte(kBtif, b);
    return true;
  }
  // A frame ("STP"): 80 | type and the length's high bits | length | 00 | data | 00 00. Type 4: WMT. In this mode there are no sums and no receipts
  // (mtk_wcn_stp_send_data 0x1ef04-0x1ef5c).
  bool send(const uint8_t *p, uint32_t n)
  {
    const uint8_t h[4] = { 0x80, uint8_t(4u << 4 | n >> 8), uint8_t(n), 0 };
    for (const uint8_t b : h) if (!sendByte(b)) return false;
    for (uint32_t i = 0; i < n; i++) if (!sendByte(p[i])) return false;
    return sendByte(0) && sendByte(0);
  }

  // Is what we have of a header possible? The vendor's receiver (stp_parser_data_in_mand_mode) refuses 2000 bytes and more and does not look at the
  // fourth byte; here it must be 0 or the sum of the other three, else a stray 0x80 would swallow the answer. Length 0: nothing in it, skipped as noise.
  bool possible() const
  {
    if (head[0] != 0x80 || (heads > 1 && head[1] & 0x80)) return false;
    const uint32_t n = uint32_t(head[1] & 15) << 8 | head[2];
    if (heads > 2 && (n == 0 || n >= 2000)) return false;
    return heads < 4 || head[3] == 0 || head[3] == uint8_t(head[0] + head[1] + head[2]);
  }
  Taken take(uint8_t b)
  {
    if (heads < 4) {
      head[heads++] = b;
      if (heads == 4 && !possible() && headersTold < 4) { headersTold++; bus.note("connsys: header %02x %02x %02x %02x dropped for its fourth byte", head[0], head[1], head[2], head[3]); }
      while (heads && !possible()) { for (uint32_t i = 1; i < heads; i++) head[i - 1] = head[i]; heads--; }
      if (heads == 4) { length = uint32_t(head[1] & 15) << 8 | head[2]; taken = 0; }
      return kMore;
    }
    if (taken < length && taken < kMostPayload) payload[taken] = b;
    if (++taken < length + 2) return kMore;
    heads = 0;
    const uint32_t type = head[1] >> 4 & 7;
    if (type == 5) {      // the firmware's last words: the vendor prints them (stp_parser_data_in_mand_mode 0x20470)
      if (!crashed) { crashed = true; crashedAt = bus.now(); }
      if (textsTold++ < 8) tellText("the firmware says", payload, length < 240 ? length : 240);
      return kMore;
    }
    if (type != 4) { bus.note("connsys: frame of type %u, %u bytes, ignored", type, length); return kMore; }
    return length > kMostPayload ? kTooLong : kFrame;
  }
  // One frame of type 4 into payload, `length` bytes.
  bool receive(uint32_t limitUs)
  {
    const uint64_t from = bus.now();
    uint32_t waited = 0, bytes = 0;
    for (;;) {
      if (!wanted()) return false;
      if (crashed && bus.now() - crashedAt >= 200000) return fail(Fault::Crashed);      // 200 ms for the rest of its words
      const bool late = waited >= limitUs || bus.now() - from >= limitUs;
      if (get(kBtif + 0x14) & kBtifHasData) {
        const Taken t = take(getData());
        if (t == kFrame) return true;
        if (t == kTooLong) { bus.note("connsys: a frame of %u bytes is too long", length); return fail(Fault::SerialReceive); }
        if (++bytes > kMostNoise) { bus.note("connsys: only noise on the serial link"); return fail(Fault::SerialReceive); }
        continue;
      }
      if (late) { bus.note("connsys: no complete answer, %u bytes came", bytes); return fail(Fault::SerialReceive); }
      const uint32_t us = heads || waited < 20000 ? 20 : waited < 100000 ? 200 : 1000;
      bus.delay(us); waited += us;
    }
  }

  // One command and its answer. Complete frames that answer something else (an event of the firmware) are noted and passed over, the time limit goes on.
  bool ask(const Command &c, uint32_t &ms)
  {
    const uint64_t from = bus.now(), limit = uint64_t(c.limitMs) * 1000;
    if (!send(c.send, c.bytes)) return false;
    for (uint32_t others = 0;; others++) {
      const uint64_t gone = bus.now() - from;
      if (!receive(gone < limit ? uint32_t(limit - gone) : 0)) return false;
      ms = uint32_t((bus.now() - from) / 1000);
      uint8_t a[10] = {};
      for (uint32_t k = 0; k < sizeof(a) && k < length; k++) a[k] = payload[k];
      const bool ours = length >= 2 && a[0] == 2 && a[1] == c.send[1];
      bus.note("connsys: %s: %u ms, %s of %u bytes: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x", c.what, ms, ours ? "answer" : "something else", length, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9]);
      if (ours) break;
      if (others >= 16) return fail(Fault::SerialReceive);
    }
    if (length < 5 || (uint32_t(payload[3]) << 8 | payload[2]) + 4 != length || payload[4] != 0) return fail(Fault::Answer);
    bool same = length == 4u + c.wantBytes;
    for (uint32_t k = 0; same && k < c.wantBytes; k++) same = payload[4 + k] == c.want[k];
    if (!same) bus.note("connsys: this answer is not the vendor's, but its state is good");
    return true;
  }
  // Empties the link: until 5 ms pass without a byte, at most about 50 ms. Last words among it are noticed. Returns the number of bytes, the first ones in p.
  uint32_t drain(uint8_t *p, uint32_t room)
  {
    uint32_t n = 0;
    for (uint32_t quiet = 0, all = 0; quiet < 25 && all < 250 && n < 2048; all++) {
      quiet++;
      while (n < 2048 && get(kBtif + 0x14) & kBtifHasData) { const uint8_t b = getData(); if (n < room) p[n] = b; n++; quiet = 0; take(b); }
      bus.delay(200);
    }
    if (heads == 4 && (head[1] >> 4 & 7) == 5) {      // last words that stopped in the middle: what is there is better than nothing
      if (!crashed) { crashed = true; crashedAt = bus.now(); }
      if (textsTold++ < 8) { const uint32_t there = taken < length ? taken : length; tellText("the firmware says (cut)", payload, there < 240 ? there : 240); }
    }
    heads = 0;
    return n;
  }
  // After a failed wait: if it was in the middle of last words, they are told and are the reason.
  bool cutWords()
  {
    if (first != Fault::SerialReceive || heads != 4 || (head[1] >> 4 & 7) != 5) return false;
    first = Fault::None; firstStep = "";
    uint8_t none[1];
    drain(none, 0);
    return fail(Fault::Crashed);
  }
  // Only what the serial link brought up may be passed over, never a stop or a register fault.
  bool forgive()
  {
    if (first != Fault::SerialReceive && first != Fault::Answer) return false;
    first = Fault::None; firstStep = "";
    uint8_t a[8] = {};
    const uint32_t n = drain(a, sizeof(a));      // what is still on its way shall not be taken for the next answer
    if (n) bus.note("connsys: %u late bytes dropped: %02x %02x %02x %02x %02x %02x %02x %02x", n, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
    if (crashed) return fail(Fault::Crashed);
    return first == Fault::None;
  }
  bool commands()
  {
    for (uint32_t i = 0; i < sizeof(kCommands) / sizeof(*kCommands); i++) {
      const Command &c = kCommands[i];
      step = c.what;
      if (!wanted()) return false;
      uint32_t ms = 0;
      bool good = ask(c, ms);
      if (!good && i == kQuery && first == Fault::SerialReceive && forgive()) {
        wake();
        good = ask(c, ms);
      }
      if (!good) {
        if (c.needed) return cutWords();
        if (!forgive()) return false;
        missing |= 1u << i;
        bus.note("connsys: %s: no good answer; the start goes on without it", c.what);
      }
      if (i == kCalibration) calibrationTime = ms;
    }
    if (crashed) return fail(Fault::Crashed);
    tellCrash();      // to learn what a healthy one leaves there
    return first == Fault::None;
  }

  // ---- off ----
  // scpsys_bus_protect_enable: from the first to the last, each one answers, at most 1 s each (0x42f0-0x4314). After a failure the vendor opens the
  // steps before it again (0x43a0); ours leave them closed: nothing uses the bus any more, and a later off() begins with the first step.
  // dead: the domain has gone off by itself. The steps are asked for all the same, so that the bus is shut, but there is nothing left to wait for.
  bool closeBus(bool dead)
  {
    struct Step { uint32_t set, state, bits; };
    static constexpr Step steps[] = { { kProtectSet, kProtectState, 0x42000 }, { kProtectSet, kProtectState, 0x4000 }, { kProtect2Set, kProtect2State, 0x400 } };
    for (const Step &s : steps) {
      put(s.set, s.bits);
      if (until(10, dead ? 1000 : 100000, [&] { return (get(s.state) & s.bits) == s.bits; })) continue;
      bus.note("connsys: bus protection %#x: %#x, wanted %#x", s.state, get(s.state), s.bits);
      if (!dead) return false;
    }
    return true;
  }
  bool wentOff()
  {
    if (until(10, 100000, [this] { return ((get(kStatus) | get(kStatus2)) & kConnBit) == 0; })) { bus.delay(100); return true; }
    stuck = true;
    bus.note("connsys: the domain does not go off: %#x %#x; the supplies stay ON", get(kStatus), get(kStatus2));
    return fail(Fault::OffFailed);
  }
};
}
#endif
