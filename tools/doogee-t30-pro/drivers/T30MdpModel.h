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
      case kStart: if (v & 1 && !(old & 1)) { r(kReader + 0x408) = 0x8000; if (asSeen) r(kStart) = 0; readPage = writePage = ~0u; return true; } break;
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
    const uint32_t size = r(kReader + 0x70), w = size & 0x1fff, h = size >> 16, format = r(kReader + 0x30), out = r(kWriter), lines = r(kWriter + 0x8) >> 8 & 0x7f;
    const bool raw = format >> 25 & 1, readMmu = r(kReaderPort) & 1, writeMmu = r(kWriterPort) & 1;
    if (r(kSys + 0x100) & kClocks) chip.bad("started without its clocks", r(kSys + 0x100));
    if (!(r(kReader) & 1) || !(r(kWriter + 0x7c) & 1) || r(kStart + 0x10) != 0x81 || r(kStart + 0xc) & 7) chip.bad("not all parts enabled", r(kStart + 0x10));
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

private:
  Chip &chip; Memory &memory; uint32_t nowhere = 0, readPage = ~0u, writePage = ~0u, *readAt = nullptr, *writeAt = nullptr;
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
