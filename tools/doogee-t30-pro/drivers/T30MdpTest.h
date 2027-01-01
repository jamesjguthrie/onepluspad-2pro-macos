// SPDX-License-Identifier: BSD-2-Clause-Patent
// The self-test of the MT6789's picture unit (T30MdpUnit.h), started by hand (sysctl kern.t30_mdp_test, T30Mdp.cpp). It works in a piece of memory of its own and
// has nothing to do with the desktop:
//   1  clock and gates on, look at the registers, off again;
//   2  a small picture, twice, while all signs of its end are watched; then the same with the fourth byte set to 0xff;
//   3  the panel's size, 2560x1600, 100 times: right to the pixel? how long?
//   4  the same as often as a desktop would: every 33 ms for 10 s;  5  one after the other for 10 s: what does the memory traffic do to the rest?
//   6  through the display's address translator with tables of our own: first pages mixed up within the piece, then pages from anywhere;
//   7  the desktop's way (T30MdpDesk.h) with pictures of our own in pages from anywhere, onto the piece: ten pictures in eight slots, then 100 times;
//   8  (T30Mdp.cpp) as the display asks for it: requests with memory as WindowServer's, three buffers in turn;
//   9  enlarging: 1920x1200 to 2560x1600 on the way, by both ways through the chip (T30MdpUnit.h), with a picture of its own (T30MdpRamps.h); then as in stage 8.
// Every pixel of the picture has a value of its own, so that a wrong one tells where it came from; everything around the target holds a pattern,
// 16 MB on either side, so that a write to the wrong place is seen.
#ifndef T30_MDP_TEST_H
#define T30_MDP_TEST_H
#include "T30MdpDesk.h"
#include "T30MdpRamps.h"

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
    const int result = stage == 9 ? enlarged(speed) : stage == 7 ? desktop(speed) : stage == 6 ? translated(speed) : plain(stage, speed);
    unit.napUs = unit.napMost = 0;      // the desktop begins anew
    if (!unit.off()) return 3;      // it may still be at work: our tables stay in place
    unit.untranslate();
    return result;
  }

  // for stage 8: the piece with an empty target; the target against a picture whose first pixel has the number `shift`
  void prepareTarget() { memory.place(kPlain); fill(0, Layout::kPictures); }
  bool checkTarget(const char *what, uint32_t shift) { return check(picture(Layout::kWidth, Layout::kHeight, true), what, true, shift); }
  static constexpr Ramps kRamps = { 1920, 1200, Layout::kWidth, Layout::kHeight };
  uint32_t goodWays = 0;      // bit n: enlarging by way n was right

  // The enlarged picture on the target against kRamps, the pattern around it. The limits are wide enough for any filter without sharpening and for the way to brightness and
  // colour and back; a picture that is a quarter of a pixel off, or strips that do not meet, show in the mean place.
  bool judge(const char *what)
  {
    static constexpr uint32_t kMost[Ramps::kBands] = { 3 * 256, 3 * 256, 7 * 256, 7 * 256, 5 * 256 };
    struct { uint32_t points, most, wrong; int64_t off, sum; uint32_t ramps; } band[Ramps::kBands] = {}; uint32_t edges = 0, edgeWrong = 0; struct { int64_t off; uint32_t points; } strip[8] = {};
    uint32_t wrong = 0, outside = 0, missing = 0, alpha = 0, judged = 0;
    memory.clean(Layout::kTarget, Layout::kArea);
    const uint32_t *page = nullptr; uint32_t have = ~0u;
    auto word = [&](uint32_t at) { if (at / Layout::kPage != have) { have = at / Layout::kPage; page = memory.page(have * Layout::kPage); } return page[at % Layout::kPage / 4]; };
    for (uint32_t i = 0; i < Layout::kArea / 4; i++) {
      const uint32_t x = i / (Layout::kTargetRow / 4), column = i % (Layout::kTargetRow / 4), v = word(Layout::kTarget + i * 4), empty = blank(Layout::kTarget / 4 + i);
      if (x >= kRamps.outWidth || column >= kRamps.outHeight) { if (v != empty && !outside++) io.note("%s: written outside the picture, first at column %u, row %u: %#x", what, column, x, v); continue; }
      if (v == empty) { missing++; continue; }
      alpha += v >> 24 != 0xff;
      int32_t want[3], slope[3]; uint32_t b; bool edge;
      if (!kRamps.want(x, kRamps.outHeight - 1 - column, want, slope, b, edge)) continue;
      if (edge) {      // counted apart: how the chip fills up at the border is not known, and only looks matter there
        bool off = false; for (uint32_t c = 0; c < 3; c++) { const int32_t d = static_cast<int32_t>((v >> c * 8 & 255) << 8) - want[c]; off |= d > static_cast<int32_t>(kMost[b]) || -d > static_cast<int32_t>(kMost[b]); }
        edges++; if (off && edgeWrong++ < 4) io.note("%s: at the border, band %u, x %u, y %u: %#010x", what, b, x, kRamps.outHeight - 1 - column, v);
        continue;
      }
      judged++; band[b].points++; bool bad = false;
      for (uint32_t c = 0; c < 3; c++) {
        const int32_t off = static_cast<int32_t>((v >> c * 8 & 255) << 8) - want[c]; const uint32_t far = static_cast<uint32_t>(off < 0 ? -off : off);
        if (far > band[b].most) band[b].most = far;
        bad |= far > kMost[b];
        band[b].off += off * slope[c]; band[b].sum += far; band[b].ramps += slope[c] != 0;
        if (!b) { strip[x / kStrip].off += off * slope[c]; strip[x / kStrip].points++; }
      }
      if (bad) { band[b].wrong++; if (wrong++ < 6) io.note("%s: band %u, x %u, y %u holds %#010x, expected about %#x %#x %#x", what, b, x, kRamps.outHeight - 1 - column, v, static_cast<uint32_t>(want[2] >> 8), static_cast<uint32_t>(want[1] >> 8), static_cast<uint32_t>(want[0] >> 8)); }
    }
    static constexpr const char *kName[Ramps::kBands] = { "grey along x", "grey along y", "colours along x", "colours along y", "squares" };
    // place: 1/1000 of a source pixel; a ramp has 4 levels = 1024 a pixel
    // the pattern in front of and behind the target
    for (uint32_t start = 0; start < Layout::kPictures; start += 2 * Layout::kArea) {
      memory.clean(start, Layout::kArea);
      for (uint32_t a = start; a < start + Layout::kArea; a += 4) if (const uint32_t v = word(a); v != blank(a / 4) && !outside++) io.note("%s: written at +%#x of the piece: %#x", what, a, v);
    }
    io.note("%s: at the picture's border: %u of %u points wrong; a smooth filter is off by about 128 in the mean along a grey ramp, repeated pixels by 256", what, edgeWrong, edges);
    auto place = [&](uint32_t b) { return band[b].ramps ? band[b].off * 1000 / 1024 / band[b].ramps : 0; };
    for (uint32_t b = 0; b < Ramps::kBands; b++) io.note("%s: %s: %u points, %u wrong, off by at most %u/256 of a level (mean %u), place %lld/1000 of a pixel off", what, kName[b], band[b].points, band[b].wrong, band[b].most, static_cast<uint32_t>(band[b].sum / (band[b].points ? 3ull * band[b].points : 1)),
                                                     static_cast<long long>(place(b)));
    auto at = [&](uint32_t n) { return static_cast<long long>(strip[n].points ? strip[n].off * 1000 / 1024 / strip[n].points : 0); };
    bool placed = true;      // single points tell half a pixel only from the rounding of colours; all together tell it to some thousandths
    for (uint32_t b = 0; b < 4; b++) { const int64_t most = b < 2 ? 150 : 700; placed &= place(b) <= most && place(b) >= -most; }
    for (uint32_t n = 1; n < 5; n++) { const int64_t step = at(n) - at(0); placed &= step <= 60 && step >= -60; }
    io.note("%s: %s: %u points judged, %u wrong, %u pixels never written, %u without a full fourth byte, %u words written elsewhere; the strips' places %lld %lld %lld %lld %lld", what,
            wrong || outside || missing || alpha || !judged || !placed ? "WRONG" : "RIGHT", judged, wrong, missing, alpha, outside, at(0), at(1), at(2), at(3), at(4));
    return !wrong && !outside && !missing && !alpha && placed && judged > 900000;
  }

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
  int enlarged(uint32_t speed)
  {
    static constexpr uint32_t kRow = kRamps.width * 4;
    memory.place(kPlain); fill(0, Layout::kPictures);
    for (uint32_t at = 0; at < kRow * kRamps.height; at += 4) memory.put(Layout::kSource + at, kRamps.pixel(at % kRow / 4, at / kRow));
    memory.clean(Layout::kSource, kRow * kRamps.height);
    Picture p = { memory.base() + Layout::kSource, memory.base() + Layout::kTarget, kRamps.width, kRamps.height, kRow, Layout::kTargetRow, true, kRamps.outWidth, kRamps.outHeight };
    const uint32_t before = unit.way; goodWays = 0; unit.assumeSign(); bool failed = false;
    for (uint32_t way = 0; way < kWays; way++) {
      const char *what = kWayNames[way];
      unit.way = way; fill(0, Layout::kSource);      // each way with everything around the target as it was
      if (!unit.on(speed, false, false, true)) { failed = true; if (unit.leftOn) return 3; continue; }
      uint64_t slowest = 0, sum = 0; bool came = unit.turn(p, kMostUs, &slowest);
      if (!came) { io.note("enlarged, %s: did not end", what); unit.giveUp(); }
      const bool right = judge(what) && came;
      for (uint32_t n = 0; right && came && n < frames; n++) {
        if (n + 1 == frames) blankTarget();      // the last one is judged: not the first one's pixels
        const uint64_t from = io.nanoseconds();
        came = unit.turn(p, kMostUs, &slowest); sum += io.nanoseconds() - from;
        if (!came) { io.note("enlarged, %s: stopped at picture %u", what, n + 1); unit.giveUp(); }
      }
      if (right && came) {
        io.note("enlarged, %s, %u MHz: %u pictures; one takes %llu us, slowest strip %llu us", what, kSpeeds[speed].mhz, frames, static_cast<unsigned long long>(sum / frames / 1000), static_cast<unsigned long long>(slowest / 1000));
        if (judge(what)) goodWays |= 1u << way;
      }
      if (!unit.off()) return 3;      // it did not stop
    }
    unit.way = goodWays & 1u << kLong ? kLong : goodWays ? static_cast<uint32_t>(kShort) : before;
    fill(Layout::kSource, Layout::kSource + Layout::kArea); blankTarget();
    return goodWays ? 0 : failed ? 2 : 1;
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
