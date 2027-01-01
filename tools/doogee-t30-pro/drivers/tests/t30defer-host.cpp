// SPDX-License-Identifier: MIT
// machdep.t30_defer on the host: WindowServer, the GPU and the copy thread with random times around the driver's own decisions
// (GopCompose.h: Pipeline::swapJob, admitSwap, takeJob, finishJob, InFlight). The rule: when WindowServer starts to draw into a surface,
// nobody reads it (the copy thread's job) or is going to (the waiting jobs). usage: t30defer-host [frames=20000]
//   clang++ -std=c++20 -O2 -Wall -Wextra -I drivers/gop/include -I drivers/gop drivers/tests/t30defer-host.cpp -o /tmp/t30defer && /tmp/t30defer
// The second half (Chain) is the whole way of a picture: drawing, encoding, GPU, holds, both waiting places, turn, refresh; with the panel
// switched off, the mode changed and the display stopped in between. Its tick stops as the panel's interrupt does. t30defer-host log FILE: every event of modes 0, 1 and 2, to compare
// two versions of GopCompose.h (the file compiles with the one before mode 3 too).
#include "../gop/NativeGopDisplay/GopCompose.h"
#include "../gop/NativeGopDisplay/GopPanelPower.h"
#include "../gop/NativeGopDisplay/GopRefresh.h"
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <queue>
#include <random>
#include <vector>
using namespace gopcompose;
static FILE *logFile;
__attribute__((format(printf, 1, 2))) static void note(const char *format, ...)
{
  if (!logFile) return;
  va_list a; va_start(a, format); vfprintf(logFile, format, a); va_end(a); fputc('\n', logFile);
}
template <typename S> static const Job *frontOf(const S &s) { if constexpr (requires { s.ahead; }) return s.ahead ? &s.front : nullptr; else return nullptr; }
template <typename J> static bool wakes(const J &job) { if constexpr (requires { job.wakes; }) return job.wakes; else return false; }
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
    note("%.4f swap job %llu kind %u offer %u wait %llu %u abort %u", now, (unsigned long long)j.serial, j.kind, unsigned(a.offer), (unsigned long long)w, wait, a.abortBusy);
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
      note("%.4f done %llu", now, (unsigned long long)busy.serial);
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
      r.violations += (busy.serial && busy.base == p) || (slot.busy && slot.job.base == p) || (frontOf(slot) && frontOf(slot)->base == p);
      note("%.4f draw into %d", now, drawing);
      drawEnd = now + vary(t.draw);
    }
  }
  r.fps = shown / now * 1000; r.frames = shown; r.latency = latency / (shown ? shown : 1);
  return r;
}
// ---------------------------------------------------------------------------------------------------------------- the whole way
static constexpr double kPeriod = 17.0357;      // the panel's refresh, ms
struct Load { double main, submit, lead, encode, gpu, turn, spread; };      // ms: the main thread's work on a picture, its commit after the start,
                                                                            // the encoding thread's start after it and its work, the GPU's, the turn
