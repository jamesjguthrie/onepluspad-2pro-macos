// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30HevcHw.h   HEVC picture -> registers of the MT6789's video decoder. Input: what T30Hevc.h read from the headers, and where the buffers are.
// Found by comparing register recordings with header values over 240 streams (work/hevc, private); each field below is confirmed by all of them.
// The decoder reads the first slice header with us (list modification and weights it must read itself), then decodes the whole picture alone,
// later slices included. It has no address translation here: all addresses are physical, below 4 GB.
// Io: read(address), write(address, value), delay(microseconds).
#pragma once
#include "T30Hevc.h"
namespace t30hevc {

struct Buffers {      // physical addresses; 512-byte alignment for pictures, 4096 is what everybody uses
  uint32_t stream, streamBytes;                       // the picture's slices, each with a start code 00 00 00 01; 64-byte aligned, zeros behind (kStreamPad)
  uint32_t luma[kSlots], chroma[kSlots], motion[kSlots];
  const uint8_t *slice = nullptr; uint32_t sliceBytes = 0;      // the first slice as the CPU has it: the decoder has to stand on the same bits as our parser
};

constexpr uint32_t kStreamPad = 0x200;                // zeros wanted behind the stream
constexpr uint32_t kMaxSide = 4096, kMaxSamples = 4096 * 2176;      // HEVC level 5; upright pictures too (the vendor library takes 2160x3840 and refuses 4096x2304)

struct Layout {      // how the decoder stores a picture: tiles of 16x32 (luma) and 16x16 (CbCr) samples, row by row; 10 bits: 5/4 of the bytes
  uint32_t width, height;      // rounded up to whole coding tree blocks and to 64: the size in memory
  uint32_t lumaBytes, chromaBytes, motionBytes;
  explicit Layout(const Sps &s)
  {
    const uint32_t c = 1u << s.log2Ctb; width = (s.width + c - 1) & ~(c - 1); height = (s.height + c - 1) & ~(c - 1);
    const uint32_t w = (width + 63) & ~63u, h = (height + 63) & ~63u, deep = s.bitDepthY > 8 ? 5 : 4;
    lumaBytes = w * h / 4 * deep; chromaBytes = lumaBytes / 2; motionBytes = w / 16 * (h / 16) * 64 + 0x200;
  }
};

enum Done : uint8_t { kStarted, kRefused, kNotIdle, kNoStream, kNoTable, kLost };      // of start()
inline const char *doneName(Done d) { static const char *const n[] = { "started", "refused", "reader not idle", "stream not fetched", "list or weight table not read", "header position differs" }; return n[d <= kLost ? d : kRefused]; }

template <class Io> class Decoder {
public:
  explicit Decoder(Io &i) : io(i) {}

  static bool can(const Sps &s, const Pps &p)      // what this decoder and this code can do; everything else needs another decoder
  {
    if (s.chromaFormat != 1 || s.bitDepthY != s.bitDepthC || (s.bitDepthY != 8 && s.bitDepthY != 10)) return false;
    if (s.width > kMaxSide || s.height > kMaxSide || s.width * s.height > kMaxSamples) return false;
    return !p.tiles || (p.tileColumns <= s.ctbs(s.width) && p.tileRows <= s.ctbs(s.height));
  }

  // Programs one picture; kStarted: all is set, start() or a write of 1 to HEVCVLD+0x90 lets it run. The caller has powered the decoder, waits for
  // its interrupt or done flag and acknowledges it.
  Done start(const Picture &p, const Buffers &b) { const Done d = prepare(p, b); if (!d) io.write(kHevc + 0x90, 1); return d; }
  Done prepare(const Picture &p, const Buffers &b)
  {
    if (!can(*p.sps, *p.pps)) return kRefused;
    if (Done d = reader(b)) return d;
    if (Done d = header(p, b)) return d;
    references(p, b); picture(p, b); scaling(p); slice(p); sequence(*p.sps, *p.pps); pictureSet(*p.sps, *p.pps); tiles(*p.sps, *p.pps); large(*p.sps);
    return kStarted;
  }

private:
  static constexpr uint32_t kVld = 0x16020000, kTop = 0x16020800, kMc = 0x16021000, kInfo = 0x16023000, kMv = 0x16024000, kMisc = 0x16025000, kHevc = 0x16028000, kUfo = 0x16029800, kGcon = 0x1602f000;
  Io &io;

  void change(uint32_t a, uint32_t set, uint32_t clear) { io.write(a, (io.read(a) & ~clear) | set); }
  bool until(uint32_t a, uint32_t mask, uint32_t value) { for (int i = 0; i < 10000; i++) { if ((io.read(a) & mask) == value) return true; io.delay(1); } return false; }
  void skip(uint32_t bits) { for (; bits >= 32; bits -= 32) io.read(kHevc + 0x80); if (bits) io.read(kHevc + 4 * bits); }      // reading +4n moves on by n bits

  bool idle() { return !(io.read(kVld + 0xf4) & 0x8000) || until(kVld + 0xf4, 1, 1); }      // 0 after a power-up

  Done reader(const Buffers &b)      // reset, and the bit reader on the start of the stream
  {
    if (!idle()) return kNotIdle;
    io.write(kVld + 0x108, 0x101); io.write(kMisc + 0xf4, 0); io.write(kVld + 0x108, 0x101); io.write(kMisc + 0xc8, 0xfeff); io.write(kMisc + 0xcc, 0x77e30180); io.write(kMisc + 0x178, 0xfffdfa60);
    io.write(kMisc + 0x84, 2); io.write(kVld + 0x108, 0); io.write(kGcon + 0x18, 1); io.write(kMisc + 0xec, 1); io.write(kMisc + 0x04, 0x100); io.write(kHevc + 0x84, 1);
    const uint32_t end = (b.stream + b.streamBytes + 0x1c0 + 63) & ~63u;
    io.write(kVld + 0xec, 0x10000000); io.write(kVld + 0xb4, b.stream >> 6); io.write(kVld + 0xb8, end >> 6);
    if (!idle()) return kNotIdle;
    io.write(kVld + 0xb0, b.stream); io.write(kVld + 0x110, end); io.write(kVld + 0x108, 0x100); io.write(kVld + 0x108, 0); io.write(kVld + 0x8c, 0x100000);
    if (!until(kVld + 0xe8, 1, 1)) return kNoStream;
    io.write(kVld + 0x8c, 0x800000);
    left = b.streamBytes;
    return io.read(kHevc) == 1 ? kStarted : kNoStream;      // the start code
  }
  uint32_t left = 0;

  static int32_t near(int32_t a, int32_t b) { const int64_t d = int64_t(a) - b; return d > 127 ? 127 : d < -128 ? -128 : int32_t(d); }      // as in 8.5.3.2.7
  static uint32_t typeWord(const Picture &p) { return uint32_t(p.h.idr()) << 31 | uint32_t(p.h.type) << 28 | detail::log2up(p.sps->ctbs(p.sps->width) * p.sps->ctbs(p.sps->height)) << 20; }
  static uint32_t countWord(const Slice &h) { return ((h.refs0 - 1u) & 15) | ((h.refs1 - 1u) & 15) << 4; }
  static uint32_t entryWord(const Slice &h) { const uint32_t n = Headers::usedNow(h); return n | (n ? detail::log2up(n) : 0) << 4; }

  bool table(uint32_t bit) { io.write(kHevc + 0x94, bit); return until(kHevc + 0x94, bit, 0); }

  Done header(const Picture &p, const Buffers &b)      // to the first bit of the slice data
  {
    const Slice &h = p.h; uint32_t at = 16;
    if (h.dataBit < 16 || (h.listAt && (h.listAt < 16 || h.listAt + h.listBits > h.dataBit)) || (h.weightAt && (h.weightAt < h.listAt + h.listBits || h.weightAt < 16 || h.weightAt + h.weightBits > h.dataBit))) return kLost;
    skip(32); skip(16); change(kHevc + 0x88, 0x100, 0); change(kHevc + 0x88, 0, 0x100);
    io.write(kHevc + 0xbc, typeWord(p));
    if (!h.isI()) io.write(kHevc + 0xc4, countWord(h));
    if (h.listAt) { skip(h.listAt - at); io.write(kHevc + 0xcc, entryWord(h)); if (!table(0x10)) return kNoTable; at = h.listAt + h.listBits; }
    if (h.weightAt) { skip(h.weightAt - at); if (!table(1)) return kNoTable; at = h.weightAt + h.weightBits; }
    skip(h.dataBit - at);
    if (io.read(kHevc + 0x84) >> 8 & 7) return kLost;      // slice data starts on a byte
    if (!b.slice) return kStarted;
    Bits own(b.slice, b.sliceBytes); own.skip(h.dataBit); const uint32_t should = own.u(32);
    return own.over || io.read(kHevc) == should ? kStarted : kLost;
  }

  // The first slice may be intra with others behind it that are not: what counts is whether the picture has references. The decoder also gets the
  // second list for P pictures.
  void references(const Picture &p, const Buffers &b)
  {
    const bool inter = p.candidates; const auto entry = [&](uint32_t i) -> const Picture::Ref & { return p.start[i >> 4][(i & 15) % p.candidates]; };
    io.write(kMc + 0xa60, 0); change(kMv + 0xb80, 0, 4); change(kUfo + 0x0c, 0, 1);
    for (uint32_t l = 0; l < 2; l++) for (uint32_t i = 0; i < 16; i++) {
      const uint32_t s = inter ? entry(16 * l + i).slot : p.slot;
      io.write(kInfo + 0x40 * l + 4 * i, b.motion[s] >> 4); io.write(kMc + (l ? 0x4dc : 0x45c) + 4 * i, b.luma[s]); io.write(kMc + (l ? 0xc60 : 0xbe0) + 4 * i, b.chroma[s]);
    }
    io.write(kHevc + 0xe0, 0xfffef7fb); io.write(kHevc + 0xd0, left + 5); change(kHevc + 0x2ac, 0x80000000, 0); io.write(kHevc + 0xd4, 0x04011d01); io.write(kMv + 0x40, 0xf011);

    uint32_t nearest = 0, longs = 0; bool past = inter; uint32_t id[4] = {}, n = 0;
    if (inter) for (uint32_t i = 0; i < p.candidates; i++) {
      const auto far = [&](uint32_t k) { const int64_t d = int64_t(p.poc) - p.start[0][k].poc; return d < 0 ? -d : d; };
      if (far(i) < far(nearest)) nearest = i;
      past &= p.start[0][i].poc <= p.poc;
    }
    // The motion data of an earlier picture names its references by number; whether one was long-term is looked up in this list.
    if (inter) for (uint32_t i = 0; i < kSlots && n < 16; i++) if (p.longSlots >> i & 1) { id[n / 4] |= (i + 1) << (8 * (n % 4)); n++; }
    io.write(kInfo + 0x210, nearest << 4); io.write(kInfo + 0x320, past);
    if (inter) {
      for (uint32_t i = 0; i < 32; i++) longs |= uint32_t(entry(i).isLong) << i;
      io.write(kInfo + 0x324, longs); for (uint32_t i = 0; i * 4 < n; i++) io.write(kInfo + 0x328 + 4 * i, id[i]);
      for (uint32_t i = 0; i < 32; i++) { const Picture::Ref &r = entry(i); io.write(kInfo + 0x338 + 4 * i, (r.slot + 1u) << 8 | (uint32_t(near(p.poc, r.poc)) & 0xff)); }
    }
    io.write(kInfo + 0x20c, b.motion[p.slot] >> 4);
  }

  void picture(const Picture &p, const Buffers &b)
  {
    const Sps &s = *p.sps; const Layout y(s);
    change(kMc + 0xb5c, 1, 0); change(kMc + 0xaf8, 0x100, 0);
    if (s.bitDepthY > 8) { io.write(kMc + 0xcec, 1); io.write(kMv + 0xb8c, 1); io.write(kMv + 0xb90, 1); }
    io.write(kMc + 0x208, s.width); io.write(kMc + 0x20c, s.height); io.write(kMc + 0x980, (s.width + 63) / 64 * 4); io.write(kMc + 0x220, 1);
    io.write(kMc + 0x224, b.luma[p.slot] >> 9); io.write(kMc + 0x228, b.chroma[p.slot] >> 8); io.write(kMc + 0x22c, y.width / 16); io.write(kMc + 0x238, 3); io.write(kMc + 0x250, 1);
    io.write(kMc + 0x260, y.width / 16 - 1); io.write(kMc + 0x264, y.height / 16 - 1);
  }

  void scaling(const Picture &p)      // matrices column by column, four coefficients a word: 4x4, 8x8, 16x16 (six each), 32x32 (two)
  {
    const Sps &s = *p.sps;
    io.write(kMv + 0x630, s.scaling);
    if (!s.scaling) return;
    const ScalingList &l = p.pps->scalingInPps ? p.pps->lists : s.lists;
    for (uint32_t k = 0; k < 2; k++) { uint32_t v = 0; for (uint32_t i = 0; i < 4; i++) v |= uint32_t(k && i > 1 ? l.dc[1][i == 2 ? 0 : 3] : l.dc[0][4 * k + i]) << (8 * i); io.write(kMv + 0x634 + 4 * k, v); }
    io.write(kMv + 0x504, 1);
    uint32_t word = 0;
    for (uint32_t size = 0; size < 4; size++) for (uint32_t m = 0; m < 6; m += size == 3 ? 3 : 1) {
      const uint32_t n = size ? 8 : 4; uint8_t col[64]; uint32_t x = 0, y = 0;
      for (uint32_t i = 0; i < n * n; i++) {      // the stream's order: up-right diagonals (6.5.3)
        col[x * n + y] = l.list[size][m][i];
        do { if (y) { y--; x++; } else { y = x + 1; x = 0; } } while ((x >= n || y >= n) && i + 1 < n * n);
      }
      for (uint32_t i = 0; i < n * n; i += 4) { io.write(kVld + 0x260, word++); io.write(kVld + 0x264, col[i] | uint32_t(col[i + 1]) << 8 | uint32_t(col[i + 2]) << 16 | uint32_t(col[i + 3]) << 24); }
    }
    io.write(kMv + 0x504, 0);
  }

  void slice(const Picture &p)
  {
    const Slice &h = p.h; const Pps &q = *p.pps; const auto five = [](int32_t v) { return uint32_t(v) & 31; };
    io.write(kHevc + 0xbc, typeWord(p));
    io.write(kHevc + 0xc0, uint32_t(h.saoY) << 5 | uint32_t(h.saoC) << 6 | uint32_t(h.cabacInit) << 7 | (uint32_t(q.initQp + h.qpDelta) & 0x7f) << 8 | five(q.cbQp + h.cbQp) << 16 | five(q.crQp + h.crQp) << 24);
    io.write(kHevc + 0xc4, countWord(h) | uint32_t(h.collocated) << 8 | uint32_t(h.mergeCandidates) << 12 | five(h.betaDiv2) << 16 | five(h.tcDiv2) << 21 | uint32_t(h.temporalMvp) << 26 | uint32_t(h.collocatedL0) << 27
                           | uint32_t(h.mvdL1Zero) << 28 | uint32_t(h.acrossSlices) << 29 | uint32_t(h.deblockOff) << 30);
    io.write(kHevc + 0xc8, h.baseCount | uint32_t(h.setWord) << 8 | uint32_t(h.longs) << 16 | uint32_t(h.longsInSps) << 24);
    io.write(kHevc + 0xcc, entryWord(h)); io.write(kHevc + 0xf4, 0xffff0015 | uint32_t(h.nal) << 8);
  }

  void sequence(const Sps &s, const Pps &p)
  {
    const uint32_t w = s.ctbs(s.width), h = s.ctbs(s.height), deep = s.bitDepthY - 8u; const auto bits = [](uint32_t n) { const uint32_t v = detail::log2up(n); return n && v ? v : 1; };
    io.write(kTop + 0x68, (h - 1) << 16 | (w - 1)); io.write(kTop + 0x70, s.height << 16 | s.width); io.write(kTop + 0x94, h << 16 | w); io.write(kTop + 0x100, deep | deep << 4);
    io.write(kHevc + 0xa0, 1 | uint32_t(s.pcm) << 2 | uint32_t(p.listModification) << 3 | uint32_t(s.amp) << 4 | uint32_t(s.sao) << 5 | uint32_t(s.pcmLoopFilterOff) << 6 | uint32_t(s.temporalMvp) << 7
                           | (s.pcm ? s.pcmBitsY - 1u : 7u) << 8 | (s.pcm ? s.pcmBitsC - 1u : 7u) << 12 | uint32_t(s.longSets) << 16 | uint32_t(s.longTerm) << 22 | uint32_t(s.shortSets) << 24);
    io.write(kHevc + 0xa4, s.log2PocLsb | bits(s.shortSets) << 8 | bits(s.longSets) << 12 | uint32_t(s.strongIntra) << 16);
    io.write(kHevc + 0xa8, s.log2MinCb | uint32_t(s.log2Ctb) << 4 | uint32_t(s.log2MinTb) << 8 | uint32_t(s.log2MaxTb) << 12 | (s.pcm ? s.log2MinPcm : 7u) << 16 | (s.pcm ? s.log2MaxPcm : 5u) << 20 | uint32_t(s.depthInter) << 24 | uint32_t(s.depthIntra) << 28);
  }

  void pictureSet(const Sps &s, const Pps &p)
  {
    const auto five = [](int32_t v) { return uint32_t(v) & 31; };
    io.write(kHevc + 0xac, uint32_t(p.signHiding) | uint32_t(p.cabacInit) << 1 | uint32_t(p.constrainedIntra) << 2 | uint32_t(p.transformSkip) << 3 | uint32_t(p.weightedP) << 4 | uint32_t(p.weightedB) << 5 | uint32_t(p.outputFlag) << 6
                           | uint32_t(p.transquantBypass) << 7 | uint32_t(p.dependentSlices) << 8 | uint32_t(p.wpp) << 9 | uint32_t(p.sliceExtension) << 11 | (p.refs0 - 1u) << 16 | (p.refs1 - 1u) << 20 | uint32_t(p.log2ParMerge) << 24);
    io.write(kHevc + 0xb0, uint32_t(p.cuQpDelta) | uint32_t(p.sliceChromaQp) << 1 | uint32_t(s.log2Ctb - p.diffCuQpDepth) << 4 | (uint32_t(p.initQp) & 0x7f) << 8 | five(p.cbQp) << 16 | five(p.crQp) << 24);
    io.write(kHevc + 0xb4, uint32_t(p.tiles) | (p.tileColumns - 1u) << 8 | (p.tileRows - 1u) << 16 | uint32_t(p.acrossTiles) << 24);
    io.write(kHevc + 0xb8, uint32_t(p.acrossSlices) | uint32_t(p.deblockControl) << 1 | uint32_t(p.deblockOverride) << 2 | uint32_t(p.deblockOff) << 3 | five(p.betaDiv2) << 4 | five(p.tcDiv2) << 9);
  }

  void tiles(const Sps &s, const Pps &p)      // one bit per column and row of coding tree blocks: the last one of a tile
  {
    const auto ends = [&](uint32_t base, uint32_t extra, uint32_t size, uint32_t count, const uint16_t *given) {
      uint32_t word[16] = {}, at = 0;
      for (uint32_t i = 0; i < count; i++) { at = i + 1 == count ? size : p.uniform ? (i + 1) * size / count : at + given[i]; if (at && at <= 512) word[(at - 1) / 32] |= 1u << ((at - 1) % 32); }
      for (uint32_t i = 0; i < 16; i++) io.write(base + 4 * i, word[i]);
      io.write(extra, 0);
    };
    ends(kHevc + 0x140, kHevc + 0x1c0, s.ctbs(s.width), p.tileColumns, p.columnWidth); ends(kHevc + 0x180, kHevc + 0x1d0, s.ctbs(s.height), p.tileRows, p.rowHeight);
  }

  void large(const Sps &s)      // above the 2560x1440 the vendor promises
  {
    const bool big = s.width > 2560 && s.height > 1440;
    if (!big) return;
    change(kMv + 0xb80, 0x1000, 0); change(kMisc + 0x160, 0x10, 0); io.write(kMisc + 0x1f0, (484u >> 2 * (6 - s.log2Ctb)) << 16 | 0xfff);
  }
};
}
