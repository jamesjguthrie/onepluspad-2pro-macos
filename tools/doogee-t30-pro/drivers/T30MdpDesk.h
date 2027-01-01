// SPDX-License-Identifier: BSD-2-Clause-Patent
// The MT6789's picture unit at work for the desktop: turns a landscape frame, whose pages lie anywhere in memory, onto the portrait panel.
// The frame is READ through the display's address translator, with tables of our own in the piece of memory the loader keeps for the unit; the panel is WRITTEN at its
// physical address, around the translator: whatever may be wrong with a table, nothing is written anywhere but to the panel's buffer.
// The last frames' tables are kept (WindowServer draws into the same few surfaces again and again). Who calls holds the frame's pages in place as long as its slot is.
#ifndef T30_MDP_DESK_H
#define T30_MDP_DESK_H
#include "T30MdpUnit.h"

namespace t30mdp {
struct DeskLayout {      // offsets in the piece, behind the self-test's part
  static constexpr uint32_t kPage = 4096, kFirst = 0x4100000, kSpare = kFirst + 0x20000, kSecond = kFirst + 0x40000, kSlots = 8, kSlotBytes = 0x2000000, kSecondBytes = kSlotBytes / kPage * 4, kEnd = kSecond + kSlots * kSecondBytes;
  static constexpr uint32_t kWindow = 0x20000000;      // the frames' addresses as the unit sees them; without the translator no memory is there
};
static_assert(DeskLayout::kEnd <= 0x4200000, "inside the 66 MB");

template <class Io, class Memory> class Desk {
public:
  using L = DeskLayout;
  Desk(Io &hardware, Memory &m, Unit<Io> &u) : io(hardware), memory(m), unit(u) {}
  struct Slot { const void *key; uint64_t from; uint32_t pages; uint64_t used; } slot[L::kSlots] = {};      // whose pages, from which of its pages on

  int find(const void *key, uint64_t from, uint32_t pages) const
  {
    for (uint32_t i = 0; i < L::kSlots; i++) if (slot[i].key == key && slot[i].from == from && slot[i].pages == pages) return static_cast<int>(i);
    return -1;
  }
  uint32_t oldest() const { uint32_t o = 0; for (uint32_t i = 1; i < L::kSlots; i++) if (slot[i].used < slot[o].used) o = i; return o; }

  // physical(i): of the i-th page. Nothing runs meanwhile (one caller at a time).
  template <class Physical> bool map(uint32_t n, const void *key, uint64_t from, uint32_t pages, Physical physical)
  {
    if (n >= L::kSlots || !pages || pages > L::kSlotBytes / L::kPage) return false;
    if (!made) { for (uint32_t i = 0; i < L::kEnd - L::kFirst; i += 4) memory.put(L::kFirst + i, 0); memory.clean(L::kFirst, L::kEnd - L::kFirst); made = true; }
    const uint32_t second = L::kSecond + n * L::kSecondBytes, first = L::kFirst + ((L::kWindow + n * L::kSlotBytes) >> 20) * 4;
    for (uint32_t i = 0; i < L::kSlotBytes / L::kPage; i++) memory.put(second + i * 4, i < pages ? Tables::page(physical(i)) : 0);
    for (uint32_t m = 0; m < L::kSlotBytes >> 20; m++) memory.put(first + m * 4, Tables::table(uint64_t(memory.base()) + second + m * 1024));
    memory.clean(second, L::kSecondBytes); memory.clean(first, (L::kSlotBytes >> 20) * 4);
    if (unit.powered() && unit.tables() == mine()) unit.forget();
    slot[n] = { key, from, pages, ++clock };
    return true;
  }

  // p.source is where the picture begins in the slot's first page; false: not (or not surely) turned.
  bool turn(uint32_t n, Picture p, uint32_t speed, uint32_t mostUs)
  {
    if (n >= L::kSlots || !slot[n].pages || p.source + uint64_t(p.sourceRow) * p.height > uint64_t(slot[n].pages) * L::kPage || !unit.powered()) return false;
    slot[n].used = ++clock;
    p.source += L::kWindow + n * L::kSlotBytes; p.opaque = true;
    unit.assumeSign();
    if (unit.tables() != mine()) unit.translate(mine(), memory.base() + L::kSpare);
    bool good = unit.on(speed, true, false, p.larger());
    if (good && !unit.turn(p, mostUs)) { good = false; if (p.larger()) unit.giveUp(); }
    if (unit.faults(false)) good = false;
    return unit.off() && good;
  }

private:
  Io &io; Memory &memory; Unit<Io> &unit; uint64_t clock = 0; bool made = false;
  uint32_t mine() const { return memory.base() + L::kFirst; }
};
}
#endif
