// SPDX-License-Identifier: BSD-2-Clause-Patent
// First power-on of the MT6789's video decoder, started by hand (sysctl kern.t30_vdec_test, see T30Vdec.cpp):
//   1  power up, read a few registers, power down;
//   2  the same, and in between reset the decoder and let its bit reader read a small HEVC stream from memory. Every value is compared
//      with a bit reader in software. No picture is decoded: the decoder's start bit (HEVCVLD+0x90) is not written;
//   3  one picture: the vendor library's register steps for the first picture of the clip (T30VdecPicture.h) with our own addresses, then the
//      start bit. Every value read on the way has to be the expected one, else it does not start. The decoder writes to memory without an
//      MMU in between: its buffers lie far apart in a piece of memory that macOS does not have, filled with a pattern that shows each write.
//   4-6  whole clips (T30VdecClips.h): the pictures one after the other, each built on the ones before it.
// The order of the power steps is that of the tablet's own kernel modules (mtk-scpsys, clk-mt6789-vcodec), the order of the reset and
// bit reader registers that of the vendor's library as recorded in an emulator.
// The hardware is behind Io, so that the same code runs against a model of the chip on a computer (work/metal32/vdectest-host.cpp).
// HEVCVLD+4n skips n bits and returns the 32 bits AFTER them; +0 shows the next 32 without skipping (seen on the tablet 2026-12-23).
// Rules: every wait ends; a step that fails goes back through the power-down; nothing in 0x16000000-0x1602ffff is touched unless the
// domain is up; no fetch starts while a port of the decoder goes through the MMU (it has no page tables, and the display shares it: after
// a power-up all ports do, seen on the tablet 2026-12-23); if the bus protection does not close, the domain stays ON (cutting the power under running transfers hangs the bus).
#ifndef T30_VDEC_TEST_H
#define T30_VDEC_TEST_H
#include <stdint.h>
#include "T30VdecPicture.h"
#include "T30VdecClips.h"

