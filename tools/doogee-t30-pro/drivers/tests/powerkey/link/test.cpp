// SPDX-License-Identifier: BSD-2-Clause-Patent
// The link between the two drivers: T30Battery's power-button part and T30LightDriver.h, both as they stand in the patched files, with the stand-in kernel (../backlight/standin.h), real threads
// and a macOS that answers or hangs. The clock runs 10 times as fast.
//   test late     the light's service comes after the button's thread   test early   it is there first   test none   an image without it
#define FAST 10
#include "../backlight/standin.h"
#include "light.inc"      // T30LightDriver.h (../backlight/cut.sh)
#include "T30PowerKey.h"
#include "DockSupply.h"

// What the cut-out text uses of the rest of T30Battery.cpp
static uint32_t number(const char *, uint32_t other) { return other; }
static void note(const char *f, ...) { char b[512]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); IOLog("%.240s\n", b); }
static struct sysctl_oid_list sysctl__kern_children [[maybe_unused]];
class T30Battery; int keySwitch(sysctl_oid *, void *, int, sysctl_req *); int keyWaitSwitch(sysctl_oid *, void *, int, sysctl_req *); int keyStateSwitch(sysctl_oid *, void *, int, sysctl_req *);
static std::atomic<bool> gButton{false};
class T30Battery : public IOService {
public:
  bool fake = false, gaugeOk = true, gpuStarted = true; IOLock *pmicLock = IOLockAlloc(); uint32_t pmicErrors = 0;
  t30powerkey::Core key; t30powerkey::Desk desk;
  t30usb::Desk dockDesk; IOLock *keyLock = nullptr; thread_call_t keyWaker = nullptr;
  int32_t pmicRead(uint16_t r) { CHECK(gHeld == 1); return r == 0x28 ? gButton ? 0x0d : 0x0f : 0; }
  void keyStart(); void keyRun();
};
#include "powerkey.inc"

struct Panel : IOService { const char *className() override { return "NativeGopDisplay"; } std::atomic<bool> on{true}; OSObject *copyProperty(const char *n) override { CHECK(gHeld == 0 && !strcmp(n, "sm8750-display-power")); auto *b = new OSBoolean; b->v = on; return b; }
  void power(bool to) { on = to; t30LightDisplay(to); } } gPanel;      // the order of do_power_state_change_gated
static int ask(const char *name, int v) { sysctl_req r = {}; r.newptr = &v; return gOids[name]->oid_handler(gOids[name], nullptr, 0, &r); }
static std::string text(const char *name) { sysctl_req r = {}; CHECK(gOids[name]->oid_handler(gOids[name], nullptr, 0, &r) == 0); return r.text; }
static bool has(const char *name, const char *what) { return text(name).find(what) != std::string::npos; }
static unsigned presses() { return unsigned(atoi(text("t30_powerkey_state").c_str() + text("t30_powerkey_state").find("presses=") + 8)); }
static uint32_t reg(int page, int at) { return __atomic_load_n(&gPages[page][at / 4], __ATOMIC_ACQUIRE); }
static bool lit() { return (reg(2, 0) & 1) && reg(2, 0x1c) >> 16; }
static void nap(double ms) { std::this_thread::sleep_for(std::chrono::microseconds(int64_t(ms * 1000 / kFast))); }
static double now() { return double(microseconds()) / 1000; }
template <class F> static bool until(F f, double ms) { const double end = now() + ms; while (!f()) { if (now() > end) return false; nap(5); } return true; }
static void press() { const unsigned n = presses(); gButton = true; CHECK(until([&] { return presses() > n; }, 20000)); gButton = false; CHECK(until([] { return has("t30_powerkey_state", "button=up"); }, 20000)); nap(100); }      // held until it was seen: this Mac is busy too

