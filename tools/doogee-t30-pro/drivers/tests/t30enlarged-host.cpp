// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30enlarged-host.cpp   the display driver's look at an enlarged frame (gop/NativeGopDisplay/T30Enlarged.h): right pictures of every kind must pass, wrong ones be seen.
// clang++ -std=c++20 -O2 -Wall -Wextra -o t30enlarged-host t30enlarged-host.cpp && ./t30enlarged-host
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <vector>
#include "../gop/NativeGopDisplay/T30Enlarged.h"
constexpr int W = 1920, H = 1200, OW = 2560, OH = 1600;
using Image = std::vector<uint32_t>;
static double cubic(double t) { t = fabs(t); return t < 1 ? 1.5 * t * t * t - 2.5 * t * t + 1 : t < 2 ? -.5 * t * t * t + 2.5 * t * t - 4 * t + 2 : 0; }
// Catmull-Rom, a sharp filter as the unit's may be; colours at half the width first; off: a place error in source pixels
static Image enlarge(const Image &s, double off)
{
  std::vector<float> a(W * H * 3), b(OW * H * 3); Image o(OW * OH);
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { const uint32_t v = s[y * W + x], v2 = s[y * W + (x ^ 1)]; const float g = float(v >> 8 & 255), r = float((v >> 16 & 255) + (v2 >> 16 & 255)) / 2, bl = float((v & 255) + (v2 & 255)) / 2; a[(y * W + x) * 3] = bl; a[(y * W + x) * 3 + 1] = g; a[(y * W + x) * 3 + 2] = r; }
  for (int y = 0; y < H; y++) for (int x = 0; x < OW; x++) { const double p = (x + .5) * .75 - .5 + off; const int f = int(floor(p)); for (int c = 0; c < 3; c++) { double v = 0; for (int k = -1; k < 3; k++) { int q = f + k; q = q < 0 ? 0 : q >= W ? W - 1 : q; v += cubic(p - f - k) * a[(y * W + q) * 3 + c]; } b[(y * OW + x) * 3 + c] = float(v); } }
  for (int y = 0; y < OH; y++) { const double p = (y + .5) * .75 - .5 + off; const int f = int(floor(p)); double w[4]; int q[4]; for (int k = 0; k < 4; k++) { w[k] = cubic(p - f - (k - 1)); q[k] = f + k - 1; q[k] = q[k] < 0 ? 0 : q[k] >= H ? H - 1 : q[k]; }
    for (int x = 0; x < OW; x++) { uint32_t v = 0xff000000; for (int c = 0; c < 3; c++) { double t = 1; for (int k = 0; k < 4; k++) t += w[k] * b[(q[k] * OW + x) * 3 + c]; int i = int(lround(t)); i = i < 0 ? 0 : i > 255 ? 255 : i; v |= uint32_t(i) << c * 8; } o[y * OW + x] = v; } }      // + 1: off by a level everywhere
  return o;
}
int main()
{
  auto make = [](std::function<uint32_t(int, int)> f) { Image s(W * H); for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) s[y * W + x] = f(x, y) | 0xff000000; return s; };
  srand(1);
  auto desk = [](int x, int y) -> uint32_t { if (y < 24) return 0xe8e8ea; if (x > 300 && x < 1400 && y > 200 && y < 900) return x < 620 ? 0xd8dde6 : y % 40 < 14 && x % 11 < 7 && x > 700 ? uint32_t(rand()) & 0x3f3f3f : 0xffffff; return uint32_t((x / 16 + 40) << 16 | (y / 12 + 60) << 8 | (200 - x / 24)); };
  const struct { const char *name; Image s; int least; } pictures[] = { { "desktop", make(desk), 1500 }, { "one colour", make([](int, int) { return 0x336699u; }), 3500 }, { "photo", make([](int x, int y) { return y > 1000 && x < 700 ? 0x203040u : uint32_t(int(128 + 90 * sin(x * .11) * cos(y * .09)) << 16 | int(128 + 90 * sin(x * .07 + y * .13)) << 8 | int(128 + 90 * cos(y * .1))); }), 60 }, { "text all over", make([](int, int) { return rand() & 1 ? 0u : 0xffffffu; }), 0 } };
  const gopscale::BaseGeometry g = { { 0, 0, W, H }, { 0, 0, OW, OH } };
  int failed = 0;
  for (auto &p : pictures) {
    const Image right = enlarge(p.s, 0);
    auto look = [&](const char *what, const Image &o, int want) {      // want: 0 passes, 1 has to be seen, -1 cannot be judged
      const auto f = t30enlarged::compare(g, OW, OH, [&](int32_t x, int32_t y) { return p.s[size_t(y) * W + x]; }, [&](int32_t x, int32_t y) { return o[size_t(y) * OW + x]; });
      const int got = f.wrong > t30enlarged::kAllowed ? 1 : f.usable < t30enlarged::kEnough ? -1 : 0; const bool good = got == want && int(f.usable) >= p.least; failed += !good;
      printf("%-14s %-28s %4u usable, %4u wrong: %s%s\n", p.name, what, f.usable, f.wrong, got < 0 ? "not judged" : got ? "WRONG PICTURE" : "passes", good ? "" : "   <-- NOT AS IT SHOULD BE");
    };
    const bool text = !p.least, few = !strcmp(p.name, "photo"), flat = !strcmp(p.name, "one colour");
    look("right", right, text || few ? -1 : 0);
    look("an eighth of a pixel off", enlarge(p.s, .125), text || few ? -1 : 0);
    Image o = right; for (int y = 0; y < OH; y++) for (int x = 1024; x < 1536; x++) o[size_t(y) * OW + x] = 0; look("a strip never written", o, text || few ? -1 : 1); o.assign(o.size(), 0); look("nothing written", o, text ? -1 : 1);
    o = right; for (int y = 0; y < OH; y++) for (int x = 0; x < OW; x++) o[size_t(y) * OW + x] = (right[size_t(y) * OW + x] & 0xff00ff00) | (right[size_t(y) * OW + x] & 255) << 16 | (right[size_t(y) * OW + x] >> 16 & 255); look("red and blue exchanged", o, text ? -1 : 1);
    o = right; for (int y = 0; y < OH; y++) for (int x = 0; x < OW; x++) o[size_t(y) * OW + x] = right[size_t(y) * OW + (x + 100) % OW]; if (!few) look("100 pixels to the side", o, text ? -1 : flat ? 0 : 1);
    o = right; for (int y = 0; y < OH; y++) for (int x = 0; x < OW; x++) o[size_t(y) * OW + x] = x < W && y < H ? p.s[size_t(y) * W + x] : 0; look("not enlarged, in the corner", o, text ? -1 : 1);
  }
  printf(failed ? "%d FAILED\n" : "ALL GOOD\n", failed);
  return failed != 0;
}
