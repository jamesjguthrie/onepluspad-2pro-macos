// SPDX-License-Identifier: BSD-2-Clause-Patent
// The MT6789's Wi-Fi core up to a running firmware: ownership, DMA engine and rings, the download of the Wi-Fi image, commands and their answers, and the
// question what it can do. On top of a radio that T30Conn.h has started. start() and alive() send nothing on the air and switch no network on;
// order(), manage() and send() are for T30WlanStation.h, which has the calibration data and the country set before it uses them for anything else.
// Facts: work/wifi/chip/{registers,descriptors,commands,firmware-image}.txt (the tablet's own wlan_drv_gen4m_6789.ko), with these read again in the
// module: scheduler word 0x601c = 0x00180001 (asicPcieDmaShdlInit 0x17dbfc; registers.txt has only the 1), 0x4208 = ... | 0x44001875 (asicPdmaConfig
// 0x17e204-0x17e234, addresses of 36 bits), receive index N - 1 (halWpdmaInitRxRing 0xefdd8), answers to start-up commands: id 1, state at +28, 3 s
// (wlanConfigWifiFuncStatus 0x18585c-0x185898), ready bits 2.5 s (wlanCheckWifiFunc 0x206c0). The code is ours.
//   Conn: core(pa, v), setCore(pa, v), loadPart(at, p, n), stopAsked(), on(): T30Conn.h.   Bus: memRead, memWrite, barrier, delay, now, note, as there.
// Rules: all rings and buffers lie at fixed places in the 6 MB at 0xBF000000 (dma()), the hardware keeps the core out of all other memory. That memory
// belongs to nobody else and is never given back, so a chip that still writes after a failed stop() writes only there. The memory test is refused while
// the domain is on. stop() comes before Conn::off(): with a transfer under way the bus does not close. The interrupt stays masked: rings are looked at.
// The shell's one lock is around every public function. An object holds a buffer of 2 KB: not for the stack.
#ifndef T30_WLAN_H
#define T30_WLAN_H
#include "T30Conn.h"

