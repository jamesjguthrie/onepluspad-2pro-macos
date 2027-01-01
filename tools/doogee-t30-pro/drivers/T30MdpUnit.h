// SPDX-License-Identifier: BSD-2-Clause-Patent
// The MT6789's picture unit ("MDP", 0x1f000000): its memory reader RDMA0 straight into its memory writer WROT0, which can turn a picture by 90
// degrees on the way. Used for one thing: a landscape picture of 32-bit pixels, W x H, into the panel's memory, H x W: panel (x, y) =
// landscape (y, H - 1 - x), the turn the GPU does today (T30MaliTurn.h).
// The writer keeps 16 or 32 lines in its own memory, 512 pixels long, so that a picture goes through in strips of 512 columns and the full height.
// A smaller picture can be enlarged on the way (Picture::outWidth, outHeight): the reader's pixels then go through one of the two scalers, by one of two ways (Way).
// What each register is for comes from the tablet's own library and from the kernel sources of related chips; the code is ours.
// The hardware is behind Io, so that the same code runs against a model of the chip on a computer (drivers/tests/t30mdp-host.cpp).
// Rules: every wait ends. The unit is in the display's power domain, which this never switches. Nothing in 0x1f000000-0x1f00cfff is touched before
// the domain is seen to be on and the unit's clock is not gated. Addresses have 32 bits; nothing starts before both memory ports are seen to go
// the way the caller asked for (around the MMU: physical addresses; through it: our tables). A unit that does not stop keeps its clocks, and
// nothing is started any more.
#ifndef T30_MDP_UNIT_H
#define T30_MDP_UNIT_H
#include "T30MdpScale.h"

