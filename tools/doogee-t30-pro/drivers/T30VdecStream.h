// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30VdecStream.h   any HEVC stream (Main, Main 10) or H.264 stream on the MT6789's decoder: power (T30VdecTest.h), headers (T30Hevc.h, T30H264.h),
// registers (T30HevcHw.h, T30H264Hw.h), and the memory behind the pictures. The same code runs against a model of the chip (work/metal36/stream-host.cpp).
// Memory: for each stream one piece below 4 GB that nobody else has: first the stream of the picture being decoded, then the slots, each luma, chroma, motion data.
// Io: as in T30VdecTest.h, and microseconds(), rest() (about 1 ms, sleeping). Memory: copy(at, data, bytes), zero(at, bytes), fence().
#pragma once
#include "T30VdecTest.h"
#include "T30HevcHw.h"
#include "T30H264Hw.h"
#include "T30VdecABI.h"
namespace t30vdec {
constexpr uint32_t kLeastSide = 64;      // HEVC: smaller pictures were never tried on the chip (H.264: T30H264.h refuses them itself)

// The decoder itself, for all streams that use it at the same time: power with the first, off with the last. One picture at a time (the caller's lock),
// and every picture programs the decoder from its reset on, so streams may take turns picture by picture.
template <class Io> class Engine : public Test<Io> {
  using Base = Test<Io>; uint32_t users = 0; uint64_t closedUntil = 0;
public:
  static constexpr uint32_t kTries = 4, kClosedUs = 10000000;
  using Base::io; using Base::get; using Base::put; using Base::stop; using Base::acknowledge; using Base::state;
  bool on = false, proven = false;      // proven: it went on and off without trouble at least once
  uint32_t stuck = 0, restarts = 0;     // stuck: pictures in a row that never came
  explicit Engine(Io &hardware) : Base(hardware, nullptr, 0, 0) {}
  uint32_t count() const { return users; }
  bool enter()
  {
    if (this->leftOn) return false;
    if (users && io.microseconds() < closedUntil) return false;
    if (!users) { stuck = 0; on = this->powerUp() && this->around(); if (!on) { this->powerDown(); return false; } }
    if (!again(false)) return false;
    users++; return true;
  }
  // Before each picture: is it on? One that got stuck is switched on afresh. The pictures lie in the memory, so the other streams lose nothing.
  // Not if that does not help either: then only when all have left, or for a stream that had good pictures (`proved`): it must not pay for a broken one.
  bool again(bool proved)
  {
    if (on) return true;
    if (!users || this->leftOn || (stuck >= kTries && !proved)) return false;
    on = this->powerUp() && this->around(); if (!on) { this->powerDown(); stuck = kTries; return false; }
    restarts++; io.note("the decoder is on again after it got stuck (%u)", restarts); return true;
  }
  // A stream was thrown out because the decoder got stuck on it: nobody new for a while (they take software), so that a web page cannot hold up
  // the others by coming back again and again.
  void shutDoor() { closedUntil = io.microseconds() + kClosedUs; io.note("a stream got the decoder stuck too often: no new ones for 10 s"); }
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

// What all codecs share: the piece of memory, the client's side, starting the decoder and waiting for it.
template <class Io, class Memory> class AnyStream {
public:
  // Streams come from the net. kWaitUs: no picture takes that long (slowest seen: 32 ms, 4096x2160), and the other streams wait as long. kStrikes: so many
  // pictures may get the decoder stuck, then the stream is over (one is forgiven after kForgive good ones). kUnits, kSets: NAL units and parameter sets in
  // one access unit, more than any level allows; without a limit ten megabytes of tiny ones would keep the parser busy for seconds.
  static constexpr uint32_t kPage = 4096, kWaitUs = 200000, kStrikes = 3, kForgive = 1000, kUnits = 2048, kSets = 576;
  AnyStream(Engine<Io> &engine, Memory &m, uint32_t physical, uint32_t size) : e(engine), memory(m), at(physical), bytes(size) {}

  uint32_t unitBytes() const { return bytes / 16; }      // 4 MB of 64
  bool open() { in = e.enter(); return in; }
  bool close() { if (!in) return !e.leftOn; in = false; return e.leave(); }      // false: see Engine::leave
  virtual void release(uint32_t slot) = 0;
  virtual void flush() = 0;
  virtual void info(T30VdecAbiInfo &i) const = 0;
  virtual void decode(const uint8_t *d, uint32_t n, T30VdecAbiPicture &r) = 0;

protected:
  Engine<Io> &e; Memory &memory; const uint32_t at, bytes; bool in = false; uint32_t strikes = 0, good = 0;      // good: pictures since the last strike or pardon
  bool usable() { return in && strikes < kStrikes && e.again(good && !strikes); }
  void strike() { good = 0; if (++strikes == kStrikes) e.shutDoor(); }
  uint32_t get(uint32_t a) { return e.get(a); }
  static uint32_t up(uint32_t v) { return (v + kPage - 1) & ~(kPage - 1); }
  uint32_t firstFree() const { return up(unitBytes() + 0x1000); }      // behind the stream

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
  template <class IsSet> static bool tooMany(const uint8_t *d, uint32_t n, IsSet isSet)
  {
    uint32_t units = 0, sets = 0;
    for (uint32_t p = 0, a, e; nal(d, n, p, a, e);) { sets += isSet(d[a]); if (++units > kUnits || sets > kSets) return true; }
    return false;
  }
  bool append(uint32_t &filled, const uint8_t *d, uint32_t n, uint32_t pad)      // one more slice for the decoder; false: no room
  {
    if (filled + 4 + n + pad > unitBytes() + 0x1000) return false;
    static const uint8_t code[4] = { 0, 0, 0, 1 };
    memory.copy(filled, code, 4); memory.copy(filled + 4, d, n); filled += 4 + n; return true;
  }
  bool ready()      // no old done flag: the acknowledge clears it at once
  {
    if (!(get(kMisc + 0xa4) & kDone)) return true;
    e.acknowledge(); return !(get(kMisc + 0xa4) & kDone);
  }
  bool go(uint32_t start, uint32_t &microseconds)      // the picture is programmed: true when it is finished (the caller reads what it wants and acknowledges)
  {
    Io &io = e.io; const uint64_t began = io.microseconds(); uint64_t us = 0;
    e.put(start, 1);
    while (!(get(kMisc + 0xa4) & kDone) && us < kWaitUs) { io.rest(); us = io.microseconds() - began; }      // sleeping from the start: hardly a picture is done within the first millisecond
    microseconds += uint32_t(us);
    if (get(kMisc + 0xa4) & kDone) { e.stuck = 0; if (++good == kForgive) { good = 1; if (strikes) strikes--; } return true; }
    e.stuck++; e.state("stream: no picture"); return false;
  }
  void halt() { if (!e.stop()) { e.io.note("stream: the decoder did not stop"); e.off(); } else if (e.stuck >= Engine<Io>::kTries) e.off(); }      // the next picture starts with a reset; if even stopping fails, only a new power-up helps (Engine::again)
};

template <class Io, class Memory> class HevcStream final : public AnyStream<Io, Memory> {
  using Base = AnyStream<Io, Memory>; using Base::e; using Base::memory; using Base::at; using Base::bytes; using Base::in; using Base::get; using Base::up; using Base::nal;
public:
  using Base::unitBytes;
  HevcStream(Engine<Io> &engine, Memory &m, uint32_t physical, uint32_t size) : Base(engine, m, physical, size), decoder(engine.io) { pictures.clear(); }
  void release(uint32_t slot) override { pictures.release(slot); }
  void flush() override { pictures.flush(); }
  void info(T30VdecAbiInfo &i) const override { i = { kT30VdecAbiVersion, bytes, unitBytes(), pictures.limit, width, height }; }

  // One access unit. The data must not change while this runs (the caller has copied it).
  void decode(const uint8_t *d, uint32_t n, T30VdecAbiPicture &r) override
  {
    r = {}; r.status = kT30VdecNothing;
    if (!Base::usable()) { r.status = kT30VdecOff; return; }
    if (n > unitBytes() || Base::tooMany(d, n, [](uint8_t h) { return (h >> 1 & 63) >= 32 && (h >> 1 & 63) <= 34; })) { r.status = kT30VdecTooLarge; pictures.flush(); return; }
    uint32_t first = 0;
    for (uint32_t p = 0, a, e; nal(d, n, p, a, e);) if (e - a > 2 && (d[a] >> 1 & 63) < 32 && !(d[a] & 1) && !(d[a + 1] >> 3) && d[a + 2] >> 7) first++;
    if (first > 1) { r.status = kT30VdecTwoPictures; return; }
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
      if (k == t30hevc::kLaterSlice && !inside(d + a, e - a)) { r.status = kT30VdecRefused; r.parse = t30hevc::kBadValue; pictures.drop(picture); pictures.flush(); return; }
      if (!Base::append(filled, d + a, e - a, t30hevc::kStreamPad + 64)) { r.status = kT30VdecTooLarge; pictures.drop(picture); pictures.flush(); return; }
    }
    if (!have) return;
    r.parse = 0; run(filled, slice, sliceBytes, r);
  }

private:
  t30hevc::Decoder<Io> decoder; t30hevc::Pictures pictures; t30hevc::Picture picture;
  uint32_t width = 0, height = 0, log2Ctb = 0, depth = 0, slotBytes = 0, lumaRoom = 0, chromaRoom = 0;

  // A later slice goes to the decoder as it is, which writes to physical addresses: one that begins behind the end of the picture must not get there,
  // nor one with another picture parameter set than the registers have.
  bool inside(const uint8_t *d, uint32_t n) const
  {
    const t30hevc::Sps &s = *picture.sps; const uint32_t type = d[0] >> 1 & 63, all = s.ctbs(s.width) * s.ctbs(s.height); t30hevc::Bits b(d, n); b.skip(17);
    if (type >= 16 && type <= 23) b.skip(1);
    if (b.ue() != picture.h.pps) return false;
    if (picture.pps->dependentSlices) b.skip(1);
    const uint32_t at = b.u(t30hevc::detail::log2up(all)); return !b.over && at && at < all;
  }

  uint32_t place(t30hevc::Picture &p)      // 0, or why there is no place for this picture
  {
    const t30hevc::Sps &s = *p.sps;
    if (!t30hevc::Decoder<Io>::can(s, *p.pps) || s.width < kLeastSide || s.height < kLeastSide) return kT30VdecRefused;
    if (s.width == width && s.height == height && s.log2Ctb == log2Ctb && s.bitDepthY == depth && s.dpbSize <= pictures.limit) return 0;
    const t30hevc::Layout y(s); const uint32_t luma = up(y.lumaBytes), chroma = up(y.chromaBytes), all = luma + chroma + up(y.motionBytes);
    uint32_t slots = (bytes - Base::firstFree()) / all; if (slots > t30hevc::kSlots) slots = t30hevc::kSlots;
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
      const uint32_t k = i < pictures.limit ? i : 0, base = at + Base::firstFree() + k * slotBytes;
      b.luma[i] = base; b.chroma[i] = base + lumaRoom; b.motion[i] = base + lumaRoom + chromaRoom;
    }
    r.slot = picture.slot; r.poc = picture.poc; r.newSequence = picture.fresh; r.output = picture.h.output;
    r.width = s.width; r.height = s.height; r.cropLeft = s.cropLeft; r.cropRight = s.cropRight; r.cropTop = s.cropTop; r.cropBottom = s.cropBottom; r.bitDepth = s.bitDepthY;
    r.storedWidth = (y.width + 63) & ~63u; r.storedHeight = (y.height + 63) & ~63u; r.lumaAt = b.luma[picture.slot] - at; r.lumaBytes = y.lumaBytes; r.chromaAt = b.chroma[picture.slot] - at; r.chromaBytes = y.chromaBytes;
    r.dpbSize = s.dpbSize; r.reorder = s.reorder; r.slots = pictures.limit;
    r.start = decoder.prepare(picture, b);
    if (r.start) { lost(r, kT30VdecNotStarted); return; }
    if (!Base::ready()) { lost(r, kT30VdecFailed); return; }
    const bool done = Base::go(kHevc + 0x90, r.microseconds);
    r.lastBlock = get(kHevc + 0x12c); r.errors[0] = get(kHevc + 0xe4); r.errors[1] = get(kHevc + 0xe8);
    if (!done) { lost(r, kT30VdecFailed); return; }
    e.acknowledge(); r.status = kT30VdecPicture;
  }

