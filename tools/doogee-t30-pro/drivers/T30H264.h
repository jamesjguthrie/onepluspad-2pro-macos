// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30H264.h   H.264 headers (ITU-T H.264 7.3, 8.2): parameter sets, slice header, picture order, reference lists and marking. Everything a decoder that
// works picture by picture needs, nothing of the picture data itself. No library, no allocation, no exceptions: for the kernel, a plug-in and host tests.
// Streams are untrusted: every count is checked against the size of its array, reading past the end gives zeros and sets `over`.
// Baseline without slice groups, Main, High and High 10, 8 or 10 bits, 4:2:0 or grey; frames, fields and MBAFF. Anything else is refused by name (Result).
#pragma once
#include "T30Hevc.h"      // Bits: emulation prevention is the same in both
namespace t30h264 {
using t30hevc::Bits;

enum Result : uint8_t { kOk, kNotAPicture, kLaterSlice, kSkipped, kTruncated, kBadValue, kNoParameterSet, kUnsupported, kNoReference, kFull };      // as t30hevc::Result
constexpr uint32_t kSlots = 24, kNone = 0xff;
enum Structure : uint8_t { kTop = 1, kBottom = 2, kFrame = 3 };

struct ScalingLists { uint8_t four[6][16], eight[2][64]; };      // in the order of the stream (zigzag); 4x4: intra Y Cb Cr, inter Y Cb Cr; 8x8: intra Y, inter Y

struct Sps {
  bool valid; uint8_t id, profile, constraints, level, chromaFormat, bitDepthY, bitDepthC, log2FrameNum, pocType, log2PocLsb, refFrames, cycle;
  bool separatePlanes, bypass, scaling, deltaAlwaysZero, gaps, frameMbsOnly, mbaff, direct8x8;
  int32_t offsetNonRef, offsetTopBottom, offsetRef[256];
  uint32_t widthMbs, heightUnits, cropLeft, cropRight, cropTop, cropBottom;      // crop in luma samples
  bool fullRange, restricted; uint8_t primaries, transfer, matrix, reorder, dpbFrames;
  ScalingLists lists;
  uint32_t heightMbs() const { return heightUnits * (frameMbsOnly ? 1 : 2); }      // of a frame
  uint32_t width() const { return widthMbs * 16; }
  uint32_t height() const { return heightMbs() * 16; }
};

struct Pps {
  bool valid; uint8_t id, sps; bool cabac, bottomPocPresent, weightedP, deblockControl, constrainedIntra, redundant, transform8x8, scaling;
  uint8_t sliceGroups, refs0, refs1, weightedB; int8_t initQp, initQs, cbQp, crQp;
  ScalingLists lists;      // what holds for a picture: from here, the SPS or the standard
};

struct Order { uint8_t op; uint32_t value, value2; };      // list modification and marking commands

struct Slice {
  uint8_t nal, refIdc, type, rawType, pps, structure; bool idr, directSpatial, refsOverride, noOutputPriors, longTermRef, adaptive;
  uint32_t firstMb, frameNum, idrId, pocLsb, redundantCount; int32_t deltaBottom, delta[2];
  uint8_t refs0, refs1, cabacInit, deblockIdc; int8_t alphaDiv2, betaDiv2; int32_t qpDelta;
  uint8_t orders[2], marks; Order order[2][66], mark[66];
  uint8_t log2WdY, log2WdC;
  uint32_t listAt, listBits, weightAt, weightBits, dataBit;      // in bits after the start code, without emulation prevention
  bool resets() const { for (uint32_t i = 0; i < marks; i++) if (mark[i].op == 5) return true; return false; }      // counts as the start of a new sequence for what comes after it
  bool field() const { return structure != kFrame; }
  bool isI() const { return type == 2; }
  bool isB() const { return type == 1; }
  bool isP() const { return type == 0; }
};

enum Coding : uint8_t { kPlainFrame, kMbaffFrame, kFieldPair };      // how a stored picture was coded: the decoder needs it to read its motion data
struct Ref { uint8_t slot = kNone, structure = 0; bool isLong = false; Coding coding = kPlainFrame; uint32_t number = 0; int32_t poc[2] = {};      // number: picNum or LongTermPicNum (8.2.4.1)
             bool operator==(const Ref &o) const { return slot == o.slot && structure == o.structure; } };
enum List : uint8_t { kP0, kB0, kB1, kLists };

struct Stored {      // a frame, or one or two fields of one, in slot = its index
  uint8_t shortRef, longRef, have; Coding coding; bool missing, held; uint32_t frameNum, longIndex; int32_t wrap, poc[2];
  uint8_t anyRef() const { return shortRef | longRef; }
  int32_t order() const { return have == kTop ? poc[0] : have == kBottom ? poc[1] : poc[0] < poc[1] ? poc[0] : poc[1]; }
};

struct Picture {
  const Sps *sps; const Pps *pps; Slice h; uint8_t slot; bool secondField, newSequence; int32_t poc[2];
  uint8_t count[kLists]; Ref start[kLists][32];      // the first lists (8.2.4.2) in their whole length, all three for every picture: later slices may be of another type; the decoder modifies them itself
};

namespace detail {
constexpr uint8_t kFour[2][16] = { { 6, 13, 13, 20, 20, 20, 28, 28, 28, 28, 32, 32, 32, 37, 37, 42 }, { 10, 14, 14, 20, 20, 20, 24, 24, 24, 24, 27, 27, 27, 30, 30, 34 } };
constexpr uint8_t kEight[2][64] = {
  { 6, 10, 10, 13, 11, 13, 16, 16, 16, 16, 18, 18, 18, 18, 18, 23, 23, 23, 23, 23, 23, 25, 25, 25, 25, 25, 25, 25, 27, 27, 27, 27, 27, 27, 27, 27, 29, 29, 29, 29, 29, 29, 29, 31, 31, 31, 31, 31, 31, 33, 33, 33, 33, 33, 36, 36, 36, 36, 38, 38, 38, 40, 40, 42 },
  { 9, 13, 13, 15, 13, 15, 17, 17, 17, 17, 19, 19, 19, 19, 19, 21, 21, 21, 21, 21, 21, 22, 22, 22, 22, 22, 22, 22, 24, 24, 24, 24, 24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 27, 27, 27, 27, 27, 27, 28, 28, 28, 28, 28, 30, 30, 30, 30, 32, 32, 32, 33, 33, 35 } };

inline uint32_t payloadBits(const uint8_t *d, uint32_t n)      // bits before the stop bit, emulation prevention left out: for more_rbsp_data()
{
  while (n && !d[n - 1]) n--;
  uint32_t zeros = 0, bytes = 0;
  for (uint32_t i = 0; i < n; i++) { if (zeros >= 2 && d[i] == 3) { zeros = 0; continue; } zeros = d[i] ? 0 : zeros + 1; bytes++; }
  if (!bytes) return 0;
  uint32_t low = 0; while (!(d[n - 1] >> low & 1)) low++;
  return bytes * 8 - low - 1;
}

inline bool readList(Bits &b, uint8_t *list, uint32_t n, bool &standard)
{
  int32_t last = 8, next = 8; standard = false;
  for (uint32_t i = 0; i < n; i++) {
    if (next) { const int32_t d = b.se(); if (d < -128 || d > 127) return false; next = (last + d + 256) & 255; if (!i && !next) { standard = true; return true; } }
    list[i] = uint8_t(next ? next : last); last = list[i];
  }
  return !b.over;
}
// other: what list 0 of each kind falls back to when it is not sent: the standard's lists (in an SPS) or the SPS's (in a PPS)
inline bool readLists(Bits &b, ScalingLists &s, const ScalingLists *other, bool eight, bool four444)
{
  for (uint32_t i = 0; i < 6; i++) {
    bool standard = false; const uint8_t *from = nullptr;
    if (b.flag()) { if (!readList(b, s.four[i], 16, standard)) return false; if (standard) from = kFour[i / 3]; }
    else from = i % 3 ? s.four[i - 1] : other ? other->four[i] : kFour[i / 3];
    if (from) for (uint32_t k = 0; k < 16; k++) s.four[i][k] = from[k];
  }
  for (uint32_t i = 0; i < 2; i++) {
    bool standard = false; const uint8_t *from = nullptr;
    if (eight && b.flag()) { if (!readList(b, s.eight[i], 64, standard)) return false; if (standard) from = kEight[i]; }
    else from = other ? other->eight[i] : kEight[i];
    if (from) for (uint32_t k = 0; k < 64; k++) s.eight[i][k] = from[k];
  }
  return !four444 && !b.over;
}
inline void flat(ScalingLists &s) { for (auto &l : s.four) for (auto &v : l) v = 16; for (auto &l : s.eight) for (auto &v : l) v = 16; }

inline uint32_t levelFrames(const Sps &s)      // MaxDpbFrames (A.3.1)
{
  const struct { uint8_t level; uint32_t mbs; } t[] = { { 10, 396 }, { 11, 900 }, { 12, 2376 }, { 13, 2376 }, { 20, 2376 }, { 21, 4752 }, { 22, 8100 }, { 30, 8100 }, { 31, 18000 }, { 32, 20480 }, { 40, 32768 },
                                                        { 41, 32768 }, { 42, 34816 }, { 50, 110400 }, { 51, 184320 }, { 52, 184320 }, { 60, 696320 }, { 61, 696320 }, { 62, 696320 } };
  uint32_t m = 696320; for (const auto &e : t) if (s.level <= e.level) { m = e.mbs; break; }
  if (s.level == 11 && s.constraints & 0x10 && s.profile < 100) m = 396;      // level 1b
  const uint32_t n = m / (s.widthMbs * s.heightMbs()); return n > 16 ? 16 : n;
}
}

class Headers {
public:
  Sps sps[32] = {}; Pps pps[256] = {}; Stored store[kSlots] = {}; uint32_t limit = kSlots;

