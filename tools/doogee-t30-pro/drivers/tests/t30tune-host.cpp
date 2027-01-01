// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30MaliTune.h on the host:  clang++ -std=c++20 -O1 -fsanitize=address,undefined -Wall -Wextra -o /tmp/t30tune drivers/tests/t30tune-host.cpp && /tmp/t30tune
#include "../T30MaliTune.h"
#include <cstdio>
#include <cstring>
#include <initializer_list>
static int bad;
#define CHECK(c) do { if (!(c)) { printf("  WRONG: %s (line %d)\n", #c, __LINE__); bad++; } } while (0)
struct Gpu { uint32_t r[4] = {0, 0, 0x10, 0x0f000000}; unsigned writes = 0; uint32_t read(uint32_t o) { return r[(o - 0xf00) / 4]; } void write(uint32_t o, uint32_t v) { r[(o - 0xf00) / 4] = o == 0xf08 ? v & 0xff : v; writes++; } };
int main()
{
  using T = T30MaliTuneT<Gpu>; char t[160];
  { Gpu g; T u; u.apply(g); CHECK(!g.writes && !u.pending); u.print(t); CHECK(!strcmp(t, "f00 0>0, f04 0>0, f08 10>10, f0c f000000>f000000")); }
  { Gpu g; T u; CHECK(u.parse("f0c=0") && u.pending); u.print(t); CHECK(strstr(t, "(pending)")); u.apply(g); CHECK(g.writes == 1 && g.r[3] == 0 && !u.pending); u.print(t); CHECK(!strcmp(t, "f00 0>0, f04 0>0, f08 10>10, f0c f000000>0*"));
    Gpu h; CHECK(u.parse("f08=FFFFFFFF")); u.apply(h); CHECK(h.writes == 2 && u.now[2] == 0xff); CHECK(u.parse("f0c=-")); Gpu k; u.apply(k); CHECK(k.writes == 1 && k.r[3] == 0x0f000000); CHECK(u.parse("-")); Gpu l; u.apply(l); CHECK(!l.writes); }
  { T u; for (const char *s : {"", "f", "f0", "f0c", "f0c=", "f0c=123456789", "f0c=12x", "f10=1", "00c=1", "f0c=--", "--", "f0c =1", "=1", "f0c=-1"}) { CHECK(!u.parse(s)); CHECK(!u.pending); } }
  { T u; for (unsigned i = 0; i < 4; i++) { u.found[i] = u.now[i] = ~0u; u.set[i] = true; } u.pending = true; u.print(t); CHECK(strlen(t) < 128); printf("longest: %zu\n", strlen(t)); }
  CHECK(T30Peek::allowed(0x10000010) && T30Peek::allowed(0x10219ffc) && !T30Peek::allowed(0x10219002) && !T30Peek::allowed(0x10226000) && !T30Peek::allowed(0) && !T30Peek::allowed(0x1010000010ull) && !T30Peek::allowed(0x13000000));
  printf("%s\n", bad ? "FAILED" : "all right"); return bad != 0;
}
