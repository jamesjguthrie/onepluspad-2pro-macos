// SPDX-License-Identifier: BSD-2-Clause-Patent
// Display holds on the host: the part between the Metal plugin and the display that T30Mali runs (T30MaliHold.h), with real threads for
// WindowServer's compositor, the plugin's encoding thread, the GPU, another program and the display. The rule: a picture goes on the
// panel only after the GPU has done all of its chains, whatever the switch does meanwhile. Two broken variants must be caught.
//   clang++ -std=c++20 -O2 -Wall -Wextra -o /tmp/t30hold drivers/tests/t30hold-host.cpp && /tmp/t30hold
#include "../T30MaliHold.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <random>
#include <thread>
#include <vector>
using namespace std::chrono_literals;
static uint64_t nowNs() { return uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()); }
static int bad;
#define CHECK(c) do { if (!(c)) { printf("  WRONG: %s (line %d)\n", #c, __LINE__); bad++; } } while (0)

enum Broken { None, EndsEarly, NoWait };
struct Result { unsigned shown, wrong, atZero, held, waited; T30MaliHold h; double ms; };
static Result run(unsigned frames, Broken broken, bool toggles, uint32_t startOn, unsigned seed)
{
  struct Frame { uint64_t ticket = 0; std::atomic<uint64_t> fence{0}; std::atomic<bool> submitted{false}; };
  struct Swap { Frame *frame; uint64_t watermark; uint32_t fence; };
  T30MaliHold h; h.on = startOn;
  std::mutex gate; std::condition_variable holdEvent, fenceEvent, encodeEvent, doneEvent, swapEvent;
  std::vector<Frame> all(frames);
  std::deque<Frame *> encode; std::deque<Swap> swaps;
  uint64_t nextFence = 0xffffff00ull, retired = nextFence - 1;      // over the 32-bit edge
  nextFence++; retired = nextFence - 1;
  bool stop = false; Result r = {};
  const int ws = 1, hold = 2; constexpr int32_t kWs = 150, kOther = 300;
  (void)ws;
  const auto began = nowNs();
  std::thread gpu([&] {
    std::mt19937 g(seed + 1);
    std::unique_lock l(gate);
    while (!stop || retired + 1 < nextFence) {
      if (retired + 1 >= nextFence) { fenceEvent.wait_for(l, 1ms); continue; }
      l.unlock(); std::this_thread::sleep_for(std::chrono::microseconds(g() % 120)); l.lock();
      retired++; fenceEvent.notify_all();
    }
  });
  std::thread other([&] {      // another program's chains between WindowServer's
    std::mt19937 g(seed + 2);
    for (;;) { std::this_thread::sleep_for(std::chrono::microseconds(100 + g() % 400)); std::lock_guard l(gate); if (stop) return; h.submitted(kOther, nextFence++); fenceEvent.notify_all(); }
  });
  std::thread encoder([&] {
    std::mt19937 g(seed + 3);
    std::unique_lock l(gate);
    for (;;) {
      encodeEvent.wait(l, [&] { return stop || !encode.empty(); });
      if (encode.empty()) return;
      Frame *f = encode.front(); encode.pop_front();
      const auto end = [&] { bool wake, asked = true; if (f->ticket) { h.call(&hold, kWs, &asked, f->ticket, kDisplayHoldOpTakeOrEnd, &wake); if (wake) holdEvent.notify_all(); } };
      if (broken == EndsEarly) end();
      for (unsigned c = 0, n = 1 + g() % 4; c < n; c++) {      // a frame's chains, one after another
        l.unlock(); std::this_thread::sleep_for(std::chrono::microseconds(g() % 150)); l.lock();
        f->fence = nextFence; h.submitted(kWs, nextFence++); fenceEvent.notify_all();
      }
      f->submitted = true;
      if (broken != EndsEarly) end();
      doneEvent.notify_all();
    }
  });
  std::thread display([&] {
    std::unique_lock l(gate);
    for (;;) {
      swapEvent.wait(l, [&] { return stop || !swaps.empty(); });
      if (swaps.empty()) return;
      const Swap s = swaps.front(); swaps.pop_front();
      const auto passed = [&](uint32_t fence) { fenceEvent.wait(l, [&] { return int32_t(uint32_t(retired) - fence) >= 0; }); };
      if (s.watermark && broken != NoWait) {
        DisplayHoldWaitResult w;
        const auto until = std::chrono::steady_clock::now() + 5s;
        const bool ok = h.wait(s.watermark, [&] { return holdEvent.wait_until(l, until) != std::cv_status::timeout; }, nowNs, &w);
        if (!ok) r.wrong++;
        for (uint32_t i = 0; i < w.fenceCount; i++) passed(uint32_t(w.fences[i].seqno));
      } else if (!s.watermark) passed(s.fence);
      // Known limit: a hold names its last chain by the fence's low 32 bits, and 0 there means "none" (DisplayHold.h, and the display skips it
      // too). So one chain in 2^32, the one numbered 0x100000000, is not waited for. Fences start at 1 with every start of the tablet: at 1200
      // chains a second that is about 40 days of drawing without a pause, for one picture. This run crosses that number on purpose.
      const bool early = !s.frame->submitted || retired < s.frame->fence;
      if (early && broken == None && s.frame->submitted && !uint32_t(s.frame->fence)) r.atZero++;
      else if (early) r.wrong++;
      r.shown++;
    }
  });
  {      // WindowServer's compositor thread, as commitAndWaitUntilSubmitted does it
    std::mt19937 g(seed);
    bool asked = false; Frame *deferred = nullptr;
    { bool wake; std::lock_guard l(gate); const uint64_t probe = h.call(&hold, kWs, &asked, 0, kDisplayHoldOpTakeOrEnd, &wake); CHECK(probe); h.call(&hold, kWs, &asked, probe, kDisplayHoldOpAbandon, &wake); CHECK(wake); }
    for (Frame &f : all) {
      std::this_thread::sleep_for(std::chrono::microseconds(g() % 250));
      std::unique_lock l(gate);
      if (toggles && g() % 8 == 0) h.on ^= 1;
      bool wake;
      f.ticket = h.call(&hold, kWs, &asked, 0, kDisplayHoldOpTakeOrEnd, &wake);
      encode.push_back(&f); encodeEvent.notify_all();
      if (f.ticket) {
        r.held++;
        if (deferred) { Frame *d = deferred; doneEvent.wait(l, [&] { return d->submitted.load(); }); }
        deferred = &f;
      } else { r.waited++; h.call(&hold, kWs, &asked, 0, kDisplayHoldOpNoteSync, &wake); doneEvent.wait(l, [&] { return f.submitted.load(); }); }
      const DisplayHoldSnapshot s = h.holds.snapshot();      // the swap (the display's swap_submit)
      swaps.push_back({&f, s.watermark, uint32_t(nextFence - 1)}); swapEvent.notify_all();
    }
    std::unique_lock l(gate);
    while (r.shown < frames) { l.unlock(); std::this_thread::sleep_for(1ms); l.lock(); }
    stop = true;
    encodeEvent.notify_all(); swapEvent.notify_all(); fenceEvent.notify_all();
  }
  gpu.join(); other.join(); encoder.join(); display.join();
  r.h = h; r.ms = double(nowNs() - began) / 1e6;
  return r;
}
int main(int argc, char **argv)
{
  const unsigned frames = argc > 1 ? unsigned(atoi(argv[1])) : 4000;
  for (int mode = 0; mode < 3; mode++) {
    const Result r = run(frames, None, mode == 1, mode != 2, 7u + unsigned(mode));
    printf("%s: %u pictures, %u with a hold, %u waited; %u shown too early (and %u at the one fence number that holds cannot name); display waited %llu times, %llu for an open hold; %.0f ms\n", mode == 0 ? "on" : mode == 1 ? "switched back and forth" : "off",
           r.shown, r.held, r.waited, r.wrong, r.atZero, (unsigned long long)r.h.waits, (unsigned long long)r.h.slept, r.ms);
    CHECK(!r.wrong); CHECK(r.atZero <= 1); CHECK(r.shown == frames); CHECK(r.h.holds.slotCount == 0); CHECK(r.h.taken == r.h.ended + r.h.abandoned); CHECK(!r.h.late);
    if (mode == 0) CHECK(r.held == frames && r.h.slept > frames / 20);
    if (mode == 1) CHECK(r.held > frames / 4 && r.waited > frames / 4 && r.h.refused == r.waited);
    if (mode == 2) CHECK(!r.held && r.h.refused == frames);
  }
  for (const Broken b : {EndsEarly, NoWait}) {
    const Result r = run(frames / 4, b, false, 1, 21);
    printf("broken on purpose (%s): %u of %u shown too early\n", b == EndsEarly ? "hold ended before the chains" : "display does not wait", r.wrong, r.shown);
    CHECK(r.wrong > 0);
  }
  {      // the owner goes: its holds are over; another's stay; late waits say so and name what they know
    T30MaliHold h; bool a = false, b = false, wake; int A = 0, B = 0; DisplayHoldWaitResult w; unsigned turns = 0;
    const uint64_t t1 = h.call(&A, 10, &a, 0, 0, &wake), t2 = h.call(&B, 11, &b, 0, 0, &wake);
    CHECK(t1 && t2 > t1);
    CHECK(!h.wait(t2, [&] { return ++turns < 3; }, nowNs, &w)); CHECK(w.timedOut && turns == 3 && h.late == 1);
    CHECK(h.close(&A)); CHECK(!h.close(&A)); CHECK(h.orphaned == 1);
    CHECK(h.wait(t1, [] { return false; }, nowNs, &w));      // only the older one is asked for
    CHECK(!h.call(&A, 10, &a, t2, 0, &wake) && !wake);      // not its ticket
    CHECK(!h.holds.drained(t2));
    h.submitted(11, 0x1fffffff5ull); h.submitted(0, 99); h.submitted(10, 77);
    CHECK(!h.call(&B, 11, &b, t2, 0, &wake) && wake);
    CHECK(h.wait(t2, [] { return false; }, nowNs, &w)); CHECK(w.fenceCount == 1 && w.fences[0].seqno == 0xfffffff5u && !w.timedOut);
    CHECK(!h.call(&B, 11, &b, t2, 0, &wake) && !wake);      // ended twice
    CHECK(!h.call(&B, 11, &b, 0, 9, &wake) && !wake);      // an op nobody knows
    unsigned got = 0; for (unsigned i = 0; i < 40; i++) got += h.call(&B, 11, &b, 0, 0, &wake) != 0;      // no more than its share
    CHECK(got == kDisplayHoldCapacityPerClient); CHECK(h.close(&B)); CHECK(!h.holds.slotCount);
    h.on = 0; bool fresh = false; int C = 0;
    CHECK(h.call(&C, 12, &fresh, 0, 0, &wake)); CHECK(!h.call(&C, 12, &fresh, 0, 0, &wake));      // the probe is answered with the switch off too
  }
  printf(bad ? "%d WRONG\n" : "ALL GOOD\n", bad);
  return bad != 0;
}
