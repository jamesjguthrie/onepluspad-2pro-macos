// SPDX-License-Identifier: MIT
// machdep.t30_defer in the driver itself: the text of NativeGopDisplay.cpp's own swap_begin_gated (without its statistics), program_hardware_gated,
// copyLoop, jobDoneAction, completeInFlight, queueRefresh, retainJob, releaseJob and stopCopies (cut out into glue.inc by t30defer-run.sh) with real
// threads for WindowServer, its encoding thread, the GPU, the pointer, the panel's ticks and its power, and with the kernel's calls replaced below.
// The picture of a surface is a plain int that the GPU writes and the display reads, so with -fsanitize=thread a surface drawn into while it is read
// or wanted is a data race. The ticks stop as the driver's do (GopRefresh.h): the panel's interrupt after 120 idle ones, the timer at once.
// usage: t30defer-driver [highest mode=3] [runs=60]
#include "../gop/NativeGopDisplay/GopCompose.h"
#include "../gop/NativeGopDisplay/GopFence.h"
#include "../gop/NativeGopDisplay/GopPanelPower.h"
#include "../gop/NativeGopDisplay/GopRefresh.h"
#include "../T30MaliHold.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mach/mach_time.h>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <thread>
#include <vector>
using gopcompose::Job; using gopcompose::Rect; using namespace std::chrono_literals;
// ------------------------------------------------------------------------------------------------ the kernel's side, as little as the text needs
typedef int32_t IOReturn; typedef uint32_t UInt32;
constexpr IOReturn kIOReturnSuccess = 0, kIOReturnNotReady = -1, kIOReturnTimeout = gopfence::kTimeout;
struct OSObject { mutable std::atomic<int> refs{1}; void retain() const { refs++; } void release() const { if (--refs < 1) { puts("released once too often"); abort(); } } };
struct IOSurface : OSObject { int picture = -1; bool cursor = false; bool free = true; };      // free: WindowServer's to draw into (under the gate)
struct IOService; struct IOLock { std::mutex m; std::condition_variable_any changed; };
struct IOInterruptEventSource { std::mutex m; std::condition_variable *wake; bool pending = false; void interruptOccurred(void *, void *, int) { { std::lock_guard l(m); pending = true; } wake->notify_all(); } };
struct IOMFBSwapIORequest { alignas(16) uint8_t bytes[256] = {}; };
struct IOTimerEventSource { uint64_t due = 0; void cancelTimeout() { due = 0; } IOReturn wakeAtTime(uint64_t t) { due = t; return 0; } IOReturn setTimeoutUS(UInt32) { return 0; } };
enum { THREAD_UNINT, kPEDisableScreen, kErhaiTraceSwapProgram, kErhaiTraceFenceDone };
static void IOLockLock(IOLock *l) { l->m.lock(); }
static void IOLockUnlock(IOLock *l) { l->m.unlock(); }
static void IOLockFree(IOLock *) {}
static void IOLockSleep(IOLock *l, const void *, int) { l->changed.wait(l->m); }
static void IOLockWakeup(IOLock *l, const void *, bool) { l->changed.notify_all(); }
static mach_timebase_info_data_t timebase() { mach_timebase_info_data_t b; mach_timebase_info(&b); return b; }
static const mach_timebase_info_data_t kBase = timebase();
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t * kBase.numer / kBase.denom; }
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *t) { *t = ns * kBase.denom / kBase.numer; }
static void iomfbUpdateSwapInfoState(void *, IOMFBSwapIORequest *, int) {}
static void PE_initialize_console(void *, int) {}
static void t30ReleaseScreenTrace() {}
#define GOPLOG(...) do { if (0) printf(__VA_ARGS__); } while (0)
#define OSSafeReleaseNULL(x) (x = nullptr)
template <typename... A> static void erhaiTrace(void *, A...) {}
static uint64_t ioSurfaceWidth(IOSurface *) { return 2560; }
static uint64_t ioSurfaceHeight(IOSurface *) { return 1600; }
static uint64_t ioSurfaceBytesPerRow(IOSurface *) { return 10240; }
static uint32_t ioSurfacePixelFormat(IOSurface *) { return gopcompose::kFormatBGRA; }
constexpr size_t kSwapID = 0, kSwapLayers = 4, kSwapDirtyValid = 5, kSwapMainSurface = 16, kSwapLayer1X = 49, kSwapLayer1Y = 53, kSwapLayerSourceRect = 60, kSwapLayerDestRect = 76, kSwapDirtyRegion = 92, kSwapNext = 112, kSwapPrev = 120, kSwapDropReasons = 128, kCurrentSwap = 0, kSwapQueueFirst = 8, kSwapQueueLast = 16;
constexpr unsigned kSwapLayerCount = gopcompose::kLayers;
static volatile uint32_t gT30Defer = 2;