enum Broken { kSound, kFrontForgotten, kStopTakesOne, kNoWake };      // versions that must be caught
struct Setup {
  Load load; uint32_t defer = 2; unsigned surfaces = 3, ahead = 2;      // ahead: WindowServer starts with fewer swaps than this not complete
  bool hold = true, extras = false, power = false, stuck = false, switches = false; double stall = 0;      // stall: once, ms, in the middle
  double giveUp = 120, late = 0;      // ms: a wait for the GPU ends (30 s in the driver); the last picture's GPU work takes so much longer
  unsigned stopAt = 0; Broken broken = kSound;
};
struct Outcome {
  unsigned frames = 0, shown = 0, displaced = 0, notFull = 0, undrawn = 0, drawnInto = 0, unfinished = 0, order = 0, completion = 0, leaked = 0, stuck = 0, second = 0, early = 0, never = 0, woken = 0;      // never: the last picture, nothing came after it
  double fps = 0, age = 0, age95 = 0, sent = 0, behind = 0, most = 0, before = 0, after = 0, last = 0;      // last: the last picture, GPU done -> seen; ms: start -> seen (mean, 95 %), submitted -> seen, finished -> its turn (mean, longest)
  unsigned late = 0;                                                                    // waited longer than a refresh behind other frames
  unsigned bad() const { return notFull + drawnInto + unfinished + order + completion + leaked + stuck + never; }
  void operator+=(const Outcome &o)
  {
    frames += o.frames; shown += o.shown; displaced += o.displaced; notFull += o.notFull; undrawn += o.undrawn; drawnInto += o.drawnInto; unfinished += o.unfinished;
    order += o.order; completion += o.completion; leaked += o.leaked; stuck += o.stuck; second += o.second; early += o.early; never += o.never; woken += o.woken; last = std::max(last, o.last);
  }
};
struct Chain {
  enum What { Tick, Ask, Submit, Ready, Read, Powered, JobDone, Power, Stop };
  struct Event { double at; uint64_t order; What what; uint64_t arg; bool operator<(const Event &o) const { return at != o.at ? at > o.at : order > o.order; } };
  struct Frame { double start = 0, submit = 0, encoded = 0, gpu = 0, turned = -1, seen = -1; int surface = 0; bool displaced = false, undrawn = false; };
  struct Swap { unsigned id; int frame; SwapLayers layers; uint64_t watermark = 0; bool fenced = false; uint32_t fence = 0; const void *replaced = nullptr; };
  Setup s; Outcome r; std::mt19937 rng; std::priority_queue<Event> events; uint64_t order = 0; double now = 0;
  Pipeline pipe; Slot slot; Busy busy; InFlight<Swap, 16> flight; PanelPower power; uint64_t done = 0, waitSerial = 0, abortSerial = 0; uint32_t defer;
  std::deque<Swap *> queue; std::vector<Frame> frames; std::deque<Swap> swaps; unsigned completed = 0;
  int pool[4], cursors[2]; bool held[4] = {}; int content[4] = {-1, -1, -1, -1}; const void *lastBase = nullptr;
  std::map<const void *, int> references; std::map<uint64_t, int> frameOf, brings;      // the driver's, by surface; by a job's serial: the frame it shows, the one it is the first to show (-1: none)
  bool asking = false, unfinished = false, covered = false, needFenced = false, published = true, stopping = false, stopped = false, copying = false, readable = false, undrawnWake = false; goprefresh::VsyncGate gate;
  uint32_t needFence = 0; Job job; int jobFrame = -1, newest = -1, lastShown = -1, submitted = -1; double mainFree = 0, flipAt = 0, readFrom = 0, readEnd = 0; unsigned limit;

  Chain(const Setup &setup, unsigned count, unsigned seed) : s(setup), rng(seed), defer(setup.defer), limit(count) {}
  double vary(double v) { return std::max(.05, v * (1 + s.load.spread * std::uniform_real_distribution<>(-1, 1)(rng))); }
  void at(double when, What what, uint64_t arg = 0) { events.push({when, ++order, what, arg}); }
  void hold(const Job &j, int by) { if (j.base) references[j.base] += by; if (j.overlay) references[j.overlay] += by; }
  int indexOf(const void *p) const { for (unsigned i = 0; i < s.surfaces; i++) if (p == &pool[i]) return int(i); return -1; }
  bool retired(uint32_t fence) const { return !fence || frames[fence - 1].gpu <= now; }