  static uint8_t nalType(const uint8_t *d) { return d[0] & 31; }

  // One NAL unit without its start code. kOk: a new picture (a frame or one field) in p; kNotAPicture: something else, kept if it is a parameter set.
  Result feed(const uint8_t *d, uint32_t n, Picture &p)
  {
    if (!n) return kNotAPicture;
    if (d[0] & 0x80) return kBadValue;
    switch (d[0] & 31) {
      case 7: return readSps(d, n);
      case 8: return readPps(d, n);
      case 1: case 5: return picture(d, n, p);
      case 2: case 3: case 4: return kUnsupported;      // data partitions
      default: return kNotAPicture;
    }
  }

  // Is this parameter set (7 or 8) the one we have already?
  bool repeats(const uint8_t *d, uint32_t n) const
  {
    if (n < 2) return false;
    const bool isSps = (d[0] & 31) == 7; Bits b(d, n); b.skip(isSps ? 32 : 8); const uint32_t id = b.ue(); if (id >= (isSps ? 32u : 256u)) return false;
    return isSps ? sps[id].valid && spsPrint[id] == fingerprint(d, n) : pps[id].valid && ppsPrint[id] == fingerprint(d, n);
  }

  void clear() { for (auto &s : sps) s.valid = false; for (auto &p : pps) p.valid = false; for (auto &s : store) s = {}; limit = kSlots; active = nullptr; flush(); }
  void release(uint32_t slot) { if (slot < kSlots) store[slot].held = false; }
  void flush() { pending = started = false; for (auto &s : store) s.shortRef = s.longRef = 0; pair = current = kNone; }      // forget all references; what the caller holds stays
  void drop(const Picture &o)      // a picture from feed() that was not decoded after all
  {
    if (started && !o.h.refIdc && !o.h.field()) { finish(); store[o.slot].held = false; pair = kNone; return; }      // nothing refers to it: only this one is lost
    store[o.slot] = {}; flush();      // starts again with the next I picture
  }
  // The size of the pictures changes with `o`, just returned by feed(), and with it the memory behind the slots: goes on with o in slot 0.
  // False if o or the caller still needs an older one; then o is lost and the stream has to start again (drop).
  bool restart(Picture &o, uint32_t newLimit)
  {
    if (!o.newSequence || o.secondField) return false;
    for (uint32_t i = 0; i < kSlots; i++) if (i != o.slot && store[i].held) return false;
    const Stored mine = store[o.slot]; for (auto &s : store) s = {};
    store[0] = mine; o.slot = current = 0; if (pair != kNone) pair = 0; limit = newLimit; return true;
  }