constexpr auto kTick = 400us;      // a refresh here
struct NativeGopDisplay : OSObject {
  // ---- the driver's own, as declared there
  alignas(16) uint8_t family[32] = {}; uint64_t fSubmitTime[16] = {}, fFenceWaits = 0, fFenceWaitNs = 0, fFenceWaitMaxNs = 0;
  struct { unsigned long v_width = 2560, v_height = 1600; } fVideo; gopcompose::SwapSequence fSequence;
  uint64_t fPeriodFrames = 0, fDirtyFrames = 0, fDirtyFramesAll = 0, fLastShape = 0, fFrames = 0, fShapeChanges = 0, fSwapGaps = 0, fFirstFrameMs = 0, fLastFrameTime = 0, fSecondStart = 0, fSecondFrames = 0, fPeakFps = 0;
  uint32_t fDamageMode = 0, fDirtyLogs = 0, fCursorMode = 1, fDefer = 2, fInFlightCount = 0, fPanelSystem = 0, fPanelAPI = 0, fCopyMode = 0; void *fTrace = nullptr;
  IOLock *fSwapWaitLock = new IOLock, *fCopyLock = new IOLock; gopcompose::SwapSyncTable fSwapSync; gopcompose::Pipeline fPipe; bool fFlipMode = false;
  gopcompose::Slot fSlot; gopcompose::Busy fBusy; uint64_t fDoneSerial = 0, fWaitSerial = 0; volatile uint64_t fAbortSerial = 0; uint64_t fCopyRequestTime = 0, fCopiesSkipped = 0, fWakeLate = 0, fWakeMaxNs = 0, fAbSwitches = 0;
  gopcompose::InFlight<IOMFBSwapIORequest, 16> fInFlight; uint64_t fDeferred = 0, fDeferNs = 0, fDeferMaxNs = 0, fPendingRelbufAbs = 0; volatile uint64_t fLastLatchAbs = 0;
  bool fCopyStop = false, fCopyThreadDone = false, fCopyAB = false, fShotEnabled = false, fPanelNeedsWake = false, fBacklightCallout = false; volatile bool fLastFlipped = false; volatile uint32_t fCopyModeWanted = 0; uint64_t fShotEpoch = 0;
  gopcompose::PanelPower fPanelPower; IOService *fPanelTouch = nullptr; IOInterruptEventSource *fJobDone = nullptr; volatile bool fUnfinished = false; bool fUndrawnWake = false; bool fFrameCovered = false, fNeedFenced = false; uint32_t fNeedFence = 0;
  void program_hardware_gated(); static void jobDoneAction(OSObject *, IOInterruptEventSource *, int); bool completeInFlight(); void retainJob(const Job &); void releaseJob(const Job &);
  void queueRefresh(const Job &); void copyLoop(); void stopCopies(); IOReturn swap_begin_gated();
  IOTimerEventSource timer, *fVBL = &timer; IOInterruptEventSource *fVsyncEvent = nullptr; goprefresh::VsyncGate fT30Gate; bool fDpuPanel = true, fPowerPublished = true, fPowerPublishedOn = true, fHwVsyncLive = true;
  bool fVblStopped = false, fVblIdleStop = true, fVblDarkStop = true, fVblIdle = false, fThumbRequested = false; uint64_t fVBLDue = 0, fPeriodNs = kTick / 1ns, fDropped = 0, fRetries = 0, fThumbPeriod = 0, fThumbNext = 0, fBehind = 0, fStalled = 0, fIdleStops = 0;
  uint32_t fRefreshPolicy = gopcompose::kRefreshUncovered, fRefreshHz = 60, fVblStops = 0;
  // ---- replaced
  void setProperty(const char *, uint64_t, int) {}
  void noteLayers(const gopcompose::SwapLayers &l, uint32_t swapID) { std::lock_guard g(seenGate); if ((l.mask & 1) && l.surface[0]) current = handed[swapID]; meant[fPipe.content + 1] = current; }      // the next job's
  void armGpuFenceDeadline(uint32_t) {}
  void releaseSurfaceMaps() {}
  bool clean_queue_gated(); bool swapNotDue(IOMFBSwapIORequest *) { return false; } void dropSwap_gated(IOMFBSwapIORequest *, bool) { abort(); } void reconcileIdle_gated() {}
  bool vsyncClientsWanted() { return false; } uint64_t effectivePeriodAbs() { return 0; } void ensureDpuVsync() {} void dpuVsyncActivity() { fT30Gate.wanted(fHwVsyncLive); }
  void backlightCallout(bool) {}
  void setFlippedSurface(IOSurface *, const gopcompose::BaseGeometry &) {}
  bool gpuHoldSnapshot(DisplayHoldSnapshot *out) { std::lock_guard l(gpuGate); *out = holds.holds.snapshot(); return true; }
  bool gpuFence(uint32_t *fence, uint32_t *retiredOut = nullptr) { std::lock_guard l(gpuGate); *fence = given; if (retiredOut) *retiredOut = retired; return true; }
  bool gpuRetired(uint32_t fence) { std::lock_guard l(gpuGate); return int32_t(retired - fence) >= 0; }
  IOReturn waitGpuHold(uint64_t watermark, DisplayHoldWaitResult *out)
  {
    std::unique_lock l(gpuGate); const auto until = std::chrono::steady_clock::now() + giveUp;
    return holds.wait(watermark, [&] { return gpuChanged.wait_until(l, until) != std::cv_status::timeout; }, [] { return mach_absolute_time(); }, out) ? kIOReturnSuccess : kIOReturnTimeout;
  }
  gopfence::Outcome waitGpuFence(uint32_t fence)
  {
    std::unique_lock l(gpuGate);
    return gpuChanged.wait_for(l, giveUp, [&] { return int32_t(retired - fence) >= 0; }) ? gopfence::Outcome::Retired : gopfence::Outcome::Timeout;
  }
  void setPanelPower(bool, uint32_t, uint32_t) { nap(300); }
  void publishDisplayPower(bool on) { fPowerPublishedOn = on; }
  void runJob(const Job &job, bool ok, bool covered, bool *flipped)      // the driver's head of it, then the turn: a slow read of the surfaces
  {
    *flipped = false;
    if (job.kind == Job::kFull && !job.refresh) fFrameCovered = covered;
    if (!job.refresh) { fNeedFenced = job.fenced; fNeedFence = job.fence; }
    switch (gopcompose::verdict(job, ok, gopcompose::kRefreshUncovered, fFrameCovered, !fNeedFenced || (job.refresh ? gpuRetired(fNeedFence) : ok))) {
    case gopcompose::Verdict::NotNeeded: return;
    case gopcompose::Verdict::Unfinished: undrawn += !job.refresh; undrawnAsleep += !job.refresh && !ticking; __atomic_store_n(&fUnfinished, true, __ATOMIC_RELEASE); return;
    case gopcompose::Verdict::Draw: break;
    }
    const auto *base = static_cast<const IOSurface *>(job.base), *overlay = static_cast<const IOSurface *>(job.overlay);
    const int first = base ? base->picture : -1, glyph = overlay ? overlay->picture : -1;
    { std::lock_guard l(seenGate); other += base && first != meant[job.content]; }
    nap(job.kind == Job::kFull ? turn : 20);
    if ((base && base->picture != first) || (overlay && overlay->picture != glyph)) torn++;
    if (base && job.kind == Job::kFull) { if (first < lastSeen) backwards++; lastSeen = first; std::lock_guard l(seenGate); seen.insert(first); }
    __atomic_store_n(&fUnfinished, false, __ATOMIC_RELEASE);
  }
  void swap_complete_gated();
  // ---- the world around it
  std::recursive_mutex gate; std::condition_variable_any gateChanged; std::deque<IOMFBSwapIORequest *> outstanding; std::chrono::milliseconds giveUp = 20s;      // giveUp: the waits for the GPU (30 s there)
  std::mutex gpuGate; std::condition_variable gpuChanged; T30MaliHold holds; uint32_t given = 0, retired = 0;
  std::mutex seenGate; std::map<uint32_t, int> handed; std::map<uint64_t, int> meant; int current = -1; std::set<int> seen;      // handed: the picture by swap, meant: by content
  int lastSeen = -1; unsigned turn = 100; std::atomic<unsigned> torn{0}, other{0}, backwards{0}, wrongOrder{0}, undrawn{0}, undrawnAsleep{0}; std::atomic<bool> ticking{false};
  const IOSurface *shownBase = nullptr, *shownCursor = nullptr; unsigned incomplete = 0;
  static void nap(unsigned us) { thread_local std::mt19937 rng(unsigned(std::hash<std::thread::id>()(std::this_thread::get_id()))); std::this_thread::sleep_for(std::chrono::microseconds(us / 2 + rng() % (us + 1))); }
};
template <typename T> static T &at(void *o, size_t offset) { return *reinterpret_cast<T *>(static_cast<uint8_t *>(o) + offset); }
template <typename T> static T &at(NativeGopDisplay *d, size_t offset) { return *reinterpret_cast<T *>(d->family + offset); }
template <typename T> static T &at(IOMFBSwapIORequest *s, size_t offset) { return *reinterpret_cast<T *>(s->bytes + offset); }
#include "glue.inc"

