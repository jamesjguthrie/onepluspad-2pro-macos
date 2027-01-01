// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30mdp-host.cpp   the picture unit's driver logic and self-test (drivers/T30MdpUnit.h, T30MdpTest.h) against the model, with one fault at a time.
// clang++ -std=c++20 -O2 -Wall -Wextra -o t30mdp-host t30mdp-host.cpp && ./t30mdp-host
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>
#include "../T30MdpModel.h"
using namespace t30mdp;

struct Memory {
  static constexpr uint32_t kBase = 0xb3400000; static constexpr uint64_t kOther = 0x1c0000000ull;      // the second beyond 4 GB
  std::vector<uint32_t> piece = std::vector<uint32_t>(Layout::kReserved / 4), seen = piece, other = std::vector<uint32_t>(2 * Layout::kArea / 4); Place now = kPlain;
  uint32_t base() const { return kBase; }
  bool place(Place p) { now = p; return true; }
  static bool picture(uint32_t at) { return at < Layout::kPictures && at / Layout::kArea & 1; }
  static uint32_t mixed(uint32_t at) { const uint32_t n = Layout::kArea / Layout::kPage; return at / Layout::kArea * Layout::kArea + (at % Layout::kArea / Layout::kPage * 1237 + 77) % n * Layout::kPage; }
  static uint32_t elsewhere(uint32_t at) { return at / Layout::kArea / 2 * Layout::kArea + mixed(at) % Layout::kArea; }
  uint32_t *plainPage(uint32_t at) { return &piece[at / 4]; }
  uint32_t *page(uint32_t at) { return !picture(at) || now == kPlain ? &piece[at / 4] : now == kMixed ? &piece[mixed(at) / 4] : &other[elsewhere(at) / 4]; }
  uint64_t physical(uint32_t at) const { return !picture(at) || now == kPlain ? kBase + at : now == kMixed ? kBase + mixed(at) : kOther + elsewhere(at); }
  // the tables: the unit sees only what was cleaned
  void clean(uint32_t from, uint32_t size) { if (from + size > Layout::kTables) for (uint32_t i = (from > Layout::kTables ? from : static_cast<uint32_t>(Layout::kTables)) / 4; i < (from + size) / 4; i++) seen[i] = piece[i]; }
  void cleanTables() { clean(Layout::kTables, Layout::kReserved - Layout::kTables); }
  // the desktop's pictures: pages from anywhere, also beyond 8 GB
  static uint32_t spot(uint32_t n) { return (n * 1237 + 77) % (2 * Layout::kArea / Layout::kPage); }
  uint32_t slots[DeskLayout::kSlots] = {};
  bool farReady() { return true; } void cleanFar(uint32_t) {}
  uint32_t *farPage(uint32_t n) { return &other[spot(n) * (Layout::kPage / 4)]; }
  uint64_t farPhysical(uint32_t n) const { return (n % 3 ? kOther : kOther + 0x80000000ull) + uint64_t(spot(n)) * Layout::kPage; }
  void farSlot(uint32_t slot, uint32_t first) { slots[slot] = first; }
  uint32_t *deskPage(uint32_t slot, uint32_t page, uint64_t pa) { return pa == farPhysical(slots[slot] + page) ? farPage(slots[slot] + page) : nullptr; }
  uint32_t *panelPage(uint32_t) { return nullptr; }
  void put(uint32_t at, uint32_t v) { piece[at / 4] = v; } uint32_t get(uint32_t at) { return seen.at(at / 4); }
};
static const char *const kFaults[] = { "none", "display-off", "clock-stuck", "gates-stuck", "ports-stuck", "reset-reader", "reset-writer", "never-ends", "never-ends-later", "no-signs", "only-writer-state", "early-signs", "pixel", "stray", "dead-translator", "copy-breaks", "clock-gated", "slow-registers", "slow-emulator", "late-pixels", "no-flush", "sleeps-long", "kept-waiting",
                                       "short-way-dead", "long-way-dead", "wrong-step", "half-pixel", "no-cut", "half-down", "way-stays-shut", "scaler-gates", "hangs-for-good", "short-way-dies-later", "forced-scaler", "enlarged-stray", "enlarged-once" };