  // Marking (8.2.5) of the picture that feed() gave last. feed() does it before the next one; earlier only if somebody wants the slots.
  void finish() { if (pending) { pending = false; mark(); } }

private:
  Slice last = {}, draft, blank = {}; bool pending = false, started = false, hadFive = false; uint8_t current = kNone, pair = kNone;      // pair: slot whose second field may come
  const Sps *active = nullptr;
  uint64_t spsPrint[32] = {}, ppsPrint[256] = {};      // of the bytes of each set
  static uint64_t fingerprint(const uint8_t *d, uint32_t n) { uint64_t h = 0xcbf29ce484222325; for (uint32_t i = 0; i < n; i++) h = (h ^ d[i]) * 0x100000001b3; return h; }
  uint32_t prevRefFrameNum = 0, prevFrameNum = 0; int64_t frameNumOffset = 0; int32_t prevMsb = 0, prevLsb = 0;

  Result readSps(const uint8_t *d, uint32_t n)
  {
    Bits b(d, n); b.skip(8); Sps s = {};
    s.profile = uint8_t(b.u(8)); s.constraints = uint8_t(b.u(8)); s.level = uint8_t(b.u(8)); const uint32_t id = b.ue(); if (id > 31) return kBadValue;
    s.id = uint8_t(id); s.chromaFormat = 1; s.bitDepthY = s.bitDepthC = 8; detail::flat(s.lists);
    switch (s.profile) {
      case 100: case 110: case 122: case 244: case 44: case 83: case 86: case 118: case 128: case 138: case 139: case 134: case 135: {
        const uint32_t c = b.ue(); if (c > 3) return kBadValue; s.chromaFormat = uint8_t(c); if (c == 3) s.separatePlanes = b.flag();
        const uint32_t y = b.ue(), k = b.ue(); if (y > 6 || k > 6) return kBadValue; s.bitDepthY = uint8_t(8 + y); s.bitDepthC = uint8_t(8 + k);
        s.bypass = b.flag(); s.scaling = b.flag();
        if (s.scaling && c == 3) return kUnsupported;
        if (s.scaling && !detail::readLists(b, s.lists, nullptr, true, false)) return kBadValue;
      }
    }
    const uint32_t f = b.ue(), t = b.ue(); if (f > 12 || t > 2) return kBadValue; s.log2FrameNum = uint8_t(f + 4); s.pocType = uint8_t(t);
    if (!t) { const uint32_t l = b.ue(); if (l > 12) return kBadValue; s.log2PocLsb = uint8_t(l + 4); }
    else if (t == 1) {
      s.deltaAlwaysZero = b.flag(); s.offsetNonRef = b.se(); s.offsetTopBottom = b.se(); const uint32_t c = b.ue(); if (c > 255) return kBadValue;
      s.cycle = uint8_t(c); for (uint32_t i = 0; i < c; i++) s.offsetRef[i] = b.se();
    }
    const uint32_t r = b.ue(); s.gaps = b.flag(); const uint32_t w = b.ue(), h = b.ue(); if (r > 16 || w > 1023 || h > 1023) return kBadValue;
    s.refFrames = uint8_t(r); s.widthMbs = w + 1; s.heightUnits = h + 1; s.frameMbsOnly = b.flag(); if (!s.frameMbsOnly) s.mbaff = b.flag(); s.direct8x8 = b.flag();
    if (b.flag()) {
      const uint32_t x = s.chromaFormat == 1 || s.chromaFormat == 2 ? 2 : 1, y = (s.chromaFormat == 1 ? 2 : 1) * (s.frameMbsOnly ? 1 : 2);
      const uint32_t v[4] = { b.ue(), b.ue(), b.ue(), b.ue() }; for (uint32_t i = 0; i < 4; i++) if (v[i] > 8192) return kBadValue;
      s.cropLeft = v[0] * x; s.cropRight = v[1] * x; s.cropTop = v[2] * y; s.cropBottom = v[3] * y;
      if (s.cropLeft + s.cropRight >= s.width() || s.cropTop + s.cropBottom >= s.height()) return kBadValue;
    }
    s.primaries = s.transfer = s.matrix = 2; const uint32_t most = detail::levelFrames(s); s.dpbFrames = uint8_t(most > r ? most : r ? r : 1);
    const bool intraOnly = s.constraints & 0x10 && (s.profile == 44 || s.profile == 86 || s.profile == 100 || s.profile == 110 || s.profile == 122 || s.profile == 244);
    s.reorder = s.profile == 66 || s.pocType == 2 || intraOnly ? 0 : s.dpbFrames;
    if (b.over) return kTruncated;
    if (b.flag()) vui(b, s);      // damage in there does not matter for decoding
    s.valid = true;
    // an SPS that is sent again unchanged must not disturb the stream; a new one counts from the next IDR picture on, which the standard asks for
    spsPrint[id] = fingerprint(d, n); if (!__builtin_memcmp(&s, &sps[id], sizeof(s))) return kNotAPicture;
    for (auto &f : ppsPrint) f = 0;      // picture sets inherit scaling lists: the same bytes may mean something else now
    finish(); if (active == &sps[id]) { active = nullptr; started = false; for (auto &x : store) x.shortRef = x.longRef = 0; pair = kNone; }
    sps[id] = s; return kNotAPicture;
  }

