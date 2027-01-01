// SPDX-License-Identifier: BSD-2-Clause-Patent
// A model of the MT6789's picture unit as T30MdpUnit.h uses it: for the test on a computer (drivers/tests/t30mdp-host.cpp) and, in the emulator, for the driver itself
// (t30-mdp-fake=1). It shows that the driver's steps, sizes and offsets fit together; that the real unit follows the same rules is for the tablet to show.
#ifndef T30_MDP_MODEL_H
#define T30_MDP_MODEL_H
#include "T30MdpTest.h"

namespace t30mdp {
// Chip: reg(at) gives a register's word, bad(what, number) takes note of a broken rule. Memory as in T30MdpTest.h, and plainPage(offset): the piece's own page.
template <class Chip, class Memory> class Model {
public:
  Model(Chip &c, Memory &m) : chip(c), memory(m) {}
  bool deadTranslator = false;
  bool asSeen = true;      // the signs as the tablet gives them (2026-12-24): the writer's flag 7, at the end 6; start bit back at once, no end in the start unit, the writer's state stays 1
  // The write has already reached the register's word; `old` is what it held. True: a strip was started, end() has to follow.
  bool written(uint32_t at, uint32_t v, uint32_t old)
  {
    auto r = [this](uint32_t a) -> volatile uint32_t & { return chip.reg(a); };
    switch (at) {
      case kTop + 0x24: r(kTop + 0x20) = r(kTop + 0x20) | v; break;
      case kTop + 0x28: r(kTop + 0x20) = r(kTop + 0x20) & ~v; break;
      case kSys + 0x104: r(kSys + 0x100) = r(kSys + 0x100) | v; break;
      case kSys + 0x108: r(kSys + 0x100) = r(kSys + 0x100) & ~v; break;
      case kReader + 0x8: if (v & 1) r(kReader + 0x408) = 0x100; break;
      case kWriter + 0x10: r(kWriter + 0x14) = v & 1; break;
      case kWriter + 0x1c: if (asSeen) { r(at) = 7; break; } r(at) = old & ~v; r(kWriter + 0xd0) = 0; break;
      case kMutex + 4: r(at) = old & v; break;
      case kStart: if (v & 1 && !(old & 1)) { r(kReader + 0x408) = 0x8000; if (asSeen) r(kStart) = 0; readPage = readPage2 = writePage = ~0u; return true; } break;
      default: break;
    }
    return false;
  }
  void signs()
  {
    if (asSeen) { chip.reg(kWriter + 0x1c) = 6; chip.reg(kWriter + 0xd0) = 1; chip.reg(kReader + 0x408) = 0x100; return; }
    chip.reg(kWriter + 0x1c) = chip.reg(kWriter + 0x18) & 7; chip.reg(kWriter + 0xd0) = 1; chip.reg(kReader + 0x408) = 0x100; chip.reg(kMutex + 4) = chip.reg(kMutex + 4) | (chip.reg(kMutex) & (kBegun | kEnded));
  }
  void end()
  {
    auto r = [this](uint32_t a) -> uint32_t { return chip.reg(a); };
    const uint32_t blocks = r(kStart + 0x10);
    if (blocks != 0x81) return enlarge(blocks);
    const uint32_t size = r(kReader + 0x70), w = size & 0x1fff, h = size >> 16, format = r(kReader + 0x30), out = r(kWriter), lines = r(kWriter + 0x8) >> 8 & 0x7f;
    const bool raw = format >> 25 & 1, readMmu = r(kReaderPort) & 1, writeMmu = r(kWriterPort) & 1;
    if (r(kSys + 0x100) & kClocks) chip.bad("started without its clocks", r(kSys + 0x100));
    if (!(r(kReader) & 1) || !(r(kWriter + 0x7c) & 1) || r(kStart + 0xc) & 7) chip.bad("not all parts enabled", r(kStart + 0x10));
    if (r(kSys + 0xf20) != 2 || r(kSys + 0xf70)) chip.bad("the way from reader to writer", r(kSys + 0xf20));
    if (r(kReader + 0x78) != size || r(kWriter + 0x78) != size || r(kWriter + 0x24) != size || r(kWriter + 0x8) >> 16 != w || !w || w > kStrip || !h) chip.bad("sizes differ", size);
    if ((format & 0xf) != 2 || (out & 0xf) != 2 || (format >> 14 & 1) != (out >> 8 & 1) || (out >> 16 & 1) != raw || (out >> 20 & 3) != 1 || out >> 24 & 1) chip.bad("format", out);
    if (!lines || lines > (raw ? 16 : 32) || lines & 3 || w * lines > kStrip * (raw ? 16u : 32u)) chip.bad("lines in the writer's memory", lines);
    const uint32_t from = r(kReader + 0xf00) + r(kReader + 0x118), to = r(kWriter + 0xf00) + r(kWriter + 0x2c) - 3, fromRow = r(kReader + 0x60), toRow = r(kWriter + 0x30), fixed = raw ? 0 : r(kWriter + 0x54);
    for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) {
      const uint32_t v = *word(from + y * fromRow + x * 4, readMmu, readPage, readAt);
      *word(to + x * toRow - y * 4, writeMmu, writePage, writeAt) = raw ? v : (v & 0xffffff) | fixed;
    }
  }

