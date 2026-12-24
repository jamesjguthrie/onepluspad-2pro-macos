// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30H264Hw.h   H.264 picture or field -> registers of the MT6789's video decoder. Input: what T30H264.h read from the headers, and where the buffers are.
// Found by comparing register recordings with header values over 230 streams (work/h264, private). As with HEVC the decoder reads list modification and
// weights of the first slice itself, then decodes the whole picture alone, later slices included: that is why it gets the lists of all slice types.
// It has no address translation here: all addresses are physical, below 4 GB.
// Io: read(address), write(address, value), delay(microseconds).
#pragma once
#include "T30H264.h"
namespace t30h264 {

constexpr uint32_t kWorkBytes = 0x36000;              // working memory of the decoder, the same for every size; 4096-byte aligned
constexpr uint32_t kStreamPad = 0x400;                // zeros wanted behind the stream
constexpr uint32_t kMaxSide = 4096, kMaxSamples = 4096 * 2176;

struct Buffers {      // physical addresses; 4096-byte alignment
  uint32_t stream, streamBytes;                       // the slices of the picture or field, each with a start code 00 00 00 01; zeros behind (kStreamPad)
  uint32_t luma[kSlots], chroma[kSlots], motion[kSlots], work;
  const uint8_t *slice = nullptr; uint32_t sliceBytes = 0;      // the first slice as the CPU has it: the decoder has to stand on the same bits as our parser
};

struct Layout {      // tiles of 16x32 (luma) and 16x16 (CbCr) samples, row by row, as with HEVC; the two fields of a frame are interleaved in it; 10 bits: 5/4 of the bytes
  // The chroma has to lie chromaAt behind the luma: the decoder writes it where it is told, but reads the chroma of a reference there, whatever its address register says.
  uint32_t width, height, lumaBytes, chromaAt, chromaBytes, motionBytes;
  explicit Layout(const Sps &s)
  {
    width = s.width(); height = (s.height() + 31) & ~31u; const uint32_t deep = s.bitDepthY > 8 ? 5 : 4;
    lumaBytes = width * height / 4 * deep; chromaBytes = lumaBytes / 2; chromaAt = (lumaBytes + 511) & ~511u; motionBytes = s.widthMbs * ((s.heightMbs() + 1) & ~1u) * 64 + 0x200;
  }
};

enum Done : uint8_t { kStarted, kRefused, kNotIdle, kNoStream, kNoTable, kLost };      // of start()
inline const char *doneName(Done d) { static const char *const n[] = { "started", "refused", "reader not idle", "stream not fetched", "list or weight table not read", "header position differs" }; return n[d <= kLost ? d : kRefused]; }

// Five mode registers hold bits of the chip's own besides ours. `found`: what was in them after the reset of the last picture. `ones`, `zeros`: bits to force, for experiments only.
struct ModeLab { static constexpr uint32_t kCount = 5; uint32_t found[kCount], ones[kCount], zeros[kCount]; bool plainOrder; };      // plainOrder: a frame's number as the vendor writes it (see frameOrder)

template <class Io> class Decoder {
public:
  static constexpr uint32_t kGo = 0x16022238, kLastX = 0x16021028, kLastY = 0x1602102c, kErrorMask = 0x16022280, kErrors = 0x16022284;      // start bit; last macroblock; error flags, of which those in the mask count
  explicit Decoder(Io &i) : io(i) {}

  static bool can(const Sps &s, const Pps &p)      // what this decoder and this code can do; everything else needs another decoder
  {
    if (s.chromaFormat > 1 || s.separatePlanes || s.bypass || (s.chromaFormat && s.bitDepthY != s.bitDepthC) || (s.bitDepthY != 8 && s.bitDepthY != 10)) return false;
    if (s.width() < 64 || s.height() < 64 || s.width() > kMaxSide || s.height() > kMaxSide || s.width() * s.height() > kMaxSamples) return false;
    return p.sliceGroups == 1 && !p.redundant;      // redundant slices: no register seen that tells the decoder about them
  }

  // Programs one picture or field; kStarted: all is set, start() or a write of 1 to AVCVLD+0x238 lets it run. The caller has powered the decoder,
  // waits for its interrupt or done flag and acknowledges it.
  Done start(const Picture &p, const Buffers &b) { const Done d = prepare(p, b); if (!d) io.write(kGo, 1); return d; }
  Done prepare(const Picture &p, const Buffers &b)
  {
    if (!can(*p.sps, *p.pps)) return kRefused;
    seen = 0;
    if (Done d = reader(b)) return d;
    references(p, b); sequence(p); pictureSet(p);
    if (Done d = header(p, b)) return d;
    picture(p, b); return kStarted;
  }

  ModeLab *lab = nullptr;

private:
  static constexpr uint32_t kVld = 0x16020000, kVldTop = 0x16020800, kMc = 0x16021000, kAvc = 0x16022000, kMv = 0x16023000, kPp = 0x16024000, kMisc = 0x16025000, kUfo = 0x16029800, kGcon = 0x1602f000;
  Io &io; uint32_t seen = 0;

  static uint32_t modeAt(uint32_t k) { static constexpr uint32_t at[ModeLab::kCount] = { kMv + 0x220, kVld + 0xec, kVldTop + 0x9c, kMc + 0x768, kMc + 0x920 }; return at[k]; }
  void mode(uint32_t k, uint32_t set, uint32_t clear)
  {
    uint32_t v = io.read(modeAt(k)); if (lab && !(seen & 1u << k)) lab->found[k] = v;
    seen |= 1u << k; v = (v & ~clear) | set; if (lab) v = (v & ~lab->zeros[k]) | lab->ones[k];
    io.write(modeAt(k), v);
  }
  void change(uint32_t a, uint32_t set, uint32_t clear) { io.write(a, (io.read(a) & ~clear) | set); }
  bool until(uint32_t a, uint32_t mask, uint32_t value) { for (int i = 0; i < 10000; i++) { if ((io.read(a) & mask) == value) return true; io.delay(1); } return false; }
  bool untilSet(uint32_t a) { for (int i = 0; i < 10000; i++) { if (io.read(a)) return true; io.delay(1); } return false; }
  void skip(uint32_t bits) { for (; bits >= 32; bits -= 32) io.read(kAvc + 0x80); if (bits) io.read(kAvc + 4 * bits); }      // reading +4n moves on by n bits
  bool idle() { return !(io.read(kVld + 0xf4) & 0x8000) || until(kVld + 0xf4, 1, 1); }      // 0 after a power-up

  Done reader(const Buffers &b)      // reset, and the bit reader behind the first start code and the NAL header
  {
    io.write(kGcon, 1); io.write(kMisc + 0xf4, 0); if (!idle()) return kNotIdle;
    io.write(kVld + 0x108, 0x101); io.write(kMisc + 0x84, 2); change(kMisc, 0x801ff0, 0x3fffff); io.write(kMisc + 0xc8, 0xfff7); io.write(kMisc + 0xcc, 0x51e30182); io.write(kMisc + 0x178, 0xfffffe60);
    io.write(kMisc + 0x84, 2); io.write(kVld + 0x108, 0); io.write(kGcon + 0x18, 1); io.write(kMisc + 0xec, 1); io.write(kMisc + 0x04, 0x10); io.write(kMisc + 0x160, 0x65ff10);
    const uint32_t end = b.stream + b.streamBytes + kStreamPad;
    io.write(kVld + 0xc0, 0x40000); io.write(kAvc + 0x84, 0x6600e007); change(kVldTop + 0x54, 1, 0); io.write(kMc + 0x24, 6);
    io.write(kVld + 0xb4, b.stream >> 6); io.write(kVld + 0xb8, end >> 6); mode(1, 0x10000000, 0); io.write(kVldTop + 0x28, b.work);
    io.write(kAvc + 0x28c, 1); io.write(kAvc + 0x28c, 0); change(kVld + 0x110, 1, 0); io.write(kVld + 0xb0, b.stream); if (!idle()) return kNotIdle;
    io.write(kVld + 0xb0, b.stream); io.write(kVld + 0x110, end); io.write(kAvc + 0x28c, 1); io.write(kVld + 0x108, 0x100); io.write(kVld + 0x108, 0); io.write(kVld + 0xcc, 0); io.write(kVld + 0x8c, 0x100000);
    if (!until(kVld + 0xe8, 1, 1)) return kNoStream;
    io.write(kVld + 0x8c, 0x800000); io.write(kAvc + 0x28c, 0);
    io.write(kAvc + 0x2d8, 1); if (!until(kAvc + 0x2d8, 1, 0) || io.read(kAvc + 0x84) >> 31) return kNoStream;
    skip(32); return kStarted;      // start code and NAL header
  }

  // Frames: entry i of a list is entries 2i (top) and 2i + 1 (bottom) of the picture-order and motion tables. Unused entries hold the first
  // one, or the picture itself if there is none. The motion data are those of the second B list, whose first entry direct prediction reads.
  void motionMode(const Sps &s) { mode(0, s.direct8x8 ? 0x20 : 0, 0x20); }      // has to be right before the tables of the B lists

  // The number of a frame is the smaller one of its two fields. For the distances between frames (implicit weights, temporal direct prediction) the
  // decoder takes this register for the current picture, but always the UPPER field of the references: wrong if their lower field comes first (seen on
  // the tablet with metal42; the vendor's driver writes the smaller one and gets the wrong pictures too). Only the differences matter, so the number
  // here gets what the references' upper fields are above their smaller ones. That is the same for all of them in any usual stream; if not, the
  // picture's own is taken.
  int32_t frameOrder(const Picture &p) const
  {
    const auto above = [](const int32_t *poc) { return poc[0] > poc[1] ? poc[0] - poc[1] : 0; };
    int32_t d = above(p.poc); const int32_t least = p.poc[0] - d; if (lab && lab->plainOrder) return least;
    bool first = true, same = true; int32_t r = 0;
    for (uint32_t l = kB0; l < kLists; l++) for (uint32_t i = 0; i < p.count[l]; i++) {
      const Ref &x = p.start[l][i]; if (x.isLong) continue;      // a long-term reference has no distance
      if (first) { r = above(x.poc); first = false; } else same &= r == above(x.poc);
    }
    if (!first && same) d = r;
    return least + d;
  }

  void references(const Picture &p, const Buffers &b)
  {
    motionMode(*p.sps);
    const Slice &h = p.h; const bool field = h.field(); const uint32_t max = 1u << p.sps->log2FrameNum;
    static constexpr uint32_t luma[kLists] = { 0x3dc, 0x45c, 0x4dc }, chroma[kLists] = { 0xb60, 0xbe0, 0xc60 }, number[kLists] = { 0xa8, 0x128, 0x1a8 }, parity[kLists] = { 0x564, 0x568, 0x56c };
    io.write(kAvc + 0x228, 1); until(kAvc + 0x228, 1, 0);
    io.write(kAvc + 0xa0, field ? 2 * max : max); io.write(kAvc + 0xa4, field ? 2 * h.frameNum + 1 : h.frameNum);
    if (!field) { io.write(kMv + 0x204, uint32_t(p.poc[0]) & 0x3ffff); io.write(kMv + 0x208, uint32_t(p.poc[1]) & 0x3ffff); }
    io.write(kMv + 0x200, uint32_t(h.structure == kTop ? p.poc[0] : h.structure == kBottom ? p.poc[1] : frameOrder(p)) & 0x3ffff);
    for (uint32_t l = 0; l < kLists; l++) {
      uint32_t bottoms = 0, order[32] = {}, motion[32]; for (auto &m : motion) m = b.motion[p.slot] >> 4;
      for (uint32_t i = 0; i < 32; i++) {
        const bool used = i < p.count[l]; const Ref &r = p.start[l][i]; const uint32_t s = used ? r.slot : p.count[l] ? p.start[l][0].slot : p.slot;
        io.write(kMc + luma[l] + 4 * i, b.luma[s]); io.write(kMc + chroma[l] + 4 * i, b.chroma[s]);
        if (!used) continue;
        io.write(kAvc + number[l] + 4 * i, r.isLong ? 0x80000 | r.number : r.number & 0x7ffff);
        if (field && r.structure == kBottom) bottoms |= 1u << i;
        for (uint32_t f = 0; f < 2; f++) {
          const uint32_t at = field ? i : 2 * i + f, bottom = field ? r.structure == kBottom : f; if (at > 31 || (field && f)) break;
          order[at] = (l == kP0 ? 0 : uint32_t(r.poc[bottom]) & 0x3ffff) | uint32_t(r.coding) << 18 | uint32_t(r.isLong) << 20 | uint32_t(!field) << 21 | bottom << 22 | s << 23;
          motion[at] = b.motion[s] >> 4 | bottom << (p.sps->direct8x8 ? 1 : 2);
        }
      }
      io.write(kMc + parity[l], bottoms);
      for (uint32_t i = 0; i < 32; i++) { io.write(kMv + 0x80 * l + 4 * i, order[i]); if (l == kB1) io.write(kMv + 0x180 + 4 * i, motion[i]); }
    }
  }

  void sequence(const Picture &p)
  {
    const Sps &s = *p.sps; const uint32_t deep = s.bitDepthY - 8u;
    io.write(kAvc + 0x88, uint32_t(s.chromaFormat) | (s.log2FrameNum - 4u) << 2 | uint32_t(s.pocType) << 6 | (s.pocType ? 0 : s.log2PocLsb - 4u) << 8 | uint32_t(s.deltaAlwaysZero) << 12 | uint32_t(s.refFrames) << 13
                          | uint32_t(s.frameMbsOnly) << 18 | uint32_t(s.mbaff) << 19 | uint32_t(s.direct8x8) << 20 | 1u << 21);
    io.write(kVldTop + 0x68, (s.heightUnits - 1) << 16 | (s.widthMbs - 1)); io.write(kVldTop + 0x100, deep | deep << 4);
    if (deep) { io.write(kMc + 0xcec, 1); io.write(kPp + 0xb8c, 1); change(kUfo + 0x0c, 0, 1); change(kPp + 0xb80, 0, 4); }
  }

  void pictureSet(const Picture &p)
  {
    const Pps &q = *p.pps; const auto five = [](int32_t v) { return uint32_t(v) & 31; }; const bool lists = p.sps->scaling || q.scaling;
    io.write(kAvc + 0x90, uint32_t(q.cabac) | uint32_t(q.bottomPocPresent) << 1 | uint32_t(q.weightedP) << 2 | uint32_t(q.weightedB) << 3 | (uint32_t(q.initQp - 26) & 63) << 5 | five(q.cbQp) << 11 | uint32_t(q.deblockControl) << 16
                          | uint32_t(q.constrainedIntra) << 17 | uint32_t(q.transform8x8) << 18 | five(q.crQp) << 19);
    if (lists) scaling(q.lists);
    io.write(kAvc + 0x94, (q.refs0 - 1u) | (q.refs1 - 1u) << 5 | (lists ? 0x3fcu << 8 : 0) | uint32_t(lists) << 18); io.write(kAvc + 0x8c, 0);
  }

  void scaling(const ScalingLists &l)      // six 4x4 and two 8x8 matrices row by row, four coefficients a word, the first one on top; the stream has them in zigzag order
  {
    uint32_t word = 0;
    for (uint32_t k = 0; k < 8; k++) {
      const uint32_t n = k < 6 ? 4 : 8; const uint8_t *v = k < 6 ? l.four[k] : l.eight[k - 6]; uint8_t row[64]; uint32_t x = 0, y = 0;
      for (uint32_t i = 0; i < n * n; i++) {
        row[y * n + x] = v[i];
        if ((x + y) & 1) { if (y == n - 1) x++; else if (!x) y++; else { x--; y++; } }      // down to the left
        else { if (x == n - 1) y++; else if (!y) x++; else { x++; y--; } }
      }
      for (uint32_t i = 0; i < n * n; i += 4, word += 4) {
        io.write(kVld + 0x260, 0x200 | word); io.write(kVld + 0x264, uint32_t(row[i]) << 24 | uint32_t(row[i + 1]) << 16 | uint32_t(row[i + 2]) << 8 | row[i + 3]); io.write(kVld + 0x260, 0x100 | word);
      }
    }
  }

  Done header(const Picture &p, const Buffers &b)      // to the first bit of the slice data
  {
    const Slice &h = p.h; uint32_t at = 8;
    if (h.dataBit < 8 || (h.listAt && (h.listAt < 8 || h.listAt + h.listBits > h.dataBit)) || (h.weightAt && (h.weightAt < h.listAt + h.listBits || h.weightAt < 8 || h.weightAt + h.weightBits > h.dataBit))) return kLost;
    io.write(kAvc + 0x98, uint32_t(h.rawType) << 13 | uint32_t(h.field()) << 17 | uint32_t(h.structure == kBottom) << 18 | uint32_t(h.directSpatial) << 19 | ((h.isI() ? p.pps->refs0 : h.refs0) - 1u) << 20 | (h.isB() ? h.refs1 - 1u : 0) << 25);
    if (h.listAt) { skip(h.listAt - at); io.write(kAvc + 0x22c, 1); if (!untilSet(kAvc + 0x22c)) return kNoTable; at = h.listAt + h.listBits; }
    if (h.weightAt) { skip(h.weightAt - at); io.write(kAvc + 0x230, 1); if (!untilSet(kAvc + 0x230)) return kNoTable; io.write(kAvc + 0xf0, 0); at = h.weightAt + h.weightBits; }
    skip(h.dataBit - at);
    if (!b.slice) return kStarted;
    Bits own(b.slice, b.sliceBytes); own.skip(h.dataBit); const uint32_t should = own.u(32);
    return own.over || io.read(kAvc) == should ? kStarted : kLost;
  }

  void picture(const Picture &p, const Buffers &b)
  {
    const Sps &s = *p.sps; const Slice &h = p.h; const Layout y(s); const uint32_t w = s.width(), height = s.height(), rows = s.heightMbs() / (h.field() ? 2 : 1), luma = b.luma[p.slot], chroma = b.chroma[p.slot];
    motionMode(s); io.write(kMisc + 0x04, 3); io.write(kMc + 0x90, 4); io.write(kVldTop + 0x58, ~0u); io.write(kMc + 0x208, w); io.write(kMc + 0x20c, height); io.write(kMisc + 0x04, 0x10); io.write(kVldTop + 0x70, height << 16 | w);
    io.write(kAvc + 0x280, 0x7fffbcb7); io.write(kAvc + 0x26c, 0x7fffbcb7); io.write(kMc + 0x220, 1); io.write(kMc + 0x224, luma >> 9); io.write(kMc + 0x228, chroma >> 8); io.write(kMc + 0x250, 1); io.write(kMc + 0x238, 3);
    io.write(kMc + 0x260, s.widthMbs - 1); io.write(kMc + 0x264, rows - 1); io.write(kMc + 0x22c, s.widthMbs);
    io.write(kMc + 0x850, (chroma + y.chromaBytes) >> 4); io.write(kMc + 0x854, luma >> 4); io.write(kMc + 0x858, 1);      // bounds of the picture: chroma lies behind luma
    io.write(kMc + 0x5e4, 0x20000); io.write(kMc + 0x560, luma); io.write(kMc + 0x55c, y.chromaAt); io.write(kMc + 0x980, s.widthMbs);
    io.write(kAvc + 0x2c8, 0xf900a03b); io.write(kAvc + 0x2d0, 0x08009101); io.write(kAvc + 0x2b4, ~0u); io.write(kAvc + 0x2b8, ~0u);
    io.write(kMv + 0x20c, b.motion[p.slot] >> 4 | uint32_t(h.structure == kBottom) << 1);
    io.write(kAvc + 0x9c, (uint32_t(h.qpDelta) & 127) | uint32_t(h.deblockIdc) << 7 | (uint32_t(h.alphaDiv2) & 15) << 9 | (uint32_t(h.betaDiv2) & 15) << 13 | uint32_t(h.refIdc) << 17 | uint32_t(h.idr) << 19 | uint32_t(h.cabacInit) << 20);
    if (p.pps->cabac) io.write(kAvc + 0x234, 1);
    change(kMc + 0x5e4, 0x1000, 0); mode(4, 0x01000000, 0); mode(3, 4, 7); io.write(kVldTop + 0x6c, s.widthMbs * rows); io.write(kVldTop + 0x50, ~0u);
    io.write(kMc + 0xa20, b.work + 0x27000); io.write(kMc + 0xa24, b.work + 0x8000); io.write(kAvc + 0x2d0, 0x08001201); io.write(kAvc + 0x2d4, 0x00204008); mode(2, 0x800, 0x1fff);
    if (w * height > 1920 * 1088) { io.write(kMisc + 0x160, 0x1eff10); change(kPp + 0xb80, 0x1000, 0); }
    uint32_t low = ~0u, high = 0; for (const uint32_t m : b.motion) if (m) { low = m < low ? m : low; high = m > high ? m : high; }
    change(kMisc + 0x28, 1, 0); io.write(kMisc + 0x3c, luma); io.write(kMisc + 0x40, luma + ((y.lumaBytes / 4 * 3 + 511) & ~511u));      // 3/4 of the luma bytes, as the vendor has it: meaning not known
    io.write(kMisc + 0x54, low); io.write(kMisc + 0x58, high + y.motionBytes);      // bounds of the motion data
    io.write(kAvc + 0x84, 0x6680e007);
  }
};
}
