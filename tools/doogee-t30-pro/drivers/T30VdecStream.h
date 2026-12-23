// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30VdecStream.h   any HEVC stream (Main, Main 10) on the MT6789's decoder: power (T30VdecTest.h), headers (T30Hevc.h), registers (T30HevcHw.h),
// and the memory behind the pictures. The same code runs against a model of the chip (work/metal36/stream-host.cpp).
// Memory: for each stream one piece below 4 GB that nobody else has: first the stream of the picture being decoded, then the slots, each luma, chroma, motion data.
// Io: as in T30VdecTest.h, and microseconds(), rest() (about 1 ms, sleeping). Memory: copy(at, data, bytes), zero(at, bytes), fence().
#pragma once
#include "T30VdecTest.h"
#include "T30HevcHw.h"
#include "T30VdecABI.h"
namespace t30vdec {

// The decoder itself, for all streams that use it at the same time: power with the first, off with the last. One picture at a time (the caller's lock),
// and every picture programs the decoder from its reset on, so streams may take turns picture by picture.
template <class Io> class Engine : public Test<Io> {
  using Base = Test<Io>; uint32_t users = 0;
public:
  using Base::io; using Base::get; using Base::put; using Base::stop; using Base::acknowledge; using Base::state;
  bool on = false, proven = false;      // proven: it went on and off without trouble at least once
  explicit Engine(Io &hardware) : Base(hardware, nullptr, 0, 0) {}
  uint32_t count() const { return users; }
  bool enter()
  {
    if (this->leftOn) return false;
    if (!users) { on = this->powerUp() && this->around(); if (!on) { this->powerDown(); return false; } }
    if (!on) return false;      // it failed under the others: only when all have left can it be switched on again
    users++; return true;
  }
  // False: the decoder's transfers did not end, its power stays on (see T30VdecTest.h) and the memory must not be used for anything else.
  bool leave() { if (!users || --users) return !this->leftOn; if (on) stop(); off(); return !this->leftOn; }
  void off() { on = false; if (this->powerDown()) proven = true; }
};

// The decoder's memory in whole MB, shared out: the first free place that is large enough. The caller locks.
class Shares {
public:
  static constexpr uint32_t kMost = 8, kMB = 1u << 20, kLeast = 16 * kMB;
  struct Share { uint32_t from = 0, bytes = 0; };
  bool take(uint32_t all, uint32_t wanted, Share &out)      // wanted 0: the largest free place
  {
    out = {}; if (count == kMost || (wanted && (wanted < kLeast || wanted > all || wanted % kMB))) return false;
    uint32_t from = 0;
    for (uint32_t i = 0; i <= count; i++) {      // `list` is in order: the gap in front of each share, and the one behind the last
      const uint32_t gap = (i < count ? list[i].from : all) - from;
      if (wanted ? gap >= wanted && !out.bytes : gap >= kLeast && gap > out.bytes) out = { from, wanted ? wanted : gap };
      if (i < count) from = list[i].from + list[i].bytes;
    }
    if (!out.bytes) return false;
    uint32_t i = count++; for (; i && list[i - 1].from > out.from; i--) list[i] = list[i - 1];
    list[i] = out; return true;
  }
  void give(const Share &s)
  {
    uint32_t i = 0; while (i < count && list[i].from != s.from) i++;
    if (i == count) return;
    for (count--; i < count; i++) list[i] = list[i + 1];
  }
  uint32_t used() const { return count; }
private:
  Share list[kMost]; uint32_t count = 0;
};

template <class Io, class Memory> class Stream {
  Engine<Io> &e; uint32_t get(uint32_t a) { return e.get(a); }
public:
  static constexpr uint32_t kPage = 4096, kWaitUs = 500000;
  Stream(Engine<Io> &engine, Memory &m, uint32_t physical, uint32_t size) : e(engine), memory(m), at(physical), bytes(size), decoder(engine.io) { pictures.clear(); }

  uint32_t unitBytes() const { return bytes / 16; }      // 4 MB of 64
  bool open() { in = e.enter(); return in; }
  bool close() { if (!in) return !e.leftOn; in = false; return e.leave(); }      // false: see Engine::leave
  void release(uint32_t slot) { pictures.release(slot); }
  void flush() { pictures.flush(); }
  void info(T30VdecAbiInfo &i) const { i = { kT30VdecAbiVersion, bytes, unitBytes(), pictures.limit, width, height }; }

  // One access unit. The data must not change while this runs (the caller has copied it).
  void decode(const uint8_t *d, uint32_t n, T30VdecAbiPicture &r)
  {
    r = {}; r.status = kT30VdecNothing;
    if (!in || !e.on) { r.status = kT30VdecOff; return; }
    uint32_t first = 0;
    for (uint32_t p = 0, a, e; nal(d, n, p, a, e);) if (e - a > 2 && (d[a] >> 1 & 63) < 32 && !(d[a] & 1) && !(d[a + 1] >> 3) && d[a + 2] >> 7) first++;
    if (first > 1) { r.status = kT30VdecTwoPictures; return; }
    if (n > unitBytes()) { r.status = kT30VdecTooLarge; pictures.flush(); return; }
    bool have = false; uint32_t filled = 0; const uint8_t *slice = nullptr; uint32_t sliceBytes = 0;
    for (uint32_t p = 0, a, e; nal(d, n, p, a, e);) {
      const uint32_t type = d[a] >> 1 & 63;
      if (have && type >= 32 && type <= 34) continue;      // never inside a picture: it would change the sets the picture was checked against
      const t30hevc::Result k = pictures.take(d + a, e - a, picture);
      if (k == t30hevc::kOk) {
        have = true; slice = d + a; sliceBytes = e - a;
        if (const uint32_t s = place(picture)) { r.status = s; if (s == kT30VdecRefused) r.parse = t30hevc::kUnsupported; pictures.drop(picture); pictures.flush(); return; }
      } else if (k != t30hevc::kLaterSlice) {
        if (k == t30hevc::kNotAPicture) continue;
        r.parse = k; r.status = k == t30hevc::kSkipped ? kT30VdecLeftOut : k == t30hevc::kFull ? kT30VdecBusy : kT30VdecRefused;
        if (type < 32) { if (have) { pictures.drop(picture); pictures.flush(); } return; }      // a slice: this picture is lost
        continue;      // a parameter set we cannot use: matters only to pictures that need it
      }
      if (!have) continue;      // the first slice is missing or was refused
      if (filled + 4 + (e - a) + t30hevc::kStreamPad + 64 > unitBytes() + 0x1000) { r.status = kT30VdecTooLarge; pictures.drop(picture); pictures.flush(); return; }
      static const uint8_t code[4] = { 0, 0, 0, 1 };
      memory.copy(filled, code, 4); memory.copy(filled + 4, d + a, e - a); filled += 4 + (e - a);
    }
    if (!have) return;
    r.parse = 0; run(filled, slice, sliceBytes, r);
  }

private:
  Memory &memory; const uint32_t at, bytes; t30hevc::Decoder<Io> decoder; t30hevc::Pictures pictures; t30hevc::Picture picture;
  bool in = false; uint32_t width = 0, height = 0, log2Ctb = 0, depth = 0, slotBytes = 0, lumaRoom = 0, chromaRoom = 0;

  static uint32_t up(uint32_t v) { return (v + kPage - 1) & ~(kPage - 1); }
  uint32_t firstSlot() const { return up(unitBytes() + 0x1000); }

  // The next NAL unit [a, e) from p on: behind 00 00 01, without zeros at its end.
  static bool nal(const uint8_t *d, uint32_t n, uint32_t &p, uint32_t &a, uint32_t &e)
  {
    const auto code = [&](uint32_t i) { while (i + 3 <= n && (d[i] || d[i + 1] || d[i + 2] != 1)) i++; return i + 3 <= n ? i : n; };
    for (;;) {
      const uint32_t c = code(p); if (c == n) return false;
      a = c + 3; p = e = code(a); while (e > a && !d[e - 1]) e--;
      if (e - a >= 2) return true;
    }
  }

  uint32_t place(t30hevc::Picture &p)      // 0, or why there is no place for this picture
  {
    const t30hevc::Sps &s = *p.sps;
    if (!t30hevc::Decoder<Io>::can(s, *p.pps)) return kT30VdecRefused;
    if (s.width == width && s.height == height && s.log2Ctb == log2Ctb && s.bitDepthY == depth && s.dpbSize <= pictures.limit) return 0;
    const t30hevc::Layout y(s); const uint32_t luma = up(y.lumaBytes), chroma = up(y.chromaBytes), all = luma + chroma + up(y.motionBytes);
    uint32_t slots = (bytes - firstSlot()) / all; if (slots > t30hevc::kSlots) slots = t30hevc::kSlots;
    if (slots < s.dpbSize) return kT30VdecNoMemory;
    if (!pictures.restart(p, slots)) return kT30VdecBusy;
    width = s.width; height = s.height; log2Ctb = s.log2Ctb; depth = s.bitDepthY; lumaRoom = luma; chromaRoom = chroma; slotBytes = all;
    return 0;
  }

  void run(uint32_t filled, const uint8_t *slice, uint32_t sliceBytes, T30VdecAbiPicture &r)
  {
    const t30hevc::Sps &s = *picture.sps; const t30hevc::Layout y(s); t30hevc::Buffers b;
    memory.zero(filled, t30hevc::kStreamPad + 64); memory.fence();
    b.stream = at; b.streamBytes = filled; b.slice = slice; b.sliceBytes = sliceBytes;
    for (uint32_t i = 0; i < t30hevc::kSlots; i++) {
      const uint32_t k = i < pictures.limit ? i : 0, base = at + firstSlot() + k * slotBytes;
      b.luma[i] = base; b.chroma[i] = base + lumaRoom; b.motion[i] = base + lumaRoom + chromaRoom;
    }
    r.slot = picture.slot; r.poc = picture.poc; r.newSequence = picture.fresh; r.output = picture.h.output;
    r.width = s.width; r.height = s.height; r.cropLeft = s.cropLeft; r.cropRight = s.cropRight; r.cropTop = s.cropTop; r.cropBottom = s.cropBottom; r.bitDepth = s.bitDepthY;
    r.storedWidth = (y.width + 63) & ~63u; r.storedHeight = (y.height + 63) & ~63u; r.lumaAt = b.luma[picture.slot] - at; r.lumaBytes = y.lumaBytes; r.chromaAt = b.chroma[picture.slot] - at; r.chromaBytes = y.chromaBytes;
    r.dpbSize = s.dpbSize; r.reorder = s.reorder; r.slots = pictures.limit;
    r.start = decoder.prepare(picture, b);
    if (r.start) { lost(r, kT30VdecNotStarted); return; }
    const bool stale = get(kMisc + 0xa4) & kDone;      // must not be: the acknowledge clears it at once
    if (stale) { e.acknowledge(); if (get(kMisc + 0xa4) & kDone) { lost(r, kT30VdecFailed); return; } }
    Io &io = e.io; const uint64_t began = io.microseconds(); uint64_t us = 0;
    e.put(kHevc + 0x90, 1);
    while (!(get(kMisc + 0xa4) & kDone) && us < kWaitUs) { if (us < 1000) io.delay(10); else io.rest(); us = io.microseconds() - began; }
    r.microseconds = uint32_t(us); r.lastBlock = get(kHevc + 0x12c); r.errors[0] = get(kHevc + 0xe4); r.errors[1] = get(kHevc + 0xe8);
    if (!(get(kMisc + 0xa4) & kDone)) { e.state("stream: no picture"); lost(r, kT30VdecFailed); return; }
    e.acknowledge(); r.status = kT30VdecPicture;
  }

  void lost(T30VdecAbiPicture &r, uint32_t status)      // the next picture starts with a reset; if even stopping fails, only a new power-up helps
  {
    r.status = status; pictures.drop(picture); pictures.flush();
    if (!e.stop()) { e.io.note("stream: the decoder did not stop"); e.off(); }
  }
};
}