  void ask()      // WindowServer: a picture on the refresh grid, once its main thread is free, the swap before last complete and a surface free
  {
    asking = false;
    if (frames.size() >= limit || now < mainFree || stopping) return;
    int free = -1;
    for (unsigned i = 0, first = rng() % s.surfaces; i < s.surfaces && free < 0; i++) if (!held[(first + i) % s.surfaces]) free = int((first + i) % s.surfaces);
    if (swaps.size() - completed >= s.ahead || free < 0) { asking = true; at(now + 4.5, Ask); return; }
    Frame f; const int k = int(frames.size()); const double before = k ? frames[k - 1].encoded : 0;
    f.start = now; f.surface = free; held[free] = true;
    r.drawnInto += references[&pool[free]] != 0;      // a job, waiting or at work, still wants what was in it
    content[free] = k;
    f.submit = std::max(now + vary(s.load.submit), before);
    f.encoded = std::max(std::max(now + s.load.lead, before) + vary(s.load.encode), f.submit - 1);
    if (!s.hold) f.submit = std::max(f.submit, f.encoded);      // without holds the commit lasts until the picture is with the GPU
    if (s.stall && unsigned(k) == limit / 2) f.encoded += s.stall;
    f.gpu = std::max(f.encoded, k ? frames[k - 1].gpu : 0) + vary(s.load.gpu) + (s.stuck && rng() % 40 == 0 ? 200 : 0) + (unsigned(k) + 1 == limit ? s.late : 0);
    mainFree = std::max(now + vary(s.load.main), f.submit);
    frames.push_back(f); at(f.submit, Submit, uint64_t(k));
    note("%.4f start frame %d in %d", now, k, free);
  }
  void submit(int frame, const SwapLayers &layers)
  {
    swaps.push_back({unsigned(swaps.size()) + 1, frame, layers}); Swap &w = swaps.back();
    if (frame >= 0) { submitted = frame; w.replaced = lastBase; lastBase = layers.surface[0]; }
    if (submitted >= 0) {      // the driver's swap_submit, for the cursor's swaps too: the newest hold while it is open, else the newest fence handed out
      if (s.hold && frames[submitted].encoded > now) w.watermark = uint64_t(submitted) + 1; else { w.fenced = true; w.fence = uint32_t(submitted) + 1; }
    }
    queue.push_back(&w); gate.wanted(true); begin();
  }
  void begin()      // swap_begin_gated
  {
    if (!published) return;
    bool programmed = false;
    while (!flight.full() && !queue.empty()) { Swap *w = queue.front(); queue.pop_front(); programmed |= w->frame >= 0; program(w); }
    Job j;
    if (s.extras && !programmed && pipe.refreshJob(&j)) refresh(j);
    if (unfinished && pipe.retryJob(true, &j)) refresh(j);
    if (s.extras && frames.size() < limit && rng() % 50 == 0 && pipe.forcedRefreshJob(&j)) refresh(j);
    if (programmed || !queue.empty() || !flight.empty() || (s.extras && pipe.refreshLeft) || unfinished) gate.wanted(true);      // hasActivity; without extras nothing counts down
  }
  void refresh(const Job &j)      // queueRefresh
  {
    hold(j, 1); frameOf[j.serial] = newest; brings[j.serial] = -1; Job displaced; const Offer o = offer(slot, j, &displaced);
    if (o == Offer::Dropped) hold(j, -1); else if (o == Offer::Merged) hold(displaced, -1);
    note("%.4f refresh %llu offer %u", now, (unsigned long long)j.serial, unsigned(o)); copy();
  }
  void program(Swap *w)      // program_hardware_gated
  {
    LayerChange change; Job j = pipe.swapJob(w->layers, w->fenced, w->fence, false, &change);
    j.holdWatermark = w->watermark;
    if (w->frame >= 0) newest = w->frame;
    if (s.switches && rng() % 9 == 0) defer = 1 + rng() % (s.defer == 3 ? 3 : 2);
    hold(j, 1); frameOf[j.serial] = newest; brings[j.serial] = w->frame;
    const bool full = frontOf(slot) != nullptr;
    Admission a = admitSwap(slot, busy, j, change, defer);
    r.second += !full && frontOf(slot);
    if (s.broken == kFrontForgotten && defer == 3) a.waitSerial = readsReleased(busy, change) ? busy.serial : 0;
    const uint64_t serial = std::max(a.waitSerial, flight.lastSerial()); const bool wait = !flight.empty() || (serial && done < serial);
    if (wait && flight.empty()) waitSerial = serial;
    if (wait && a.abortBusy) { abortSerial = busy.serial; if (copying && readable) { readEnd = std::min(readEnd, now + .3); at(readEnd, Read, busy.serial); } }
    if (a.hadJob && a.offer == Offer::Merged) {
      const int before = brings[a.displaced.serial];
      if (w->frame < 0) brings[j.serial] = before; else if (before >= 0) { frames[before].displaced = true; r.displaced++; r.notFull += defer == 3 && !full; }
      hold(a.displaced, -1);
    }
    note("%.4f program swap %u job %llu kind %u defer %u offer %u wait %llu %u abort %u", now, w->id, (unsigned long long)j.serial, j.kind, defer, unsigned(a.offer),
         (unsigned long long)serial, wait, a.abortBusy);
    if (wait) { flight.push({w, w->id, serial, 0}); pipe.pending = true; } else complete(w);
    copy();
  }
  void complete(Swap *w)      // swap_complete_gated: the surface the swap replaced is WindowServer's again
  {
    r.completion += w->id != ++completed;
    if (w->frame >= 0 && w->replaced && w->replaced != w->layers.surface[0]) held[indexOf(w->replaced)] = false;
    note("%.4f complete swap %u", now, w->id);
  }
  void jobDone()      // jobDoneAction
  {
    InFlight<Swap, 16>::Entry e; bool any = false;
    while (flight.popDone(done, &e)) { complete(e.swap); any = true; waitSerial = flight.empty() ? 0 : flight.front().serial; }
    if (any && flight.empty()) pipe.swapDone(false);
    const bool wake = power.wakeComplete; power.wakeComplete = false; published |= wake;
    const bool undrawn = undrawnWake; undrawnWake = false; r.woken += undrawn;
    if (any || wake || undrawn) begin();
  }
  void copy()      // the copy thread looks for work
  {
    if (copying || stopped) return;
    if (stopping) { stopped = true; return; }
    bool on;
    if (power.begin(on)) { copying = true; readable = false; at(now + vary(on ? 60 : 20), Powered, on); return; }
    if (!power.canPresent() || !takeJob(slot, busy, &job)) return;
    copying = true; readable = false; jobFrame = frameOf[job.serial];
    double ready = now;
    if (job.holdWatermark) ready = std::max(ready, frames[job.holdWatermark - 1].gpu);
    if (job.fenced) ready = std::max(ready, frames[job.fence - 1].gpu);
    note("%.4f take %llu kind %u refresh %u last %u of %d over %d at %d fence %u %u hold %llu content %llu all %u", now, (unsigned long long)job.serial, job.kind, job.refresh, job.last,
         job.base ? indexOf(job.base) : -1, job.overlay ? int((const int *)job.overlay - cursors) : -1, job.x1, job.fenced, job.fence, (unsigned long long)job.holdWatermark,
         (unsigned long long)job.content, job.frameAll);
    at(std::min(ready, now + (s.stuck || s.late ? s.giveUp : 1e6)), Ready, job.serial);      // the driver's waits give up too (30 s there)
  }
  void ready()      // runJob up to the drawing
  {
    bool ok = (!job.holdWatermark || retired(uint32_t(job.holdWatermark))) && (!job.fenced || retired(job.fence));
    if (job.holdWatermark && !ok && !job.fenced) { job.fenced = true; for (unsigned k = 0; k < frames.size() && frames[k].encoded <= now; k++) job.fence = k + 1; }      // the newest handed out
    const bool waited = job.holdWatermark || job.fenced;
    if (job.kind == Job::kFull && !job.refresh) covered = waited && ok;
    if (!job.refresh) { needFenced = job.fenced; needFence = job.fence; }
    const Verdict v = verdict(job, ok, kRefreshUncovered, covered, !needFenced || (job.refresh ? retired(needFence) : ok));
    if (v != Verdict::Draw) {
      if (v == Verdict::Unfinished) { unfinished = true; if (brings[job.serial] >= 0) { frames[jobFrame].undrawn = true; r.undrawn++; } }
      return finish(false);
    }
    readable = true;
    readFrom = job.kind == Job::kFull ? std::max(now, flipAt) : now;      // the other panel buffer is free after the refresh that took the last flip
    if (brings[job.serial] >= 0) frames[jobFrame].turned = readFrom;
    readEnd = readFrom + (job.kind == Job::kFull ? vary(s.load.turn) : .3); at(readEnd, Read, job.serial);
  }
  void finish(bool drawn)
  {
    const int in = job.base ? indexOf(job.base) : -1;
    if (drawn && in >= 0) {      // what was read is this job's frame, whole and finished, from the first row to the last
      r.drawnInto += content[in] != jobFrame; if (frames[content[in]].gpu > readFrom) (frames[content[in]].undrawn && job.refresh ? r.early : r.unfinished)++;      // early: a retry after a wait gave up
      if (job.kind == Job::kFull && abortSerial != job.serial) {
        unfinished = false; r.order += jobFrame < lastShown;
        flipAt = (std::floor(now / kPeriod) + 1) * kPeriod;
        if (jobFrame != lastShown) { frames[jobFrame].seen = flipAt; r.shown++; lastShown = jobFrame; }
      }
    }
    note("%.4f done %llu drawn %u frame %d", now, (unsigned long long)job.serial, drawn, jobFrame);
    const bool signal = finishJob(busy, &done, waitSerial), undrawn = !signal && s.broken != kNoWake && wakes(job) && unfinished; hold(job, -1); copying = false; undrawnWake |= undrawn;
    if (signal || undrawn) at(now + .05, JobDone);
    copy();
  }
  Outcome run()
  {
    at(0, Tick); if (s.power) at(100, Power); if (s.stopAt) at(s.stopAt, Stop);
    for (double end = 1e18; !events.empty() && events.top().at < end;) {
      const Event e = events.top(); events.pop(); now = e.at;
      switch (e.what) {
      case Tick:
        if (stopping) break;
        at(now + kPeriod, Tick); if (gate.on) { gate.refreshed(); begin(); }
        if (!asking) { asking = true; at(now + 5.6, Ask); }
        if (s.extras && frames.size() < limit && rng() % 6 == 0 && swaps.size() - completed < 8) {      // the cursor alone, or hidden
          SwapLayers l; l.mask = 2; l.surface[1] = rng() % 5 ? &cursors[rng() % 2] : nullptr; l.x1 = int(rng() % 2000); submit(-1, l);
        }
        if (frames.size() >= limit && end == 1e18 && queue.empty() && power.wantedOn) end = std::max(now, frames.back().gpu) + 3000;      // the GPU may be far behind
        break;
      case Ask: ask(); break;
      case Submit: {
        if (stopping) break;
        SwapLayers l; l.mask = 1; l.surface[0] = &pool[frames[e.arg].surface]; l.geometry = {{0, 0, 2560, 1600}, {0, 0, 2560, 1600}};
        if (s.extras && rng() % 5 == 0) { l.mask |= 2; l.surface[1] = &cursors[rng() % 2]; l.x1 = int(rng() % 2000); }
        submit(int(e.arg), l); break;
      }
      case Ready: ready(); break;
      case Read: if (copying && readable && busy.serial == e.arg && now >= readEnd) finish(true); break;
      case Powered: power.finish(e.arg); copying = false; if (power.wakeComplete) at(now + .05, JobDone); copy(); break;
      case JobDone: jobDone(); break;
      case Power: if (stopping) break; power.request(!power.wantedOn); published = power.canPresent(); copy(); if (frames.size() < limit || !power.wantedOn) at(now + 20 + rng() % (power.wantedOn ? 900 : 150), Power); break;
      case Stop: stopping = true; end = now + 1000; copy(); break;
      }
    }
    if (s.stopAt) {      // stopCopies: what still waits gives its references back
      Job j; Busy none;
      if (s.broken == kStopTakesOne) { if (slot.busy) hold(slot.job, -1); } else while (takeJob(slot, none, &j)) hold(j, -1);
    } else {
      r.stuck += completed != swaps.size() || !flight.empty() || slot.busy || busy.serial;
      for (unsigned k = 0; k < frames.size(); k++) r.stuck += frames[k].seen < 0 && !frames[k].displaced && !frames[k].undrawn;      // neither shown nor replaced
      r.never = !frames.empty() && lastShown != int(frames.size()) - 1; if (!r.never && !frames.empty()) r.last = frames.back().seen - frames.back().gpu;      // undrawn once is no excuse for the last one
    }
    for (const auto &[p, n] : references) r.leaked += n != 0;
    std::vector<double> age, sent, behind, before, after;
    for (unsigned k = 20; k < frames.size(); k++) {
      const Frame &f = frames[k]; if (f.seen < 0 || f.turned < 0) continue;
      age.push_back(f.seen - f.start); sent.push_back(f.seen - f.submit); behind.push_back(f.turned - f.gpu); r.late += f.turned - f.gpu > kPeriod;
      if (k > limit / 2 - limit / 4 && k < limit / 2) before.push_back(f.seen - f.start);
      if (k > limit / 2 + 40) after.push_back(f.seen - f.start);
    }
    const auto mean = [](const std::vector<double> &v) { double t = 0; for (double x : v) t += x; return v.empty() ? 0 : t / double(v.size()); };
    std::sort(age.begin(), age.end());
    r.frames = unsigned(frames.size()); r.age = mean(age); r.age95 = age.empty() ? 0 : age[age.size() * 95 / 100]; r.sent = mean(sent); r.behind = mean(behind); r.most = behind.empty() ? 0 : *std::max_element(behind.begin(), behind.end());
    r.before = mean(before); r.after = mean(after);
    double first = -1, last = -1; for (unsigned k = 20; k < frames.size(); k++) if (frames[k].seen >= 0) { if (first < 0) first = frames[k].seen; last = frames[k].seen; }
    r.fps = last > first ? double(r.shown - 20) / (last - first) * 1000 : 0;
    return r;
  }
};
static Setup randomSetup(uint32_t defer, unsigned seed)
{
  std::mt19937 rng(seed); const auto ms = [&](double a, double b) { return std::uniform_real_distribution<>(a, b)(rng); };
  Setup s; s.load = {ms(1, 40), ms(1, 25), ms(0, 6), ms(1, 40), ms(1, 40), ms(1, 25), ms(0, .9)}; s.defer = defer; s.surfaces = 3 + rng() % 2; s.ahead = 1 + rng() % 4;
  s.hold = rng() % 4; s.extras = rng() % 3; s.power = rng() % 3 == 0; s.stuck = rng() % 4 == 0; s.switches = rng() % 3 == 0; s.stopAt = rng() % 4 == 0 ? 200 + rng() % 5000 : 0;
  return s;
}
// the last picture's wait gives up, as a rule after the tick has gone to sleep (2.5 s), and the GPU needs a little longer still
static Setup lateSetup(uint32_t defer, unsigned seed)
{
  std::mt19937 rng(seed + 77); Setup s = randomSetup(defer, seed);
  s.extras = true; s.power = s.stuck = s.switches = false; s.stopAt = 0; s.giveUp = 200 + rng() % 6000; s.late = s.giveUp + 60 + rng() % 400; return s;
}
// the two places by hand: what is merged goes into the newest one, and only a frame that waits makes the next one take the second
template <typename S> static bool places()
{
  if constexpr (requires(S s) { s.ahead; }) {
    using J = decltype(S::job);      // through S, so that the header before mode 3 still compiles
    const auto job = [](uint64_t serial, Job::Kind kind, bool frame, bool refresh) { J j; j.serial = serial; j.kind = kind; j.frame = frame; j.refresh = refresh; return j; };
    S two, one, still; Job gone, j; Busy busy;
    bool ok = offer(two, job(1, Job::kFull, true, false), &gone, true) == Offer::Taken && !two.ahead && offer(two, job(2, Job::kFull, true, false), &gone, true) == Offer::Taken && two.ahead;
    ok &= offer(two, job(3, Job::kCursor, false, false), &gone, true) == Offer::Merged && gone.serial == 2 && two.front.serial == 1 && two.job.serial == 3 && two.job.kind == Job::kFull && two.job.frame;
    ok &= offer(two, job(4, Job::kFull, false, true), &gone, true) == Offer::Dropped && offer(two, job(5, Job::kFull, true, false), &gone, true) == Offer::Merged && gone.serial == 3 && two.front.serial == 1;
    ok &= takeJob(two, busy, &j) && j.serial == 1 && takeJob(two, busy, &j) && j.serial == 5 && !takeJob(two, busy, &j) && !two.busy && !two.ahead;
    ok &= offer(one, job(1, Job::kFull, true, false), &gone) == Offer::Taken && offer(one, job(2, Job::kFull, true, false), &gone) == Offer::Merged && !one.ahead;      // modes 0 to 2
    ok &= offer(still, job(1, Job::kFull, false, true), &gone, true) == Offer::Taken && offer(still, job(2, Job::kCursor, false, false), &gone, true) == Offer::Merged &&      // a refresh and a cursor change: no frame,
          offer(still, job(3, Job::kFull, true, false), &gone, true) == Offer::Merged && !still.ahead && still.job.serial == 3;                                                   // the next one replaces them
    return ok;
  }
  return true;
}
// every event of the modes the old header has too
static int writeLog(const char *path)
{
  logFile = fopen(path, "w"); if (!logFile) { perror(path); return 1; }
  std::mt19937 rng(7);
  for (unsigned i = 0; i < 60; i++) {
    const auto ms = [&](double a, double b) { return std::uniform_real_distribution<>(a, b)(rng); };
    const Times t = {ms(1, 60), ms(1, 60), ms(1, 40), ms(0, .9)};
    for (uint32_t d = 0; d < 3; d++) { note("--- short way %u, mode %u", i, d); run(d, 2 + i % 2, t, 300, i, true); }
  }
  for (unsigned i = 0; i < 300; i++) for (uint32_t d = 0; d < 3; d++) {
    Setup s = randomSetup(d, i); if (!d) s.switches = false;      // switches: between 1 and 2 while running
    note("--- whole way %u, mode %u", i, d); Chain(s, 300, i).run();
  }
  for (unsigned i = 0; i < 200; i++) for (uint32_t d = 0; d < 3; d++) { note("--- last picture late %u, mode %u", i, d); Chain(lateSetup(d, i), 60, i).run(); }
  return fclose(logFile) != 0;
}
static Outcome sweep(uint32_t defer, unsigned runs, unsigned frames, Broken broken = kSound)
{
  Outcome all;
  for (unsigned i = 0; i < runs; i++) { Setup s = randomSetup(defer, i); s.broken = broken; all += Chain(s, frames, i).run(); }
  return all;
}
int main(int argc, char **argv)
{
  if (argc > 2 && !strcmp(argv[1], "log")) return writeLog(argv[2]);
  const unsigned frames = argc > 1 ? unsigned(atoi(argv[1])) : 20000;
  unsigned bad[4] = {}, runs = 0;
  std::mt19937 rng(5);
  for (unsigned i = 0; i < 400; i++) {      // any times: safety only
    const auto ms = [&](double a, double b) { return std::uniform_real_distribution<>(a, b)(rng); };
    const Times t = {ms(1, 60), ms(1, 60), ms(1, 40), ms(0, .9)};
    for (unsigned surfaces = 2; surfaces <= 3; surfaces++)
      for (uint32_t d = 0; d < 4; d++) bad[d] += run(d, surfaces, t, frames / 20, i, true).violations;
    runs++;
  }
  printf("%u random settings, 2 and 3 surfaces, %u frames each: drawn into while read: mode 0 %u, mode 1 %u, mode 2 %u, mode 3 %u\n", runs, frames / 20, bad[0], bad[1], bad[2], bad[3]);
  struct { const char *name; Times t; } const cases[] = {{"CPU turn (18.8 ms)", {17, 8.1, 18.8, .05}}, {"GPU turn (5.1 ms)", {17, 8.1, 5.1, .05}},
    {"GPU turn, WindowServer 15 ms", {15, 8.1, 5.1, .05}}, {"GPU turn, WindowServer 10 ms", {10, 8.1, 5.1, .05}}};
  for (const auto &c : cases)
    for (uint32_t d = 3; d >= 1; d--) { const Result r = run(d, 3, c.t, frames, 1, false);
      printf("%-30s mode %u: %.1f frames a second, %u merged, %u violations\n", c.name, d, r.fps, r.merged, r.violations); }
  const bool byHand = places<Slot>(); printf("the two places by hand: %s\n", byHand ? "good" : "WRONG");
  bool ok = byHand && bad[0] && !bad[1] && !bad[2] && !bad[3];

  puts("\nthe whole way, random times; holds, cursor, refreshes, panel off, a GPU that hangs, 1-4 swaps under way, stops, modes changed while running:");
  const auto line = [](const char *name, const Outcome &o) {
    printf("%-34s %6u frames: %6u shown, %5u displaced (%u with a place free), %4u undrawn; drawn into while wanted %u, shown unfinished %u, out of order %u, "
           "completed out of order %u, references left %u, left over %u, last picture never drawn %u; second place used %u times; retried too early after a wait gave up: %u\n", name, o.frames, o.shown, o.displaced, o.notFull, o.undrawn, o.drawnInto,
           o.unfinished, o.order, o.completion, o.leaked, o.stuck, o.never, o.second, o.early);
  };
  for (uint32_t d = 0; d <= 3; d++) {
    const Outcome o = sweep(d, 1500, frames / 50); char name[40]; snprintf(name, sizeof name, "mode %u", d); line(name, o);
    ok &= d ? !o.bad() : o.drawnInto > 0;
  }
  const Outcome forgotten = sweep(3, 1500, frames / 50, kFrontForgotten), one = sweep(3, 1500, frames / 50, kStopTakesOne);
  line("broken: waiting frame not asked", forgotten); line("broken: stop empties one place", one);
  ok &= forgotten.drawnInto > 0 && one.leaked > 0;
  Outcome own;      // WindowServer's own rule: two swaps under way, three surfaces; nothing goes wrong around it
  for (unsigned i = 0; i < 1500; i++) { Setup s = randomSetup(3, i); s.surfaces = 3; s.ahead = 2; s.power = s.stuck = s.switches = false; s.stopAt = 0; own += Chain(s, frames / 50, i).run(); }
  line("mode 3, two under way", own); ok &= !own.bad() && !own.displaced && own.shown == own.frames;

  puts("\nthe last picture's wait gives up and the GPU still works; nothing else comes (the tick sleeps 2.5 s after the last change):");
  for (double giveUp : {400., 2100., 3000., 30000.}) for (uint32_t d = 1; d <= 4; d++) {
    Setup s; s.load = {15, 12.3, 4.1, 16, 8.3, 7.4, .06}; s.defer = std::min(d, 3u); s.extras = true; s.giveUp = giveUp; s.late = giveUp + 40; s.broken = d == 4 ? kNoWake : kSound;
    const Outcome o = Chain(s, 60, 3).run(); printf("  given up after %5.0f ms, mode %u%-22s ", giveUp, s.defer, d == 4 ? " without the wake-up:" : ":");
    if (o.never) puts("NEVER DRAWN"); else printf("seen %.0f ms after the GPU was done\n", o.last);
    ok &= d == 2 || d == 3 ? !o.bad() : true;
  }
  for (uint32_t d = 1; d <= 4; d++) {
    Outcome o; for (unsigned i = 0; i < 1500; i++) { Setup s = lateSetup(std::min(d, 3u), i); if (d == 4) s.broken = kNoWake; o += Chain(s, 60, i).run(); }
    printf("  1500 random settings, mode %u%-22s last picture never drawn %u times, seen at most %.0f ms after the GPU was done; the copy thread woke the work loop %u times\n", std::min(d, 3u), d == 4 ? " without the wake-up:" : ":", o.never, o.last, o.woken);
    ok &= d == 2 || d == 3 ? !o.bad() && (d == 3) == (o.woken > 0) : o.never > 0 && !o.woken;      // 1 never woke it, and stays so
  }

  puts("\nhow old a picture is when it is seen (WindowServer's rule, start on the grid, holds, turn 7.4 ms, refresh 17.04 ms), means in ms:\n"
       "                                 mode  a second  displaced  start->seen (95 %)  submitted->seen  finished->its turn (longest; longer than a refresh)");
  struct { const char *name; Load l; double stall; } const loads[] = {
    {"encoding 23.6, GPU 8.3 (size 14)", {15, 12.3, 4.1, 23.6, 8.3, 7.4, .06}, 0}, {"encoding 23.6, GPU 16.5 (size 3)", {15, 12.3, 4.1, 23.6, 16.5, 7.4, .06}, 0},
    {"encoding 23.6, GPU 23 (size 7)", {15, 12.3, 4.1, 23.6, 23, 7.4, .06}, 0}, {"encoding 16, GPU 8.3 (size 14)", {15, 12.3, 4.1, 16, 8.3, 7.4, .06}, 0},
    {"encoding 16, GPU 16.5 (size 3)", {15, 12.3, 4.1, 16, 16.5, 7.4, .06}, 0}, {"encoding 16, GPU 23 (size 7)", {15, 12.3, 4.1, 16, 23, 7.4, .06}, 0},
    {"encoding 14, GPU 8.3", {14, 11, 4.1, 14, 8.3, 7.4, .06}, 0}, {"light: encoding 7, GPU 5", {8, 6, 3, 7, 5, 7.4, .06}, 0}, {"light, times +- 50 %", {8, 6, 3, 7, 5, 7.4, .5}, 0},
    {"encoding 14, one stall of 60 ms", {14, 11, 4.1, 14, 8.3, 7.4, .06}, 60}, {"light, one stall of 60 ms", {8, 6, 3, 7, 5, 7.4, .06}, 60},
    {"very light, one stall of 60 ms", {4, 3, 1, 3, 2, 7.4, .06}, 60}};
  for (const auto &l : loads) for (uint32_t d = 1; d <= 3; d++) {
    Setup s; s.load = l.l; s.defer = d; s.stall = l.stall; const Outcome o = Chain(s, frames / 10, 3).run(); ok &= !o.bad();
    printf("%-34s %u    %5.1f     %4u          %5.1f (%5.1f)         %5.1f            %5.1f (%4.1f; %u of %u)", l.name, d, o.fps, o.displaced, o.age, o.age95, o.sent, o.behind, o.most, o.late, o.frames);
    if (l.stall) printf("   start->seen before the stall %.1f, from 40 pictures after it to the end %.1f", o.before, o.after);
    puts("");
  }
  puts(ok ? "DEFER: PASSED" : "DEFER: FAILED");
  return !ok;
}
