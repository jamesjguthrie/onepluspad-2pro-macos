// SPDX-License-Identifier: BSD-2-Clause-Patent
// The self-test of the MT6789's picture unit (T30MdpUnit.h), started by hand (sysctl kern.t30_mdp_test, T30Mdp.cpp). It works in a piece of memory of its own and
// has nothing to do with the desktop:
//   1  clock and gates on, look at the registers, off again;
//   2  a small picture, twice, while all signs of its end are watched; then the same with the fourth byte set to 0xff;
//   3  the panel's size, 2560x1600, 100 times: right to the pixel? how long?
//   4  the same as often as a desktop would: every 33 ms for 10 s;  5  one after the other for 10 s: what does the memory traffic do to the rest?
//   6  through the display's address translator with tables of our own: first pages mixed up within the piece, then pages from anywhere;
//   7  the desktop's way (T30MdpDesk.h) with pictures of our own in pages from anywhere, onto the piece: ten pictures in eight slots, then 100 times;
//   8  (T30Mdp.cpp) as the display asks for it: requests with memory as WindowServer's, three buffers in turn.
// Every pixel of the picture has a value of its own, so that a wrong one tells where it came from; everything around the target holds a pattern,
// 16 MB on either side, so that a write to the wrong place is seen.
#ifndef T30_MDP_TEST_H
#define T30_MDP_TEST_H
#include "T30MdpDesk.h"

