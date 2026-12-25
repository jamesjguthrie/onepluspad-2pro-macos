// SPDX-License-Identifier: MIT
// machdep.t30_defer on the host: WindowServer, the GPU and the copy thread with random times around the driver's own decisions
// (GopCompose.h: Pipeline::swapJob, admitSwap, takeJob, finishJob, InFlight). The rule: when WindowServer starts to draw into a surface,
// nobody reads it (the copy thread's job) or is going to (the waiting job). usage: t30defer-host [frames=20000]
//   clang++ -std=c++20 -O2 -Wall -Wextra -I drivers/gop/include -I drivers/gop drivers/tests/t30defer-host.cpp -o /tmp/t30defer && /tmp/t30defer
#include "../gop/NativeGopDisplay/GopCompose.h"
#include <cstdio>
#include <cstdlib>
#include <random>
using namespace gopcompose;
struct Times { double draw, gpu, turn, spread; };      // ms: WindowServer's work, its GPU work after the submission, the turn; +- spread
struct Result { double fps; unsigned violations, merged, frames; double latency; };
static Result run(uint32_t defer, unsigned surfaces, Times t, unsigned frames, unsigned seed, bool extras)
{
  std::mt19937 rng(seed);
  const auto vary = [&](double v) { return v * (1 + t.spread * (std::uniform_real_distribution<>(-1, 1)(rng))); };
  Pipeline pipe; Slot slot; Busy busy; InFlight<int, 8> flight;
  uint64_t done = 0, waitSerial = 0;
  int pool[4], cursors[2], swapObject = 0;
  bool held[4] = {};      // the family holds it: on the screen, or in a swap that is not complete
  const void *onScreen = nullptr;      // base of the last completed swap
  struct Pending { const void *base; } queue[8]; unsigned qn = 0;
  double now = 0, tick = 0, drawEnd = -1, jobEnd = -1, gpuFree = 0, fenceAt[2] = {}, submitAt = 0, latency = 0;
  int drawing = -1; bool allComplete = true, overlayNow = false; unsigned shown = 0, submitted = 0; Result r = {};
  Job job;
  const auto index = [&](const void *p) { for (unsigned i = 0; i < surfaces; i++) if (p == &pool[i]) return int(i); return -1; };
  const auto complete = [&](const void *base) {      // the family: the swap's surface is the one on the screen, the one before is free
    if (base) { if (onScreen && onScreen != base) held[index(onScreen)] = false; onScreen = base; }
  };
  const auto submit = [&](SwapLayers &layers, double fence) {
    LayerChange change; Job j = pipe.swapJob(layers, true, 1, false, &change);
    const Admission a = admitSwap(slot, busy, j, change, defer);
    const uint64_t w = a.waitSerial > flight.lastSerial() ? a.waitSerial : flight.lastSerial();
    const bool wait = !flight.empty() || (w && done < w);
    if (wait && flight.empty()) waitSerial = w;
    if (a.hadJob && a.offer == Offer::Merged) r.merged += !a.displaced.refresh;
    if (j.kind != Job::kNone && fence > fenceAt[1]) fenceAt[1] = fence;
    const void *base = layers.mask & 1 ? layers.surface[0] : nullptr;
    if (wait) { flight.push({&swapObject, 0, w, 0}); queue[qn++] = {base}; pipe.pending = true; } else complete(base);
    allComplete = flight.empty();
  };
  while (submitted < frames) {
    // the copy thread takes a job: it waits for the job's fence, then reads the surface until the turn is done
    if (jobEnd < 0 && takeJob(slot, busy, &job)) { const double s = now > fenceAt[1] ? now : fenceAt[1]; jobEnd = s + vary(job.kind == Job::kFull ? t.turn : 0.3); }
    double next = tick;
    if (drawEnd >= 0 && drawEnd < next) next = drawEnd;
    if (jobEnd >= 0 && jobEnd < next) next = jobEnd;
    now = next;
    if (jobEnd >= 0 && now == jobEnd) {
      jobEnd = -1; shown += !job.refresh && job.kind == Job::kFull; if (!job.refresh && job.kind == Job::kFull) latency += now - submitAt;
      if (finishJob(busy, &done, waitSerial) | true) {
        InFlight<int, 8>::Entry e;
        while (flight.popDone(done, &e)) { complete(queue[0].base); for (unsigned i = 1; i < qn; i++) queue[i - 1] = queue[i]; qn--; }
        waitSerial = flight.empty() ? 0 : flight.front().serial;
        pipe.pending = !flight.empty(); allComplete = flight.empty();
      }
      continue;
    }
    if (drawEnd >= 0 && now == drawEnd) {
      drawEnd = -1; submitted++; submitAt = now;
      gpuFree = (now > gpuFree ? now : gpuFree) + vary(t.gpu);
      SwapLayers l; l.mask = 1; l.surface[0] = &pool[drawing]; l.geometry = {{0, 0, 2560, 1600}, {0, 0, 2560, 1600}};
      if (extras && rng() % 5 == 0) { overlayNow = !overlayNow; l.mask |= 2; l.surface[1] = overlayNow ? &cursors[rng() % 2] : nullptr; l.x1 = int(rng() % 2000); }
      drawing = -1; submit(l, gpuFree);
      continue;
    }
    tick += 1000 / 60.;
    if (extras && allComplete && rng() % 7 == 0) { SwapLayers l; l.mask = 2; l.surface[1] = &cursors[rng() % 2]; l.x1 = int(rng() % 2000); submit(l, 0); }      // the cursor alone
    Job refresh, displaced;
    if (extras && drawing >= 0 && pipe.refreshJob(&refresh)) offer(slot, refresh, &displaced);
    if (drawing < 0 && allComplete) {      // WindowServer: the next frame at a tick, once its last swap is complete
      for (unsigned i = 0; i < surfaces && drawing < 0; i++) if (!held[i]) drawing = int(i);
      if (drawing < 0) continue;
      held[drawing] = true;
      const void *p = &pool[drawing];
      r.violations += (busy.serial && busy.base == p) || (slot.busy && slot.job.base == p);
      drawEnd = now + vary(t.draw);
    }
  }
  r.fps = shown / now * 1000; r.frames = shown; r.latency = latency / (shown ? shown : 1);
  return r;
}
int main(int argc, char **argv)
{
  const unsigned frames = argc > 1 ? unsigned(atoi(argv[1])) : 20000;
  unsigned bad[3] = {}, runs = 0;
  std::mt19937 rng(5);
  for (unsigned i = 0; i < 400; i++) {      // any times: safety only
    const auto ms = [&](double a, double b) { return std::uniform_real_distribution<>(a, b)(rng); };
    const Times t = {ms(1, 60), ms(1, 60), ms(1, 40), ms(0, .9)};
    for (unsigned surfaces = 2; surfaces <= 3; surfaces++)
      for (uint32_t d = 0; d < 3; d++) bad[d] += run(d, surfaces, t, frames / 20, i, true).violations;
    runs++;
  }
  printf("%u random settings, 2 and 3 surfaces, %u frames each: drawn into while read: mode 0 %u, mode 1 %u, mode 2 %u\n", runs, frames / 20, bad[0], bad[1], bad[2]);
  struct { const char *name; Times t; } const cases[] = {{"CPU turn (18.8 ms)", {17, 8.1, 18.8, .05}}, {"GPU turn (5.1 ms)", {17, 8.1, 5.1, .05}},
    {"GPU turn, WindowServer 15 ms", {15, 8.1, 5.1, .05}}, {"GPU turn, WindowServer 10 ms", {10, 8.1, 5.1, .05}}};
  for (const auto &c : cases)
    for (uint32_t d = 2; d >= 1; d--) { const Result r = run(d, 3, c.t, frames, 1, false);
      printf("%-30s mode %u: %.1f frames a second, %u merged, %u violations\n", c.name, d, r.fps, r.merged, r.violations); }
  const bool ok = bad[0] && !bad[1] && !bad[2];
  puts(ok ? "DEFER: PASSED" : "DEFER: FAILED");
  return !ok;
}