int main(int argc, char **argv)
{
  const std::string how = argc > 1 ? argv[1] : "late";
  gPages[0][0xa0 / 4] = 0x1000100; gPages[1][0xac / 4] = 0x100; gPages[2][0] = 1; gPages[2][0x18 / 4] = 0x10000; gPages[2][0x1c / 4] = 0x03ff03ff;
  static std::atomic<int> asked{0}; static std::atomic<bool> hangs{false}, answers{false}; IOService::getPMRootDomain()->wake = [] { asked++; while (hangs) nap(20); if (answers) { nap(300); gPanel.power(true); nap(200); t30LightPicture(t30LightEpoch()); } };
  auto *b = new T30Battery; if (how == "early") t30LightStart(&gPanel);
  b->keyStart(); CHECK(b->keyWaker && has("t30_powerkey_state", "mode=0 button=off"));
  if (how != "early") { CHECK(ask("t30_powerkey", 2) == 0); CHECK(until([] { return has("t30_powerkey_state", "button=up"); }, 5000)); }      // the thread runs without either service: display state unknown
  gPanel.registerService(); nap(1500);
  if (how == "none") {      // no T30Light: the press wakes through macOS as without the link
    gPanel.power(false); nap(100); answers = true; press(); CHECK(until([] { return gPanel.on.load(); }, 5000) && asked >= 1 && lit()); goto end; }
  if (how == "late") t30LightStart(&gPanel);
  nap(1500); CHECK(ask("t30_powerkey", 2) == 0); CHECK(until([] { return has("t30_powerkey_state", "button=up"); }, 5000));

  // the light's switch at 0: a press in the dark asks macOS and does not touch the panel, not even a page is mapped
  gPanel.power(false); nap(100); press(); CHECK(until([] { return asked == 1; }, 2000) && lit() && !gT30Light->t30_test_mapped()); gPanel.power(true); nap(2500);
  // the button's switch at 0, then at 1: a press in the dark stays without effect on the panel
  CHECK(ask("t30_light", 2) == 0); gPanel.power(false); CHECK(!lit()); CHECK(ask("t30_powerkey", 0) == 0); gButton = true; nap(500); gButton = false; nap(500); CHECK(!lit() && asked == 1);
  CHECK(ask("t30_powerkey", 1) == 0); CHECK(until([] { return has("t30_powerkey_state", "button=up"); }, 5000)); press(); CHECK(!lit() && asked == 1 && has("t30_light_state", "button 0 "));
  // macOS hangs, even in the call that should wake it: the panel is lit all the same, stays so for 10 s, goes dark, and the next press works as well
  hangs = true; CHECK(ask("t30_powerkey", 2) == 0); CHECK(until([] { return has("t30_powerkey_state", "button=up"); }, 5000));
  for (int i = 1; i <= 2; i++) {
    const double from = now(); press(); CHECK(until(lit, 1000)); nap(5000); CHECK(lit() || now() - from > 9900); CHECK(until([] { return !lit(); }, 60000)); CHECK(now() - from > 9900 && gPanel.on == false);
    char want[48]; snprintf(want, sizeof want, "button %d (%d without macOS)", i, i); CHECK(has("t30_light_state", want)); }
  CHECK(asked == 2);      // 1 before, 1 that hangs: the button's thread did not wait for it
  // macOS is back: the press lights at once, macOS switches on, and it stays lit
  hangs = false; nap(500); answers = true; press(); CHECK(until(lit, 1000)); CHECK(until([] { return gPanel.on.load(); }, 5000)); for (int i = 0; i < 130; i++) { CHECK(lit()); nap(100); }
  // a short press on the lit display: for the helper; nothing of it reaches the panel
  { const std::string before = text("t30_light_state"); press(); CHECK(lit()); CHECK(until([] { return has("t30_powerkey_state", "sleep=1"); }, 2000)); CHECK(text("t30_light_state").find(before.substr(before.find("button "), 12)) != std::string::npos); }
end:
  puts(text("t30_powerkey_state").c_str()); if (gT30Light) puts(text("t30_light_state").c_str());
  printf("link, %s: %u wrong\n", how.c_str(), wrong.load()); fflush(stdout); _Exit(wrong != 0);
}
