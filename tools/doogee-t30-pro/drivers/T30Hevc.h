// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30Hevc.h   HEVC headers (H.265 7.3, 8.1, 8.3): parameter sets, slice header, picture order, reference pictures. Everything a decoder that works
// picture by picture needs, nothing of the picture data itself. No library, no allocation, no exceptions: for the kernel, a plug-in and host tests.
// Streams are untrusted: every count is checked against the size of its array, reading past the end gives zeros and sets `over`.
// Main and Main 10, 4:2:0, one layer. Anything else is refused by name (Result).
#pragma once
#include <stdint.h>
namespace t30hevc {

enum Result : uint8_t { kOk, kNotAPicture, kLaterSlice, kSkipped, kTruncated, kBadValue, kNoParameterSet, kUnsupported, kNoReference, kFull };
inline const char *resultName(Result r)
{
  static const char *const n[] = { "ok", "not a picture", "a later slice of the same picture", "skipped (leading picture without its references)", "truncated", "bad value",
                                   "parameter set missing", "unsupported", "reference missing", "no free picture" };
  return n[r <= kFull ? r : kBadValue];
}

struct Bits {      // the bits of a NAL unit without its emulation prevention bytes
  const uint8_t *d; uint32_t n, p = 0, zeros = 0, used = 0; uint32_t left = 0; uint8_t cur = 0; bool over = false;
  Bits(const uint8_t *data, uint32_t bytes) : d(data), n(bytes) {}
  uint32_t bit()
  {
    if (!left) {
      if (zeros >= 2 && p < n && d[p] == 3) { p++; zeros = 0; }
      if (p < n) cur = d[p++]; else { cur = 0; over = true; }
      zeros = cur ? 0 : zeros + 1; left = 8;
    }
    used++; return cur >> --left & 1;
  }
  uint32_t u(uint32_t bits) { uint32_t v = 0; while (bits--) v = v << 1 | bit(); return v; }
  bool flag() { return bit(); }
  void skip(uint32_t bits) { while (bits--) bit(); }
  uint32_t ue()
  {
    uint32_t z = 0;
    while (!bit()) if (++z > 32 || over) { over = true; return 0; }
    return z == 32 ? (u(32), over = true, 0) : (1u << z) - 1 + u(z);
  }
  int32_t se() { const uint32_t v = ue(); return v & 1 ? int32_t(v / 2 + 1) : -int32_t(v / 2); }
};

struct ShortSet {      // st_ref_pic_set, resolved: negatives first (nearest first), then positives
  uint8_t negatives, positives; uint16_t used; int32_t delta[16];
  uint8_t back, base;      // predicted from the set `back` before it, which has `base` entries; 0 = written out
  uint32_t count() const { return negatives + positives; }
};

struct ScalingList { uint8_t list[4][6][64], dc[2][6]; };      // [size][matrix], coefficients in the order of the stream; dc for 16x16 and 32x32

struct Sps {
  bool valid; uint8_t id, vps, profile, subLayers, chromaFormat, bitDepthY, bitDepthC, log2PocLsb, log2MinCb, log2Ctb, log2MinTb, log2MaxTb, depthInter, depthIntra;
  uint32_t width, height, cropLeft, cropRight, cropTop, cropBottom;      // crop in luma samples
  uint8_t dpbSize, reorder; uint32_t latency;
  bool scaling, scalingInSps, amp, sao, pcm, pcmLoopFilterOff, longTerm, temporalMvp, strongIntra;
  uint8_t pcmBitsY, pcmBitsC, log2MinPcm, log2MaxPcm, shortSets, longSets, longUsed[33]; uint16_t longPocLsb[33];
  bool fullRange; uint8_t primaries, transfer, matrix;      // as in the stream, 2 = not said
  ShortSet shortSet[65];
  ScalingList lists;
  uint32_t ctbs(uint32_t samples) const { return (samples + (1u << log2Ctb) - 1) >> log2Ctb; }
};

struct Pps {
  bool valid; uint8_t id, sps;
  bool dependentSlices, outputFlag, signHiding, cabacInit, constrainedIntra, transformSkip, cuQpDelta, sliceChromaQp, weightedP, weightedB, transquantBypass, tiles, wpp;
  bool uniform, acrossTiles, acrossSlices, deblockControl, deblockOverride, deblockOff, scalingInPps, listModification, sliceExtension, extended;
  uint8_t extraBits, refs0, refs1, diffCuQpDepth, log2ParMerge, tileColumns, tileRows;
  int8_t initQp, cbQp, crQp, betaDiv2, tcDiv2;
  uint16_t columnWidth[20], rowHeight[22];      // as in the stream (not uniform)
  ScalingList lists;
};

struct Slice {
  uint8_t nal, temporalId, pps, type, colourPlane; bool first, noOutputPriors, dependent, output, sps_short, temporalMvp, saoY, saoC, mvdL1Zero, cabacInit, collocatedL0, deblockOverride, deblockOff, acrossSlices;
  uint32_t address; uint32_t pocLsb; uint32_t shortIndex; ShortSet own;
  uint8_t longs; uint32_t longPoc[33], longCycle[33]; bool longUsed[33], longMsb[33];
  uint8_t refs0, refs1, collocated, mergeCandidates; bool modified[2]; uint8_t entry[2][16];
  int32_t qpDelta, cbQp, crQp, betaDiv2, tcDiv2; uint32_t entryPoints, entryBits;
  uint32_t rpsBits;           // bits of short_term_ref_pic_set() in this header
  uint8_t baseCount, setWord, longsInSps;             // of the set read last (setWord also from an earlier header): its base's size; the size of the last one written out, 1 if that was in an SPS and predicted (the vendor's value, probably unused); long-term entries from the SPS
  uint32_t listAt, listBits;  // ref_pic_lists_modification(), like weightAt
  uint32_t weightAt, weightBits;      // position (bits after the NAL header's start, without emulation prevention) and length of pred_weight_table()
  uint32_t dataBit;           // where slice_segment_data() starts, same count
  uint8_t log2WdY, log2WdC;
  bool irap() const { return nal >= 16 && nal <= 23; }
  bool idr() const { return nal == 19 || nal == 20; }
  bool isI() const { return type == 2; }
  bool isB() const { return type == 0; }
};

namespace detail {
constexpr uint8_t kIntra8[64] = { 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 16, 17, 16, 17, 18, 17, 18, 18, 17, 18, 21, 19, 20, 21, 20, 19, 21, 24, 22, 22, 24, 24, 22, 22, 24, 25, 25, 27, 30, 27, 25, 25, 29, 31, 35, 35, 31, 29, 36, 41, 44, 41, 36, 47, 54, 54, 47, 65, 70, 65, 88, 88, 115 };
constexpr uint8_t kInter8[64] = { 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17, 17, 18, 18, 18, 18, 18, 18, 20, 20, 20, 20, 20, 20, 20, 24, 24, 24, 24, 24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 28, 28, 28, 28, 28, 28, 33, 33, 33, 33, 33, 41, 41, 41, 41, 54, 54, 54, 71, 71, 91 };
inline uint32_t log2up(uint32_t v) { uint32_t n = 0; while ((1u << n) < v) n++; return n; }

inline void defaultList(ScalingList &s, uint32_t size, uint32_t m)
{
  for (uint32_t i = 0; i < 64; i++) s.list[size][m][i] = !size ? 16 : m < 3 ? kIntra8[i] : kInter8[i];
  if (size > 1) s.dc[size - 2][m] = 16;
}
inline void defaultLists(ScalingList &s) { for (uint32_t k = 0; k < 4; k++) for (uint32_t m = 0; m < 6; m++) defaultList(s, k, m); }

inline bool readLists(Bits &b, ScalingList &s)      // scaling_list_data
{
  defaultLists(s);
  for (uint32_t k = 0; k < 4; k++) for (uint32_t m = 0; m < 6; m += k == 3 ? 3 : 1) {
    if (!b.flag()) {      // copied from an earlier matrix, 0 = the default
      const uint32_t d = b.ue() * (k == 3 ? 3 : 1);
      if (d > m) return false;
      if (!d) defaultList(s, k, m);
      else { for (uint32_t i = 0; i < 64; i++) s.list[k][m][i] = s.list[k][m - d][i]; if (k > 1) s.dc[k - 2][m] = s.dc[k - 2][m - d]; }
    } else {
      int32_t next = 8; const uint32_t n = k ? 64 : 16;
      if (k > 1) { const int32_t dc = b.se(); if (dc < -7 || dc > 247) return false; next = dc + 8; s.dc[k - 2][m] = uint8_t(next); }
      for (uint32_t i = 0; i < n; i++) { const int32_t d = b.se(); if (d < -128 || d > 127) return false; next = (next + d + 256) & 255; if (!next) return false; s.list[k][m][i] = uint8_t(next); }
    }
  }
  return !b.over;
}

inline bool readShortSet(Bits &b, ShortSet &s, const ShortSet *sets, uint32_t index, uint32_t count, uint32_t most)      // st_ref_pic_set(index); index == count: in a slice header
{
  s = {};
  if (index && b.flag()) {      // predicted from another set
    const uint32_t back = index == count ? b.ue() + 1 : 1;
    if (back > index) return false;
    const ShortSet &r = sets[index - back];
    const bool negative = b.flag(); const uint32_t a = b.ue() + 1; if (a > 0x8000) return false;
    const int32_t d = negative ? -int32_t(a) : int32_t(a); const uint32_t n = r.count();
    bool used[17], keep[17];
    for (uint32_t i = 0; i <= n; i++) { used[i] = b.flag(); keep[i] = used[i] || b.flag(); }
    int32_t v[17]; uint32_t c = 0, mask = 0;
    auto add = [&](uint32_t i, int32_t x) { if (c < 17) { if (used[i]) mask |= 1u << c; v[c++] = x; } };
    for (int32_t i = r.positives - 1; i >= 0; i--) { const uint32_t j = r.negatives + uint32_t(i); if (r.delta[j] + d < 0 && keep[j]) add(j, r.delta[j] + d); }
    if (d < 0 && keep[n]) add(n, d);
    for (uint32_t i = 0; i < r.negatives; i++) if (r.delta[i] + d < 0 && keep[i]) add(i, r.delta[i] + d);
    const uint32_t neg = c;
    for (int32_t i = r.negatives - 1; i >= 0; i--) if (r.delta[i] + d > 0 && keep[i]) add(uint32_t(i), r.delta[i] + d);
    if (d > 0 && keep[n]) add(n, d);
    for (uint32_t i = r.negatives; i < n; i++) if (r.delta[i] + d > 0 && keep[i]) add(i, r.delta[i] + d);
    if (c > most || c > 16) return false;
    s.negatives = uint8_t(neg); s.positives = uint8_t(c - neg); s.used = uint16_t(mask); s.back = uint8_t(back); s.base = uint8_t(n);
    for (uint32_t i = 0; i < c; i++) s.delta[i] = v[i];
  } else {
    const uint32_t neg = b.ue(), pos = b.ue();
    if (neg > most || pos > most || neg + pos > most || neg + pos > 16) return false;
    s.negatives = uint8_t(neg); s.positives = uint8_t(pos); int32_t at = 0;
    for (uint32_t i = 0; i < neg + pos; i++) {
      if (i == neg) at = 0;
      const uint32_t step = b.ue() + 1; if (step > 0x8000) return false;
      at += i < neg ? -int32_t(step) : int32_t(step); s.delta[i] = at; if (b.flag()) s.used |= uint16_t(1u << i);
    }
  }
  return !b.over;
}

inline bool readHrd(Bits &b, uint32_t sub)      // hrd_parameters(1, sub): only to get past it
{
  const bool nal = b.flag(), vcl = b.flag(); bool du = false;
  if (nal || vcl) { if ((du = b.flag())) b.skip(19); b.skip(8); if (du) b.skip(4); b.skip(15); }
  for (uint32_t i = 0; i <= sub; i++) {
    const bool general = b.flag(), within = general || b.flag(); bool lowDelay = false; uint32_t n = 1;
    if (within) b.ue(); else lowDelay = b.flag();
    if (!lowDelay) n = b.ue() + 1;
    if (n > 32) return false;
    for (uint32_t k = 0; k < (nal + vcl) * n; k++) { b.ue(); b.ue(); if (du) { b.ue(); b.ue(); } b.skip(1); }
  }
  return !b.over;
}

inline bool readVui(Bits &b, Sps &s, uint32_t sub)
{
  if (b.flag() && b.u(8) == 255) b.skip(32);      // aspect ratio
  if (b.flag()) b.skip(1);
  if (b.flag()) { b.skip(3); s.fullRange = b.flag(); if (b.flag()) { s.primaries = uint8_t(b.u(8)); s.transfer = uint8_t(b.u(8)); s.matrix = uint8_t(b.u(8)); } }
  if (b.flag()) { b.ue(); b.ue(); }
  b.skip(3);
  if (b.flag()) for (uint32_t i = 0; i < 4; i++) b.ue();
  if (b.flag()) { b.skip(64); if (b.flag()) b.ue(); if (b.flag() && !readHrd(b, sub)) return false; }
  if (b.flag()) { b.skip(3); for (uint32_t i = 0; i < 5; i++) b.ue(); }
  return !b.over;
}
}

class Headers {      // the parameter sets seen so far, and the reading of slice headers with them
public:
  Sps sps[16]; Pps pps[64]; uint8_t lastSet = 0;
  void clear() { lastSet = 0; for (Sps &s : sps) s.valid = false; for (Pps &p : pps) p.valid = false; }

