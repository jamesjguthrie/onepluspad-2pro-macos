// SPDX-License-Identifier: BSD-2-Clause-Patent
// The GPU counters on the host: T30MaliPerf.h against a simulated GPU that counts, dumps through its cache and needs the registers set
// as the real one does (panfrost's order). Three broken GPUs must be noticed. Writes a log file for the evaluation script's own test.
//   clang++ -std=c++20 -O2 -Wall -Wextra -o /tmp/t30perf drivers/tests/t30perf-host.cpp && /tmp/t30perf [LOG]
#include "../T30MaliPerf.h"
#include <cstdio>
#include <cstring>
#include <vector>
static int bad;
#define CHECK(c) do { if (!(c)) { printf("  WRONG: %s (line %d)\n", #c, __LINE__); bad++; } } while (0)

enum Fault { None, NoSample, NoClean, WrongSpace };
struct Gpu {
  Fault fault = None;
  uint64_t va = 0x2000000; unsigned as = 3;      // where the dump buffer is
  uint32_t reg[64] = {}, raw = 0, live[8][64] = {}, cache[8][64] = {}, memory[8][64] = {};
  uint32_t present = 0x5; bool dirty = false; unsigned waits = 0, writes = 0;
  uint32_t read(uint32_t o) { return o == 0x20 ? raw : reg[o / 4]; }
  bool on() const { return (reg[0x68 / 4] & 15) == 1; }
  void write(uint32_t o, uint32_t v)
  {
    writes++;
    if (o == 0x24) { raw &= ~v; return; }
    if (o == 0x68 && (v & 15) == 1) CHECK((reg[0x68 / 4] & 15) == 0 && reg[0x60 / 4] && reg[0x6c / 4] && reg[0x70 / 4] && reg[0x74 / 4] && reg[0x7c / 4]);      // all set before it starts
    reg[o / 4] = v;
    if (o != 0x30) return;
    if (v == 3) memset(live, 0, sizeof live);
    if (v == 4 && fault != NoSample && on()) {
      const uint64_t to = uint64_t(reg[0x64 / 4]) << 32 | reg[0x60 / 4];
      if (to == va && (reg[0x68 / 4] >> 4 & 15) == as) {
        const uint32_t enable[8] = {reg[0x6c / 4], reg[0x74 / 4], reg[0x7c / 4], reg[0x70 / 4], reg[0x70 / 4], reg[0x70 / 4], 0, 0};
        for (unsigned b = 0; b < 6; b++) {
          if (b >= 3 && !(present >> (b - 3) & 1)) continue;      // the hole: not written
          memcpy(cache[b], live[b], sizeof cache[b]); cache[b][2] = enable[b];
        }
        dirty = true;
      }
      memset(live, 0, sizeof live); raw |= 1u << 16;
    }
    if (v == 7 && fault != NoClean) {
      if (dirty) for (unsigned b = 0; b < 6; b++) if (b < 3 || (present >> (b - 3) & 1)) memcpy(memory[b], cache[b], sizeof memory[b]);
      dirty = false; raw |= 1u << 17;
    }
  }
  bool wait(uint32_t o, uint32_t mask, uint32_t want, uint32_t) { waits++; return (read(o) & mask) == want; }
  void work(uint32_t n) { for (unsigned b = 0; b < 6; b++) for (unsigned w = 4; w < 64; w++) live[b][w] += n * (b * 100 + w); }
};
using Unit = T30MaliPerfUnit<Gpu>;

static T30MaliPerfLog fresh(std::vector<T30MaliPerfRecord> &store)
{
  T30MaliPerfLog l; store.assign(kT30PerfRecords, {}); l.ring = store.data(); CHECK(l.layout(0x1, 0x5)); return l;
}
static bool chain(Gpu &g, T30MaliPerfLog &l, uint64_t n, uint32_t work)
{
  Unit::clear(g); g.work(work);
  auto *dump = reinterpret_cast<volatile uint32_t *>(g.memory);
  l.mark(dump);
  if (!Unit::sample(g, g.va)) { l.head.failures++; return false; }
  T30MaliPerfRecord *r = l.next();
  r->fence = n; r->jc = 0x1000 + 64 * n; r->startNs = 1000000 * n; r->endNs = 1000000 * n + 1000 * work; r->startCycles = 0; r->endCycles = 800ull * work;
  r->pid = 77; r->slot = n & 1; r->ok = 1; l.take(r, dump); return true;
}