namespace t30wlan {
enum : uint32_t {
  kOwn = 0x18007000, kOwnTake = 2, kOwnFirmware = 1,                   // bit 0: the registers belong to the firmware
  kLineOn = 0x18007008, kReadyBits = 0x180c1140, kReadyBoth = 6, kModemPath = 0x180080d0, kModemBit = 1u << 23,
  kCoreReset = 0x18004100, kSleepGuard = 0x18004154, kGuardOn = 1, kGuardReady = 1u << 16, kKeepAwake = 0x18004160, kErrorMask = 0x180041f4,
  kIntState = 0x18004200, kIntMask = 0x18004204, kDma = 0x18004208, kDmaTx = 1, kDmaTxBusy = 2, kDmaRx = 4, kDmaRxBusy = 8, kDmaBypass = 1u << 9,
  kDmaClear = 0x04000400, kDmaSet = 0x44001870,                        // burst 3, write back, multi 2, little endian, addresses of 36 bits, clock never gated
  kDmaIndexReset = 0x1800420c, kDmaPause = 0x18004224, kRxLevels = 0x18004260, kRxLevels2 = 0x18004264,
  kTxRing = 0x18004300, kRxRing = 0x18004400, kTxHigh = 0x18004500, kRxHigh = 0x18004580,      // + 16 n: base, count, processor's index, engine's index; + 4 n: address bits 32-35
  kShare = 0x18006000,
  // descriptor, 16 bytes: buffer | control | second buffer | high address bits
  kDone = 1u << 31, kLast = 1u << 30, kLengthAt = 16, kLengthMask = 0x3fff,
  // commands: 64 bytes in front of the data
  kHead = 64, kBlock = 2048, kSlot = 4096, kRxBytes = 2048, kRxHead = 20,      // kRxHead: 20 here, 16 in the open driver for other chips
  kCmdDownload = 1, kCmdStart = 2, kCmdCapability = 0x8a, kEventCrash = 0xf0,
  kPartEncrypted = 1, kPartKey = 6, kPartMode = 0x10, kPartStart = 0x20, kPartSkip = 0x40, kPartEmi = 0x80,
};

enum class Fault : uint8_t { None, Order, Image, Reach, Own, Stop, Send, NoAnswer, Refused, Answer, NotReady, Stopped, Crashed };
static inline const char *name(Fault f)
{
  constexpr const char *n[] = { "none", "not in this order", "Wi-Fi image", "the core can not be reached", "the firmware keeps the registers", "the DMA engine does not stop", "a block is not taken", "no answer",
    "the firmware refuses", "answer", "the Wi-Fi firmware does not get ready", "stopped from outside", "the Wi-Fi firmware has crashed" };
  static_assert(sizeof(n) / sizeof(*n) == size_t(Fault::Crashed) + 1);
  return size_t(f) < sizeof(n) / sizeof(*n) ? n[size_t(f)] : "?";
}

// Places in the 6 MB. Ring 0 (data) has descriptors only: its frames lie at kPlaces.
struct Ring { uint32_t number, count, table, buffers, slot; };
static constexpr Ring kTxData = { 0, 64, 0x0000, 0, 0 }, kTxBlocks = { 3, 16, 0x0400, 0x10000, kSlot }, kTxCommands = { 15, 16, 0x0800, 0x20000, kSlot };
static constexpr Ring kRxFrames = { 0, 256, 0x1000, 0x80000, kRxBytes }, kRxEvents = { 1, 64, 0x2000, 0x40000, kRxBytes };
static constexpr uint32_t kUsed = 0x100000;                            // of the 6 MB
static_assert(kTxBlocks.buffers + kTxBlocks.count * kSlot <= kTxCommands.buffers && kTxCommands.buffers + kTxCommands.count * kSlot <= kRxEvents.buffers);
static_assert(kRxEvents.buffers + kRxEvents.count * kRxBytes <= kRxFrames.buffers && kRxFrames.buffers + kRxFrames.count * kRxBytes == kUsed && kUsed <= t30conn::kPoolSize);
static_assert(kTxData.table + kTxData.count * 16 <= kTxBlocks.table && kTxBlocks.table + 256 <= kTxCommands.table && kTxCommands.table + 256 <= kRxFrames.table && kRxFrames.table + 4096 <= kRxEvents.table && kRxEvents.table + 1024 <= kTxBlocks.buffers);
static_assert(kHead + kBlock <= kSlot);
static constexpr uint32_t kPlaces = kUsed, kTokens = 256;              // data frames on their way out: 512 KB behind the rings
static_assert(kPlaces + kTokens * kRxBytes <= t30conn::kPoolSize);

// What the firmware says about itself. The address itself is not kept: it must not get into a log.
struct Ability { uint32_t parts, tags /* bit n: tag n came */, hardware, software, adie; bool address; uint8_t phyBytes, phy[12]; };      // phy: HT, VHT, 5 GHz, widest, streams, two bands, LDPC tx rx, STBC tx rx, bands, HE
struct Counts { uint32_t events, frames, others, pieces; };            // frames: anything that is no event; others: too short or cut; pieces: longer than one buffer

template <class Conn, class Bus> class Wlan {
public:
  Wlan(Conn &connsys, Bus &hardware) : conn(connsys), bus(hardware) {}
  bool on() const { return up; }                                       // the firmware runs and has answered
  Fault fault() const { return first; }
  const char *where() const { return firstStep; }
  const Counts &counts() const { return seen; }
  uint32_t readyMs() const { return readyTime; }
  void forget() { first = Fault::None; firstStep = ""; }

  // Everything up to the answer what it can do. When it fails the DMA engine is stopped again; the caller then switches the radio off.
  bool start(const uint8_t *file, size_t size, Ability &can)
  {
    can = Ability{};
    forget();
    step = "begin";
    if (up || touched || !conn.on()) return fail(Fault::Order);
    seen = Counts{}; readyTime = 0; crashed = false; told = 0; sequence = 0;
    if (check(file, size) && own() && engine() && load(file) && run() && ask(can)) { up = true; return true; }
    tell();
    stop();
    return false;
  }

  // While it runs: ready bits, ownership, what came in, and the question again.
  bool alive(Ability &can)
  {
    can = Ability{};
    step = "running";
    if (!up) return fail(Fault::Order);
    if (crashed) return fail(Fault::Crashed);
    uint32_t ready, owner;
    if (!get(kReadyBits, ready) || !get(kOwn, owner)) return false;
    if (owner & kOwnFirmware) return fail(Fault::Own);
    if ((ready & kReadyBoth) != kReadyBoth) { bus.note("wlan: ready bits %#x", ready); return fail(Fault::NotReady); }
    return ask(can);
  }

  // ---- for T30WlanStation.h, only while on() ----
  // A command that is not answered by itself: true means that it lies in the ring, not that the firmware liked it.
  bool order(uint8_t id, const uint8_t *p, uint32_t n)
  {
    step = "order";
    if (!up) return fail(Fault::Order);
    if (n > kBlock) return fail(Fault::Send);
    uint32_t h[kHead / 4];
    if (!++sequence) sequence = 1;
    fillHead(h, n, id, sequence, false, false);
    h[9] |= 1u << 16;                                                  // +0x26: 1 = set
    return push(kTxCommands, commandsHead, h, p, n);
  }
  bool taken() { step = "orders"; return up ? drained(kTxCommands, commandsHead) : fail(Fault::Order); }
  // A management frame for the firmware to send: its 8 words, then the frame.
  bool manage(const uint32_t (&txd)[8], const uint8_t *frame, uint32_t n)
  {
    step = "management frame";
    if (!up) return fail(Fault::Order);
    if (n < 24 || n > 1024) return fail(Fault::Send);
    uint32_t h[kHead / 4];
    for (uint32_t i = 0; i < 8; i++) h[i] = txd[i];
    for (uint32_t i = 0; i < 8; i++) h[8 + i] = word(frame, n, 4 * i);
    return pushBytes(kTxCommands, commandsHead, h, frame + 32 < frame + n ? frame + 32 : frame, n > 32 ? n - 32 : 0, 32 + n);
  }
  // Data: the frame lies in a place of the 6 MB (kTokens places behind the rings) until the chip gives its number back.
  static constexpr uint32_t place(uint32_t token) { return dma(kPlaces + token * kRxBytes); }
  bool send(uint32_t token, const uint32_t (&txd)[8], uint32_t n)       // the frame has been written to place(token) + kHead before
  {
    step = "data frame";
    if (!up) return fail(Fault::Order);
    if (token >= kTokens || n < 14 || n > kRxBytes - kHead) return fail(Fault::Send);
    const uint32_t b = place(token), index = kTxRing + kTxData.number * 16;
    uint32_t v;
    const Seen s = until(index + 12, 100, 200000, false, v, [&](uint32_t x) { return (dataHead + 1) % kTxData.count != x; });
    if (s != kYes) return s == kLost ? false : fail(Fault::Send);
    for (uint32_t i = 0; i < 8; i++) bus.memWrite(b + 4 * i, txd[i]);
    bus.memWrite(b + 32, token | 0x8000); bus.memWrite(b + 36, 0);
    bus.memWrite(b + 40, b + kHead); bus.memWrite(b + 44, n | 0x8000);
    for (uint32_t i = 48; i < kHead; i += 4) bus.memWrite(b + i, 0);
    const uint32_t d = descriptor(kTxData, dataHead);
    bus.memWrite(d, b); bus.memWrite(d + 8, 0); bus.memWrite(d + 12, 0); bus.memWrite(d + 4, kHead << kLengthAt | kLast);
    bus.barrier();
    dataHead = (dataHead + 1) % kTxData.count;
    return put(index + 8, dataHead);
  }
  bool roomForData() { step = "data ring"; uint32_t v; return up && get(kTxRing + kTxData.number * 16 + 12, v) && (dataHead + 1) % kTxData.count != v; }
  // What came in, one at a time, into packet(). None: nothing there, or a fault.
  enum class In : uint8_t { None, Event, Frame, Freed, Other };
  In receive()
  {
    step = "receive";
    if (!up) return In::None;
    if (!take(kRxEvents) && (first != Fault::None || !take(kRxFrames))) return In::None;
    if (first != Fault::None) return In::None;
    if (length < 8) { seen.others++; return In::Other; }
    const uint32_t w = dataWord(0), n = w & 0xffff, type = w >> 29;
    if (n < 8 || n > length) { seen.others++; return In::Other; }
    length = n;
    if (type == 6) return In::Freed;                                   // 10 bytes with one number
    if (n < kRxHead) { seen.others++; return In::Other; }
    if (type == 2 || (type == 7 && (w >> 16 & 15) == 1)) { seen.frames++; return In::Frame; }
    if (type != 7 || length < kRxHead + 8) { seen.others++; return In::Other; }
    seen.events++;
    if (data[kRxHead + 4] == kEventCrash) { crashed = true; fail(Fault::Crashed); return In::None; }
    return In::Event;
  }
  const uint8_t *packet() const { return data; }
  uint32_t packetBytes() const { return length; }
  bool reachable() { step = "running"; uint32_t v; if (!get(kOwn, v)) return false; return !(v & kOwnFirmware) || fail(Fault::Own); }
  bool stopping() const { return conn.stopAsked(); }

  // The radio is off: whatever stop() could not do is done with.
  void gone() { up = touched = false; }

  // Before the radio goes off, from any state, also twice. True: the engine is idle, or there is nothing left that could run.
  bool stop()
  {
    up = false;
    if (!touched) return true;
    step = "stop";
    if (!conn.on()) { touched = false; return true; }                  // the radio has been switched off without us
    uint32_t owner;
    if (!conn.core(kOwn, owner)) { touched = false; bus.note("wlan: the core can not be reached any more: nothing to stop"); return true; }
    if (owner & kOwnFirmware && !takeOwn(true)) return fail(Fault::Own);
    if (!put(kIntMask, 0) || !put(kLineOn, 0)) return false;
    const bool idle = quiet();
    touched = false;
    bus.note("wlan: DMA engine %s; %u events, %u frames, %u others, %u pieces came", idle ? "stopped" : "NOT IDLE", seen.events, seen.frames, seen.others, seen.pieces);
    return idle || fail(Fault::Stop);
  }

private:
  Conn &conn; Bus &bus;
  Fault first = Fault::None; const char *firstStep = "", *step = "";
  bool up = false, touched = false /* the engine may have been switched on */, crashed = false;
  uint8_t sequence = 0;
  uint32_t blocksHead = 0, commandsHead = 0, dataHead = 0, tail[2] = {}, told = 0, readyTime = 0;
  bool inPiece[2] = {};
  Counts seen = {};
  t30conn::WifiImage image = {};
  uint32_t entry = 0;
  uint32_t length = 0;                                                 // of what lies in data
  uint8_t data[kRxBytes] = {};

  bool fail(Fault f)
  {
    bus.note("wlan: FAULT: %s (%s)", name(f), step);
    if (first == Fault::None) { first = f; firstStep = step; }
    return false;
  }
  bool get(uint32_t pa, uint32_t &v) { return conn.core(pa, v) || fail(Fault::Reach); }
  bool put(uint32_t pa, uint32_t v) { return conn.setCore(pa, v) || fail(Fault::Reach); }
  bool set(uint32_t pa, uint32_t mask, uint32_t bits) { uint32_t v; return get(pa, v) && put(pa, (v & ~mask) | bits); }
  // Looks until ok(value) or the time is over. always: also while a stop is asked for.
  enum Seen : uint8_t { kYes, kNever, kLost };
  template <class Ok> Seen until(uint32_t pa, uint32_t us, uint32_t limitUs, bool always, uint32_t &v, Ok ok)
  {
    const uint64_t from = bus.now();
    for (;;) {
      const bool late = bus.now() - from >= limitUs;
      if (!get(pa, v)) return kLost;
      if (ok(v)) return kYes;
      if (!always && conn.stopAsked()) { fail(Fault::Stopped); return kLost; }
      if (late) return kNever;
      bus.delay(us);
    }
  }

  // ---- the only way to an address for the engine ----
  static constexpr uint32_t dma(uint32_t at) { return t30conn::kPoolBase + at; }
  static uint32_t descriptor(const Ring &r, uint32_t i) { return dma(r.table + (i % r.count) * 16); }
  static uint32_t buffer(const Ring &r, uint32_t i) { return dma(r.buffers + (i % r.count) * r.slot); }

  // ---- the image: all of it is looked at before anything is touched ----
  bool check(const uint8_t *file, size_t size)
  {
    step = "image";
    const char *why = t30conn::parseWifiImage(file, size, image);
    uint32_t entries = 0;
    for (uint32_t i = 0; !why && i < image.regions; i++) {
      const t30conn::Region &r = image.region[i];
      if (r.feature & (kPartSkip | 0x08)) why = "a region with an unknown feature";
      else if (r.feature & kPartStart) { entries++; entry = r.address; if (r.feature & kPartEmi) why = "the first instruction is not in the chip's own memory"; }
    }
    if (!why && entries != 1) why = "not exactly one start address";
    if (why) { bus.note("wlan: Wi-Fi image: %s", why); return fail(Fault::Image); }
    bus.note("wlan: Wi-Fi image %s, built %s, %u regions, starts at %#x", image.version, image.build, image.regions, entry);
    return true;
  }

  bool takeOwn(bool always)
  {
    uint32_t v;
    if (!put(kOwn, kOwnTake)) return false;
    const Seen s = until(kOwn, 1000, 3000000, always, v, [](uint32_t x) { return !(x & kOwnFirmware); });
    return s == kYes;
  }
  bool own()
  {
    step = "ownership";
    if (!takeOwn(false)) return first != Fault::None ? false : fail(Fault::Own);
    uint32_t v;
    if (!get(kModemPath, v)) return false;
    return !(v & kModemBit) || put(kModemPath, v & ~kModemBit);        // the vendor's first write: 1 only with its way to the modem
  }

  // The engine off, idle, its indexes and its scheduler reset. asicPdmaConfig 0x17e360-0x17e408.
  bool quiet()
  {
    uint32_t v;
    if (!set(kDma, kDmaTx | kDmaRx, 0)) return false;
    Seen s = until(kDma, 1000, 100000, true, v, [](uint32_t x) { return !(x & (kDmaTxBusy | kDmaRxBusy)); });
    if (s == kLost) return false;
    bool idle = s == kYes;
    if (!idle) bus.note("wlan: DMA engine busy: %#x", v);
    if (!put(kDmaIndexReset, 0xffffffff) || !set(kSleepGuard, kGuardOn, kGuardOn)) return false;
    s = until(kSleepGuard, 20, 400000, true, v, [](uint32_t x) { return (x & kGuardReady) != 0; });
    if (s == kLost) return false;
    if (s != kYes) { idle = false; bus.note("wlan: the engine's bus is not idle: %#x", v); }
    return put(kCoreReset, 0x20) && put(kCoreReset, 0x30) && set(kSleepGuard, kGuardOn, 0) && idle;
  }
  bool layOut(const Ring &r, bool receives)
  {
    for (uint32_t i = 0; i < r.count; i++) {
      const uint32_t d = descriptor(r, i);
      bus.memWrite(d, receives ? buffer(r, i) : 0); bus.memWrite(d + 4, receives ? r.slot << kLengthAt : kDone); bus.memWrite(d + 8, 0); bus.memWrite(d + 12, 0);
    }
    bus.barrier();
    const uint32_t at = (receives ? kRxRing : kTxRing) + r.number * 16;
    return put((receives ? kRxHigh : kTxHigh) + r.number * 4, 0) && put(at, dma(r.table)) && put(at + 8, receives ? r.count - 1 : 0) && put(at + 4, r.count);
  }
  bool engine()
  {
    step = "DMA engine";
    touched = true;
    if (!put(kIntMask, 0)) return false;
    if (!quiet() && first != Fault::None) return false;                // not idle is only told: nothing was under way since the power came, and the reset has been done
    if (!put(kIntState, 0xffffffff) || !set(kDma, kDmaClear, kDmaSet)) return false;
    blocksHead = commandsHead = dataHead = tail[0] = tail[1] = 0; inPiece[0] = inPiece[1] = false;
    if (!layOut(kTxData, false) || !layOut(kTxBlocks, false) || !layOut(kTxCommands, false) || !layOut(kRxFrames, true) || !layOut(kRxEvents, true)) return false;
    // Two groups with 3 to 4095 pages, none for the others; queues 0-3 to the first, 4-7 to the second.
    if (!set(kShare + 0x1c, 0x0fff0fff, 0x00180001) || !put(kShare + 0x10, 0xfffc0000)) return false;
    for (uint32_t i = 0; i <= 14; i++) if (!put(kShare + 0x20 + 4 * i, i < 2 ? 0x0fff0003 : 0)) return false;
    if (!put(kShare + 0xd0, 0x11110000)) return false;
    uint32_t v;
    if (!set(kDma, 0, kDmaTx | kDmaRx) || !put(kDmaPause, 0) || !put(kErrorMask, 0x3c) || !set(kKeepAwake, 0x10, 0x10) || !put(kRxLevels, 0x20002) || !put(kRxLevels2, 0x20002) || !put(kLineOn, 1) || !get(kDma, v)) return false;
    bus.note("wlan: DMA engine on: %#x", v);
    return true;
  }

  // ---- sending ----
  static uint32_t word(const uint8_t *p, uint32_t n, uint32_t i)       // filled up with 0 behind the end
  {
    uint32_t v = 0;
    for (uint32_t k = 0; k < 4 && i + k < n; k++) v |= uint32_t(p[i + k]) << 8 * k;
    return v;
  }
  // head: the 16 words in front of the data
  bool push(const Ring &r, uint32_t &next, const uint32_t (&head)[kHead / 4], const uint8_t *p, uint32_t n) { return pushBytes(r, next, head, p, n, kHead + n); }
  bool pushBytes(const Ring &r, uint32_t &next, const uint32_t (&head)[kHead / 4], const uint8_t *p, uint32_t n, uint32_t all)
  {
    const uint32_t index = kTxRing + r.number * 16;
    uint32_t v;
    // one place stays free: next index equal to the engine's means empty
    const Seen s = until(index + 12, 100, 1000000, false, v, [&](uint32_t x) { return (next + 1) % r.count != x; });
    if (s != kYes) return s == kLost ? false : fail(Fault::Send);
    const uint32_t b = buffer(r, next), d = descriptor(r, next);
    for (uint32_t i = 0; i < kHead / 4; i++) bus.memWrite(b + 4 * i, head[i]);
    for (uint32_t i = 0; i < n; i += 4) bus.memWrite(b + kHead + i, word(p, n, i));
    bus.memWrite(d, b); bus.memWrite(d + 8, 0); bus.memWrite(d + 12, 0);
    bus.memWrite(d + 4, all << kLengthAt | kLast);
    bus.barrier();                                                     // all of it is in memory before the engine hears of it
    next = (next + 1) % r.count;
    return put(index + 8, next);
  }
  // asicFillInitCmdTxd, asicFillCmdTxd. early: a command of the start; block: a piece of the image (then there is no command).
  static void fillHead(uint32_t (&h)[kHead / 4], uint32_t n, uint8_t id, uint8_t number, bool early, bool block)
  {
    for (uint32_t &w : h) w = 0;
    h[0] = (kHead + n) | (block ? 0xf800u : 0x8000u) << 16;            // to the processor: queue 0x1e for the image, 0 for commands
    h[1] = 0xa000 | (block ? 3u : 2u) << 24;
    h[8] = kHead + n - 0x20;
    h[9] = block ? 0 : id | 0xa000u | uint32_t(number) << 24;          // +0x26: 0 = a question
    if (!early && !block) h[10] = 3u << 16;                            // +0x2a, the processor it is for: 3 in the vendor's driver
  }
  bool drained(const Ring &r, uint32_t next)
  {
    uint32_t v;
    const Seen s = until(kTxRing + r.number * 16 + 12, 100, 1000000, false, v, [&](uint32_t x) { return x == next; });
    if (s == kNever) { bus.note("wlan: ring %u: sent up to %u, taken up to %u", r.number, next, v); return fail(Fault::Send); }
    return s == kYes;
  }

  // ---- receiving ----
  // The next filled buffer of a ring into data. False: none, or the core is gone (then there is a fault).
  bool take(const Ring &r)
  {
    uint32_t &at = tail[r.number];
    const uint32_t d = descriptor(r, at), control = bus.memRead(d + 4);
    if (!(control & kDone)) return false;
    bus.barrier();                                                     // the data are read after the mark that they are there
    length = control >> kLengthAt & kLengthMask;
    const bool whole = control & kLast && !inPiece[r.number] && length <= kRxBytes;
    if (!whole) { seen.pieces++; length = 0; }
    inPiece[r.number] = !(control & kLast);
    const uint32_t b = buffer(r, at);
    for (uint32_t i = 0; i < length; i += 4) { const uint32_t v = bus.memRead(b + i); for (uint32_t k = 0; k < 4 && i + k < length; k++) data[i + k] = uint8_t(v >> 8 * k); }
    bus.memWrite(d, b); bus.memWrite(d + 8, 0); bus.memWrite(d + 12, 0); bus.memWrite(d + 4, r.slot << kLengthAt);
    bus.barrier();
    const uint32_t mine = at;
    at = (at + 1) % r.count;
    return put(kRxRing + r.number * 16 + 8, mine);
  }
  uint32_t dataWord(uint32_t i) const { return word(data, length, i); }
  // Event: descriptor of 20 bytes, then length, kind, id, sequence number. True: an event; `length` is then its own length.
  bool isEvent()
  {
    if (length < kRxHead + 8) { if (length) seen.others++; return false; }
    const uint32_t w = dataWord(0), n = w & 0xffff;
    if (w >> 29 != 7 || (w >> 16 & 15) == 1) { seen.frames++; return false; }      // 7 with a 1 there: a management frame that comes this way
    if (n < kRxHead + 8 || n > length) { seen.others++; return false; }
    length = n; seen.events++;
    return true;
  }
  // The answer with this number into data. Events nobody asked for are counted, the first ones named by their id only: what they hold may be private.
  bool wait(uint8_t number, uint32_t limitMs)
  {
    const uint64_t from = bus.now();
    for (uint32_t looks = 0;; looks++) {
      const bool late = bus.now() - from >= uint64_t(limitMs) * 1000;
      static constexpr const Ring *both[] = { &kRxEvents, &kRxFrames };
      for (const Ring *r : both) for (uint32_t k = 0; k < r->count && take(*r); k++) {
        if (!isEvent()) continue;
        const uint8_t id = data[kRxHead + 4], n = data[kRxHead + 5];
        const bool unasked = id == 0x0a || id == 0x0b || id == 0x0d || (id >= 0x0f && id <= 0x14) || id == 0x27;      // they carry numbers of their own
        if (n == number && id != kEventCrash && !unasked) return true;
        if (told++ < 16) bus.note("wlan: event %#x of %u bytes, number %u, not asked for", id, length, n);
        if (id == kEventCrash) { crashed = true; return fail(Fault::Crashed); }
      }
      if (first != Fault::None) return false;
      if (conn.stopAsked()) return fail(Fault::Stopped);
      if (late) { uint32_t v; return get(kOwn, v) && fail(Fault::NoAnswer); }      // the wait looks at memory only: is the core still there?
      bus.delay(looks < 100 ? 100 : 1000);
    }
  }
  bool command(uint8_t id, const uint8_t *p, uint32_t n, bool early, uint32_t limitMs)
  {
    uint32_t h[kHead / 4];
    if (!++sequence) sequence = 1;                                     // 0: events that answer nothing
    fillHead(h, n, id, sequence, early, false);
    return push(kTxCommands, commandsHead, h, p, n) && wait(sequence, limitMs);
  }
  // A command of the start: its answer has the id 1 and a state.
  bool early(uint8_t id, const uint32_t *v, uint32_t words)
  {
    uint8_t p[12];
    for (uint32_t i = 0; i < words * 4; i++) p[i] = uint8_t(v[i / 4] >> 8 * (i % 4));
    if (!command(id, p, words * 4, true, 3000)) return false;
    if (length < kRxHead + 9 || data[kRxHead + 4] != 1) { bus.note("wlan: answer to %u: id %#x, %u bytes: %08x %08x %08x %08x %08x %08x %08x %08x", id, data[kRxHead + 4], length, dataWord(0), dataWord(4), dataWord(8), dataWord(12), dataWord(16), dataWord(20), dataWord(24), dataWord(28)); return fail(Fault::Answer); }
    if (data[kRxHead + 8]) { bus.note("wlan: the firmware answers %u with state %u", id, data[kRxHead + 8]); return fail(Fault::Refused); }
    return true;
  }

  // ---- the start ----
  bool load(const uint8_t *file)
  {
    for (uint32_t i = 0; i < image.regions; i++) {
      const t30conn::Region &r = image.region[i];
      const uint8_t *const p = file + r.at;
      step = "download";
      if (conn.stopAsked()) return fail(Fault::Stopped);
      if (r.feature & kPartEmi) {
        if (!conn.loadPart(r.address - t30conn::kFwWindow, p, r.bytes)) return fail(Fault::Image);
      } else {
        const uint32_t ask[3] = { r.address, r.bytes, 0x80000000u | (r.feature & kPartEncrypted ? 9 : 0) | (r.feature & kPartKey) | (r.feature & kPartMode ? 0x40 : 0) };
        if (!early(kCmdDownload, ask, 3) || !set(kDma, 0, kDmaBypass)) return false;
        for (uint32_t at = 0; at < r.bytes; at += kBlock) {
          const uint32_t n = r.bytes - at < kBlock ? r.bytes - at : kBlock;
          uint32_t h[kHead / 4];
          fillHead(h, n, 0, 0, true, true);
          if (!push(kTxBlocks, blocksHead, h, p + at, n)) return false;
        }
        if (!drained(kTxBlocks, blocksHead)) return false;
      }
      bus.note("wlan: region %u: %#x, %u bytes, %s", i, r.address, r.bytes, r.feature & kPartEmi ? "copied, 0 words differ" : "sent and taken");
    }
    return true;
  }
  bool run()
  {
    step = "firmware start";
    const uint32_t ask[2] = { 1, entry };
    if (!early(kCmdStart, ask, 2)) return false;
    // Only the ready bits, as the vendor does (wlanCheckWifiFunc 0x20704-0x20750, 2.5 s from the answer on), also while the firmware has the registers; nothing else
    // is touched before they are ours again.
    const uint64_t from = bus.now();
    bool away = false;
    for (uint32_t v = 0, owner;;) {
      const bool late = bus.now() - from >= 2500000;
      if (!get(kOwn, owner)) return false;
      if (owner & kOwnFirmware && !away) { away = true; bus.note("wlan: the firmware has the registers while it starts"); }
      if (!get(kReadyBits, v)) return false;
      if ((v & kReadyBoth) == kReadyBoth) break;
      if (conn.stopAsked()) return fail(Fault::Stopped);
      if (late) { bus.note("wlan: ready bits %#x", v); return fail(Fault::NotReady); }
      bus.delay(5000);
    }
    readyTime = uint32_t((bus.now() - from) / 1000);
    bus.note("wlan: Wi-Fi firmware ready after %u ms", readyTime);
    if (!takeOwn(false)) return first != Fault::None ? false : fail(Fault::Own);
    return set(kDma, kDmaBypass, 0);
  }

  // Count (2 bytes), 2 free, then tag, length (4 bytes each) and content. Everything is untrusted.
  bool ask(Ability &can)
  {
    step = "abilities";
    if (!command(kCmdCapability, nullptr, 0, false, 5000)) return false;
    uint32_t at = kRxHead + 12;
    if (length < at + 4) { bus.note("wlan: abilities: id %#x, only %u bytes", data[kRxHead + 4], length); return fail(Fault::Answer); }
    const uint32_t n = dataWord(at) & 0xffff;
    at += 4;
    for (uint32_t i = 0; i < n; i++) {
      if (length - at < 8) { bus.note("wlan: abilities: %u of %u parts there", i, n); return fail(Fault::Answer); }
      const uint32_t tag = dataWord(at), bytes = dataWord(at + 4);
      at += 8;
      if (bytes > length - at) { bus.note("wlan: abilities: part %u is longer than what is left", i); return fail(Fault::Answer); }
      if (tag < 32) can.tags |= 1u << tag;
      if (tag == 5 && bytes >= 4) can.hardware = dataWord(at);
      if (tag == 6 && bytes >= 4) can.software = dataWord(at);
      if (tag == 7) can.address = bytes >= 6;
      if (tag == 8) { can.phyBytes = uint8_t(bytes < sizeof(can.phy) ? bytes : sizeof(can.phy)); for (uint32_t k = 0; k < can.phyBytes; k++) can.phy[k] = data[at + k]; }
      if (tag == 0x14 && bytes >= 4) can.adie = dataWord(at);
      at += bytes;
    }
    can.parts = n;
    if (!n) return fail(Fault::Answer);
    bus.note("wlan: %u abilities (tags %#x), hardware %#x, software %#x, A-die %#x, address %s", n, can.tags, can.hardware, can.software, can.adie, can.address ? "present, 6 bytes" : "MISSING");
    bus.note("wlan: radio: HT %u VHT %u 5 GHz %u widest %u streams %u two bands at once %u LDPC %u %u STBC %u %u bands %#x HE %u (%u bytes)", can.phy[0], can.phy[1], can.phy[2], can.phy[3], can.phy[4], can.phy[5], can.phy[6], can.phy[7], can.phy[8], can.phy[9], can.phy[10], can.phy[11], can.phyBytes);
    return true;
  }

  // Before everything goes off after a failed start.
  void tell()
  {
    if (!touched || first == Fault::Stopped || first == Fault::Reach) return;
    uint32_t v[11] = {};
    static constexpr uint32_t at[11] = { kOwn, kReadyBits, kDma, kIntState, kTxRing + 0x38, kTxRing + 0x3c, kTxRing + 0xf8, kTxRing + 0xfc, kRxRing + 0x0c, kRxRing + 0x18, kRxRing + 0x1c };
    for (uint32_t i = 0; i < 11; i++) {
      if (!conn.core(at[i], v[i])) return;
      if (!i && v[0] & kOwnFirmware) { bus.note("wlan: the firmware has the registers: they are not read"); return; }
    }
    bus.note("wlan: own %#x, ready %#x, DMA %#x, interrupts %#x; blocks %u/%u, commands %u/%u, frames /%u, events %u/%u (ours/the engine's)", v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10]);
    bus.note("wlan: %u events, %u frames, %u others, %u pieces; the first event buffer: %08x %08x %08x %08x %08x %08x %08x %08x", seen.events, seen.frames, seen.others, seen.pieces, first8(0), first8(1), first8(2), first8(3), first8(4), first8(5), first8(6), first8(7));
  }
  uint32_t first8(uint32_t i) { return bus.memRead(buffer(kRxEvents, 0) + 4 * i); }      // the answer to the first command of a start: nothing private
};
}
#endif