  Result readSps(const uint8_t *nal, uint32_t bytes)
  {
    Bits b(nal, bytes); b.skip(16); Sps &s = work.s; s = {};
    s.primaries = s.transfer = s.matrix = 2; s.vps = uint8_t(b.u(4)); const uint32_t sub = b.u(3); s.subLayers = uint8_t(sub + 1); b.skip(1);
    if (sub > 6) return kBadValue;
    b.skip(3); s.profile = uint8_t(b.u(5)); b.skip(80 + 8);      // profile_tier_level: not judged, what the stream really uses decides
    bool subProfile[8] = {}, subLevel[8] = {};
    for (uint32_t i = 0; i < sub; i++) { subProfile[i] = b.flag(); subLevel[i] = b.flag(); }
    if (sub) b.skip(2 * (8 - sub));
    for (uint32_t i = 0; i < sub; i++) b.skip((subProfile[i] ? 88 : 0) + (subLevel[i] ? 8 : 0));
    const uint32_t id = b.ue(); if (id > 15) return kBadValue;
    sps[id].valid = false;      // the set with this number is replaced, also if we cannot use the new one: its pictures must not get the old one
    s.id = uint8_t(id); s.chromaFormat = uint8_t(b.ue()); if (s.chromaFormat != 1) return kUnsupported;
    s.width = b.ue(); s.height = b.ue(); if (!s.width || !s.height || s.width > 8192 || s.height > 8192) return b.over ? kTruncated : kUnsupported;
    if (b.flag()) {
      s.cropLeft = 2 * b.ue(); s.cropRight = 2 * b.ue(); s.cropTop = 2 * b.ue(); s.cropBottom = 2 * b.ue();
      if (s.cropLeft > s.width || s.cropRight > s.width || s.cropLeft + s.cropRight >= s.width || s.cropTop > s.height || s.cropBottom > s.height || s.cropTop + s.cropBottom >= s.height) return kBadValue;
    }
    const uint32_t by = b.ue(), bc = b.ue(), lsb = b.ue(); if (by > 2 || bc > 2) return kUnsupported; if (lsb > 12) return kBadValue;
    s.bitDepthY = uint8_t(by + 8); s.bitDepthC = uint8_t(bc + 8); s.log2PocLsb = uint8_t(lsb + 4);
    const bool all = b.flag();
    for (uint32_t i = all ? 0 : sub; i <= sub; i++) { const uint32_t d = b.ue(), r = b.ue(); s.latency = b.ue(); if (d > 15 || r > d) return kBadValue; s.dpbSize = uint8_t(d + 1); s.reorder = uint8_t(r); }
    const uint32_t minCb = b.ue() + 3, ctb = minCb + b.ue(), minTb = b.ue() + 2, maxTb = minTb + b.ue(), inter = b.ue(), intra = b.ue();
    if (minCb > 6 || ctb < 4 || ctb > 6 || minTb >= minCb || maxTb > 5 || maxTb > ctb || inter > ctb - minTb || intra > ctb - minTb) return kBadValue;
    s.log2MinCb = uint8_t(minCb); s.log2Ctb = uint8_t(ctb); s.log2MinTb = uint8_t(minTb); s.log2MaxTb = uint8_t(maxTb); s.depthInter = uint8_t(inter); s.depthIntra = uint8_t(intra);
    if ((s.width | s.height) & ((1u << minCb) - 1)) return kBadValue;
    s.scaling = b.flag(); detail::defaultLists(s.lists);
    if (s.scaling && (s.scalingInSps = b.flag()) && !detail::readLists(b, s.lists)) return kBadValue;
    s.amp = b.flag(); s.sao = b.flag(); s.pcm = b.flag();
    if (s.pcm) {
      s.pcmBitsY = uint8_t(b.u(4) + 1); s.pcmBitsC = uint8_t(b.u(4) + 1); const uint32_t lo = b.ue() + 3, hi = lo + b.ue(); s.pcmLoopFilterOff = b.flag();
      if (lo > 5 || hi > 5 || hi > ctb || s.pcmBitsY > s.bitDepthY || s.pcmBitsC > s.bitDepthC) return kBadValue;
      s.log2MinPcm = uint8_t(lo); s.log2MaxPcm = uint8_t(hi);
    }
    const uint32_t sets = b.ue(); if (sets > 64) return kBadValue;
    s.shortSets = uint8_t(sets);
    for (uint32_t i = 0; i < sets; i++) if (!detail::readShortSet(b, s.shortSet[i], s.shortSet, i, sets, s.dpbSize - 1u)) return b.over ? kTruncated : kBadValue;
    if ((s.longTerm = b.flag())) {
      const uint32_t n = b.ue(); if (n > 32) return kBadValue;
      s.longSets = uint8_t(n); for (uint32_t i = 0; i < n; i++) { s.longPocLsb[i] = uint16_t(b.u(s.log2PocLsb)); s.longUsed[i] = b.flag(); }
    }
    s.temporalMvp = b.flag(); s.strongIntra = b.flag();
    if (b.flag() && !detail::readVui(b, s, sub)) return b.over ? kTruncated : kBadValue;
    if (b.flag() && s.profile > 3) { const uint32_t e = b.u(8); if ((e & 0x80 && b.u(9)) || e & 0x10) return b.over ? kTruncated : kUnsupported; }      // range extension in use, screen content; in Main and Main 10 these bits mean nothing
    if (b.over) return kTruncated;
    if (sets) lastSet = word(s.shortSet[sets - 1]);
    s.valid = true; sps[id] = s; return kNotAPicture;
  }