struct Io {
  std::map<uint32_t, uint32_t> r; std::map<uint32_t, uint64_t> tlb; Memory &memory; Model<Io, Memory> model; int fault; bool quiet; uint64_t now = 1000, due = 0, early = 0; uint32_t broken = 0, strips = 0; bool pending = false, dead = false;
  Io(Memory &m, int f, bool q) : memory(m), model(*this, m), fault(f), quiet(q)
  {
    r[kSpm + 0x16c] = r[kSpm + 0x170] = is("display-off") ? 0 : kDisplay; r[kTop + 0x20] = 0x01010a07 | (is("clock-gated") ? kMuxGated : 0); r[kSys + 0x100] = 0xffff; r[kReaderPort] = r[kWriterPort] = 1; model.deadTranslator = is("dead-translator"); model.asSeen = !is("only-writer-state") && !is("no-signs") && !is("early-signs") && !is("late-pixels"); r[kWriter + 0x1c] = 7;
    r[kIommu] = 4; r[kIommu + 0x110] = 0x1000;
  }
  bool is(const char *n) const { return !strcmp(kFaults[fault], n); }
  uint32_t &reg(uint32_t at) { return r[at]; }
  uint64_t remembered(uint32_t page, uint64_t pa) { return tlb.emplace(page, pa).first->second; }      // until it is told to forget
  void bad(const char *w, uint32_t n) { if (broken++ < 5) printf("  RULE BROKEN: %s (%#x)\n", w, n); }
  void check(uint32_t at)
  {
    if (at < kSys || at >= kSharp + 0x1000) return;
    if (is("slow-registers")) pass(1500);      // each access takes that much longer
    if (!(r[kSpm + 0x16c] & kDisplay)) bad("touched while the domain is off", at);
    if (r[kTop + 0x20] & kMuxGated) bad("touched without its clock", at);
    if (at >= kMutex && r[kSys + 0x100] & kClocks) bad("a part touched while its gate is shut", at);
    static constexpr struct { uint32_t part, gate; } own[] = { { kSharp, 1 }, { kScaler0, 9 }, { kTone, 10 }, { kScaler1, 13 }, { kContrast, 15 } };
    for (auto &o : own) if ((at & ~0xfffu) == o.part && r[kSys + 0x100] >> o.gate & 1) bad("a block touched while its gate is shut", at);
  }
  void pass(uint64_t ns)
  {
    now += ns;
    if (pending && early && now >= early) { model.signs(); early = 0; }
    if (pending && now >= due) {
      pending = false;
      if (!is("early-signs") && !is("late-pixels")) model.signs();
      if (is("enlarged-once") && r[kStart + 0x10] != 0x81 && r[kWriter + 0x2c] < 0x10000 && enlargedStrips++ % 5) return;      // from the second picture on the first strip writes nothing
      model.end();
      if (is("enlarged-stray") && r[kStart + 0x10] == 0x2b5) memory.piece[Layout::kArea / 8] ^= 0x100u << (enlargedStrips++ % 20);
      if (is("no-signs") || is("only-writer-state")) { r[kWriter + 0x1c] = 0; r[kMutex + 4] = 0; if (is("no-signs")) { r[kWriter + 0xd0] = 0; r[kReader + 0x408] = 0x8000; } }
      if (is("pixel") && strips == 9) *memory.page(Layout::kTarget + 0x5000) ^= 1;
      if (is("stray") && strips == 9) memory.piece[Layout::kArea / 2] ^= 1;
      if (is("copy-breaks") && r[kWriter] >> 16 & 1) *memory.page(Layout::kTarget) ^= 0xff000000u;
    }
  }
  uint32_t read(uint32_t at) { check(at); pass(200); uint32_t v = r[at]; if ((is("reset-reader") || (is("hangs-for-good") && stuck)) && at == kReader + 0x408) v = 0; if (is("reset-writer") && at == kWriter + 0x14) v = 0; return v; }
  void write(uint32_t at, uint32_t v)
  {
    check(at); pass(50); const uint32_t old = r[at];
    if (is("clock-stuck") && (at == kTop + 0x24 || at == kTop + 0x28)) return;
    if (is("gates-stuck") && at == kSys + 0x108) return;
    if (is("ports-stuck") && at == kWriterPort) return;
    const uint32_t part = at & ~0xfffu, in = at & 0xfff; const bool scaler = part == kScaler0 || part == kScaler1;
    if (is("scaler-gates") && at == kSys + 0x108) v &= kClocks;
    if (is("way-stays-shut") && (at == kSys + 0xf28 || at == kSys + 0xf34)) return;
    if (is("wrong-step") && scaler && in == 0x18) v += 64;
    if (is("half-pixel") && scaler && (in == 0x24 || in == 0x34)) v ^= 0x4000;
    if (is("half-down") && scaler && in == 0x2c) v ^= 0x4000;
    if (is("no-cut") && scaler && in == 0x8) v &= ~(1u << 11);
    if (pending && at >= kReader && at < kSharp + 0x1000 && !(scaler && in == 0x44) && at != kWriter + 0x7c && at != kReader && at != kReader + 8 && at != kWriter + 0x10) bad("a register written while the unit runs", at);
    if (pending && (at == kReader + 8 || at == kWriter + 0x10) && v) { pending = false; }      // a reset ends it
    r[at] = v;
    if (at == kIommu + 0x20 && v == 2 && r[kIommu + 0x2c] == 3 && !is("no-flush")) tlb.clear();
    if (model.written(at, v, old)) {
      strips++; const uint32_t size = r[kWriter + 0x78]; const uint64_t ns = uint64_t(size & 0xffff) * (size >> 16) * 1000 / 594;
      if (is("never-ends") || (is("never-ends-later") && strips > 12)) return;
      if (is("hangs-for-good") && r[kStart + 0x10] == 0x2b5 && ++enlargedStrips > 2) { stuck = true; return; }
      if (is("short-way-dies-later") && r[kStart + 0x10] == 0xc1 && ++enlargedStrips > 7) return;
      if ((is("short-way-dead") && r[kStart + 0x10] == 0xc1) || (is("long-way-dead") && r[kStart + 0x10] == 0x2b5)) return;
      pending = true; due = now + ns; early = is("early-signs") ? now + ns / 2 : is("late-pixels") ? due - 8000 : 0;
      if (is("slow-emulator")) pass(6000000);      // as the driver's own model: all done before the start's write returns
    }
  }
  uint32_t asked = 0, enlargedStrips = 0; bool stuck = false;
  uint64_t nanoseconds() { if (is("kept-waiting") && pending && ++asked % 401 == 400) pass(300000000); pass(30); return now; }      // now and then the thread does not run for 300 ms
  void delay(uint32_t us) { pass(uint64_t(us) * 1000); }
  void nap(uint32_t us) { pass(uint64_t(us) * 1000 + (is("sleeps-long") ? 900000 : 40000)); }
  void rest(uint32_t ms) { pass(uint64_t(ms) * 1000000); }
  void extras(uint32_t open) { if (is("forced-scaler")) for (const uint32_t at : { kScaler0 + 0x18u, kScaler1 + 0x18u }) if (const uint32_t gate = gateOf(at); !gate || open & gate) write(at, 0x6000); }
  void trust() {}
  void settle(const char *f, ...) __printflike(2, 3) { va_list a; va_start(a, f); say(f, a); va_end(a); }
  void note(const char *f, ...) __printflike(2, 3) { va_list a; va_start(a, f); say(f, a); va_end(a); }
  void say(const char *f, va_list a) { if (quiet) return; printf("  "); vprintf(f, a); printf("\n"); }
};

