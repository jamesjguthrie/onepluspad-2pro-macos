// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30vsync-host.cpp   host test of what the panel's own refresh tick needs from GopRefresh.h: the period's fixed-point forms, the interrupt's gate, the period tracker
// at 58.70 Hz against its nominal value, and the timer's grid (machdep.t30_vsync=0).   c++ -std=c++20 -I drivers/gop/NativeGopDisplay drivers/tests/t30vsync-host.cpp && ./a.out
#include "GopRefresh.h"
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
using namespace goprefresh;
static int bad = 0;
#define CHECK(x) do { if (!(x)) { bad++; printf("WRONG line %d: %s\n", __LINE__, #x); } } while (0)
int main()
{
    constexpr uint64_t T = 17035600, k60 = 16666666;
    auto same = [](uint64_t ns) { return ns; };
    uint64_t w[kWords];
    CHECK(fixedAttributes(60, periodNs(60), same, w) && w[kMinFixed] == 0x04444444 && w[kMaxAbs] == k60 && w[kStepAbs] == 0);      // as before
    CHECK(fixedAttributes(60, T, same, w) && w[kMinFixed] == w[kMaxFixed] && w[kMinAbs] == T);
    CHECK(double(w[kMinFixed]) / 4294967296.0 > 0.01703559 && double(w[kMinFixed]) / 4294967296.0 < 0.01703561);
    CHECK(!fixedAttributes(20, T, same, w));
    CHECK(rateFixed(k60) == 60u << 16);
    CHECK(rateFixed(T) / 65536.0 > 58.699 && rateFixed(T) / 65536.0 < 58.702);
    CHECK(rateFixed(0) == 0);
    // The gate: on once, off after kIdleRefreshes refreshes nobody asked for, on again at the next use, never on without a wish.
    VsyncGate g;
    CHECK(!g.refreshed());
    CHECK(g.wanted(true) && g.on && !g.wanted(true));
    unsigned n = 1;
    while (g.refreshed()) n++;
    CHECK(n == VsyncGate::kIdleRefreshes && !g.on && !g.refreshed());
    CHECK(g.wanted(true) && g.on);
    for (unsigned i = 0; i < 1000; i++) { CHECK(g.refreshed()); if (i % 100 == 0) CHECK(!g.wanted(true)); }
    CHECK(g.wanted(false) && !g.on && !g.wanted(false));
    // The tracker: finds the panel's period with 50 us of interrupt jitter, whichever nominal it starts from; a pause does not spoil it.
    for (uint64_t nominal : {T, k60}) {
        VblankPeriodTracker t;
        uint64_t at = 1000000000;
        srand(1);
        for (unsigned i = 0; i < 400; i++) {
            at += i == 200 ? 3 * 1000000000ull : T;
            t.record(at + rand() % 50000, nominal);
        }
        CHECK(t.calibrated() && t.periodAbs > T - 1500 && t.periodAbs < T + 1500);
        printf("found %llu ns from nominal %llu\n", (unsigned long long)t.periodAbs, (unsigned long long)nominal);
    }
    printf(bad ? "%d FAILED\n" : "all PASSED\n", bad);
    return bad != 0;
}