  Result readPps(const uint8_t *nal, uint32_t bytes)
  {
    Bits b(nal, bytes); b.skip(16); Pps &p = work.p; p = {};
    const uint32_t id = b.ue(), sid = b.ue(); if (id > 63) return kBadValue;
    pps[id].valid = false; if (sid > 15) return kBadValue;      // as for the SPS
    p.id = uint8_t(id); p.sps = uint8_t(sid); p.dependentSlices = b.flag(); p.outputFlag = b.flag(); p.extraBits = uint8_t(b.u(3)); p.signHiding = b.flag(); p.cabacInit = b.flag();
    const uint32_t r0 = b.ue() + 1, r1 = b.ue() + 1; const int32_t qp = b.se(); if (r0 > 15 || r1 > 15 || qp < -38 || qp > 25) return kBadValue;
    p.refs0 = uint8_t(r0); p.refs1 = uint8_t(r1); p.initQp = int8_t(26 + qp); p.constrainedIntra = b.flag(); p.transformSkip = b.flag();
    if ((p.cuQpDelta = b.flag())) { const uint32_t d = b.ue(); if (d > 3) return kBadValue; p.diffCuQpDepth = uint8_t(d); }
    const int32_t cb = b.se(), cr = b.se(); if (cb < -12 || cb > 12 || cr < -12 || cr > 12) return kBadValue;
    p.cbQp = int8_t(cb); p.crQp = int8_t(cr); p.sliceChromaQp = b.flag(); p.weightedP = b.flag(); p.weightedB = b.flag(); p.transquantBypass = b.flag(); p.tiles = b.flag(); p.wpp = b.flag();
    p.tileColumns = p.tileRows = 1; p.uniform = p.acrossTiles = true;
    if (p.tiles) {
      const uint32_t c = b.ue() + 1, r = b.ue() + 1; if (c > 20 || r > 22) return kBadValue;
      p.tileColumns = uint8_t(c); p.tileRows = uint8_t(r);
      if (!(p.uniform = b.flag())) {
        for (uint32_t i = 0; i + 1 < c; i++) { const uint32_t v = b.ue() + 1; if (v > 512) return kBadValue; p.columnWidth[i] = uint16_t(v); }
        for (uint32_t i = 0; i + 1 < r; i++) { const uint32_t v = b.ue() + 1; if (v > 512) return kBadValue; p.rowHeight[i] = uint16_t(v); }
      }
      p.acrossTiles = b.flag();
    }
    p.acrossSlices = b.flag();
    if ((p.deblockControl = b.flag())) {
      p.deblockOverride = b.flag();
      if (!(p.deblockOff = b.flag())) { const int32_t be = b.se(), tc = b.se(); if (be < -6 || be > 6 || tc < -6 || tc > 6) return kBadValue; p.betaDiv2 = int8_t(be); p.tcDiv2 = int8_t(tc); }
    }
    if ((p.scalingInPps = b.flag()) && !detail::readLists(b, p.lists)) return kBadValue;
    p.listModification = b.flag(); const uint32_t par = b.ue() + 2; if (par > 6) return kBadValue;
    p.log2ParMerge = uint8_t(par); p.sliceExtension = b.flag();
    if (b.over) return kTruncated;
    if (b.flag()) { const uint32_t e = b.u(8); p.extended = e & 0x10 || (e & 0x80 && ((p.transformSkip && b.ue()) || b.u(2) || b.ue() || b.ue())); }      // counts only if the profile has extensions (readSlice)
    p.valid = true; pps[id] = p; return kNotAPicture;
  }