namespace t30vdec {
enum : uint32_t {
  kTop = 0x10000000, kInfra = 0x10001000, kSpm = 0x10006000, kSmi = 0x14002000, kLarb0 = 0x14003000, kLarb1 = 0x14004000, kIommu = 0x14016000, kBase = 0x16000000, kVld = 0x16020000,
  kMc = 0x16021000, kAvc = 0x16023000, kMisc = 0x16025000, kDone = 1u << 16, kHevc = 0x16028000, kLarb = 0x1602e000, kGcon = 0x1602f000,
  kControl = kSpm + 0x340, kDomain = 1u << 16, kDisplay = 1u << 21,
  kReset = 1, kIsolate = 2, kOn = 4, kOn2 = 8, kClockOff = 0x10, kSramOff = 0x100, kSramAck = 0x1000,
  kPorts = 0x380, kDecoderPorts = 12,      // larb: one word per memory port, bit 0 = through the MMU; the decoder has ports 0-11 (vdec_fmt 12, 13)
  kSlowSource = 4,      // mainpll/5/2 = 218 MHz: the vendor's lowest step, so that the core voltage is no question
};

// The stream as the decoder should see it: without emulation prevention bytes (00 00 03), counted from the 16-byte block of the start.
class Bits {
public:
  Bits(const uint8_t *data, uint32_t bytes, uint32_t from, bool strip) : d(data), n(bytes), p(from & ~15u), s(strip) { while (p < from) step(); }
  uint32_t peek() const
  {
    Bits c = *this; uint64_t v = 0;
    for (int i = 0; i < 5; i++) { v = v << 8 | (c.p < c.n ? c.d[c.p] : 0); c.step(); }
    return static_cast<uint32_t>(v >> (8 - bit));
  }
  uint32_t eat(uint32_t count) { const uint32_t v = peek(); for (bit += count; bit >= 8; bit -= 8) step(); return v; }
  uint32_t zeros() const { const uint32_t v = peek(); return v ? static_cast<uint32_t>(__builtin_clz(v)) : 32; }
  uint32_t ue() { const uint32_t z = zeros(); if (z > 15) return ~0u; eat(z + 1); return (1u << z) - 1 + (z ? eat(z) >> (32 - z) : 0); }
  uint32_t se() { const uint32_t u = ue(); return u & 1 ? (u + 1) / 2 : 0u - u / 2; }
  void nextStart() { if (bit) { bit = 0; step(); } while (p + 3 < n && !(d[p] == 0 && d[p + 1] == 0 && d[p + 2] == 1)) p++; zero = 0; }
  uint32_t at() const { return p; }
  uint32_t place() const { return p % 4 * 8 + bit; }      // as HEVCVLD+0x84 bits 8-13 have it
private:
  void step()
  {
    zero = p < n && d[p] == 0 ? zero + 1 : 0; p++;
    if (s && zero >= 2 && p < n && d[p] == 3) { p++; zero = 0; }
  }
  const uint8_t *d; uint32_t n, p, bit = 0, zero = 0; bool s;
};

// The buffers in the kept piece, 1 MB apart, and what is in them afterwards. 8-bit pictures come out in tiles, row by row: luma 16x32,
// CbCr pairs 16 bytes x 16.
struct Frame {
  static constexpr uint32_t kBytes = 0x800000, kLuma = 0x100000, kChroma = 0x200000, kMotion = 0x300000, kApart = 0x100000;
  static constexpr uint32_t kLumaBytes = kPicturePitch * kPictureRows, kChromaBytes = kLumaBytes / 2, kMotionBytes = 0x8000;
  // clips: streams 16 KB apart, motion data from +1 MB 64 KB apart, pictures from +3 MB 512 KB apart with their chroma 256 KB on
  static constexpr uint32_t kStreamApart = 0x4000, kMotionFirst = 0x100000, kMotionApart = 0x10000, kPicture = 0x300000, kPictureApart = 0x80000, kChromaOn = 0x40000, kPictures = 10, kMotions = 20;
  static uint32_t place(uint32_t buffer, uint32_t picture)      // buffer as in T30VdecClips.h; ~0 = there is none
  {
    if (!buffer) return picture < kPictures ? picture * kStreamApart : ~0u;
    if (buffer >= 16 && buffer < 16 + kMotions) return kMotionFirst + (buffer - 16) * kMotionApart;
    if (buffer >= 64 && buffer < 64 + 2 * kPictures) return kPicture + (buffer - 64) / 2 * kPictureApart + (buffer & 1) * kChromaOn;
    return ~0u;
  }
  volatile uint64_t *p;
  void load(uint32_t at, const uint8_t *data, uint32_t bytes, uint32_t room) const      // zeros behind it
  {
    for (uint32_t i = 0; i < room / 8; i++) {
      uint64_t v = 0; for (uint32_t j = 0; j < 8; j++) if (i * 8 + j < bytes) v |= uint64_t(data[i * 8 + j]) << (8 * j);
      p[at / 8 + i] = v;
    }
  }
  bool holds(uint32_t at, const uint8_t *data, uint32_t bytes) const { for (uint32_t i = 0; i < bytes; i++) if (byte(at + i) != data[i]) return false; return true; }
  static uint64_t pattern(uint32_t i) { return 0x5aa5c33c00000000ull | i; }
  void fill(const uint8_t *clip, uint32_t bytes) const
  {
    for (uint32_t i = 0; i < kBytes / 8; i++) p[i] = pattern(i);
    if (clip) load(0, clip, bytes, 8192);
  }
  void fill(const Clip &c) const { fill(nullptr, 0); for (uint32_t k = 0; k < c.count; k++) load(k * kStreamApart, c.data + c.pictures[k].stream, c.pictures[k].bytes, kStreamApart); }
  bool holds(const Clip &c) const { for (uint32_t k = 0; k < c.count; k++) if (!holds(k * kStreamApart, c.data + c.pictures[k].stream, c.pictures[k].bytes)) return false; return true; }
  bool filled(const uint8_t *clip, uint32_t bytes) const
  {
    for (uint32_t i = 1024; i < kBytes / 8; i++) if (p[i] != pattern(i)) return false;
    for (uint32_t i = 0; i < bytes; i++) if (byte(i) != clip[i]) return false;
    return true;
  }
  uint8_t byte(uint32_t at) const { return uint8_t(p[at / 8] >> (8 * (at % 8))); }
  // first and last changed byte of [from, to), false when nothing changed
  bool changed(uint32_t from, uint32_t to, uint32_t &first, uint32_t &last, uint32_t &words) const
  {
    words = 0; first = last = 0;
    for (uint32_t i = from / 8; i < to / 8; i++) if (p[i] != pattern(i)) { if (!words++) first = i * 8; last = i * 8 + 7; }
    return words;
  }
  uint64_t hash(uint32_t plane, uint32_t tileRows, uint32_t rows) const      // the visible part, row by row
  {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t y = 0; y < rows; y++) for (uint32_t x = 0; x < kPictureWidth; x++) {
      const uint32_t tile = (y / tileRows) * (kPicturePitch / 16) + x / 16;
      h = (h ^ byte(plane + tile * 16 * tileRows + (y % tileRows) * 16 + x % 16)) * 0x100000001b3ull;
    }
    return h;
  }
};