void NativeGopDisplay::swap_complete_gated()      // the family: in order, and what the swap took off the screen is WindowServer's again
{
  IOMFBSwapIORequest *swap = at<IOMFBSwapIORequest *>(this, kCurrentSwap); at<IOMFBSwapIORequest *>(this, kCurrentSwap) = nullptr;
  if (outstanding.empty() || outstanding.front() != swap) wrongOrder++;
  std::erase(outstanding, swap);
  for (unsigned layer = 0; layer < 2; layer++) {
    if (!(at<uint8_t>(swap, kSwapLayers) >> layer & 1)) continue;
    const IOSurface *&shown = layer ? shownCursor : shownBase; const IOSurface *next = at<IOSurface *>(swap, kSwapMainSurface + 8 * layer);
    if (shown && shown != next) const_cast<IOSurface *>(shown)->free = true;
    shown = next;
  }
  delete swap; gateChanged.notify_all();
}
bool NativeGopDisplay::clean_queue_gated() { return !at<IOMFBSwapIORequest *>(this, kCurrentSwap) && at<IOMFBSwapIORequest *>(this, kSwapQueueFirst); }

struct Setup { uint32_t defer; unsigned ahead, surfaces; bool hold, pointer, power, switches, stopEarly; unsigned frames, work, encode, gpu, turn; bool timer = false; unsigned giveUp = 0, late = 0; bool back = false, crossing = false; };      // timer: the ticks are the timer's; giveUp,
      // late (ms): the waits end after the one, the last picture is finished after the other; back: then the mode goes back to 2, with a swap that changes nothing