  // Reads the first slice header of a picture (or tells that this is a later one).
  static uint8_t word(const ShortSet &s) { return s.back ? s.back : uint8_t(s.count()); }
  Result readSlice(const uint8_t *nal, uint32_t bytes, Slice &h)
  {
    h = {}; if (bytes < 4) return kTruncated;
    Bits b(nal, bytes); b.skip(1); h.nal = uint8_t(b.u(6)); if (b.u(6)) return kNotAPicture;      // another layer
    const uint32_t tid = b.u(3); if (!tid) return kBadValue;
    h.temporalId = uint8_t(tid - 1); if (h.nal > 21 || (h.nal > 9 && h.nal < 16)) return kNotAPicture;
    h.first = b.flag(); if (h.irap()) h.noOutputPriors = b.flag();
    const uint32_t id = b.ue(); if (id > 63) return kBadValue; if (!pps[id].valid || !sps[pps[id].sps].valid) return kNoParameterSet;
    const Pps &p = pps[id]; const Sps &s = sps[p.sps]; h.pps = uint8_t(id);
    if (p.extended && s.profile > 3) return kUnsupported;
    if (!h.first) return kLaterSlice;
    b.skip(p.extraBits); h.type = uint8_t(b.ue()); if (h.type > 2) return kBadValue; if (h.irap() && h.type != 2) return kBadValue;
    h.output = p.outputFlag ? b.flag() : true; h.collocatedL0 = true;
    if (!h.idr()) {
      h.pocLsb = b.u(s.log2PocLsb); h.sps_short = b.flag();
      if (!h.sps_short) { const uint32_t at = b.used; if (!detail::readShortSet(b, h.own, s.shortSet, s.shortSets, s.shortSets, s.dpbSize - 1u)) return b.over ? kTruncated : kBadValue; h.rpsBits = b.used - at; h.baseCount = h.own.base; if (!h.own.back) lastSet = word(h.own); }
      else { if (!s.shortSets) return kBadValue; h.shortIndex = b.u(detail::log2up(s.shortSets)); if (h.shortIndex >= s.shortSets) return kBadValue; h.own = s.shortSet[h.shortIndex]; }
      if (s.longTerm) {
        const uint32_t inSps = s.longSets ? b.ue() : 0, here = b.ue(); if (inSps > 32 || here > 32 || inSps + here > 32 || inSps + here + h.own.count() > 16) return kBadValue;
        h.longsInSps = uint8_t(inSps); h.longs = uint8_t(inSps + here); uint32_t msb = 0;
        for (uint32_t i = 0; i < h.longs; i++) {
          if (i < inSps) { const uint32_t k = s.longSets > 1 ? b.u(detail::log2up(s.longSets)) : 0; if (k >= s.longSets) return kBadValue; h.longPoc[i] = s.longPocLsb[k]; h.longUsed[i] = s.longUsed[k]; }
          else { h.longPoc[i] = b.u(s.log2PocLsb); h.longUsed[i] = b.flag(); }
          h.longMsb[i] = b.flag();
          const uint32_t delta = h.longMsb[i] ? b.ue() : 0; msb = !i || i == inSps ? delta : msb + delta;      // delta_poc_msb_cycle_lt adds up (7-52)
          h.longCycle[i] = msb;
        }
      }
      if (s.temporalMvp) h.temporalMvp = b.flag();
    }
    if (s.sao) { h.saoY = b.flag(); h.saoC = b.flag(); }
    h.refs0 = h.isI() ? 0 : p.refs0; h.refs1 = h.isB() ? p.refs1 : 0;
    if (!h.isI()) {
      if (b.flag()) { const uint32_t a = b.ue() + 1, c = h.isB() ? b.ue() + 1 : 0; if (a > 15 || c > 15) return kBadValue; h.refs0 = uint8_t(a); h.refs1 = uint8_t(c); }
      const uint32_t total = usedNow(h);
      if (!total) return kNoReference;
      if (p.listModification && total > 1) h.listAt = b.used;
      if (p.listModification && total > 1) for (uint32_t l = 0; l < (h.isB() ? 2u : 1u); l++) if ((h.modified[l] = b.flag())) for (uint32_t i = 0; i < (l ? h.refs1 : h.refs0); i++) { const uint32_t e = b.u(detail::log2up(total)); if (e >= total) return kBadValue; h.entry[l][i] = uint8_t(e); }
      if (h.listAt) h.listBits = b.used - h.listAt;
      if (h.isB()) h.mvdL1Zero = b.flag();
      if (p.cabacInit) h.cabacInit = b.flag();
      if (h.temporalMvp) {
        if (h.isB()) h.collocatedL0 = b.flag();
        const uint32_t n = h.collocatedL0 ? h.refs0 : h.refs1; if (n > 1) { const uint32_t c = b.ue(); if (c >= n) return kBadValue; h.collocated = uint8_t(c); }
      }
      if ((p.weightedP && !h.isB()) || (p.weightedB && h.isB())) { h.weightAt = b.used; if (!weights(b, h)) return kBadValue; h.weightBits = b.used - h.weightAt; }
      const uint32_t m = b.ue(); if (m > 4) return kBadValue; h.mergeCandidates = uint8_t(5 - m);
    }
    h.qpDelta = b.se(); if (h.qpDelta < -100 || h.qpDelta > 100) return kBadValue;
    if (p.sliceChromaQp) { h.cbQp = b.se(); h.crQp = b.se(); if (h.cbQp < -12 || h.cbQp > 12 || h.crQp < -12 || h.crQp > 12) return kBadValue; }
    if (p.deblockOverride) h.deblockOverride = b.flag();
    h.deblockOff = p.deblockOff; h.betaDiv2 = p.betaDiv2; h.tcDiv2 = p.tcDiv2;
    if (h.deblockOverride && !(h.deblockOff = b.flag())) { h.betaDiv2 = b.se(); h.tcDiv2 = b.se(); if (h.betaDiv2 < -6 || h.betaDiv2 > 6 || h.tcDiv2 < -6 || h.tcDiv2 > 6) return kBadValue; }
    h.acrossSlices = p.acrossSlices; if (p.acrossSlices && (h.saoY || h.saoC || !h.deblockOff)) h.acrossSlices = b.flag();
    if (p.tiles || p.wpp) {
      h.entryPoints = b.ue(); if (h.entryPoints > 22 * 512) return kBadValue;
      if (h.entryPoints) { h.entryBits = b.ue() + 1; if (h.entryBits > 32) return kBadValue; for (uint32_t i = 0; i < h.entryPoints && !b.over; i++) b.skip(h.entryBits); }
    }
    if (p.sliceExtension) { const uint32_t n = b.ue(); if (n > 256) return kBadValue; b.skip(8 * n); }
    if (!b.flag()) return kBadValue;
    b.skip(b.left);      // byte_alignment
    h.setWord = lastSet; h.dataBit = b.used; return b.over ? kTruncated : kOk;
  }