  static void hrd(Bits &b) { const uint32_t c = b.ue(); b.skip(8); if (c > 31) { b.over = true; return; } for (uint32_t i = 0; i <= c; i++) { b.ue(); b.ue(); b.flag(); } b.skip(20); }
  static void vui(Bits &b, Sps &s)
  {
    if (b.flag() && b.u(8) == 255) b.skip(32);
    if (b.flag()) b.flag();
    if (b.flag()) { b.skip(3); s.fullRange = b.flag(); if (b.flag()) { s.primaries = uint8_t(b.u(8)); s.transfer = uint8_t(b.u(8)); s.matrix = uint8_t(b.u(8)); } }
    if (b.flag()) { b.ue(); b.ue(); }
    if (b.flag()) b.skip(65);
    const bool nal = b.flag(); if (nal) hrd(b);
    const bool vcl = b.flag(); if (vcl) hrd(b);
    if (nal || vcl) b.flag();
    b.flag();
    if (!b.flag()) return;
    b.flag(); b.ue(); b.ue(); b.ue(); b.ue(); const uint32_t r = b.ue(), m = b.ue();
    if (b.over || r > m || m > 16) return;
    s.restricted = true; s.reorder = uint8_t(r); s.dpbFrames = uint8_t(m > s.refFrames ? m : s.refFrames ? s.refFrames : 1);
  }

  Result readPps(const uint8_t *d, uint32_t n)
  {
    Bits b(d, n); b.skip(8); Pps p = {}; const uint32_t id = b.ue(), si = b.ue(); if (id > 255 || si > 31) return kBadValue;
    const Sps &s = sps[si]; if (!s.valid) return kNoParameterSet;
    p.id = uint8_t(id); p.sps = uint8_t(si); p.cabac = b.flag(); p.bottomPocPresent = b.flag(); const uint32_t g = b.ue(); if (g > 7) return kBadValue;
    p.sliceGroups = uint8_t(g + 1);
    if (g) { p.valid = true; pps[id] = p; ppsPrint[id] = fingerprint(d, n); return kNotAPicture; }      // slice groups: its pictures are refused, the rest is not needed
    const uint32_t r0 = b.ue(), r1 = b.ue(); if (r0 > 31 || r1 > 31) return kBadValue; p.refs0 = uint8_t(r0 + 1); p.refs1 = uint8_t(r1 + 1);
    p.weightedP = b.flag(); p.weightedB = uint8_t(b.u(2)); const int32_t q = b.se(), qs = b.se(), c = b.se(); if (p.weightedB > 2 || q < -62 || q > 25 || qs < -26 || qs > 25 || c < -12 || c > 12) return kBadValue;
    p.initQp = int8_t(26 + q); p.initQs = int8_t(26 + qs); p.cbQp = p.crQp = int8_t(c); p.deblockControl = b.flag(); p.constrainedIntra = b.flag(); p.redundant = b.flag();
    p.lists = s.lists;
    if (b.used < detail::payloadBits(d, n)) {
      p.transform8x8 = b.flag(); p.scaling = b.flag();
      if (p.scaling && s.chromaFormat == 3) return kUnsupported;
      if (p.scaling && !detail::readLists(b, p.lists, s.scaling ? &s.lists : nullptr, p.transform8x8, false)) return kBadValue;
      const int32_t k = b.se(); if (k < -12 || k > 12) return kBadValue; p.crQp = int8_t(k);
    }
    if (b.over) return kTruncated;
    finish(); p.valid = true; pps[id] = p; ppsPrint[id] = fingerprint(d, n); return kNotAPicture;
  }