int main(int argc, char **argv)
{
  std::vector<T30MaliPerfRecord> store;
  {
    T30MaliPerfLog l; CHECK(l.layout(0x1, 0x5)); CHECK(l.head.l2Blocks == 1 && l.head.coreBlocks == 3 && l.head.blocks == 6);
    CHECK(l.layout(0x301, 0x3) && l.head.blocks == 8); CHECK(!l.layout(0x301, 0x5)); CHECK(!l.layout(0xf01, 0xff));
    static_assert(sizeof(T30MaliPerfHeader) == 56 && sizeof(T30MaliPerfRecord) == 64 + 2048);
  }
  {      // each chain's own counts, whatever ran uncounted before
    Gpu g; T30MaliPerfLog l = fresh(store); Unit::arm(g, g.va, g.as); g.work(999);
    for (unsigned n = 1; n <= 5; n++) CHECK(chain(g, l, n, n * 10));
    CHECK(l.head.total == 5 && !l.head.failures && !g.raw);
    for (unsigned n = 1; n <= 5; n++) {
      const T30MaliPerfRecord &r = store[n - 1];
      CHECK(r.fence == n && r.written == 0b101111 && r.words[0][2] == ~0u && r.words[4][2] == kT30PerfMark);
      for (unsigned b = 0; b < 6; b++) for (unsigned w = 4; w < 64; w++) CHECK(r.words[b][w] == (b == 4 ? 0 : n * 10 * (b * 100 + w)));
    }
    std::vector<unsigned char> file; auto out = [&](const void *p, size_t n) { file.insert(file.end(), (const unsigned char *)p, (const unsigned char *)p + n); return 0; };
    CHECK(l.read(out) == 0 && file.size() == 56 + 5 * sizeof(T30MaliPerfRecord));
    if (argc > 1) { FILE *f = fopen(argv[1], "wb"); if (!f || fwrite(file.data(), 1, file.size(), f) != file.size()) bad++; if (f) fclose(f); }
    CHECK(l.read([](const void *, size_t) { return 14; }) == 14);      // an error ends it
    Unit::off(g); CHECK(!g.on() && !g.reg[0x6c / 4] && !g.reg[0x70 / 4] && !g.reg[0x74 / 4] && !g.reg[0x7c / 4]);
  }
  {      // more chains than records: the newest stay, oldest first
    Gpu g; T30MaliPerfLog l = fresh(store); Unit::arm(g, g.va, g.as);
    for (unsigned n = 1; n <= kT30PerfRecords + 7; n++) chain(g, l, n, 1);
    uint64_t want = 8; unsigned seen = 0; bool first = true;
    l.read([&](const void *p, size_t) { if (first) { first = false; CHECK(((const T30MaliPerfHeader *)p)->count == kT30PerfRecords); return 0; } CHECK(((const T30MaliPerfRecord *)p)->fence == want); want++; seen++; return 0; });
    CHECK(seen == kT30PerfRecords && want == kT30PerfRecords + 8);
  }
  for (Fault f : {NoSample, NoClean}) {      // a GPU that never answers: reported, no record
    Gpu g; g.fault = f; T30MaliPerfLog l = fresh(store); Unit::arm(g, g.va, g.as); CHECK(!chain(g, l, 1, 5)); CHECK(l.head.failures == 1 && l.head.total == 0);
  }
  {      // a dump that lands nowhere: complete for the GPU, but the marks show it
    Gpu g; T30MaliPerfLog l = fresh(store); Unit::arm(g, g.va, g.as + 1); CHECK(chain(g, l, 1, 5)); CHECK(store[0].written == 0);
  }
  printf("%s\n", bad ? "FAILED" : "t30perf: all checks passed"); return bad != 0;
}