namespace t30mdp {
enum : uint32_t {
  kTop = 0x10000000, kSpm = 0x10006000, kIommu = 0x14016000, kSys = 0x1f000000, kMutex = 0x1f001000, kLarb = 0x1f002000, kReader = 0x1f003000, kWriter = 0x1f00a000,
  kDisplay = 1u << 21,
  kMuxGated = 1u << 15,                                                // topckgen +0x20: bits 11:8 source, bit 15 gated; +0x24 set, +0x28 clear, +4 bit 5 take over
  kClocks = 1u << 0 | 1u << 6 | 1u << 7 | 1u << 8 | 1u << 11,          // +0x100: a 1 stops it: reader, memory port, register bus, writer, start unit; +0x104 stop, +0x108 run
  kReaderPort = kLarb + 0x380, kWriterPort = kLarb + 0x388,            // bit 0: through the MMU
  kHandle = 3, kStart = kMutex + 0x20 + 0x20 * kHandle,                // the start unit: +0 start, +0xc by whom, +0x10 and +0x14 which blocks
  kBegun = 1u << kHandle, kEnded = 1u << (16 + kHandle),               // its state register, +4
  kStrip = 512,
  // for enlarging: scaler 0 with the three blocks of the vendor's way around it (tone, contrast, sharpness: all let the picture through unchanged), scaler 1 on the short way
  kContrast = 0x1f005000, kTone = 0x1f007000, kScaler0 = 0x1f008000, kScaler1 = 0x1f009000, kSharp = 0x1f00c000,
  kLongClocks = 1u << 1 | 1u << 9 | 1u << 10 | 1u << 15, kShortClocks = 1u << 13,
};
enum Way : uint32_t { kLong, kShort, kWays };                          // reader-tone-contrast-scaler 0-sharpness-writer (the vendor's); reader-scaler 1-writer
static constexpr const char *kWayNames[kWays] = { "long way", "short way" };
struct Speed { uint32_t mhz, millivolts, source; };                    // the vendor's steps, and the core voltage each of them asks for (source 10 runs at 275 MHz: measured 2026-12-24)
static constexpr Speed kSpeeds[] = { { 229, 550, 2 }, { 344, 600, 4 }, { 436, 650, 6 }, { 594, 725, 8 } };
static constexpr uint32_t kSpeedCount = sizeof(kSpeeds) / sizeof(*kSpeeds);

struct Picture {
  uint32_t source, target;            // as the unit sees them
  uint32_t width, height;             // of the source; the target is height wide and has width rows
  uint32_t sourceRow, targetRow;      // bytes from row to row
  bool opaque;                        // the fourth byte becomes 0xff; else it is copied as it is
  uint32_t outWidth = 0, outHeight = 0;      // enlarged to this before the turn; 0: as large as it is
  bool larger() const { return outWidth != 0; }
  uint32_t wide() const { return outWidth ? outWidth : width; }
  uint32_t high() const { return outHeight ? outHeight : height; }
};

// The gate in front of a register that is not always open while the unit is: 0 for the others.
static inline uint32_t gateOf(uint32_t at)
{
  switch (at & ~0xfffu) { case kSharp: return 1u << 1; case kScaler0: return 1u << 9; case kTone: return 1u << 10; case kScaler1: return 1u << 13; case kContrast: return 1u << 15; default: return 0; }
}

// How many lines the writer collects before it writes: the vendor's rule for 32-bit pixels.
static inline uint32_t linesFor(uint32_t w, bool opaque)
{
  auto up = [](uint32_t n, uint32_t m) { return (n + m - 1) / m; };
  const uint32_t most = opaque ? 32 : 16, room = kStrip * most, a = room / (w * 2) * 2, b = up(w, a), c = up(w, b * 4) * 4;
  uint32_t n = c > w ? up(w, 4) * 4 : c;
  if (n > most) n = most;
  while (n > 4 && up(w, n) * n * n > kStrip * 32) n -= 4;
  return n;
}

template <class Io> class Unit {
public:
  explicit Unit(Io &hardware) : io(hardware) {}
  bool leftOn = false;      // it did not stop: keeps its clocks, is not used again
  bool running() const { return reached != 0; }
  uint32_t way = kLong;     // for enlarging

  // Signs that a strip is finished. Which of them this chip gives is found out by watching a first one (learn); wait() then takes the best.
  enum Sign { kWriterFlag, kUnitEnd, kWriterState, kReaderState, kStartBit, kSigns };
  static const char *signName(uint32_t s) { constexpr const char *n[kSigns] = { "writer's flag", "end in the start unit", "writer's state", "reader's state", "start bit" }; return s < kSigns ? n[s] : "none"; }
  uint32_t sign = kSigns, signValue = 0, lagUs = 0;      // lagUs: how much longer the last pixels take than the sign
  void assumeSign() { if (sign >= kSigns) { sign = kWriterFlag; signValue = 6; lagUs = 0; } }      // what the tablet showed (2026-12-24): 7 while it runs, 6 with the last pixels
  uint32_t look(uint32_t s)
  {
    switch (s) {
      case kWriterFlag: return get(kWriter + 0x1c) & 7;
      case kUnitEnd: return get(kMutex + 4) & kEnded;
      case kWriterState: return get(kWriter + 0xd0) & 1;               // of its 33 inner words the one chosen in arm(): bit 0 = frame done
      case kReaderState: return get(kReader + 0x408) >> 8 & 0x7ff;     // 1 idle, 2 waits for the start, 0x80 data running
      default: return get(kStart) & 1;
    }
  }

  bool powered() { return get(kSpm + 0x16c) & get(kSpm + 0x170) & kDisplay; }
  bool on(uint32_t speed, bool readMmu, bool writeMmu, bool scaler = false)
  {
    if (!leftOn && !reached) clocks = kClocks | (scaler ? (way == kLong ? kLongClocks : kShortClocks) : 0u);
    if (leftOn || reached) { io.note("still in use: nothing done"); return false; }
    if (!powered()) { io.note("the display domain is off (%#x %#x): nothing done", get(kSpm + 0x16c), get(kSpm + 0x170)); return false; }
    mux = get(kTop + 0x20);
    reached = 1; clock(kSpeeds[speed].source, false);
    const uint32_t now = get(kTop + 0x20);
    if ((now >> 8 & 15) != kSpeeds[speed].source || now & kMuxGated) { io.note("the clock did not change: %#x, was %#x", now, mux); return off(), false; }
    io.settle("clock %u MHz (selector %#x, was %#x, the display's source %u); next: the unit's first register", kSpeeds[speed].mhz, now, mux, now & 15);
    stopped = get(kSys + 0x100);
    reached = 2; put(kSys + 0x108, clocks);
    const uint32_t still = get(kSys + 0x100);
    if (still & clocks) { io.note("the gates did not open: %#x, were %#x", still, stopped); return off(), false; }
    io.settle("gates %#x, were %#x; next: the memory ports", still, stopped);
    ports[0] = get(kReaderPort); ports[1] = get(kWriterPort);
    starts = get(kMutex);
    reached = 3; route(readMmu, writeMmu);
    const uint32_t r = get(kReaderPort), w = get(kWriterPort);
    if ((r & 1) != readMmu || (w & 1) != writeMmu) { io.note("the memory ports did not change: %#x %#x, were %#x %#x", r, w, ports[0], ports[1]); return off(), false; }
    io.settle("ports %#x %#x, were %#x %#x; next: reset", r, w, ports[0], ports[1]);
    if (!reset()) { off(); return false; }
    return true;
  }

  bool off()
  {
    if (!reached) return !leftOn;
    if (reached >= 3) {
      put(kStart, 0); set(kWriter + 0x7c, 1, 0); set(kReader, 1, 0);
      if (busy && !reset()) { leftOn = true; io.note("the unit stays ON: its transfers did not end"); return false; }
      put(kMutex, starts); put(kReaderPort, ports[0]); put(kWriterPort, ports[1]);
    }
    if (reached >= 3 && clocks != kClocks) set(way == kLong ? kScaler0 : kScaler1, 1, 0);
    if (reached >= 2) put(kSys + 0x104, stopped & clocks);
    clock(mux >> 8 & 15, mux & kMuxGated);
    reached = 0;
    return true;
  }

  bool reset()
  {
    put(kReader + 0x8, 1);
    const bool a = wait(kReader + 0x408, 0x100, 0x100, "the reader's reset");
    put(kReader + 0x8, 0); put(kWriter + 0x10, 1);
    const bool b = wait(kWriter + 0x14, 1, 1, "the writer's reset");
    put(kWriter + 0x10, 0);
    const bool c = wait(kWriter + 0x14, 1, 0, "the writer after its reset");
    if (a && b && c) busy = false;
    return a && b && c;
  }

  // What stays the same for all strips of a picture.
  void begin(const Picture &p)
  {
    const uint32_t raw = p.opaque ? 0 : 1;
    put(kReader, 1);
    set(kReader + 0x28, 0x30071, 0x10071);
    put(kReader + 0x20, 0x1010);
    set(kReader + 0x30, 0x038cfe0f, kFormat | 0x600 | 0x20000 | raw << 25);
    set(kReader + 0x38, 0xb0000000, 0);
    put(kReader + 0x60, p.sourceRow); put(kReader + 0x90, 0);
    put(kReader + 0x200, p.larger() ? 1u << 16 : 15u << 23);           // no colour conversion; for the scaler: to brightness and colour (its colours have half the width inside)
    set(kReader + 0x240, 0x07ff007f, 0x03000020); put(kReader + 0x258, 0); put(kReader + 0x270, 0); put(kReader + 0x288, 0); set(kReader + 0x2a8, 7, 0);
    put(kReader + 0xf00, p.source); put(kReader + 0xf08, p.source); put(kReader + 0xf10, p.source);

    set(kWriter + 0x7c, 1, 1);
    put(kWriter + 0xf00, p.target); put(kWriter + 0xf04, p.target); put(kWriter + 0xf08, p.target);
    set(kWriter, 0xf131510f, 2u << 30 | 2u << 28 | 1u << 20 | raw << 16 | 0x5000 | kFormat);      // 1 << 20: by 90 degrees
    put(kWriter + 0xdc, 0); set(kWriter + 0xe0, 0x04000000, 0); set(kWriter + 0x48, 7, 0);
    put(kWriter + 0x74, 0x60010); put(kWriter + 0x30, p.targetRow); put(kWriter + 0x3c, 0); put(kWriter + 0x6c, 0);
    put(kWriter + 0x58, 0); put(kWriter + 0x84, p.larger() ? 0x41 : 0); put(kWriter + 0x54, 0xff000000); set(kWriter + 0x70, 0x80000000, 0x80000000);
    put(kWriter + 0x80, 0x100); put(kWriter + 0x50, 0); set(kWriter + 0x7c, 0x900000, 0x900000);
    if (p.larger()) scaler(p);
    io.extras(clocks);
  }
  // The same for the scaler and, on the long way, the blocks that only pass the picture on.
  void scaler(const Picture &p)
  {
    const uint32_t s = way == kLong ? kScaler0 : kScaler1;
    set(s, 0x10000, 0x10000); set(s, 0x10000, 0); set(s, 1, 1);
    put(s + 0x22c, 0);                                                 // no sharpening
    set(s + 0x4, 0x07fffdf3, 0x05290013);                              // both directions, rows first, filter 9 of its own; colours made smooth before they are halved
    set(s + 0x8, 0x0fffc290, 0);
    set(s + 0x18, 0x7fffff, scaleStep(p.width, p.wide())); set(s + 0x1c, 0x7fffff, scaleStep(p.height, p.high()));
    if (way != kLong) return;
    set(kTone, 0x30000001, 0x10000001); set(kTone + 0x4, 1, 1);
    set(kContrast, 1, 1); set(kContrast + 0x200, 0x80, 0x80); set(kContrast + 0x20, 1, 1);
    set(kSharp + 0x100, 5, 5); set(kSharp + 0x110, 3, 3); set(kSharp + 0x500, 0x101, 0);
  }

  // Everything for one strip but the start.
  void arm(const Picture &p, uint32_t x, uint32_t w)      // x, w: columns of the turned picture's source, enlarged ones if it is
  {
    const uint32_t size = p.high() << 16 | w;
    const ScaleStrip s = p.larger() ? scaleStrip(x, w, p.width, p.wide()) : ScaleStrip{ x, w, 0, 0, 0 };
    const uint32_t from = p.height << 16 | s.inWidth;
    put(kReader, 1);
    put(kReader + 0x118, s.in * 4); put(kReader + 0x120, 0); put(kReader + 0x128, 0);
    put(kReader + 0x70, from); put(kReader + 0x78, from); put(kReader + 0x80, 0);
    put(kWriter + 0x2c, x * p.targetRow + p.high() * 4 - 1);           // the last byte of the strip's first row: it writes from right to left
    put(kWriter + 0x38, 0); put(kWriter + 0x68, 0);
    put(kWriter + 0x78, size); put(kWriter + 0x24, size); put(kWriter + 0x20, 0);
    set(kWriter + 0x8, 0xffff7f00, w << 16 | linesFor(w, p.opaque) << 8); set(kWriter + 0x8, 0x77, 0);
    put(kWriter + 0x18, 0x301); put(kWriter + 0x1c, 1);                // may raise its flag; inner word 3 at +0xd0
    set(kWriter + 0x7c, 1, 1);
    if (p.larger()) armScaler(p, s, from, size);
    else { put(kSys + 0xf20, 2); put(kSys + 0xf70, 0); }               // reader to writer, writer from reader
    put(kMutex, starts | kBegun | kEnded); put(kMutex + 4, ~(kBegun | kEnded));
    put(kStart + 0x10, !p.larger() ? 0x81 : way == kLong ? 0x2b5 : 0xc1); put(kStart + 0x14, 0); set(kStart + 0xc, 7, 0);
  }
  void armScaler(const Picture &p, const ScaleStrip &s, uint32_t from, uint32_t size)
  {
    const uint32_t at = way == kLong ? kScaler0 : kScaler1; const int64_t down = scalePlace(0, p.height, p.high());
    const uint32_t part = static_cast<uint32_t>(down & (kScaleOne - 1)), whole = static_cast<uint32_t>((down - part) / kScaleOne) & 0xffff;
    set(at + 0x8, kScaleFlags, s.flags); put(at + 0x10, from);
    put(at + 0x20, s.whole); put(at + 0x24, s.part); put(at + 0x28, whole); put(at + 0x2c, part);
    put(at + 0x30, s.whole); put(at + 0x34, s.part); put(at + 0x14, size);
    if (way != kLong) { put(kSys + 0xf20, 4); put(kSys + 0xf34, 2); put(kSys + 0xf70, 2); put(kSys + 0xf84, 0); return; }
    const uint32_t w = s.inWidth, h = p.height, outW = size & 0xffff, outH = size >> 16;
    put(kTone + 0x14, from); put(kTone + 0x18, (w - 1) << 16); put(kTone + 0x1c, (h - 1) << 16);
    put(kContrast + 0x30, w << 16 | h); put(kContrast + 0x38, 0); put(kContrast + 0x34, w << 16 | h);
    put(kSharp + 0x120, outW << 16 | outH); put(kSharp + 0x124, 0); put(kSharp + 0x128, outW << 16 | outH);
    put(kSys + 0xf20, 1); put(kSys + 0xf28, 1); put(kSys + 0xf30, 0); put(kSys + 0xf70, 1); put(kSys + 0xf80, 0);
  }
  void go() { busy = true; put(kStart, 1); }
  void finish()
  {
    put(kStart, 0); set(kWriter + 0x7c, 1, 0); set(kReader, 1, 0); busy = false;
    if (clocks != kClocks) { constexpr uint32_t ways[] = { 0xf20, 0xf28, 0xf30, 0xf34, 0xf70, 0xf80, 0xf84 }; for (const uint32_t at : ways) put(kSys + at, 0); }      // the way through the scaler, off again
  }
  // For a strip that did not end: says where it hangs, stops everything. False: it cannot be stopped.
  bool giveUp()
  {
    if (clocks != kClocks) {
      const uint32_t s = way == kLong ? kScaler0 : kScaler1;
      put(s + 0x44, 2);
      io.note("scaler, %s: +0 %#x, +4 %#x, +c %#x, its inner word %#x, in %#x, out %#x", kWayNames[way], get(s), get(s + 0x4), get(s + 0xc), get(s + 0x48), get(s + 0x10), get(s + 0x14));
      put(s + 0x44, 0);
    }
    const bool good = reset(); finish(); busy = !good;      // off() tries once more, then leaves it on
    if (clocks != kClocks) {
      const uint32_t s = way == kLong ? kScaler0 : kScaler1;
      put(s, 0); put(s, 0x10000); put(s, 0);
      if (way == kLong) { put(kSharp + 0x100, 0); put(kSharp + 0x100, 2); put(kSharp + 0x100, 0); }
    }
    return good;
  }

  // One strip's end, by the sign that learn() chose. With napUs the thread sleeps for most of the strip and only watches its end; how long, follows from the strips before.
  struct Waiting { uint32_t strips, overslept; uint64_t awakeNs; } waiting = {};      // overslept: it was finished at the first look
  uint32_t napUs = 0, napMost = 0;
  void napFor(uint32_t stripUs) { if (napMost != stripUs * 97 / 100) { napMost = stripUs * 97 / 100; napUs = stripUs * 85 / 100; } }
  bool waitStrip(uint32_t mostUs)
  {
    const uint64_t from = io.nanoseconds();
    if (napUs) io.nap(napUs);
    const uint64_t woke = io.nanoseconds();
    for (uint32_t looks = 0;; looks++) {
      const uint64_t before = io.nanoseconds();      // the time from before the look: a thread kept from running in between (busy start, metal49) must look again
      const bool ended = look(sign) == signValue;
      const uint64_t now = io.nanoseconds();
      if (ended) {
        if (lagUs) io.delay(lagUs);
        waiting.strips++; waiting.awakeNs += now - woke;
        if (napUs && !looks) { waiting.overslept++; napUs = napUs > napMost / 2 + 40 ? napUs - 40 : napMost / 2; }
        else if (napUs && now - woke > 100000 && napUs < napMost) napUs += 8;
        return true;
      }
      if (before - from > uint64_t(mostUs) * 1000) break;
      if (napUs && now - woke > 3000000) io.nap(500); else io.delay(napUs ? 4 : 1);
    }
    io.note("TIMEOUT: strip not finished: flag %#x, start unit %#x, writer %#x, reader %#x, start bit %#x", look(0), get(kMutex + 4), look(2), look(3), look(4));
    return false;
  }

  bool turn(const Picture &p, uint32_t mostUs, uint64_t *slowestStrip = nullptr)
  {
    if (reached != 3 || leftOn || sign >= kSigns) return false;
    if (p.larger() && (!p.opaque || !(clocks & (way == kLong ? kLongClocks : kShortClocks)))) return false;      // the fourth byte cannot be copied through the colours' conversion; or on() was not told
    begin(p);
    const uint32_t wide = p.wide();
    for (uint32_t x = 0; x < wide; x += kStrip) {
      const uint64_t from = io.nanoseconds();
      arm(p, x, wide - x < kStrip ? wide - x : static_cast<uint32_t>(kStrip)); go();
      if (!waitStrip(mostUs)) return false;
      finish();
      if (const uint64_t n = io.nanoseconds() - from; slowestStrip && n > *slowestStrip) *slowestStrip = n;
    }
    return true;
  }

  // Starts one strip and watches all signs until long after its end, next to `arrived`: true once the strip's last pixels are in memory. A sign is
  // good when it has one value before the start and another from some moment on, and the pixels are there when they are looked at right after it: in the same
  // round of reads (a round takes some microseconds). A second run has to agree with the first. Returns false when the pixels never came.
  struct Watch { uint32_t before[kSigns], after[kSigns]; uint64_t when[kSigns], came; uint32_t round[kSigns], cameRound; };
  template <class Arrived> bool watch(const Picture &p, Watch &w, uint32_t us, Arrived arrived)
  {
    begin(p); arm(p, 0, p.width);
    for (uint32_t s = 0; s < kSigns; s++) { w.after[s] = w.before[s] = look(s); w.when[s] = 0; w.round[s] = 0; }
    w.before[kStartBit] = w.after[kStartBit] = 1;
    w.came = 0; w.cameRound = 0; uint32_t round = 0;
    const uint64_t from = io.nanoseconds(); go();
    for (uint64_t t = 0; t < uint64_t(us) * 1000 || round < 3; t = io.nanoseconds() - from) {
      round++;
      for (uint32_t s = 0; s < kSigns; s++) if (const uint32_t v = look(s); v != w.after[s]) { w.after[s] = v; w.when[s] = io.nanoseconds() - from; w.round[s] = round; }
      if (!w.came && arrived()) { w.came = io.nanoseconds() - from; w.cameRound = round; }
    }
    return w.came;
  }
  bool learn(const Watch &a, const Watch &b)
  {
    sign = kSigns; lagUs = 0; uint32_t nearly = kSigns; uint64_t lag = 0;
    for (uint32_t s = 0; s < kSigns; s++) {
      const bool same = a.after[s] != a.before[s] && a.before[s] == b.before[s] && a.after[s] == b.after[s], good = same && a.round[s] >= a.cameRound && b.round[s] >= b.cameRound &&
                        a.when[s] < a.came + 200000 && b.when[s] < b.came + 200000;
      io.note("sign %u, %s: %#x, then %#x after %llu ns; again %#x, %#x after %llu ns: %s", s, signName(s), a.before[s], a.after[s], a.when[s], b.before[s], b.after[s], b.when[s], good ? "good" : "no use");
      if (good && sign == kSigns) { sign = s; signValue = a.after[s]; }
      if (const uint64_t x = a.came - a.when[s], y = b.came - b.when[s]; same && !good && a.when[s] < a.came && b.when[s] < b.came && x < 20000 && y < 20000 && (nearly == kSigns || (x > y ? x : y) < lag)) { nearly = s; lag = x > y ? x : y; }
    }
    if (sign == kSigns && nearly < kSigns) { sign = nearly; signValue = a.after[sign]; lagUs = static_cast<uint32_t>(lag * 3 / 2000) + 2; }      // a little early: wait that much longer
    io.note("the last pixels came after %llu and %llu ns, round %u and %u; sign taken: %s, %u us more", a.came, b.came, a.cameRound, b.cameRound, signName(sign), lagUs);
    return sign != kSigns;
  }

  // For the display's address translator, off again with the old values.
  struct Translator { uint32_t base = 0, control = 0, protect = 0, interrupts[2] = {}; bool set = false; } old;
  void translate(uint32_t tables, uint32_t spare)
  {
    old = { get(kIommu), get(kIommu + 0x110), get(kIommu + 0x114), { get(kIommu + 0x120), get(kIommu + 0x124) }, true };
    io.settle("translator: tables %#x, control %#x, spare %#x, +48 %#x, +54 %#x, faults %#x %#x; next: our tables at %#x", old.base, old.control, old.protect, get(kIommu + 0x48),
              get(kIommu + 0x54), get(kIommu + 0x130), get(kIommu + 0x134), tables);
    put(kIommu + 0x114, spare); put(kIommu + 0x110, old.control | 0x22); put(kIommu + 0x120, 0x1063); put(kIommu + 0x124, 0x1fbf);
    put(kIommu, tables); forget();
  }
  uint32_t tables() { return get(kIommu); }
  void forget() { put(kIommu + 0x2c, 3); put(kIommu + 0x20, 2); get(kIommu); io.delay(20); }      // all it remembers of the tables
  uint32_t faults(bool say)
  {
    const uint32_t a = get(kIommu + 0x130) & 0x3ff & ~0x10u, b = get(kIommu + 0x134) & 0x3fff;
    if (say || a || b) io.note("translator: faults %#x %#x, at %#x (table %#x), from %#x", a, b, get(kIommu + 0x13c), get(kIommu + 0x138), get(kIommu + 0x150));
    if (a || b) set(kIommu + 0x120, 1u << 12, 1u << 12);
    return a | b;
  }
  void untranslate()
  {
    if (!old.set) return;
    put(kIommu, old.base); forget(); put(kIommu + 0x120, old.interrupts[0]); put(kIommu + 0x124, old.interrupts[1]); put(kIommu + 0x110, old.control); put(kIommu + 0x114, old.protect);
    old.set = false;
  }

  void state()      // stage 1: values nobody has seen yet
  {
    io.note("reader: +0 %#x, con %#x, port %#x, format %#x, comp %#x, buffer %#x, state %#x", get(kReader), get(kReader + 0x20), get(kReader + 0x28), get(kReader + 0x30), get(kReader + 0x38), get(kReader + 0x240),
            get(kReader + 0x408));
    io.note("writer: +0 %#x, size %#x, enable %#x, ahead %#x, fifo %#x, shadow %#x, flag %#x; high addresses +f34 %#x, reader's +f30 %#x", get(kWriter), get(kWriter + 0x8), get(kWriter + 0x7c), get(kWriter + 0x74),
            get(kWriter + 0x80), get(kWriter + 0x8c), get(kWriter + 0x1c), get(kWriter + 0xf34), get(kReader + 0xf30));
    io.note("start unit: %#x %#x, handle: %#x %#x %#x; route %#x %#x; clocks %#x %#x; larb +0 %#x, +10 %#x, +14 %#x", get(kMutex), get(kMutex + 4), get(kStart), get(kStart + 0xc), get(kStart + 0x10),
            get(kSys + 0xf20), get(kSys + 0xf70), get(kSys + 0x100), get(kSys + 0x120), get(kLarb), get(kLarb + 0x10), get(kLarb + 0x14));
  }

private:
  static constexpr uint32_t kFormat = 2;      // four bytes a pixel; first and third not exchanged
  Io &io; uint32_t reached = 0, mux = 0, stopped = 0, clocks = kClocks, ports[2] = {}, starts = 0; bool busy = false;      // reached: 1 clock changed, 2 gates open, 3 ports changed
  uint32_t get(uint32_t at) { return io.read(at); }
  void put(uint32_t at, uint32_t v) { io.write(at, v); }
  void set(uint32_t at, uint32_t mask, uint32_t v) { put(at, (get(at) & ~mask) | v); }
  void route(bool read, bool write) { set(kReaderPort, 0xf01, read); set(kWriterPort, 0xf01, write); }
  void clock(uint32_t source, bool gated)
  {
    put(kTop + 0x28, 0xf00 | (gated ? 0 : static_cast<uint32_t>(kMuxGated))); put(kTop + 0x24, source << 8 | (gated ? static_cast<uint32_t>(kMuxGated) : 0)); put(kTop + 0x4, 1u << 5); io.delay(20);
  }
  bool wait(uint32_t at, uint32_t mask, uint32_t want, const char *what)
  {
    uint32_t v = get(at);
    for (uint32_t t = 0; (v & mask) != want && t < 20000; t += 10) { io.delay(10); v = get(at); }
    if ((v & mask) == want) return true;
    io.note("TIMEOUT: %s (%#x is %#x, mask %#x, want %#x)", what, at, v, mask, want);
    return false;
  }
};

// The translator's tables (ARM's short format, with MediaTek's bits for addresses up to 35 bits), for the lowest 4 GB of its address space.
struct Tables {
  static uint32_t high(uint64_t pa) { return (pa >> 32 & 1) << 9 | (pa >> 33 & 1) << 4 | (pa >> 34 & 1) << 5; }
  static uint32_t megabyte(uint64_t pa) { return static_cast<uint32_t>(pa & 0xfff00000) | 0xb1002u | high(pa); }      // 1 << 19 | 1 << 17 | 1 << 16 | 1 << 12 | 2
  static uint32_t page(uint64_t pa) { return static_cast<uint32_t>(pa & 0xfffff000) | 0xc42u | high(pa); }
  static uint32_t table(uint64_t pa) { return static_cast<uint32_t>(pa & 0xfffffc00) | 9u | high(pa); }
};
}
#endif