  Result readSlice(const uint8_t *d, uint32_t n, Slice &h)
  {
    Bits b(d, n); h = {}; b.skip(1); h.refIdc = uint8_t(b.u(2)); h.nal = uint8_t(b.u(5)); h.idr = h.nal == 5;
    h.firstMb = b.ue(); const uint32_t t = b.ue(), id = b.ue(); if (t > 9 || id > 255) return kBadValue; h.type = uint8_t(t % 5); h.rawType = uint8_t(t); h.pps = uint8_t(id);
    const Pps &p = pps[id]; if (!p.valid) return kNoParameterSet; const Sps &s = sps[p.sps]; if (!s.valid) return kNoParameterSet;
    if (h.type > 2 || p.sliceGroups > 1 || s.separatePlanes) return kUnsupported;      // SP, SI, slice groups
    h.frameNum = b.u(s.log2FrameNum); h.structure = kFrame; if (!s.frameMbsOnly && b.flag()) h.structure = b.flag() ? kBottom : kTop;
    if (h.idr) { h.idrId = b.ue(); if (h.idrId > 65535 || !h.refIdc) return kBadValue; }
    if (!s.pocType) { h.pocLsb = b.u(s.log2PocLsb); if (p.bottomPocPresent && !h.field()) h.deltaBottom = b.se(); }
    if (s.pocType == 1 && !s.deltaAlwaysZero) { h.delta[0] = b.se(); if (p.bottomPocPresent && !h.field()) h.delta[1] = b.se(); }
    if (p.redundant) h.redundantCount = b.ue();
    if (h.isB()) h.directSpatial = b.flag();
    if (!h.isI()) {
      h.refs0 = p.refs0; h.refs1 = h.isB() ? p.refs1 : 0; h.refsOverride = b.flag();
      if (h.refsOverride) { const uint32_t a = b.ue(), c = h.isB() ? b.ue() : 0; if (a > 31 || c > 31) return kBadValue; h.refs0 = uint8_t(a + 1); h.refs1 = h.isB() ? uint8_t(c + 1) : 0; }
      if (!h.field() && (h.refs0 > 16 || h.refs1 > 16)) return kBadValue;
      h.listAt = b.used;
      for (uint32_t l = 0; l < (h.isB() ? 2u : 1u); l++) if (b.flag()) for (;;) {
        const uint32_t op = b.ue(); if (op == 3) break; if (op > 2 || h.orders[l] >= 66 || b.over) return kBadValue;
        h.order[l][h.orders[l]++] = { uint8_t(op), b.ue(), 0 };
      }
      h.listBits = b.used - h.listAt;
    }
    if ((p.weightedP && h.isP()) || (p.weightedB == 1 && h.isB())) {
      h.weightAt = b.used; const uint32_t y = b.ue(), c = s.chromaFormat ? b.ue() : 0; if (y > 7 || c > 7) return kBadValue; h.log2WdY = uint8_t(y); h.log2WdC = uint8_t(c);
      for (uint32_t l = 0; l < (h.isB() ? 2u : 1u); l++) for (uint32_t i = 0; i < (l ? h.refs1 : h.refs0); i++) { if (b.flag()) { b.se(); b.se(); } if (s.chromaFormat && b.flag()) for (uint32_t k = 0; k < 4; k++) b.se(); }
      h.weightBits = b.used - h.weightAt;
    }
    if (h.refIdc) {
      if (h.idr) { h.noOutputPriors = b.flag(); h.longTermRef = b.flag(); }
      else if ((h.adaptive = b.flag())) for (;;) {
        const uint32_t op = b.ue(); if (!op) break; if (op > 6 || h.marks >= 66 || b.over) return kBadValue;
        Order &o = h.mark[h.marks++]; o = { uint8_t(op), 0, 0 }; if (op != 5) o.value = b.ue(); if (op == 3) o.value2 = b.ue();
      }
    }
    if (p.cabac && !h.isI()) { const uint32_t c = b.ue(); if (c > 2) return kBadValue; h.cabacInit = uint8_t(c); }
    h.qpDelta = b.se(); if (h.qpDelta < -87 || h.qpDelta > 87) return kBadValue;
    if (p.deblockControl) {
      const uint32_t i = b.ue(); if (i > 2) return kBadValue; h.deblockIdc = uint8_t(i);
      if (i != 1) { const int32_t a = b.se(), c = b.se(); if (a < -6 || a > 6 || c < -6 || c > 6) return kBadValue; h.alphaDiv2 = int8_t(a); h.betaDiv2 = int8_t(c); }
    }
    h.dataBit = b.used; return b.over ? kTruncated : kOk;
  }