  static uint32_t usedNow(const Slice &h) { uint32_t n = 0; for (uint32_t i = 0; i < h.own.count(); i++) n += h.own.used >> i & 1; for (uint32_t i = 0; i < h.longs; i++) n += h.longUsed[i]; return n; }

private:
  struct { Sps s; Pps p; } work;
  static bool weights(Bits &b, Slice &h)      // pred_weight_table: the decoder reads it itself, only its length and the two shifts matter here
  {
    const uint32_t y = b.ue(); const int32_t c = int32_t(y) + b.se(); if (y > 7 || c < 0 || c > 7) return false;
    h.log2WdY = uint8_t(y); h.log2WdC = uint8_t(c);
    for (uint32_t l = 0; l < (h.isB() ? 2u : 1u); l++) {
      const uint32_t n = l ? h.refs1 : h.refs0; bool luma[16], chroma[16];
      for (uint32_t i = 0; i < n; i++) luma[i] = b.flag();
      for (uint32_t i = 0; i < n; i++) chroma[i] = b.flag();
      for (uint32_t i = 0; i < n; i++) for (uint32_t k = 0; k < 2u * luma[i] + 4u * chroma[i]; k++) b.se();
    }
    return !b.over;
  }
};

constexpr uint32_t kSlots = 17;      // 16 reference pictures and the one being decoded

struct Picture {      // one picture to decode
  Slice h; const Sps *sps; const Pps *pps; int32_t poc; uint8_t slot;
  bool fresh;                                                // starts a sequence: nothing before it is needed any more
  uint8_t refs[2];                                           // active entries of the two lists
  struct Ref { uint8_t slot; bool isLong; int32_t poc; } list[2][16];
  uint8_t candidates; Ref start[2][16];                      // all usable references in the starting order of the two lists (8.3.4), before any modification
  uint32_t longSlots;                                        // slots whose picture is or was a long-term reference (also ones no longer used)
  uint32_t inUse;                                            // slots this and later pictures may still refer to (bit = slot), without this one
};

// Picture order count, reference picture set, lists and slots. The caller owns the memory behind the slots; a slot comes back when no later picture
// can refer to it (inUse) and the caller has released it (release), so that a picture can still be shown. The free slot that rested longest is
// taken next: the decoder keeps slot numbers in its motion data, and an old picture there must not be taken for a new one.
class Pictures {
public:
  Headers headers;
  uint32_t limit = kSlots;      // slots the caller has memory for: at least the SPS's dpbSize, more if pictures wait to be shown
  void clear() { headers.clear(); for (Slot &s : slots) s = {}; flush(); }
  void flush() { for (Slot &s : slots) { const bool held = s.held; s = {}; s.held = held; } clock = 0; started = false; ended = true; }      // held slots stay held
  // The size of the pictures changes with `o`, just returned by take(), and with it the memory behind the slots: starts again with o in slot 0.
  // False if o or the caller still needs an older one; then o is lost and the stream has to start again (flush).
  bool restart(Picture &o, uint32_t newLimit)
  {
    if (!o.fresh) return false;
    for (uint32_t i = 0; i < kSlots; i++) if (i != o.slot && slots[i].held) return false;
    const Slot mine = slots[o.slot]; for (Slot &s : slots) s = {};
    slots[0] = mine; o.slot = 0; o.longSlots = 0; limit = newLimit; return true;
  }
  void release(uint32_t slot) { if (slot < kSlots) slots[slot].held = false; }
  void drop(const Picture &o) { slots[o.slot] = {}; }      // a picture from take() that was not decoded after all