int main(int argc, char **argv)
{
  // for each fault the results of the stages 1, 2, 3, 6, 7 and 9; -1 = any; the good ways for enlarging
  struct Case { const char *fault; int want[6]; uint32_t ways = 3; } const cases[] = {
    { "none", { 0, 0, 0, 0, 0, 0 } }, { "clock-gated", { 0, 0, 0, 0, 0, 0 } }, { "slow-registers", { 0, 0, 0, 0, 0, 0 } }, { "slow-emulator", { 0, 0, 0, 0, 0, 0 } }, { "late-pixels", { 0, 0, 0, 0, -1, -1 }, 0 }, { "display-off", { 2, 2, 2, 2, 2, 2 }, 0 }, { "clock-stuck", { 2, 2, 2, 2, 2, 2 }, 0 }, { "gates-stuck", { 2, 2, 2, 2, 2, 2 }, 0 }, { "ports-stuck", { 2, 2, 2, 2, 2, 2 }, 0 }, { "reset-reader", { 2, 2, 2, 2, 2, 2 }, 0 },
    { "reset-writer", { 2, 2, 2, 2, 2, 2 }, 0 }, { "never-ends", { 0, 2, 2, 2, 2, -1 }, 0 }, { "never-ends-later", { 0, 0, 2, 2, 2, -1 }, 0 }, { "no-signs", { 0, 2, 2, 2, 2, -1 }, 0 }, { "only-writer-state", { 0, 0, 0, 0, 0, -1 }, 0 }, { "early-signs", { 0, 2, 2, 2, -1, -1 }, 0 },
    { "pixel", { 0, 0, 1, -1, -1, 0 } }, { "stray", { 0, 0, 1, -1, -1, 0 } }, { "dead-translator", { 0, 0, 0, 1, 1, 0 } }, { "copy-breaks", { 0, 0, 0, 0, 0, 0 } }, { "no-flush", { 0, 0, 0, -1, 1, 0 } }, { "sleeps-long", { 0, 0, 0, 0, 0, 0 } }, { "kept-waiting", { 0, 0, 0, 0, 0, 0 } },
    { "short-way-dead", { 0, 0, 0, 0, 0, 0 }, 1 }, { "long-way-dead", { 0, 0, 0, 0, 0, 0 }, 2 }, { "wrong-step", { 0, 0, 0, 0, 0, 1 }, 0 }, { "half-pixel", { 0, 0, 0, 0, 0, 1 }, 0 }, { "no-cut", { 0, 0, 0, 0, 0, 1 }, 0 },
    { "half-down", { 0, 0, 0, 0, 0, 1 }, 0 }, { "way-stays-shut", { 0, 0, 0, 0, 0, -1 }, 0 }, { "scaler-gates", { 0, 0, 0, 0, 0, 2 }, 0 },
    { "hangs-for-good", { 0, 0, 0, 0, 0, 3 }, 0 }, { "short-way-dies-later", { 0, 0, 0, 0, 0, 0 }, 1 }, { "forced-scaler", { 0, 0, 0, 0, 0, 0 } },
    { "enlarged-stray", { 0, 0, 0, 0, 0, 0 }, 2 }, { "enlarged-once", { 0, 0, 0, 0, 0, 1 }, 0 } };
  int failed = 0;
  for (auto &c : cases) {
    if (argc > 1 && strcmp(argv[1], c.fault)) continue;
    int f = 0; while (strcmp(kFaults[f], c.fault)) f++;
    static Memory memory; memory.now = kPlain; Io io(memory, f, argc < 2); const auto before = io.r;
    Unit<Io> unit(io); Desk<Io, Memory> desk(io, memory, unit); Test<Io, Memory> test(io, memory, unit, desk); test.frames = 4; test.repeats = 2;
    printf("%-18s", c.fault); if (argc > 1) printf("\n");
    bool good = true; const int stages[6] = { 1, 2, 3, 6, 7, 9 }; int got[6];
    for (int i = 0; i < 6; i++) { got[i] = test.run(stages[i], 3); good &= c.want[i] < 0 || got[i] == c.want[i]; }
    // a plain picture after the enlarged ones, whatever became of them
    const bool on = io.is("hangs-for-good"); const int plainAfter = test.run(3, 3); if (on != unit.leftOn) { printf(" LEFT ON: %d;", unit.leftOn); good = false; }
    if (c.want[2] == 0 && !on && plainAfter) { printf(" PLAIN AFTER ENLARGING: %d;", plainAfter); good = false; }
    if (c.want[5] >= 0 && c.want[5] < 2 && test.goodWays != c.ways) good = false;
    for (uint32_t at : { static_cast<uint32_t>(kTop + 0x20), static_cast<uint32_t>(kSys + 0x100), static_cast<uint32_t>(kReaderPort), static_cast<uint32_t>(kWriterPort), static_cast<uint32_t>(kIommu), static_cast<uint32_t>(kIommu + 0x110), static_cast<uint32_t>(kIommu + 0x120) }) {
      auto b = before.find(at); const uint32_t was = b == before.end() ? 0 : b->second;
      if (io.r[at] != was && !unit.leftOn) { printf(" NOT AS BEFORE: %#x is %#x, was %#x;", at, io.r[at], was); good = false; }
    }
    if (!io.is("dead-translator") && !io.is("no-flush") && !io.is("way-stays-shut") ? io.broken : !io.broken) good = false;      // in these two a broken rule is what has to be seen
    printf(" stages 1 2 3 6 7 9: %d %d %d %d %d %d, ways %u, %u strips, %s, a picture %u us, copies %d: %s\n", got[0], got[1], got[2], got[3], got[4], got[5], test.goodWays, io.strips, Unit<Io>::signName(unit.sign), test.frameUs, test.copies, good ? "as it should be" : "WRONG");
    failed += !good;
  }
  printf(failed ? "%d FAILED\n" : "ALL GOOD\n", failed);
  return failed != 0;
}
