// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30LightDriver.h's own text with a stand-in kernel (standin.h) and real threads. Each of the four runs starts anew, because a panic or a shutdown leaves its marks:
//   test-driver [rounds = 150]   the display's work loop, its copy thread, the switch, the state line, the timer, the button
//   test-driver shutdown         a restart while dark, as the kernel does it
//   test-driver untouched        the same with the switch never set
//   test-driver panic            a panic while dark, with the lock held by a dead thread
#include "standin.h"
#include "light.inc"      // T30LightDriver.h without its kernel includes (run.sh)

static int set(int v) { sysctl_req r = {}; r.newptr = &v; return gOids["t30_light"]->oid_handler(gOids["t30_light"], nullptr, 0, &r); }
static int get() { sysctl_req r = {}; gOids["t30_light"]->oid_handler(gOids["t30_light"], nullptr, 0, &r); return r.out; }
static uint32_t reg(int page, int at) { return __atomic_load_n(&gPages[page][at / 4], __ATOMIC_ACQUIRE); }
static bool lit() { return (reg(2, 0) & 1) && reg(2, 0x1c) >> 16; }
static void nap(double driverMs) { std::this_thread::sleep_for(std::chrono::microseconds(int64_t(driverMs * 1000 / kFast))); }
static bool soon(bool want) { for (int i = 0; i < 4000; i++) { if (lit() == want) return true; std::this_thread::sleep_for(500us); } return false; }      // generous: this Mac is busy too

static std::string state() { sysctl_req r = {}; gOids["t30_light_state"]->oid_handler(gOids["t30_light_state"], nullptr, 0, &r); return r.text; }
static bool logged(const char *what) { std::lock_guard l(gLogLock); return gLog.find(what) != std::string::npos; }
static int press() { return gT30Light->callPlatformFunction("t30-light-press", false, nullptr, nullptr, nullptr, nullptr); }
static int done(const char *what) { puts(state().c_str()); printf("driver text, %s: %u log lines, %u wrong\n", what, lines.load(), wrong.load()); fflush(stdout); _Exit(wrong != 0); }

int main(int argc, char **argv)
{
  const std::string how = argc > 1 ? argv[1] : "150"; const int rounds = atoi(how.c_str());
  gPages[0][0xa0 / 4] = 0x1000100; gPages[1][0xac / 4] = 0x100; gPages[2][0] = 1; gPages[2][0x18 / 4] = 0x10000; gPages[2][0x1c / 4] = 0x03ff03ff;
  t30LightDisplay(false); t30LightPicture(t30LightEpoch()); t30LightDisplay(true);      // before the service is there
  IOService panel; t30LightStart(&panel); t30LightStart(&panel); CHECK(gOids.size() == 2 && gT30Light->listed);
  t30LightDisplay(false); t30LightDisplay(true); CHECK(!gT30Light->epoch() == false && lit() && get() == 0);
  if (how == "shutdown") {      // really dark before; the light has to come from the shutdown alone, and stay
    CHECK(press() == kIOReturnNotReady); CHECK(set(2) == 0); t30LightDisplay(false); nap(3000); CHECK(!lit());
    kernelShutdown(gT30Light, 0); CHECK(lit() && gT30Light->down && logged("shutdown or restart: the light is on")); t30LightDisplay(true); t30LightDisplay(false); nap(3000); CHECK(lit() && press() == kIOReturnNotReady); done("shutdown while dark");
  }
  if (how == "untouched") { kernelShutdown(gT30Light, 0); CHECK(gT30Light->down && logged("shutdown or restart: the light was never touched") && !gT30Light->t30_test_mapped()); done("shutdown with the switch at 0"); }
  if (how == "panic") {
    const OSSymbol other{"something"}; CHECK(set(2) == 0); t30LightDisplay(false); nap(3000); CHECK(!lit() && gT30Light->callPlatformFunction(&other, false, nullptr, nullptr, nullptr, nullptr) == -1 && !lit());
    gT30Light->t30_test_hold(true); kernelPanic(gT30Light); CHECK(lit()); gT30Light->t30_test_hold(false); done("panic while dark");
  }
  CHECK(set(4) == EINVAL && set(-1) == EINVAL);
  gPages[1][0xac / 4] |= 4; CHECK(set(2) == ENXIO && get() == 0); gPages[1][0xac / 4] &= ~4u; nap(3000);
  CHECK(set(1) == 0 && get() == 1); CHECK(set(3) == 0); CHECK(!lit()); CHECK(soon(true) && get() == 1);
  CHECK(set(2) == 0); t30LightDisplay(false); CHECK(!lit()); nap(3000); CHECK(!lit()); t30LightDisplay(true); CHECK(soon(true));
  // The usual wake: light 40 ms after the picture, not the 2 s without one. One clean try out of ten is enough: this Mac is busy too, and 2 s are only 40 ms here
  { bool quick = false; for (int i = 0; i < 10 && !quick; i++) { t30LightDisplay(false); CHECK(!lit()); const uint32_t late = gT30Light->t30_test_late(); t30LightDisplay(true); nap(100); t30LightPicture(t30LightEpoch()); CHECK(soon(true)); quick = gT30Light->t30_test_late() == late; nap(2500); } CHECK(quick); }
  // The button with macOS hanging: no display-on ever comes. Lit at once, still lit after 5 s, dark by itself after 10 s; again and again
  CHECK(press() == kIOReturnNotReady); t30LightDisplay(false); CHECK(!lit());
  for (int i = 0; i < 3; i++) { const uint64_t from = fast_time(); CHECK(press() == kIOReturnSuccess && lit()); nap(5000); uint64_t ns; absolutetime_to_nanoseconds(fast_time() - from, &ns); CHECK(lit() || ns > 9900000000ull); CHECK(soon(false)); absolutetime_to_nanoseconds(fast_time() - from, &ns); CHECK(ns > 9900000000ull); }
  CHECK(logged("2 s after the button macOS has not switched the display on") && state().find("button 3 (3 without macOS)") != std::string::npos);
  CHECK(press() == kIOReturnSuccess && lit()); t30LightDisplay(true); nap(15000); CHECK(lit());      // macOS answers: stays lit
  std::atomic<bool> stop{false};
  std::thread copier([&] { while (!stop) { const uint32_t e = t30LightEpoch(); nap(7); t30LightPicture(e); nap(10); } });
  std::thread reader([&] { while (!stop) { sysctl_req r = {}; CHECK(gOids["t30_light_state"]->oid_handler(gOids["t30_light_state"], nullptr, 0, &r) == 0 && strlen(r.text) < 399); get(); nap(20); } });
  std::thread user([&] { unsigned i = 0; while (!stop) { set(i % 7 == 3 ? 1 : i % 7 == 5 ? 3 : i % 11 == 6 ? 0 : 2); i++; nap(130); } });
  std::thread button([&] { while (!stop) { press(); nap(170); } });
  for (int i = 0; i < rounds; i++) { t30LightDisplay(false); nap(i % 5 ? i % 40 : 900); t30LightDisplay(true); nap(i % 3 ? i % 90 : 2500); }
  stop = true; copier.join(); reader.join(); user.join(); button.join(); CHECK(soon(true) && gPages[2][0x1c / 4] == 0x03ff03ff);
  done("all threads");
}