  // One NAL unit, without its start code. Anything but kOk leaves the header in `out` alone (later slices of a picture come before it is decoded).
  // kOk: `out` is a picture to decode now (all its slices belong to it); done when the decoder is finished.
  Result take(const uint8_t *nal, uint32_t bytes, Picture &out)
  {
    if (bytes < 2) return kTruncated;
    if (nal[0] & 0x80) return kBadValue;
    const uint32_t type = nal[0] >> 1 & 63; if ((nal[0] & 1) || nal[1] >> 3) return kNotAPicture;      // another layer
    if (type == 33) return headers.readSps(nal, bytes);
    if (type == 34) return headers.readPps(nal, bytes);
    if (type == 36 || type == 37) { ended = true; return kNotAPicture; }
    if (type > 31) return kNotAPicture;
    const Result r = headers.readSlice(nal, bytes, draft); if (r != kOk) return r;
    out.h = draft; return begin(out);
  }

private:
  Slice draft;
  struct Slot { bool reference, isLong, held, wasLong; int32_t poc; uint32_t last; } slots[kSlots]; uint32_t clock;
  bool started, ended, skipLeading; int32_t previousPoc;      // previous picture with TemporalId 0 that is no RASL, RADL or sub-layer non-reference picture

  uint32_t find(int32_t poc, uint32_t mask, bool any) const      // mask: compare only these bits; any: also pictures already long-term
  {
    for (uint32_t i = 0; i < kSlots; i++) if (slots[i].reference && (any || !slots[i].isLong) && (uint32_t(slots[i].poc) & mask) == (uint32_t(poc) & mask)) return i;
    return kSlots;
  }

