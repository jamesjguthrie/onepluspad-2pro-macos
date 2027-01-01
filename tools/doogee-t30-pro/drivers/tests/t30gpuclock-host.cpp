// SPDX-License-Identifier: BSD-2-Clause-Patent
// c++ -std=c++17 -Wall -Wextra -fsanitize=undefined,address drivers/tests/t30gpuclock-host.cpp -o /tmp/x && /tmp/x
#include "../T30GpuClock.h"
#include <cstdio>
using namespace t30gpuclock;
int main() {
  int bad = 0, n = 0; auto t = [&](bool ok, const char *w) { n++; if (!ok) { bad++; printf("WRONG %s\n", w); } };
  const uint32_t f775 = 1100u << 8 | 124, f825 = 1100u << 8 | 132, f831 = 1100u << 8 | 133;
  t(choose(1003, 850, f775).mhz == 1003, "good chip"); t(choose(1003, 850, 0x21c4c7c).mhz == 1003, "this tablet's word"); t(choose(1003, 850, f825).mhz == 1003, "825 is the edge"); t(choose(1003, 850, f831).mhz == 990, "over the edge");
  t(choose(1003, 850, ~0u).mhz == 990, "all ones"); t(choose(1003, 850, 0).mhz == 990, "no fuse");
  t(choose(1003, 850, 1003u << 8 | 124).mhz == 990, "wrong MHz in the fuse"); t(choose(1003, 850, 1100u << 8 | 10).mhz == 990, "voltage too small to be true");
  t(choose(1100, 900, f775).mhz == 990, "1100 never"); t(choose(5000, 850, f775).mhz == 990, "nonsense"); t(choose(990, 850, 0).mhz == 990, "as today"); t(choose(976, 850, 0).mhz == 976, "976");
  t(choose(990, 843, f775).mhz == 0, "990 too low"); t(choose(1003, 793, f775).mhz == 0, "1003 too low"); t(choose(1003, 800, f775).mhz == 1003, "fuse + 25"); t(choose(991, 850, f775).mhz == 990, "991"); t(choose(500, 850, f775).mhz == 0, "500");
  for (uint32_t m = 0; m < 2000; m++) for (uint32_t mv = 0; mv < 1300; mv += 7) for (uint32_t v = 0; v < 256; v++) {
    const uint32_t r = choose(m, mv, 1100u << 8 | v).mhz; if (r > 1003 || (r == 1003 && (m != 1003 || v * 6250 + 25000 > mv * 1000)) || (r && r <= 990 && r > m)) { t(false, "sweep"); return 1; } }
  t(measuredRight(990, 989) && measuredRight(1003, 1002) && measuredRight(1003, 1003), "right clocks"); t(measuredRight(990, 975), "990 tolerant"); t(!measuredRight(1003, 990) && !measuredRight(1003, 989) && !measuredRight(990, 364) && !measuredRight(1003, 0), "wrong clocks");
  printf("%d checks, %d wrong\n", n, bad); return bad != 0;
}