namespace t30mdp {
struct Layout {      // offsets in the piece
  static constexpr uint32_t kArea = 0x1000000, kTarget = kArea, kSource = 3 * kArea, kPictures = 4 * kArea, kTables = kPictures, kSecond = kTables + 0x10000, kSpare = kTables + 0x20000,
                            kBytes = kPictures + 0x100000, kReserved = 0x4200000, kPage = 4096, kWidth = 2560, kHeight = 1600, kSourceRow = kWidth * 4, kTargetRow = kHeight * 4;
};
enum Place { kPlain, kMixed, kElsewhere };      // where the CPU finds a page of target and source: at its place; mixed up within its area; in other memory

static constexpr uint32_t kFactor = 0x9e3779b1u, kAdd = 0x01234567u;
static constexpr uint32_t inverse(uint32_t a) { uint32_t x = a; for (int i = 0; i < 5; i++) x *= 2 - a * x; return x; }
static inline uint32_t pixel(uint32_t i) { return i * kFactor + kAdd; }
static inline uint32_t origin(uint32_t v) { return (v - kAdd) * inverse(kFactor); }
static inline uint32_t blank(uint32_t i) { return i * 0x01000193u ^ 0x5aa5c33cu; }
static_assert(inverse(kFactor) * kFactor == 1, "every pixel has its own value");

// Memory: page(offset) is the CPU's pointer to that page of the piece, under its present place; clean(from, bytes) writes back and forgets what the caches hold
// of it; base() is the piece's physical address; physical(offset) that of the page; put(offset, v) writes a table word.
template <class Io, class Memory> class Test {
public:
  Test(Io &hardware, Memory &m, Unit<Io> &u, Desk<Io, Memory> &d) : io(hardware), memory(m), unit(u), desk(d) {}
  uint32_t frames = 100, paced = 300, seconds = 10, repeats = 20; uint32_t frameUs = 0; bool copies = true;      // copies: the fourth byte comes out as it is
  // 0 good; 1 pixels differ or a write went elsewhere; 2 a step failed, unit off again; 3 it stays on
  int run(int stage, uint32_t speed)
  {
    unit.napUs = unit.napMost = 0;      // the tests watch all the time, but for the desktop's way
    const int result = stage == 7 ? desktop(speed) : stage == 6 ? translated(speed) : plain(stage, speed);
    unit.napUs = unit.napMost = 0;      // the desktop begins anew
    if (!unit.off()) return 3;      // it may still be at work: our tables stay in place
    unit.untranslate();
    return result;
  }

  // for stage 8: the piece with an empty target; the target against a picture whose first pixel has the number `shift`
  void prepareTarget() { memory.place(kPlain); fill(0, Layout::kPictures); }
  bool checkTarget(const char *what, uint32_t shift) { return check(picture(Layout::kWidth, Layout::kHeight, true), what, true, shift); }

private:
  Io &io; Memory &memory; Unit<Io> &unit; Desk<Io, Memory> &desk;
  static constexpr uint32_t kMostUs = 100000;
  Picture picture(uint32_t w, uint32_t h, bool opaque) const { return { memory.base() + Layout::kSource, memory.base() + Layout::kTarget, w, h, Layout::kSourceRow, Layout::kTargetRow, opaque }; }

  void fill(uint32_t from, uint32_t to)      // the source's pixels, the pattern elsewhere
  {
    for (uint32_t at = from; at < to; at += Layout::kPage) {
      uint32_t *p = memory.page(at); const bool source = at >= Layout::kSource; const uint32_t first = (source ? at - Layout::kSource : at) / 4;
      for (uint32_t i = 0; i < Layout::kPage / 4; i++) p[i] = source ? pixel(first + i) : blank(first + i);
    }
    memory.clean(from, to - from);
  }
  void blankTarget() { fill(Layout::kTarget, Layout::kTarget + Layout::kArea); }

  // The whole target area: the picture turned, the pattern around it. `all`: the rest of the piece too.
  bool check(const Picture &p, const char *what, bool all, uint32_t shift = 0)      // shift: the source's first pixel has that number
  {
    uint32_t wrong = 0, outside = 0, shown = 0, missing = 0;
    memory.clean(0, Layout::kPictures);
    const uint32_t *page = nullptr; uint32_t have = ~0u;
    auto word = [&](uint32_t at) { if (at / Layout::kPage != have) { have = at / Layout::kPage; page = memory.page(have * Layout::kPage); } return page[at % Layout::kPage / 4]; };
    for (uint32_t i = 0; i < Layout::kArea / 4; i++) {
      const uint32_t y = i / (Layout::kTargetRow / 4), x = i % (Layout::kTargetRow / 4), v = word(Layout::kTarget + i * 4);
      const bool in = y < p.width && x < p.height;
      const uint32_t from = (p.height - 1 - x) * (Layout::kSourceRow / 4) + y, right = !in ? blank(Layout::kTarget / 4 + i) : p.opaque ? pixel(from + shift) | 0xff000000u : pixel(from + shift);
      if (v == right) continue;
      if (!in) { outside++; if (outside == 1) io.note("%s: written outside the picture, first at column %u, row %u: %#x", what, x, y, v); continue; }
      wrong++; missing += v == blank(Layout::kTarget / 4 + i);
      if (shown++ < 6) { const uint32_t o = origin(v); io.note("%s: column %u, row %u holds %#010x, right is %#010x; that value is the source's column %u, row %u", what, x, y, v, right, o % Layout::kWidth, o / Layout::kWidth); }
    }
    if (all) for (uint32_t at = 0; at < Layout::kPictures; at += Layout::kPage) {
      if (at == Layout::kTarget) at += Layout::kArea;
      const uint32_t *q = memory.page(at); const bool source = at >= Layout::kSource; const uint32_t first = (source ? at - Layout::kSource : at) / 4;
      for (uint32_t i = 0; i < Layout::kPage / 4; i++) if (q[i] != (source ? pixel(first + i) : blank(first + i)) && !outside++) io.note("%s: written at +%#x of the piece: %#x", what, at + i * 4, q[i]);
    }
    io.note("%s: %s: %u of %u pixels wrong (%u never written), %u words written elsewhere", what, wrong || outside ? "WRONG" : "RIGHT", wrong, p.width * p.height, missing, outside);
    return !wrong && !outside;
  }

  bool learn()      // small pictures, all signs watched
  {
    bool good[2] = {}; typename Unit<Io>::Watch a, b; uint32_t sign[2] = {}, value[2] = {}, lag[2] = {};
    for (uint32_t opaque = 0; opaque < 2; opaque++) {
      const Picture p = picture(256, 128, opaque);
      auto arrived = [&] {
        for (uint32_t y = 0; y < p.width; y += p.width - 1) {
          const uint32_t at = Layout::kTarget + y * p.targetRow; memory.clean(at, 4);
          if (memory.page(at & ~(Layout::kPage - 1))[at % Layout::kPage / 4] == blank(at / 4)) return false;
        }
        return true;
      };
      const char *what = opaque ? "small picture, opaque" : "small picture, copied";
      bool came = true;
      for (uint32_t turn = 0; came && turn < 2; turn++) { blankTarget(); came = unit.watch(p, turn ? b : a, 3000, arrived); unit.finish(); }
      const bool signs = came && unit.learn(a, b);
      if (!came) io.note("%s: its pixels never came: flag %#x, end %#x, writer %#x, reader %#x", what, unit.look(0), unit.look(1), unit.look(2), unit.look(3));
      sign[opaque] = unit.sign; value[opaque] = unit.signValue; lag[opaque] = unit.lagUs;
      good[opaque] = check(p, what, true) && signs;
      if (!came && !unit.reset()) break;
      if (!good[opaque]) fill(0, Layout::kPictures);
    }
    copies = good[0] || !good[1];
    unit.sign = sign[!copies]; unit.signValue = value[!copies]; unit.lagUs = lag[!copies];
    return good[0] || good[1];
  }

  int plain(int stage, uint32_t speed)
  {
    if (stage > 1) { memory.place(kPlain); fill(0, Layout::kPictures); }
    if (!unit.on(speed, false, false)) return 2;
    if (stage == 1) { unit.state(); return 0; }
    if (stage == 2 || unit.sign >= Unit<Io>::kSigns) { const bool good = learn(); if (!good || stage == 2) return good ? 0 : unit.sign < Unit<Io>::kSigns ? 1 : 2; }
    return pictures(stage, speed, stage == 3 ? "2560x1600" : stage == 4 ? "2560x1600 every 33 ms" : "2560x1600 without a pause");
  }

  int pictures(int stage, uint32_t speed, const char *what)
  {
    const Picture p = picture(Layout::kWidth, Layout::kHeight, !copies);
    const uint32_t count = stage == 3 ? frames : stage == 4 ? paced : ~0u;
    uint64_t least = ~0ull, most = 0, sum = 0, slowest = 0; uint32_t done = 0; bool right = true;
    blankTarget();
    const uint64_t begun = io.nanoseconds();
    for (; done < count && (stage != 5 || io.nanoseconds() - begun < uint64_t(seconds) * 1000000000); done++) {
      const bool look = stage == 3 && (!done || done == count / 2);
      if (look && done) blankTarget();
      const uint64_t from = io.nanoseconds();
      if (!unit.turn(p, kMostUs, &slowest)) { io.note("%s: stopped at picture %u", what, done); return 2; }
      const uint64_t n = io.nanoseconds() - from;
      sum += n; if (n < least) least = n; if (n > most) most = n;
      if (look && !check(p, what, !done)) {
        io.rest(5);
        if (!check(p, "the same 5 ms later", false)) right = false; else { io.note("%s: the sign came BEFORE the last pixels", what); right = false; }
        if (!right) break;
      }
      if (stage == 4) { const uint64_t next = begun + (done + 1) * 33333333ull, now = io.nanoseconds(); if (next > now) io.rest(static_cast<uint32_t>((next - now) / 1000000)); }
    }
    if (!done) return 1;
    frameUs = static_cast<uint32_t>(sum / done / 1000);
    io.note("%s, %u MHz, %s: %u pictures; one takes %llu us (least %llu, most %llu), slowest strip %llu us; %llu pictures a second", what, kSpeeds[speed].mhz, copies ? "copied" : "opaque", done, sum / done / 1000,
            least / 1000, most / 1000, slowest / 1000, done * 1000000000ull / (io.nanoseconds() - begun));
    return right && check(p, "at the end", true) ? 0 : 1;
  }

  void tables()
  {
    for (uint32_t i = 0; i < 0x10000; i += 4) memory.put(Layout::kTables + i, 0);
    const uint32_t base = memory.base();
    for (uint32_t area = 0; area < 4; area++) for (uint32_t m = 0; m < 16; m++) {
      const uint32_t at = area * Layout::kArea + (m << 20), entry = Layout::kTables + ((base + at) >> 20) * 4;
      if (!(area & 1)) { memory.put(entry, Tables::megabyte(base + at)); continue; }      // around the pictures: as it is
      const uint32_t second = Layout::kSecond + (area / 2 * 16 + m) * 1024;
      for (uint32_t i = 0; i < 256; i++) memory.put(second + i * 4, Tables::page(memory.physical(at + i * Layout::kPage)));
      memory.put(entry, Tables::table(uint64_t(base) + second));
    }
    memory.cleanTables();
  }

  // The unit's addresses are the piece's own numbers in every case: if the translator does nothing, all writes still end up in the piece.
  int translated(uint32_t speed)
  {
    if (unit.sign >= Unit<Io>::kSigns) { if (const int first = plain(2, speed)) return first; if (!unit.off()) return 3; }
    for (uint32_t place = kMixed; place <= kElsewhere; place++) {
      const char *what = place == kMixed ? "translated, mixed pages" : "translated, pages from anywhere";
      if (!memory.place(static_cast<Place>(place))) { io.note("%s: no memory", what); return 2; }
      fill(0, Layout::kPictures); tables();
      unit.translate(memory.base() + Layout::kTables, memory.base() + Layout::kSpare);
      if (!unit.on(speed, true, true)) return 2;
      const Picture small = picture(256, 128, !copies);
      const bool came = unit.turn(small, kMostUs);
      if (unit.faults(false) || !came || !check(small, what, true)) return came ? 1 : 2;
      const Picture p = picture(Layout::kWidth, Layout::kHeight, !copies);
      uint64_t sum = 0, slowest = 0;
      for (uint32_t i = 0; i < repeats; i++) {
        const uint64_t from = io.nanoseconds();
        if (!unit.turn(p, kMostUs, &slowest)) { unit.faults(true); return 2; }
        sum += io.nanoseconds() - from;
      }
      const uint32_t faults = unit.faults(true);
      io.note("%s, %u MHz: 2560x1600 takes %llu us, slowest strip %llu us", what, kSpeeds[speed].mhz, sum / repeats / 1000, slowest / 1000);
      if (!check(p, what, true) || faults) return 1;
      if (!unit.off()) return 3;
      unit.untranslate();
    }
    return 0;
  }

  // Pictures that begin one page further each: a table or a remembered address left over from the picture before shows at every pixel.
  int desktop(uint32_t speed)
  {
    memory.place(kPlain); fill(0, Layout::kPictures);
    if (!memory.farReady()) { io.note("the desktop's way: no memory"); return 2; }
    const uint32_t pages = Layout::kWidth * Layout::kHeight * 4 / Layout::kPage, pictures = DeskLayout::kSlots + 2;
    for (uint32_t n = 0; n < pages + pictures; n++) { uint32_t *q = memory.farPage(n); for (uint32_t i = 0; i < Layout::kPage / 4; i++) q[i] = pixel(n * (Layout::kPage / 4) + i); }
    memory.cleanFar(pages + pictures);
    Picture p = picture(Layout::kWidth, Layout::kHeight, true); p.source = 0;
    unit.napFor(kStrip * Layout::kHeight / kSpeeds[speed].mhz);
    unit.waiting = {};
    uint64_t sum = 0, most = 0; uint32_t slot = 0;
    for (uint32_t n = 0; n < pictures + frames; n++) {
      const uint32_t first = n < pictures ? n : pictures - 1;
      if (n < pictures) {
        slot = desk.oldest(); memory.farSlot(slot, first);
        if (!desk.map(slot, &memory, first, pages, [&](uint32_t i) { return memory.farPhysical(first + i); })) return 2;
        blankTarget();
      }
      const uint64_t from = io.nanoseconds();
      if (!desk.turn(slot, p, speed, kMostUs)) { io.note("the desktop's way: stopped at picture %u", n); unit.faults(true); return 2; }
      io.trust();      // no pauses for the log any more: they would be measured
      const uint64_t ns = io.nanoseconds() - from;
      if (n >= pictures) { sum += ns; if (ns > most) most = ns; }
      if ((n < pictures || n + 1 == pictures + frames) && !check(p, n < pictures ? "the desktop's way" : "the desktop's way, at the end", n + 1 >= pictures, first * (Layout::kPage / 4))) return 1;
      if (n + 1 == pictures) { unit.waiting = {}; blankTarget(); }
    }
    io.note("the desktop's way, %u MHz: %u pictures; one takes %llu us (most %llu); asleep %u us a strip, awake %llu us a picture, overslept %u of %u strips", kSpeeds[speed].mhz, frames, sum / frames / 1000,
            most / 1000, unit.napUs, unit.waiting.awakeNs / frames / 1000, unit.waiting.overslept, unit.waiting.strips);
    return 0;
  }
};
}
#endif