  Result begin(Picture &o)
  {
    const Slice &h = o.h; o.pps = &headers.pps[h.pps]; o.sps = &headers.sps[o.pps->sps];
    const bool fresh = h.irap() && (h.idr() || (h.nal >= 16 && h.nal <= 18) || ended);      // NoRaslOutputFlag
    o.fresh = fresh; if (!started && !h.irap()) return kSkipped;
    if (h.irap()) skipLeading = fresh;
    if ((h.nal == 8 || h.nal == 9) && skipLeading) return kSkipped;      // RASL
    started = true; ended = false;
    const uint32_t size = 1u << o.sps->log2PocLsb; int32_t msb = 0;
    if (!fresh) {
      const int32_t lsb = previousPoc & int32_t(size - 1), was = previousPoc - lsb, now = int32_t(h.pocLsb);
      msb = now < lsb && lsb - now >= int32_t(size / 2) ? was + int32_t(size) : now > lsb && now - lsb > int32_t(size / 2) ? was - int32_t(size) : was;
    }
    o.poc = msb + int32_t(h.pocLsb);
    if (!h.temporalId && !(h.nal >= 6 && h.nal <= 9) && !(h.nal < 16 && !(h.nal & 1))) previousPoc = o.poc;

    uint8_t before[16], after[16], lasting[16]; uint32_t nb = 0, na = 0, nl = 0, keep = 0; bool longs[kSlots] = {}, missing = false;
    if (fresh) for (Slot &s : slots) s.reference = s.wasLong = false;
    else {
      for (uint32_t i = 0; i < h.longs; i++) {      // long-term first: they are looked for among all pictures
        const int32_t poc = h.longMsb[i] ? o.poc - int32_t(h.longCycle[i] * size) - (o.poc & int32_t(size - 1)) + int32_t(h.longPoc[i]) : int32_t(h.longPoc[i]);
        const uint32_t k = find(poc, h.longMsb[i] ? ~0u : size - 1, true);
        if (k == kSlots) { missing |= h.longUsed[i]; continue; }
        longs[k] = true; keep |= 1u << k; if (h.longUsed[i]) lasting[nl++] = uint8_t(k);
      }
      for (uint32_t i = 0; i < h.own.count(); i++) {
        const uint32_t k = find(o.poc + h.own.delta[i], ~0u, false); const bool used = h.own.used >> i & 1;
        if (k == kSlots || longs[k]) { missing |= used; continue; }
        keep |= 1u << k; if (used) (i < h.own.negatives ? before[nb++] : after[na++]) = uint8_t(k);
      }
      for (uint32_t i = 0; i < kSlots; i++) { slots[i].reference = keep >> i & 1; slots[i].isLong = longs[i]; slots[i].wasLong |= longs[i]; }
    }
    o.refs[0] = h.refs0; o.refs[1] = h.refs1; o.inUse = keep;
    if (missing) return kNoReference;      // also if the first slice is intra: others need not be
    const uint32_t total = nb + na + nl; if (!h.isI() && !total) return kNoReference;
    o.candidates = uint8_t(total);
    for (uint32_t l = 0; l < 2; l++) for (uint32_t e = 0; e < 16; e++) {      // 8.3.4
      o.start[l][e] = {}; if (e >= total) continue;
      const uint32_t n1 = l ? na : nb, n2 = l ? nb : na; const uint8_t *a = l ? after : before, *b = l ? before : after;
      const uint32_t k = e < n1 ? a[e] : e < n1 + n2 ? b[e - n1] : lasting[e - n1 - n2];
      o.start[l][e] = { uint8_t(k), e >= n1 + n2, slots[k].poc };
    }
    for (uint32_t l = 0; l < 2; l++) for (uint32_t i = 0; i < 16; i++) o.list[l][i] = i < o.refs[l] ? o.start[l][h.modified[l] ? h.entry[l][i] : i % total] : Picture::Ref{};
    clock++; uint32_t slot = kSlots;
    for (uint32_t i = 0; i < kSlots && i < limit; i++) {
      if (slots[i].reference || slots[i].held) slots[i].last = clock;
      else if (slot == kSlots || slots[i].last < slots[slot].last) slot = i;
    }
    if (slot == kSlots) return kFull;
    slots[slot] = { true, false, true, false, o.poc, clock }; o.slot = uint8_t(slot); o.longSlots = 0;
    for (uint32_t i = 0; i < kSlots; i++) o.longSlots |= uint32_t(slots[i].wasLong) << i;
    return kOk;
  }
};
}