struct Outcome { unsigned frames = 0, shown = 0, torn = 0, other = 0, backwards = 0, order = 0, leaked = 0, stuck = 0, skipped = 0, bothAtStop = 0, undrawn = 0, asleep = 0, woken = 0, never = 0; double after = 0; };
template <typename S> static bool bothTaken(const S &slot) { if constexpr (requires { slot.ahead; }) return slot.ahead; else return false; }      // the header before has one place
static Outcome run(const Setup &s, unsigned seed)
{
  NativeGopDisplay d; Outcome r; std::condition_variable loopWake; IOInterruptEventSource jobDone; jobDone.wake = &loopWake; d.fJobDone = &jobDone; d.turn = s.turn; gT30Defer = s.defer; d.fDefer = s.defer; d.holds.on = s.hold; IOInterruptEventSource refreshed; refreshed.wake = &loopWake; d.fVsyncEvent = &refreshed; d.fHwVsyncLive = !s.timer; at<IOMFBSwapIORequest **>(&d, kSwapQueueLast) = &at<IOMFBSwapIORequest *>(&d, kSwapQueueFirst);
  if (s.giveUp) d.giveUp = std::chrono::milliseconds(s.giveUp);
  std::vector<IOSurface> pool(s.surfaces), glyphs(3); std::atomic<bool> quit{false}, ended{false}; const int ws = 1; constexpr int32_t kPid = 150;
  struct Work { IOSurface *surface; int picture; uint64_t ticket; uint32_t fence; std::atomic<bool> *submitted; }; std::deque<Work> encode, gpu;
  std::condition_variable encodeChanged; bool over = false; uint32_t lastID = 0; std::chrono::steady_clock::time_point finished;
  // swap_submit: what the picture waits for is noted now, the family programs it when it can. crossing: a pointer's swap notes its fence and is overtaken by a
  // picture before the gate; mergeJobs has to keep the later fence, or the picture is read unfinished (until 2026-12-28 it kept the newer job's, in every mode).
  std::mutex handing;
  auto submit = [&](unsigned mask, IOSurface *base, IOSurface *glyph, int picture = -1) {
    std::unique_lock one(handing, std::defer_lock); if (!s.crossing) one.lock();
    DisplayHoldSnapshot h; d.gpuHoldSnapshot(&h); uint32_t fence = 0; if (!h.watermark) d.gpuFence(&fence);
    if (s.crossing && !(mask & 1)) NativeGopDisplay::nap(500);
    std::lock_guard l(d.gate); auto *w = new IOMFBSwapIORequest; at<uint32_t>(w, kSwapID) = ++lastID; at<uint8_t>(w, kSwapLayers) = uint8_t(mask);
    if (base) { std::lock_guard k(d.seenGate); d.handed[at<uint32_t>(w, kSwapID)] = picture; }
    at<IOSurface *>(w, kSwapMainSurface) = base; at<IOSurface *>(w, kSwapMainSurface + 8) = glyph;
    d.fSwapSync.record(at<uint32_t>(w, kSwapID), h.watermark, !h.watermark, fence);
    IOMFBSwapIORequest **&last = at<IOMFBSwapIORequest **>(&d, kSwapQueueLast); at<IOMFBSwapIORequest **>(w, kSwapPrev) = last; *last = w; last = &at<IOMFBSwapIORequest *>(w, kSwapNext);
    d.outstanding.push_back(w); d.dpuVsyncActivity(); d.swap_begin_gated();
  };
  std::thread copier([&] { d.copyLoop(); });
  std::thread loop([&] {      // the work loop: the copy thread's interrupts and the panel's ticks
    std::mt19937 g(seed + 9); auto tick = std::chrono::steady_clock::now();
    while (!ended) {
      { std::unique_lock l(jobDone.m); loopWake.wait_until(l, tick, [&] { return jobDone.pending || ended; });
        if (jobDone.pending) { jobDone.pending = false; l.unlock(); std::lock_guard c(d.gate); IOLockLock(d.fCopyLock); r.woken += d.fUndrawnWake; IOLockUnlock(d.fCopyLock); d.jobDoneAction(&d, nullptr, 0); d.ticking = d.fT30Gate.on || d.timer.due; } }
      if (std::chrono::steady_clock::now() < tick) continue;
      tick = std::chrono::steady_clock::now() + kTick; std::lock_guard c(d.gate); Job j;
      const bool counted = d.fT30Gate.on; if (counted) d.fT30Gate.refreshed();      // t30VsyncLine: this one still counts, then the interrupt may be off
      if (counted || (d.timer.due && mach_absolute_time() >= d.timer.due)) d.swap_begin_gated();
      d.ticking = d.fT30Gate.on || d.timer.due;
      if (g() % 40 == 0 && !quit && d.fPipe.forcedRefreshJob(&j)) d.queueRefresh(j);
      if (s.switches && g() % 5 == 0) __atomic_store_n(&gT30Defer, 1 + g() % s.defer, __ATOMIC_RELEASE);
    }
  });
  std::thread encoder([&] {
    std::unique_lock l(d.gpuGate);
    for (;;) {
      encodeChanged.wait(l, [&] { return over || !encode.empty(); }); if (encode.empty()) return;
      Work w = encode.front(); encode.pop_front(); l.unlock(); NativeGopDisplay::nap(s.encode); l.lock();
      w.fence = ++d.given; d.holds.submitted(kPid, w.fence); gpu.push_back(w); bool wake, asked = true;
      if (w.ticket) d.holds.call(&ws, kPid, &asked, w.ticket, kDisplayHoldOpTakeOrEnd, &wake);
      *w.submitted = true; d.gpuChanged.notify_all();
    }
  });
  std::thread card([&] {
    std::unique_lock l(d.gpuGate);
    for (;;) {
      d.gpuChanged.wait(l, [&] { return over || !gpu.empty(); }); if (gpu.empty()) return;
      const Work w = gpu.front(); gpu.pop_front(); l.unlock(); w.surface->picture = -2; NativeGopDisplay::nap(s.gpu); if (s.late && w.picture == int(s.frames) - 1) { std::this_thread::sleep_for(std::chrono::milliseconds(s.late)); finished = std::chrono::steady_clock::now(); } w.surface->picture = w.picture; l.lock();
      d.retired = w.fence; d.gpuChanged.notify_all();
    }
  });
  std::thread pointer([&] {
    std::mt19937 g(seed + 3); int n = 0;
    while (s.pointer && !quit) {
      NativeGopDisplay::nap(300); IOSurface *glyph = nullptr;
      { std::lock_guard l(d.gate); if (!d.fFrames || d.outstanding.size() > 6) continue; if (g() % 5) for (IOSurface &c : glyphs) if (c.free) { glyph = &c; c.free = false; break; } }
      if (glyph) glyph->picture = n++;
      submit(2, nullptr, glyph);
    }
  });
  std::thread power([&] {
    bool on = true; std::mt19937 g(seed + 4);
    while (s.power && (!quit || (!on && !s.stopEarly))) {
      NativeGopDisplay::nap(on ? 6000 : 1500); on = !on;
      std::lock_guard l(d.gate); IOLockLock(d.fCopyLock); if (!on) d.publishDisplayPower(false); if (d.fPanelPower.request(on)) IOLockWakeup(d.fCopyLock, &d.fSlot, true); if (on && d.fPanelPower.canPresent()) d.publishDisplayPower(true); IOLockUnlock(d.fCopyLock);
    }
  });
  std::deque<std::atomic<bool>> submitted(s.frames); std::mt19937 g(seed); const unsigned stopAt = s.stopEarly ? s.frames / 2 + g() % (s.frames / 2) : s.frames; bool asked = false, wake;
  { std::lock_guard l(d.gpuGate); d.holds.call(&ws, kPid, &asked, 0, kDisplayHoldOpTakeOrEnd, &wake); if (d.holds.holds.slotCount) d.holds.holds.releaseOwner(&ws); }      // the plugin's first question
  for (unsigned k = 0; k < stopAt; k++) {      // WindowServer's main thread
    IOSurface *to = nullptr;
    {
      std::unique_lock l(d.gate);
      const bool came = d.gateChanged.wait_for(l, 10s, [&] { unsigned pictures = 0; for (auto *w : d.outstanding) pictures += at<uint8_t>(w, kSwapLayers) & 1; if (pictures >= s.ahead) return false; for (IOSurface &p : pool) if (p.free) { to = &p; return true; } return false; });
      if (!came) { r.stuck++; break; }
      to->free = false;
    }
    NativeGopDisplay::nap(s.work); r.frames++;
    uint64_t ticket; { std::lock_guard l(d.gpuGate); ticket = d.holds.call(&ws, kPid, &asked, 0, kDisplayHoldOpTakeOrEnd, &wake); encode.push_back({to, int(k), ticket, 0, &submitted[k]}); encodeChanged.notify_all(); }
    if (!ticket) { std::unique_lock l(d.gpuGate); d.gpuChanged.wait(l, [&] { return submitted[k].load(); }); }
    submit(1, to, nullptr, int(k));
  }
  if (s.back) { __atomic_store_n(&gT30Defer, 2, __ATOMIC_RELEASE); submit(2, nullptr, nullptr); }
  quit = true; pointer.join(); power.join();
  if (!s.stopEarly && !r.stuck) {      // everything handed over is answered
    std::unique_lock l(d.gate); if (!d.gateChanged.wait_for(l, 10s, [&] { return d.outstanding.empty(); })) r.stuck++;
    l.unlock(); for (unsigned i = 0; i < 4000; i++) { IOLockLock(d.fCopyLock); const bool idle = !d.fSlot.busy && !d.fBusy.serial; IOLockUnlock(d.fCopyLock); if (idle) break; std::this_thread::sleep_for(1ms); }
    if (s.late) {      // nothing else comes: the last picture has to be drawn all the same, once the GPU is done
      const auto drawn = [&] { std::lock_guard k(d.seenGate); return d.seen.count(int(s.frames) - 1) != 0; }; const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(s.late + 1000);
      while (!drawn() && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(1ms);
      std::lock_guard k(d.gpuGate); if (!drawn()) r.never++; else r.after = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - finished).count();
    }
  }
  ended = true; loopWake.notify_all(); loop.join();
  IOLockLock(d.fCopyLock);
  r.bothAtStop = bothTaken(d.fSlot);
  IOLock *const lock = d.fCopyLock; IOLockUnlock(d.fCopyLock);
  d.stopCopies(); copier.join(); delete lock;
  { std::lock_guard l(d.gpuGate); over = true; } encodeChanged.notify_all(); d.gpuChanged.notify_all(); encoder.join(); card.join();
  for (const void *p : d.fPipe.layers.surface) if (p) static_cast<const OSObject *>(static_cast<const IOSurface *>(p))->release();
  for (const IOSurface &p : pool) r.leaked += p.refs != 1;
  for (const IOSurface &p : glyphs) r.leaked += p.refs != 1;
  for (auto *w : d.outstanding) delete w;
  delete d.fSwapWaitLock;
  r.shown = unsigned(d.seen.size()); r.torn = d.torn; r.other = d.other; r.backwards = d.backwards; r.order = d.wrongOrder; r.skipped = unsigned(d.fCopiesSkipped); r.undrawn = d.undrawn; r.asleep = d.undrawnAsleep;
  return r;
}
int main(int argc, char **argv)
{
  const uint32_t highest = argc > 1 ? uint32_t(atoi(argv[1])) : 3; const unsigned runs = argc > 2 ? unsigned(atoi(argv[2])) : 60; const int kinds = argc > 3 ? 3 : 4; bool ok = true;      // a third argument: a driver from before the later fence
  for (uint32_t mode = 1; mode <= highest; mode++) for (int kind = 0; kind < kinds; kind++) {
    Outcome all; unsigned both = 0;
    for (unsigned i = 0; i < runs; i++) {
      std::mt19937 g(i * 3 + 1); const auto us = [&](unsigned a, unsigned b) { return a + g() % (b - a); };
      Setup s = {mode, 2, 3, true, false, false, false, false, 60, us(20, 300), us(20, 400), us(20, 400), us(20, 300)};      // WindowServer's own rule
      if (kind) { s.ahead = 1 + g() % 4; s.surfaces = 3 + g() % 2; s.hold = g() % 4; s.pointer = g() % 3; s.power = g() % 2; s.switches = g() % 2; s.stopEarly = kind == 2; }
      if (kind == 3) { s.crossing = s.pointer = true; s.hold = false; s.power = false; }      // two threads hand over at once; without the hold only the fence says when a picture is finished
      if (s.stopEarly) s.turn += 600;      // so that something waits when the stop comes
      const Outcome o = run(s, i);
      all.frames += o.frames; all.shown += o.shown; all.torn += o.torn; all.other += o.other; all.backwards += o.backwards; all.order += o.order; all.leaked += o.leaked; all.stuck += o.stuck; all.skipped += o.skipped; both += o.bothAtStop;
    }
    const bool good = !all.torn && !all.other && !all.backwards && !all.order && !all.leaked && !all.stuck && (mode != 3 || kind || (all.shown + all.skipped == all.frames && all.skipped * 100 <= all.frames));      // times are a hundredth
    // of the real ones: a picture made in the moment between a job's end and the next one's start can find both places full (mode 2: its one)
    printf("mode %u, %-46s %5u frames, %5u shown, %4u jobs displaced; changed while read %u, not the picture meant %u, backwards %u, completed out of order %u, references left %u, stuck %u; both places full at the stop %u times%s\n", mode,
           kind == 0 ? "two under way, three surfaces" : kind == 1 ? "anything: pointer, panel off, modes, 1-4 ahead" : kind == 2 ? "the same, stopped in the middle" : "two threads hand over at once", all.frames, all.shown, all.skipped, all.torn, all.other, all.backwards, all.order, all.leaked, all.stuck, both, good ? "" : "   WRONG");
    ok &= good;
  }
  // The last picture's wait gives up after the ticks have gone to sleep, and the GPU still works. 2: its own swap waits, so the ticks go on, and wakes the work loop. 3: the copy thread has to. 1 (and 0) never did, and stays so.
  for (uint32_t mode = 1; mode <= highest; mode++) {
    Outcome all; unsigned tries = 0;
    for (unsigned i = 0; i < (mode == 3 ? 8 : 4); i++) {
      const Outcome o = run({mode, 2, 3, !(i & 1), false, false, false, false, 12, 100, 100, 100, 100, bool(i & 2), 250, 450, i >= 4}, i);
      tries++; all.undrawn += o.undrawn; all.asleep += o.asleep; all.woken += o.woken; all.never += o.never; all.stuck += o.stuck; all.torn += o.torn; all.other += o.other; all.order += o.order; all.leaked += o.leaked; all.after = std::max(all.after, o.after);
    }
    const bool good = (mode == 2 || all.asleep == tries) && all.undrawn == tries && !all.stuck && !all.torn && !all.other && !all.order && !all.leaked && (mode == 1 || !all.never) && all.woken == (mode == 3 ? tries : 0);
    printf("mode %u, last picture given up while the ticks sleep: %u times (%u asleep), never drawn %u, drawn at most %.1f ms after the GPU was done, the copy thread woke the work loop for it %u times; changed while read %u, not the picture meant %u, out of order %u, references left %u, stuck %u%s\n",
           mode, all.undrawn, all.asleep, all.never, all.after, all.woken, all.torn, all.other, all.order, all.leaked, all.stuck, good ? "" : "   WRONG");
    ok &= good;
  }
  puts(ok ? "DRIVER: PASSED" : "DRIVER: FAILED");
  return !ok;
}