  bool samePicture(const Slice &a, const Slice &b) const      // 7.4.1.2.4, turned round
  {
    return a.frameNum == b.frameNum && a.pps == b.pps && a.structure == b.structure && !a.refIdc == !b.refIdc && a.idr == b.idr && (!a.idr || a.idrId == b.idrId) && a.pocLsb == b.pocLsb
           && a.deltaBottom == b.deltaBottom && a.delta[0] == b.delta[0] && a.delta[1] == b.delta[1];
  }

  uint32_t freeSlot() const { for (uint32_t i = 0; i < limit && i < kSlots; i++) if (!store[i].anyRef() && !store[i].held && i != current) return i; return kNone; }

  Result picture(const uint8_t *d, uint32_t n, Picture &p)
  {
    Slice &h = draft; if (const Result r = readSlice(d, n, h)) return r;      // a member: too large for a kernel stack
    if (h.redundantCount) return kNotAPicture;
    const Pps &q = pps[h.pps]; const Sps &s = sps[q.sps];
    if (current != kNone && h.firstMb && samePicture(h, last)) return kLaterSlice;
    if (current != kNone && pending && samePicture(h, last)) return kLaterSlice;
    finish();
    if (!started && !h.idr && !h.isI()) return kSkipped;      // wait for a place to start
    if (active != &s) { if (!h.idr && started) return kBadValue; active = &s; }
    const uint32_t max = 1u << s.log2FrameNum; p.newSequence = h.idr || !started;
    if (!started && !h.idr) { prevRefFrameNum = h.frameNum; prevFrameNum = h.frameNum; frameNumOffset = 0; prevMsb = 0; prevLsb = int32_t(h.pocLsb); }

    // the second field of the frame that began with the picture before?
    const bool second = h.field() && pair != kNone && store[pair].have == (h.structure ^ 3) && store[pair].frameNum == h.frameNum && last.field() && !h.idr && (last.refIdc || !h.refIdc);
    if (h.idr) { for (auto &x : store) x.shortRef = x.longRef = 0; prevRefFrameNum = 0; }
    if (!second) {
      pair = kNone; current = kNone;
      if (!h.idr && started && h.frameNum != prevRefFrameNum && h.frameNum != (prevRefFrameNum + 1) % max) if (const Result r = gap(s, h.frameNum, max)) return r;
      const uint32_t slot = freeSlot(); if (slot == kNone) return kFull;
      current = uint8_t(slot); store[slot] = {}; store[slot].frameNum = h.frameNum;
    } else current = pair;
    Stored &c = store[current]; int32_t poc[2]; order(s, h, poc);
    if (h.structure & kTop) c.poc[0] = poc[0];
    if (h.structure & kBottom) c.poc[1] = poc[1];
    p.sps = &s; p.pps = &q; p.h = h; p.slot = current; p.secondField = second; p.poc[0] = c.poc[0]; p.poc[1] = c.poc[1];
    if (!second) c.coding = h.field() ? kFieldPair : s.mbaff ? kMbaffFrame : kPlainFrame;
    lists(p, max);
    if (!h.isI() && !p.count[h.isB() ? kB0 : kP0]) { if (!second) current = kNone; return kNoReference; }
    c.have |= h.structure; c.held = true; started = true; last = h; pending = true;
    pair = h.field() && !second ? current : uint8_t(kNone);
    return kOk;
  }

  Result gap(const Sps &s, uint32_t frameNum, uint32_t max)      // 8.2.5.2: frames that were never sent
  {
    uint32_t k = (prevRefFrameNum + 1) % max, steps = 0;
    if (!s.gaps) { const uint32_t missing = (frameNum + max - k) % max; if (missing > 16) { prevRefFrameNum = frameNum; return kOk; } }      // damage: go on with what there is
    if ((frameNum + max - k) % max > s.refFrames) k = (frameNum + max - (s.refFrames ? s.refFrames : 1)) % max;      // the older ones would slide out again
    for (; k != frameNum && steps < 17; k = (k + 1) % max, steps++) {
      window(s, k, max, kNone); const uint32_t i = freeSlot(); if (i == kNone) return kFull;
      const int32_t near = newest(); store[i] = {}; Stored &x = store[i]; x.frameNum = k; x.have = kFrame; x.shortRef = kFrame; x.missing = true; x.poc[0] = x.poc[1] = near;
      if (s.pocType) { blank.frameNum = k; blank.refIdc = 1; blank.structure = kFrame; order(s, blank, x.poc); prevFrameNum = k; }
      prevRefFrameNum = k;
    }
    return kOk;
  }
  int32_t newest() const { int32_t v = 0; bool any = false; for (const auto &x : store) if (x.anyRef() && (!any || x.order() > v)) { v = x.order(); any = true; } return v; }