  // Through a scaler: bilinear, colours at full width, from what the registers of reader, scaler and writer say. The margin a longer filter needs is a rule here.
  void enlarge(uint32_t blocks)
  {
    auto r = [this](uint32_t a) -> uint32_t { return chip.reg(a); };
    const bool lengthy = blocks == 0x2b5; const uint32_t s = lengthy ? kScaler0 : kScaler1, in = r(s + 0x10), out = r(s + 0x14), w = in & 0xffff, h = in >> 16, outW = out & 0xffff, outH = out >> 16;
    if (!lengthy && blocks != 0xc1) { chip.bad("blocks", blocks); return; }
    if (r(kSys + 0x100) & (kClocks | (lengthy ? kLongClocks : kShortClocks))) chip.bad("started without its clocks", r(kSys + 0x100));
    if (!(r(kReader) & 1) || !(r(kWriter + 0x7c) & 1) || (r(s) & 0x10001) != 1 || (r(s + 0x4) & 0x13) != 0x13 || r(kStart + 0xc) & 7) chip.bad("not all parts enabled", r(s));
    if (lengthy ? r(kSys + 0xf20) != 1 || r(kSys + 0xf28) != 1 || r(kSys + 0xf30) || r(kSys + 0xf70) != 1 || r(kSys + 0xf80) : r(kSys + 0xf20) != 4 || r(kSys + 0xf34) != 2 || r(kSys + 0xf70) != 2 || r(kSys + 0xf84)) chip.bad("the way through the scaler", r(kSys + 0xf20));
    if (r(kReader + 0x70) != in || r(kReader + 0x78) != in || r(kWriter + 0x78) != out || r(kWriter + 0x24) != out || r(kWriter + 0x8) >> 16 != outW || !w || w > kScaleRoom || !h || !outW || outW > kStrip || outH < h) chip.bad("sizes differ", in);
    if (lengthy && (r(kTone + 0x14) != in || r(kContrast + 0x30) != (w << 16 | h) || r(kSharp + 0x120) != (outW << 16 | outH) || !(r(kTone + 0x4) & 1) || !(r(kContrast + 0x20) & 1) || !(r(kSharp + 0x110) & 1))) chip.bad("a block that has to pass the picture on", r(kTone + 0x14));
    if (r(kReader + 0x200) != 0x10000 || r(kWriter + 0x84) != 0x41) chip.bad("colours not brought into the scaler's form and back", r(kReader + 0x200));
    const uint32_t flags = r(s + 0x8), cut = flags >> 11 & 1 ? 2 : 0, lines = r(kWriter + 0x8) >> 8 & 0x7f;
    if (r(kReader + 0x118) & 7 || (w & 1) == (flags >> 12 & 1)) chip.bad("whole pairs of columns", w);
    if (!lines || lines > 32 || lines & 3 || outW * lines > kStrip * 32) chip.bad("lines in the writer's memory", lines);
    if (r(s + 0x30) != r(s + 0x20) || r(s + 0x34) != r(s + 0x24)) chip.bad("colours elsewhere than brightness", r(s + 0x34));
    const bool readMmu = r(kReaderPort) & 1, writeMmu = r(kWriterPort) & 1, last = !(flags >> 13 & 1); const uint32_t from = r(kReader + 0xf00) + r(kReader + 0x118), to = r(kWriter + 0xf00) + r(kWriter + 0x2c) - 3, fromRow = r(kReader + 0x60), toRow = r(kWriter + 0x30);
    auto place = [](uint32_t whole, uint32_t part) { return int64_t(static_cast<int16_t>(whole)) * kScaleOne + part; };
    const int64_t x0 = place(r(s + 0x20), r(s + 0x24)), y0 = place(r(s + 0x28), r(s + 0x2c)), stepX = r(s + 0x18), stepY = r(s + 0x1c);
    auto two = [](int64_t p, uint32_t n, uint32_t &a, uint32_t &b, uint32_t &part) { if (p < 0) { a = b = part = 0; return; } a = static_cast<uint32_t>(p >> 15); part = static_cast<uint32_t>(p & 32767); if (a >= n - 1) { a = b = n - 1; part = 0; } else b = a + 1; };
    if (((x0 + (outW - 1) * stepX) >> 15) + cut + 3 >= w && !last) chip.bad("too few columns on the right", w);
    if (r(kReader + 0x118) && (x0 >> 15) < 2) chip.bad("too few columns on the left", static_cast<uint32_t>(x0));
    for (uint32_t y = 0; y < outH; y++) {
      uint32_t ya, yb, yp; two(y0 + y * stepY, h, ya, yb, yp);
      for (uint32_t x = 0; x < outW; x++) {
        uint32_t xa, xb, xp; two(x0 + x * stepX, w - cut, xa, xb, xp);
        const uint32_t p[4] = { *word(from + ya * fromRow + (xa + cut) * 4, readMmu, readPage, readAt), *word(from + ya * fromRow + (xb + cut) * 4, readMmu, readPage, readAt), *word(from + yb * fromRow + (xa + cut) * 4, readMmu, readPage2, readAt2),
                                *word(from + yb * fromRow + (xb + cut) * 4, readMmu, readPage2, readAt2) };
        uint32_t v = r(kWriter + 0x54);
        for (uint32_t c = 0; c < 24; c += 8) {
          const uint64_t top = uint64_t(p[0] >> c & 255) * (kScaleOne - xp) + uint64_t(p[1] >> c & 255) * xp, low = uint64_t(p[2] >> c & 255) * (kScaleOne - xp) + uint64_t(p[3] >> c & 255) * xp;
          v |= static_cast<uint32_t>((top * (kScaleOne - yp) + low * yp + (1u << 29)) >> 30) << c;
        }
        *word(to + x * toRow - y * 4, writeMmu, writePage, writeAt) = v;
      }
    }
  }

private:
  Chip &chip; Memory &memory; uint32_t nowhere = 0, readPage = ~0u, writePage = ~0u, *readAt = nullptr, *writeAt = nullptr, readPage2 = ~0u, *readAt2 = nullptr;
  uint32_t *word(uint32_t at, bool through, uint32_t &havePage, uint32_t *&have)      // the last page is remembered: 4 million pixels in the emulator
  {
    if (at & 3) { chip.bad("address", at); return &nowhere; }
    if (at / Layout::kPage != havePage) { have = page(at & ~(Layout::kPage - 1), through); havePage = have ? at / Layout::kPage : ~0u; }
    return have ? have + at % Layout::kPage / 4 : &nowhere;
  }
  uint32_t *page(uint32_t at, bool through)
  {
    const uint32_t offset = at - memory.base(), desk = at - DeskLayout::kWindow; const bool inPiece = offset < Layout::kPictures, inDesk = desk < DeskLayout::kSlots * DeskLayout::kSlotBytes;
    if (!through || deadTranslator) {
      if (inPiece) return memory.plainPage(offset);
      uint32_t *panel = memory.panelPage(at);
      if (!panel) chip.bad("address outside the piece and the panel", at);
      return panel;
    }
    if (!inPiece && !inDesk) { chip.bad("translated address outside piece and window", at); return nullptr; }
    const uint32_t tables = chip.reg(kIommu) - memory.base(), one = memory.get(tables + (at >> 20) * 4);
    uint64_t pa = 0;
    if ((one & 3) == 2) pa = (one & 0xfff00000u) | (at & 0xff000u) | wide(one);
    else if ((one & 3) == 1) {
      const uint64_t second = (one & 0xfffffc00u) | wide(one); const uint32_t two = memory.get(static_cast<uint32_t>(second - memory.base()) + (at >> 12 & 255) * 4);
      if ((two & 3) == 2) pa = (two & 0xfffff000u) | wide(two);
    }
    pa = chip.remembered(at / Layout::kPage, pa);
    if (inDesk) { uint32_t *p = memory.deskPage(desk / DeskLayout::kSlotBytes, desk % DeskLayout::kSlotBytes / Layout::kPage, pa); if (!p) chip.bad("the desktop's tables lead elsewhere", at); return p; }
    if (pa != memory.physical(offset)) { chip.bad("the tables lead elsewhere", at); return nullptr; }
    return memory.page(offset);
  }
  static uint64_t wide(uint32_t entry) { return uint64_t(entry >> 9 & 1) << 32 | uint64_t(entry >> 4 & 1) << 33 | uint64_t(entry >> 5 & 1) << 34; }
};
}
#endif
