// SPDX-License-Identifier: BSD-2-Clause-Patent
// The REAL T30Battery::keyRun(), put in here by drivers.py, with the case's padlock key, the tablet's own button, a made-up kernel, display (0.4 s to change) and helper
#include "PLACE/DockSupply.h"
#include "PLACE/T30PowerKey.h"
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <vector>
struct Stop {}; static uint64_t us = 5000000, endAt; static std::function<void()> tick; static bool on = true; static int lights, wakers, held; static const char *name_ = "";
#define CHECK(x) do { if (!(x)) { printf("KEYRUN: FAILED, line %d, %s: %s\n", __LINE__, name_, #x); exit(1); } } while (0)
static uint64_t microseconds() { return us; }
static void pass() { us += 1000; if (tick) tick(); if (us >= endAt) throw Stop(); }
static void IOSleep(unsigned ms) { CHECK(!held); while (ms--) pass(); }
static void IOLockLock(int *) { CHECK(!held); held = 1; } static void IOLockUnlock(int *) { CHECK(held); held = 0; }
#define THREAD_UNINT 0
static void IOLockSleep(int *, void *, int) { CHECK(held); held = 0; pass(); held = 1; } static void IOLockWakeup(int *, void *, bool) {}
struct OSObject {}; struct OSBoolean : OSObject { bool isTrue() { return on; } }; static OSBoolean yes; struct OSDictionary {};
#define OSDynamicCast(T, p) static_cast<T *>(p)
#define OSSafeReleaseNULL(x) (void)(x)
struct IOService { static OSDictionary *serviceMatching(const char *) { static OSDictionary d; return &d; } static IOService *copyMatchingService(OSDictionary *) { static IOService s; return &s; } OSObject *copyProperty(const char *) { return &yes; }
  void callPlatformFunction(const char *, bool, void *, void *, void *, void *) { CHECK(!held); lights++; } };
static void thread_call_enter(int) { CHECK(!held); wakers++; }
static void note(const char *, ...) {}
struct T30Battery { bool fake = false; int lock = 0, *keyLock = &lock, *pmicLock = &lock, keyWaker = 0; t30powerkey::Desk desk; t30powerkey::Core key; t30usb::Desk dockDesk; int32_t reg = 0xf; int32_t pmicRead(uint32_t) { return reg; } void keyRun(); };
THE_REAL_ONE
struct Do { unsigned at; std::function<void(T30Battery &)> f; }; struct Result { bool lit; unsigned sleeps, wakes, lent, presses; };
static Result go(const char *name, std::vector<Do> todo, unsigned ms, int mode = 2, bool helper = true, bool lit = true)
{
  name_ = name; T30Battery b; b.desk.set(mode); on = lit; lights = wakers = held = 0; const uint64_t from = us; endAt = us + ms * 1000ull; size_t i = 0; uint64_t offAt = 0, onAt = 0, back = 0; int seen = 0;
  tick = [&] { const unsigned t = unsigned((us - from) / 1000); while (i < todo.size() && todo[i].at <= t) todo[i++].f(b);
    if (offAt && us >= offAt) { on = false; offAt = 0; } if (onAt && us >= onAt) { on = true; onAt = 0; } if (wakers != seen) { seen = wakers; onAt = us + 400000; }
    if (helper && us >= back && (b.desk.waiting || b.desk.enter(us / 1000))) { const int w = b.desk.take(us / 1000); if (w) { b.desk.leave(); back = us + 110000; if (w == 1) offAt = us + 410000; else onAt = us + 400000; } } };
  try { b.keyRun(); } catch (Stop &) {}
  tick = nullptr; held = 0; CHECK(lights == wakers); return {on, b.key.sleeps, b.key.wakes, b.desk.lent, b.key.presses};
}
int main()
{
  const auto pad = [](T30Battery &b) { b.dockDesk.powerKeys++; }; const auto down = [](T30Battery &b) { b.reg = 0xd; }; const auto up = [](T30Battery &b) { b.reg = 0xf; }; const auto mode = [](int m) { return [m](T30Battery &b) { b.desk.set(m); }; };
  Result r = go("lit", {{500, pad}}, 9000); CHECK(!r.lit && r.sleeps == 1 && !r.wakes && r.lent == 1);
  r = go("dark", {{500, pad}}, 9000, 2, true, false); CHECK(r.lit && !r.sleeps && r.wakes == 1);
  for (unsigned d : {2u, 80u, 200u, 400u}) { r = go("twice at once", {{500, pad}, {500 + d, pad}}, 9000); CHECK(!r.lit && r.sleeps == 1 && !r.wakes); }
  r = go("lock, later wake", {{500, pad}, {4500, pad}}, 9000); CHECK(r.lit && r.sleeps == 1 && r.wakes == 1);
  r = go("lock with the padlock, wake with the button", {{500, pad}, {4500, down}, {4700, up}}, 9000); CHECK(r.lit && r.sleeps == 1 && r.wakes == 1 && r.lent == 1);
  r = go("only logged", {{500, pad}}, 9000, 1); CHECK(r.lit && r.sleeps == 1);
  r = go("off, then on", {{500, pad}, {1500, mode(2)}}, 5000, 0); CHECK(r.lit && !r.presses && !r.lent); r = go("off, then on, then pressed", {{500, pad}, {1500, mode(2)}, {3000, pad}}, 9000, 0); CHECK(!r.lit && r.sleeps == 1);
  r = go("off for a moment", {{500, mode(0)}, {600, pad}, {700, mode(2)}}, 5000); CHECK(r.lit && !r.presses);
  r = go("no helper", {{500, pad}}, 9000, 2, false); CHECK(r.lit); r = go("no helper, dark", {{500, pad}}, 9000, 2, false, false); CHECK(r.lit && r.wakes == 1);
  { std::vector<Do> v; for (unsigned t = 500; t < 20000; t += 300) v.push_back({t, pad}); v.push_back({9000, [](T30Battery &) { on = false; }}); v.push_back({9050, down}); v.push_back({9300, up}); std::stable_sort(v.begin(), v.end(), [](const Do &a, const Do &b) { return a.at < b.at; }); r = go("a contact that flaps as fast as it may", v, 10500); CHECK(r.lit); }
  puts("KEYRUN: PASSED");
}