  void lost(T30VdecAbiPicture &r, uint32_t status) { r.status = status; if (r.start != t30hevc::kLost) Base::strike(); pictures.drop(picture); pictures.flush(); Base::halt(); }
};

// H.264: a unit holds one frame, or its two fields one behind the other: two starts, one picture.
template <class Io, class Memory> class H264Stream final : public AnyStream<Io, Memory> {
  using Base = AnyStream<Io, Memory>; using Base::e; using Base::memory; using Base::at; using Base::bytes; using Base::in; using Base::get; using Base::up; using Base::nal;
public:
  using Base::unitBytes;
  H264Stream(Engine<Io> &engine, Memory &m, uint32_t physical, uint32_t size) : Base(engine, m, physical, size), decoder(engine.io) { headers.clear(); }
  void release(uint32_t slot) override { if (slot != half) headers.release(slot); }
  void flush() override { forget(); headers.flush(); }
  void info(T30VdecAbiInfo &i) const override { i = { kT30VdecAbiVersion, bytes, unitBytes(), headers.limit, width, height }; }

  // One unit. The data must not change while this runs (the caller has copied it).
  void decode(const uint8_t *d, uint32_t n, T30VdecAbiPicture &r) override
  {
    r = {}; r.status = kT30VdecNothing;
    if (!Base::usable()) { r.status = kT30VdecOff; return; }
    if (n > unitBytes() || Base::tooMany(d, n, [](uint8_t h) { return (h & 31) == 7 || (h & 31) == 8; })) { r.status = kT30VdecTooLarge; flush(); return; }
    uint32_t first = 0;
    for (uint32_t p = 0, a, e; nal(d, n, p, a, e);) first += slice(d[a]) && d[a + 1] >> 7;
    if (first > 2) { r.status = kT30VdecTwoPictures; return; }
    bool have = false, ran = false; uint32_t filled = 0; const uint8_t *head = nullptr; uint32_t headBytes = 0;
    for (uint32_t p = 0, a, e; nal(d, n, p, a, e);) {
      const uint32_t type = d[a] & 31;
      if (have && (type == 7 || type == 8)) {      // the picture is complete (7.4.1.2.3) and has to run with the sets it was checked against: the second field may need the new ones
        if (headers.repeats(d + a, e - a)) continue;      // sets sent again between the slices of a picture, as some encoders do
        if (!ran && !run(filled, head, headBytes, r)) return;
        ran = true;
      }
      const t30h264::Result k = headers.feed(d + a, e - a, incoming);
      if (k == t30h264::kOk) {
        if (have) {      // a second one: only the other field of the same frame, and only now is the first one complete
          if (!incoming.secondField) { r.status = kT30VdecTwoPictures; give(); return; }
          if (!ran && !run(filled, head, headBytes, r)) return;
        }
        if (!incoming.secondField) forget();      // a frame whose second field never came
        picture = incoming; have = true; ran = false; filled = 0; head = d + a; headBytes = e - a;
        if (const uint32_t s = place(picture)) { r.status = s; if (s == kT30VdecRefused) r.parse = t30h264::kUnsupported; give(); return; }
        if (picture.h.field()) half = picture.slot;
      } else if (k != t30h264::kLaterSlice) {
        if (k == t30h264::kNotAPicture) continue;
        r.parse = k; r.status = k == t30h264::kSkipped ? kT30VdecLeftOut : k == t30h264::kFull ? kT30VdecBusy : kT30VdecRefused;
        if (k == t30h264::kFull && !have) { forget(); return; }      // nothing is lost: the same unit once more
        if (type < 6) {      // a slice: this picture is lost; if this decoder cannot do it at all, so is everything that refers to it
          if (have || half != t30h264::kNone) give(); else if (k == t30h264::kUnsupported) headers.flush();
          return;
        }
        continue;      // a parameter set we cannot use: matters only to pictures that need it
      }
      if (!have || ran) continue;      // the first slice is missing or was refused, or the picture is over
      if (!inside(d + a, e - a)) { r.status = kT30VdecRefused; r.parse = t30h264::kBadValue; give(); return; }
      if (!Base::append(filled, d + a, e - a, t30h264::kStreamPad)) { r.status = kT30VdecTooLarge; give(); return; }
    }
    if (!have) return;
    r.parse = 0; if (!ran && !run(filled, head, headBytes, r)) return;
    if (picture.h.field() && !picture.secondField) { r.status = kT30VdecNothing; return; }      // the other field comes with the next unit
    half = t30h264::kNone; r.status = kT30VdecPicture;
  }

  void experiment(t30h264::ModeLab *lab) { decoder.lab = lab; }

private:
  t30h264::Decoder<Io> decoder; t30h264::Headers headers; t30h264::Picture picture, incoming;
  bool fresh = false; uint32_t half = t30h264::kNone;      // half: slot of a frame that has only one field yet, the caller does not know it
  uint32_t width = 0, height = 0, depth = 0, slotBytes = 0, motionAt = 0;

  static bool slice(uint8_t header) { return (header & 31) == 1 || (header & 31) == 5; }
  // Every slice goes to the decoder as it is, which writes to physical addresses: one that begins behind the end of the picture or field must not get there.
  bool inside(const uint8_t *d, uint32_t n) const
  {
    const t30h264::Sps &s = *picture.sps; t30hevc::Bits b(d, n); b.skip(8); const uint32_t at = b.ue();
    return !b.over && at < s.widthMbs * s.heightMbs() / (picture.h.field() || s.mbaff ? 2 : 1);
  }
  uint32_t firstSlot() const { return Base::firstFree() + t30h264::kWorkBytes; }
  void forget() { if (half != t30h264::kNone) headers.release(half); half = t30h264::kNone; }
  void give() { half = t30h264::kNone; headers.drop(incoming); headers.drop(picture); }      // the picture is lost

  uint32_t place(t30h264::Picture &p)      // 0, or why there is no place for this picture
  {
    const t30h264::Sps &s = *p.sps;
    if (!t30h264::Decoder<Io>::can(s, *p.pps)) return kT30VdecRefused;
    const uint32_t least = (s.refFrames ? s.refFrames : 1u) + 1;
    if (s.width() == width && s.height() == height && s.bitDepthY == depth && least <= headers.limit) return 0;
    const t30h264::Layout y(s); const uint32_t samples = up(y.chromaAt + y.chromaBytes), all = samples + up(y.motionBytes);
    uint32_t slots = (bytes - firstSlot()) / all; if (slots > t30h264::kSlots) slots = t30h264::kSlots;
    if (slots < least) return kT30VdecNoMemory;
    if (!headers.restart(p, slots)) return kT30VdecBusy;
    width = s.width(); height = s.height(); depth = s.bitDepthY; motionAt = samples; slotBytes = all;
    return 0;
  }

  bool run(uint32_t filled, const uint8_t *head, uint32_t headBytes, T30VdecAbiPicture &r)      // one start: a frame or a field
  {
    const t30h264::Sps &s = *picture.sps; const t30h264::Layout y(s); t30h264::Buffers b;
    memory.zero(filled, t30h264::kStreamPad); memory.fence();
    b.stream = at; b.streamBytes = filled; b.slice = head; b.sliceBytes = headBytes; b.work = at + Base::firstFree();
    for (uint32_t i = 0; i < t30h264::kSlots; i++) {
      const uint32_t k = i < headers.limit ? i : 0, base = at + firstSlot() + k * slotBytes;
      b.luma[i] = base; b.chroma[i] = base + y.chromaAt; b.motion[i] = base + motionAt;
    }
    r.slot = picture.slot; r.poc = picture.h.structure == t30h264::kFrame || picture.secondField ? (picture.poc[0] < picture.poc[1] ? picture.poc[0] : picture.poc[1]) : picture.poc[picture.h.structure == t30h264::kBottom];
    if (!picture.secondField) fresh = picture.newSequence;
    if (picture.h.resets()) { fresh = true; r.poc = 0; }      // shown after everything before it, and the order starts again
    r.newSequence = fresh;
    r.output = 1; r.width = s.width(); r.height = s.height(); r.cropLeft = s.cropLeft; r.cropRight = s.cropRight; r.cropTop = s.cropTop; r.cropBottom = s.cropBottom; r.bitDepth = s.bitDepthY;
    r.storedWidth = y.width; r.storedHeight = y.height; r.lumaAt = b.luma[picture.slot] - at; r.lumaBytes = y.lumaBytes; r.chromaAt = b.chroma[picture.slot] - at; r.chromaBytes = y.chromaBytes;
    r.dpbSize = (s.refFrames ? s.refFrames : 1u) + 1; r.reorder = s.reorder; r.slots = headers.limit;
    r.start = decoder.prepare(picture, b);
    if (r.start) return lost(r, kT30VdecNotStarted);
    if (!Base::ready()) return lost(r, kT30VdecFailed);
    const bool done = Base::go(t30h264::Decoder<Io>::kGo, r.microseconds);
    r.lastBlock = (get(t30h264::Decoder<Io>::kLastY) & 0xffff) << 16 | (get(t30h264::Decoder<Io>::kLastX) & 0xffff); r.errors[0] |= get(t30h264::Decoder<Io>::kErrors) & get(t30h264::Decoder<Io>::kErrorMask);
    if (!done) return lost(r, kT30VdecFailed);
    e.acknowledge(); return true;
  }

  bool lost(T30VdecAbiPicture &r, uint32_t status) { r.status = status; if (r.start != t30h264::kLost) Base::strike(); give(); Base::halt(); return false; }
};
}