  void order(const Sps &s, const Slice &h, int32_t *poc)      // 8.2.1
  {
    int64_t top = 0, bottom = 0;
    if (!s.pocType) {
      if (h.idr) prevMsb = prevLsb = 0;
      const int32_t lsb = int32_t(h.pocLsb), max = 1 << s.log2PocLsb;
      int64_t msb = prevMsb; if (lsb < prevLsb && prevLsb - lsb >= max / 2) msb += max; else if (lsb > prevLsb && lsb - prevLsb > max / 2) msb -= max;
      top = msb + lsb; bottom = h.structure == kFrame ? top + h.deltaBottom : msb + lsb;
      if (h.refIdc) { prevMsb = int32_t(msb); prevLsb = lsb; }
    } else {
      if (h.idr) frameNumOffset = 0; else if (prevFrameNum > h.frameNum) frameNumOffset += int64_t(1) << s.log2FrameNum;
      if (s.pocType == 2) top = bottom = h.idr ? 0 : 2 * (frameNumOffset + h.frameNum) - !h.refIdc;
      else {
        int64_t n = s.cycle ? frameNumOffset + h.frameNum : 0; if (!h.refIdc && n > 0) n--;
        int64_t expected = 0, sum = 0; for (uint32_t i = 0; i < s.cycle; i++) sum += s.offsetRef[i];
        if (n > 0) { expected = (n - 1) / s.cycle * sum; for (int64_t i = 0; i <= (n - 1) % s.cycle; i++) expected += s.offsetRef[i]; }
        if (!h.refIdc) expected += s.offsetNonRef;
        top = expected + h.delta[0]; bottom = h.structure == kFrame ? top + s.offsetTopBottom + h.delta[1] : expected + s.offsetTopBottom + h.delta[0];
      }
      prevFrameNum = h.frameNum;
    }
    if (h.structure & kTop) poc[0] = int32_t(top);
    if (h.structure & kBottom) poc[1] = int32_t(bottom);
  }

  // ---- reference lists (8.2.4)
  template <class Less> static void sort(uint8_t *v, uint32_t n, Less less) { for (uint32_t i = 1; i < n; i++) for (uint32_t k = i; k && less(v[k], v[k - 1]); k--) { const uint8_t t = v[k]; v[k] = v[k - 1]; v[k - 1] = t; } }

  Ref entry(uint8_t slot, uint8_t structure, bool isLong, uint8_t own) const
  {
    const Stored &x = store[slot]; const uint32_t n = isLong ? x.longIndex : uint32_t(x.wrap);
    return { slot, structure, isLong, x.coding, own == kFrame ? n : 2 * n + (structure == own), { x.poc[0], x.poc[1] } };
  }
  void fields(const uint8_t *frames, uint32_t n, bool isLong, uint8_t own, Ref *out, uint8_t &count) const      // 8.2.4.2.5: fields in turn, beginning with the own parity
  {
    uint32_t at[2] = { 0, 0 }; const uint8_t parity[2] = { own, uint8_t(own ^ 3) }; const auto marked = [&](uint32_t i, uint8_t f) { const Stored &x = store[frames[i]]; return ((isLong ? x.longRef : x.shortRef) & f) != 0; };
    const auto next = [&](uint32_t k) { while (at[k] < n && !marked(at[k], parity[k])) at[k]++; return at[k] < n; };
    const auto put = [&](uint32_t k) { if (count < 32) out[count++] = entry(frames[at[k]], parity[k], isLong, own); at[k]++; };
    for (;;) {
      if (!next(0)) { while (next(1)) put(1); return; }
      put(0);
      if (!next(1)) { while (next(0)) put(0); return; }
      put(1);
    }
  }

  void lists(Picture &p, uint32_t max)
  {
    const Slice &h = p.h; for (uint32_t l = 0; l < kLists; l++) { p.count[l] = 0; for (auto &r : p.start[l]) r = {}; }
    for (auto &x : store) x.wrap = x.frameNum > h.frameNum ? int32_t(x.frameNum) - int32_t(max) : int32_t(x.frameNum);
    uint8_t shorts[kSlots], longs[kSlots]; uint32_t ns = 0, nl = 0; const bool field = h.field();
    for (uint32_t i = 0; i < kSlots; i++) {
      if (!field && i == current) continue;
      if (field ? store[i].shortRef != 0 : store[i].shortRef == kFrame) shorts[ns++] = uint8_t(i);
      if (field ? store[i].longRef != 0 : store[i].longRef == kFrame) longs[nl++] = uint8_t(i);
    }
    sort(longs, nl, [&](uint8_t a, uint8_t b) { return store[a].longIndex < store[b].longIndex; });
    const int32_t now = h.structure == kTop ? p.poc[0] : h.structure == kBottom ? p.poc[1] : p.poc[0] < p.poc[1] ? p.poc[0] : p.poc[1];
    const auto before = [&](uint8_t i) { return field ? store[i].order() <= now : store[i].order() < now; };
    for (uint32_t l = 0; l < kLists; l++) {
      if (l == kP0) sort(shorts, ns, [&](uint8_t a, uint8_t b) { return store[a].wrap > store[b].wrap; });
      else sort(shorts, ns, [&](uint8_t a, uint8_t b) {
        const bool x = before(a) == (l == kB0), y = before(b) == (l == kB0); if (x != y) return x;
        return before(a) ? store[a].order() > store[b].order() : store[a].order() < store[b].order(); });
      if (field) { fields(shorts, ns, false, h.structure, p.start[l], p.count[l]); fields(longs, nl, true, h.structure, p.start[l], p.count[l]); }
      else { for (uint32_t i = 0; i < ns; i++) p.start[l][p.count[l]++] = entry(shorts[i], kFrame, false, kFrame); for (uint32_t i = 0; i < nl && p.count[l] < 32; i++) p.start[l][p.count[l]++] = entry(longs[i], kFrame, true, kFrame); }
    }
    bool same = p.count[kB1] > 1; for (uint32_t i = 0; same && i < p.count[kB1]; i++) same = p.start[kB0][i] == p.start[kB1][i];
    if (same) { const Ref t = p.start[kB1][0]; p.start[kB1][0] = p.start[kB1][1]; p.start[kB1][1] = t; }
  }