template <class Io> class Test {
public:
  Test(Io &hardware, const uint8_t *stream, uint32_t streamBytes, uint32_t streamAt) : io(hardware), clip(stream), bytes(streamBytes), pa(streamAt) {}
  uint32_t equal = 0, different = 0; bool leftOn = false;

  // 0 all well; 1 values differ; 2 a step failed, decoder off again; 3 a step failed and the domain stays on
  int run(int stage, uint32_t sliceAt)
  {
    const bool up = powerUp();
    bool good = up;
    if (up) { look(); if (stage == 2) good = reader(sliceAt); if (stage == 3) good = picture(); if (stage >= 4 && stage < 4 + static_cast<int>(sizeof(kClips) / sizeof(*kClips))) good = whole(kClips[stage - 4]); }
    const bool down = powerDown();
    if (leftOn) return 3;
    if (!up || !good || !down) return 2;
    return different ? 1 : 0;
  }

protected:      // also used by T30VdecStream.h
  Io &io; const uint8_t *clip; uint32_t bytes, pa;
  uint32_t mux = 0, before = 0, reached = 0;      // reached: 1 mux changed, 2 switches on, 3 released from isolation, 4 clock gates, 5 SRAM, 6 bus open
  uint32_t shown = 0;

  uint32_t get(uint32_t at) { return io.read(at); }
  void put(uint32_t at, uint32_t v) { io.write(at, v); }
  bool wait(uint32_t at, uint32_t mask, uint32_t want, const char *what, uint32_t us = 100000)
  {
    uint32_t v = get(at);
    for (uint32_t t = 0; (v & mask) != want && t < us; t += 10) { io.delay(10); v = get(at); }
    if ((v & mask) == want) return true;
    io.note("TIMEOUT: %s (%#x is %#x, mask %#x, want %#x)", what, at, v, mask, want);
    return false;
  }
  bool domain(bool on, const char *what)
  {
    const uint32_t want = on ? kDomain : 0;
    return wait(kSpm + 0x16c, kDomain, want, what) && wait(kSpm + 0x170, kDomain, want, what);
  }
  void source(uint32_t s) { put(kTop + 0xf8, 0xf00); put(kTop + 0xf4, s << 8); put(kTop + 0x8, 1u << 26); io.delay(20); }
  void control(uint32_t set, uint32_t clear) { put(kControl, (get(kControl) & ~clear) | set); }

  bool powerUp()
  {
    const uint32_t s1 = get(kSpm + 0x16c), s2 = get(kSpm + 0x170);
    if (!(s1 & s2 & kDisplay)) { io.note("the display domain, the decoder's parent, is off (%#x %#x): nothing done", s1, s2); return false; }
    if ((s1 | s2) & kDomain) { io.note("the decoder is already on (%#x %#x, control %#x): nothing done", s1, s2, get(kControl)); leftOn = true; return false; }
    mux = get(kTop + 0xf0); before = get(kControl);
    io.note("before: control %#x, clock mux %#x, bus protection %#x %#x", before, mux, get(kInfra + 0x2d0), get(kInfra + 0x2ec));
    if (mux >> 15 & 1) { io.note("the clock mux is gated: nothing done"); return false; }
    reached = 1; source(kSlowSource);
    if ((get(kTop + 0xf0) >> 8 & 15) != kSlowSource) { io.note("the clock mux did not change: %#x", get(kTop + 0xf0)); return false; }
    reached = 2; control(kOn, 0); control(kOn2, 0);
    if (!domain(true, "the power switches")) return false;
    io.delay(100);
    reached = 3; control(0, kClockOff); control(0, kIsolate); control(kReset, 0);
    io.note("switches on, control %#x; next: the clock gates (first access to the decoder)", get(kControl));
    io.settle();
    reached = 4; put(kGcon + 0x0, 1); put(kGcon + 0x8, 1);
    io.note("clock gates: decoder %#x, larb %#x", get(kGcon + 0x0), get(kGcon + 0x8));
    if (!(get(kGcon + 0x0) & 1) || !(get(kGcon + 0x8) & 1)) { io.note("the clock gates did not open"); return false; }
    reached = 5; control(0, kSramOff);
    if (!wait(kControl, kSramAck, 0, "the decoder's SRAM")) return false;
    reached = 6; put(kInfra + 0x2d8, 1u << 25); put(kInfra + 0x2d8, 1u << 24);
    io.note("UP: control %#x, status %#x %#x, bus protection %#x %#x", get(kControl), get(kSpm + 0x16c), get(kSpm + 0x170), get(kInfra + 0x2d0), get(kInfra + 0x2ec));
    io.settle();
    return true;
  }

  bool powerDown()
  {
    if (!reached) return !leftOn;
    if (reached >= 6) {
      put(kInfra + 0x2d4, 1u << 24);
      bool shut = wait(kInfra + 0x2ec, 1u << 24, 1u << 24, "bus protection, first half");
      if (shut) { put(kInfra + 0x2d4, 1u << 25); shut = wait(kInfra + 0x2ec, 1u << 25, 1u << 25, "bus protection, second half"); }
      if (!shut) {
        put(kInfra + 0x2d8, 1u << 25); put(kInfra + 0x2d8, 1u << 24); leftOn = true;
        io.note("the decoder stays ON: its transfers did not end"); return false;
      }
    }
    if (reached >= 5) { control(kSramOff, 0); if (!wait(kControl, kSramAck, kSramAck, "SRAM off")) { leftOn = true; io.note("the decoder stays ON"); return false; } }
    if (reached >= 4) { put(kGcon + 0xc, 1); put(kGcon + 0x4, 1); }
    if (reached >= 2) {
      control(kIsolate, 0); control(0, kReset); control(kClockOff, 0); control(0, kOn); control(0, kOn2);
      if (!domain(false, "the power switches, off")) { leftOn = true; return false; }
    }
    source(mux >> 8 & 15);
    io.note("DOWN: control %#x (before %#x), status %#x %#x, clock mux %#x (before %#x), bus protection %#x %#x", get(kControl), before,
            get(kSpm + 0x16c), get(kSpm + 0x170), get(kTop + 0xf0), mux, get(kInfra + 0x2d0), get(kInfra + 0x2ec));
    reached = 0;
    return true;
  }

  // Values nobody has seen yet, before anything is set: how the block comes out of the power-up.
  void look()
  {
    io.note("look: gates %#x %#x %#x %#x, sys+18 %#x", get(kGcon), get(kGcon + 0x8), get(kGcon + 0x190), get(kGcon + 0x200), get(kGcon + 0x18));
    io.note("look: larb ports (bit 0 = through the MMU): 0 %#x, 7 %#x, 8 %#x, 11 %#x; +24 %#x, +40 %#x", get(kLarb + 0x380), get(kLarb + 0x39c),
            get(kLarb + 0x3a0), get(kLarb + 0x3ac), get(kLarb + 0x24), get(kLarb + 0x40));
    io.note("look: the display's ports: larb 0: %#x %#x %#x, larb 1: %#x %#x %#x", get(kLarb0 + kPorts), get(kLarb0 + kPorts + 4), get(kLarb0 + kPorts + 8),
            get(kLarb1 + kPorts), get(kLarb1 + kPorts + 4), get(kLarb1 + kPorts + 8));
    io.note("look: smi common +220 %#x, +3c0 %#x; iommu +0 %#x, +48 %#x, +110 %#x", get(kSmi + 0x220), get(kSmi + 0x3c0), get(kIommu), get(kIommu + 0x48), get(kIommu + 0x110));
    io.note("look: base %#x, vld+f4 %#x, vld+e8 %#x, misc+a4 %#x, misc+104 %#x, hevcvld+84 %#x", get(kBase), get(kVld + 0xf4), get(kVld + 0xe8), get(kMisc + 0xa4),
            get(kMisc + 0x104), get(kHevc + 0x84));
    io.settle();
  }

  // Physical addresses for the decoder: its ports go around the MMU.
  bool around()
  {
    uint32_t through = 0;
    for (uint32_t i = 0; i < kDecoderPorts; i++) {
      const uint32_t at = kLarb + kPorts + 4 * i;
      put(at, get(at) & ~1u);
      if (const uint32_t v = get(at)) { through += v & 1; io.note("memory port %u: %#x", i, v); }
    }
    io.note("memory ports: %u of %u still go through the MMU%s", through, static_cast<uint32_t>(kDecoderPorts), through ? ": no fetch" : "");
    return !through;
  }

  bool idle() { return !(get(kVld + 0xf4) & 0x8000) || wait(kVld + 0xf4, 1, 1, "the memory reader to be idle"); }

  bool reset()
  {
    if (!idle()) return false;
    put(kVld + 0x108, 0x101); put(kMisc + 0xf4, 0); put(kVld + 0x108, 0x101);
    put(kMisc + 0xc8, 0xfeff); put(kMisc + 0xcc, 0x77e30180); put(kMisc + 0x178, 0xfffdfa60); put(kMisc + 0x84, 2);      // parts HEVC does not use: off
    put(kVld + 0x108, 0); put(kGcon + 0x18, 1); put(kMisc + 0xec, 1); put(kMisc + 0x4, 0x100); put(kHevc + 0x84, 1);
    return true;
  }

  // The bit reader at byte `from` of the stream. It starts at a 16-byte block; the bytes before `from` are eaten one by one. Bits 24-27 of
  // HEVCVLD+0x84 mark the bytes of the current word that were emulation prevention bytes and are gone already.
  bool begin(uint32_t from)
  {
    const uint32_t end = pa + bytes + 0x200;
    put(kVld + 0xec, 0x10000000); put(kVld + 0xb4, pa >> 6); put(kVld + 0xb8, end >> 6);
    if (!idle()) return false;
    put(kVld + 0xb0, pa + from); put(kVld + 0x110, end & ~0x3fu); put(kVld + 0x108, 0x100); put(kVld + 0x108, 0); put(kVld + 0x8c, 0x100000);
    if (!wait(kVld + 0xe8, 1, 1, "the first fetch from memory")) {
      io.note("reader: +8c %#x, +b0 %#x, +e8 %#x, +f4 %#x, +fc %#x; iommu +110 %#x, +134 %#x, +13c %#x, +140 %#x", get(kVld + 0x8c), get(kVld + 0xb0), get(kVld + 0xe8),
              get(kVld + 0xf4), get(kVld + 0xfc), get(kIommu + 0x110), get(kIommu + 0x134), get(kIommu + 0x13c), get(kIommu + 0x140));
      return false;
    }
    put(kVld + 0x8c, 0x800000);
    uint32_t eaten = 0, gone = 0;
    for (uint32_t turns = 0; eaten + gone < (from & 15) && turns < 32; turns++) {
      const uint32_t v = get(kHevc + 0x84);
      if (v >> (24 + (eaten & 3) + gone) & 1) { gone++; continue; }
      get(kHevc + 0x20); eaten++;
      if (!(eaten & 3)) { const uint32_t k = static_cast<uint32_t>(__builtin_popcount(v >> 24 & 15)); gone -= k; eaten += k; }
    }
    return true;
  }

  void compare(const char *part, uint32_t number, const char *what, uint32_t is, uint32_t should)
  {
    if (is == should) { equal++; return; }
    different++;
    if (shown++ < 12) io.note("DIFFERENT: %s, read %u (%s): decoder %#010x, software %#010x", part, number, what, is, should);
  }

  // The start of the slice as the vendor's library reads it, then `more` reads of mixed length into the coded data.
  void slice(uint32_t from, uint32_t more)
  {
    Bits s(clip, bytes, from, true); uint32_t n = 0;
    auto eat = [&](uint32_t bits) { s.eat(bits); compare("slice", n++, "bits", get(kHevc + 4 * bits), s.peek()); };
    compare("slice", n++, "peek", get(kHevc), s.peek());
    io.note("slice: the decoder shows %#010x %#010x, software %#010x", get(kHevc), get(kHevc), s.peek());
    eat(8); eat(8); eat(32);                                   // start code 00 00 00 01 and the NAL header
    eat(1); eat(1);                                            // first slice of the picture, no output of prior pictures
    const uint32_t pps = get(kHevc + 0x98), type = get(kHevc + 0x98), pps2 = s.ue(), type2 = s.ue();
    compare("slice", n++, "ue", pps, pps2); compare("slice", n++, "ue", type, type2);
    eat(1); eat(1);
    const uint32_t qp = get(kHevc + 0x9c), qp2 = s.se();
    compare("slice", n++, "se", qp, qp2);
    io.note("slice: parameter set %u, type %u, quantiser offset %d (software %u, %u, %d)", pps, type, static_cast<int>(qp), pps2, type2, static_cast<int>(qp2));
    for (uint32_t i = 0; i < more; i++) eat(1 + i * 7 % 32);
    const uint32_t end = get(kVld + 0xfc);
    io.note("slice: %u reads, read pointer %#x = stream + %#x (software + %#x), +84 %#x", n, end, end - pa, s.at(), get(kHevc + 0x84));
  }

  // The parameter sets at the start of the stream have emulation prevention bytes: does the reader leave them out, as the emulator assumes?
  void parameters()
  {
    Bits without(clip, bytes, 0, true), with(clip, bytes, 0, false); uint32_t a = 0, b = 0; constexpr uint32_t kReads = 48;
    for (uint32_t i = 0; i < kReads; i++) {
      without.eat(8); with.eat(8);
      const uint32_t v = get(kHevc + 0x20), x = without.peek(), y = with.peek();
      a += v == x; b += v == y; compare("parameter sets", i, "bits", v, x);
    }
    io.note("parameter sets: %u of %u reads as without the 00 00 03 bytes, %u as with them", a, kReads, b);
  }

  bool search()
  {
    Bits s(clip, bytes, 0, true); s.eat(32); get(kHevc + 0x80);
    put(kHevc + 0x84, get(kHevc + 0x84) | 0x10); put(kHevc + 0x94, 0x100);
    if (!wait(kHevc + 0x94, 0x100, 0, "the start code search")) return false;
    s.nextStart(); const uint32_t v = get(kHevc);
    io.note("search: the decoder shows %#010x, software %#010x; read pointer %#x, %#x", v, s.peek(), get(kVld + 0xfc), get(kVld + 0x100));
    compare("search", 0, "peek", v, s.peek());
    return true;
  }

  bool stop()
  {
    put(kMisc + 0x100, get(kMisc + 0x100) | 1);
    const bool good = wait(kMisc + 0x104, 0x11, 0x11, "the decoder to stop");
    put(kVld + 0x108, 1); put(kVld + 0x108, 0);
    return good;
  }

  uint32_t address(uint32_t buffer) const { constexpr uint32_t at[4] = { 0, Frame::kLuma, Frame::kChroma, Frame::kMotion }; return pa + at[buffer & 3]; }

  // All steps up to the start; false at the first value that is not the expected one.
  bool prepare() { return prepare(kPicture, sizeof(kPicture) / sizeof(*kPicture), [this](uint32_t buffer) { return address(buffer); }, true); }
  template <class Where> bool prepare(const Step *step, uint32_t count, Where where, bool loud)
  {
    for (uint32_t i = 0; i < count; i++) {
      const Step &s = step[i];
      const uint32_t at = kVld + s.reg;
      if (s.what == kPut) put(at, s.value);
      else if (s.what == kAddress) {
        const uint32_t to = where(s.extra >> 8);
        if (to == ~0u) { io.note("NOT STARTED: step %u: buffer %u is unknown", i, s.extra >> 8); return false; }
        put(at, (to + s.value) >> (s.extra & 0xff));
      }
      else if (s.what == kChange) { const uint32_t v = get(at); put(at, (v & ~s.extra) | s.value); if (loud && (v & ~s.extra & ~s.value)) io.note("step %u: %#x held %#x, kept", i, at, v); }
      else if (s.what == kUntil) { if (!wait(at, s.extra, s.value, "a step before the picture")) return false; }
      else if (s.what == kIdle) { if (!idle()) return false; }
      else if (s.what == kSame) {
        const uint32_t v = get(at); compare("picture", i, "step", v & s.extra, s.value & s.extra);
        if (different) { io.note("NOT STARTED: step %u, %#x is %#x, not %#x", i, at, v, s.value); return false; }
      } else if (s.what != kStart || i + 1 != count) { io.note("NOT STARTED: step %u is unknown", i); return false; }
    }
    return true;
  }

  void state(const char *when)
  {
    io.note("%s: active %#x, misc+a4 %#x, place %#x, errors +e0 %#x +e4 %#x +e8 %#x, +120 %#x, vld+120 %#x %#x %#x %#x, read pointer %#x", when, get(kBase), get(kMisc + 0xa4),
            get(kHevc + 0x12c), get(kHevc + 0xe0), get(kHevc + 0xe4), get(kHevc + 0xe8), get(kHevc + 0x120), get(kVld + 0x120), get(kVld + 0x124), get(kVld + 0x128),
            get(kVld + 0x12c), get(kVld + 0xfc));
  }

  // Starts the decoder and waits for the picture; microseconds, ~0 = it never came. If the picture before is still reported (nobody has seen
  // yet whether the acknowledge clears it at once), the flag says nothing: then 10 ms, more than ten times what these pictures take.
  uint32_t finish()
  {
    const bool stale = get(kMisc + 0xa4) & kDone;
    put(kHevc + 0x90, 1);
    if (stale) { for (int i = 0; i < 10; i++) io.delay(1000); if (!staleShown) io.note("the done flag was still set before the start: 10 ms instead"); staleShown = true; return 10000; }
    uint32_t us = 0, v = get(kMisc + 0xa4);
    for (; !(v & kDone) && us < 300000; us += us < 20000 ? 10 : 1000) { io.delay(us < 20000 ? 10 : 1000); v = get(kMisc + 0xa4); }
    return v & kDone ? us : ~0u;
  }
  bool staleShown = false;
  void acknowledge() { put(kMisc + 0xa4, get(kMisc + 0xa4) | 0x11); put(kMisc + 0xa4, get(kMisc + 0xa4) & ~0x10u); }      // as the vendor's interrupt handler

  bool whole(const Clip &c)
  {
    if (!around()) return false;
    io.note("clip: %s, %u pictures", c.name, c.count); io.settle();
    bool good = true; uint32_t all = 0;
    for (uint32_t k = 0; k < c.count && good; k++) {
      const Picture &p = c.pictures[k]; const uint32_t before = equal;
      good = prepare(c.steps + p.first, p.steps, [this, k](uint32_t buffer) { const uint32_t to = Frame::place(buffer, k); return to == ~0u ? to : pa + to; }, false);
      if (!good) { io.note("clip: picture %u not started", k); break; }
      const uint32_t us = finish(), place = get(kHevc + 0x12c), e4 = get(kHevc + 0xe4), e8 = get(kHevc + 0xe8);
      good = us != ~0u;
      io.note("clip: picture %u: %u steps, %u values as expected, %s after about %u us, last block %#x, errors %#x %#x", k, p.steps, equal - before, good ? "DONE" : "NOT done", good ? us : 300000, place, e4, e8);
      if (good) { acknowledge(); if (!k) io.note("clip: done flag after the acknowledge: %#x", get(kMisc + 0xa4)); all += us; } else state("clip");
    }
    const bool stopped = stop();
    io.note("clip: %s, %u us for all pictures%s", good ? "all pictures done" : "NOT FINISHED", all, stopped ? "" : ", did not stop");
    io.settle();
    return good && stopped;
  }

  bool picture()
  {
    if (!around()) return false;
    if (!prepare()) { const bool stopped = stop(); io.note("picture: not started%s", stopped ? "" : ", did not stop"); io.settle(); return false; }
    io.note("picture: %u steps, %u values as expected; luma out %#x (want %#x), chroma out %#x (want %#x), motion %#x (want %#x)", static_cast<uint32_t>(sizeof(kPicture) / sizeof(*kPicture)),
            equal, get(kMc + 0x224), address(1) >> 9, get(kMc + 0x228), address(2) >> 8, get(kAvc + 0x20c), address(3) >> 4);
    state("before the start"); io.settle();
    const uint32_t us = finish(); const bool done = us != ~0u;
    io.note("picture: %s after about %u us", done ? "DONE" : "NOT done", us);
    state("after it");
    io.note("sums: %#x %#x %#x %#x %#x %#x %#x %#x", get(kMisc + 0x8), get(kMisc + 0xc), get(kMisc + 0x10), get(kMisc + 0x14), get(kMisc + 0x18), get(kMisc + 0x1c), get(kMisc + 0x20), get(kMisc + 0x24));
    if (done) acknowledge();
    const bool stopped = stop();
    if (!stopped) io.note("picture: did not stop");
    io.settle();
    return done && stopped;
  }

  bool reader(uint32_t sliceAt)
  {
    if (!around()) return false;
    bool good = reset() && begin(sliceAt);
    if (good) { slice(sliceAt, 200); good = reset() && begin(0); }
    if (good) { parameters(); good = reset() && begin(0); }
    if (good) good = search();
    const bool stopped = stop();
    io.note("bit reader: %u values equal, %u different%s%s", equal, different, good ? "" : ", NOT FINISHED", stopped ? "" : ", did not stop");
    io.settle();
    return good;
  }
};
}
#endif