  Ref find(bool isLong, int32_t number, uint8_t structure) const      // picNumF, LongTermPicNumF
  {
    const bool field = structure != kFrame; const uint8_t parity = field ? (number & 1 ? structure : uint8_t(structure ^ 3)) : uint8_t(kFrame); const int32_t want = field ? (number - (number & 1)) / 2 : number;
    for (uint32_t i = 0; i < kSlots; i++) {
      if (!field && i == current) continue;
      const Stored &x = store[i]; const uint8_t m = isLong ? x.longRef : x.shortRef;
      if ((m & parity) == parity && (isLong ? int32_t(x.longIndex) : x.wrap) == want) { Ref r; r.slot = uint8_t(i); r.structure = parity; r.isLong = isLong; return r; }
    }
    return {};
  }

  // ---- marking (8.2.5)
  void window(const Sps &s, uint32_t frameNum, uint32_t max, uint32_t own)
  {
    for (;;) {
      uint32_t n = 0, oldest = kNone; int32_t least = 0;
      for (uint32_t i = 0; i < kSlots; i++) if (i != own && store[i].anyRef()) {
        n++; const int32_t w = store[i].frameNum > frameNum ? int32_t(store[i].frameNum) - int32_t(max) : int32_t(store[i].frameNum);
        if (store[i].shortRef && (oldest == kNone || w < least)) { oldest = i; least = w; }
      }
      if (n < (s.refFrames ? s.refFrames : 1u) || oldest == kNone) return;
      store[oldest].shortRef = 0;
    }
  }
  void dropLong(uint32_t index, uint32_t keep) { for (uint32_t i = 0; i < kSlots; i++) if (i != keep && store[i].longRef && store[i].longIndex == index) store[i].longRef = 0; }

  void mark()
  {
    if (current == kNone || !active) return;
    const Slice &h = last; Stored &c = store[current]; const uint32_t max = 1u << active->log2FrameNum; hadFive = false;
    if (h.refIdc) {
      if (h.idr) { if (h.longTermRef) { c.longRef |= h.structure; c.longIndex = 0; } else c.shortRef |= h.structure; }
      else {
        bool own = false;
        if (h.adaptive) {
          for (auto &x : store) x.wrap = x.frameNum > h.frameNum ? int32_t(x.frameNum) - int32_t(max) : int32_t(x.frameNum);
          const int32_t now = int32_t(h.field() ? 2 * h.frameNum + 1 : h.frameNum);
          for (uint32_t k = 0; k < h.marks; k++) {
            const Order &o = h.mark[k];
            if (o.op == 1 || o.op == 3) {
              const Ref r = o.value < 2 * max ? find(false, now - int32_t(o.value + 1), h.structure) : Ref{}; if (r.slot == kNone) continue;
              Stored &x = store[r.slot]; x.shortRef &= uint8_t(~r.structure);
              if (o.op == 3 && o.value2 < 16) { if (x.longRef && x.longIndex != o.value2) x.longRef = 0; dropLong(o.value2, r.slot); x.longRef |= r.structure; x.longIndex = o.value2; }
            } else if (o.op == 2) { const Ref r = o.value < 64 ? find(true, int32_t(o.value), h.structure) : Ref{}; if (r.slot != kNone) store[r.slot].longRef &= uint8_t(~r.structure); }
            else if (o.op == 4) { for (auto &x : store) if (x.longRef && x.longIndex + 1 > o.value) x.longRef = 0; }
            else if (o.op == 5) { for (auto &x : store) x.shortRef = x.longRef = 0; hadFive = true; }
            else if (o.op == 6 && o.value < 16) { dropLong(o.value, current); if (c.longRef && c.longIndex != o.value) c.longRef = 0; c.longRef |= h.structure; c.longIndex = o.value; own = true; }
          }
        } else if (!(c.shortRef && c.have == kFrame && h.field())) window(*active, h.frameNum, max, current);      // not for the second field of a reference frame
        if (!own) c.shortRef |= h.structure;
      }
      prevRefFrameNum = h.frameNum;
    }
    if (hadFive) {      // 8.2.1: as if this had been an IDR picture, seen from the next one
      const int32_t t = h.structure == kFrame ? (c.poc[0] < c.poc[1] ? c.poc[0] : c.poc[1]) : c.poc[h.structure == kBottom];
      if (h.structure & kTop) c.poc[0] -= t;
      if (h.structure & kBottom) c.poc[1] -= t;
      prevRefFrameNum = prevFrameNum = 0; frameNumOffset = 0; c.frameNum = 0; prevMsb = 0; prevLsb = h.structure == kBottom ? 0 : c.poc[0];
    }
  }
};
}
