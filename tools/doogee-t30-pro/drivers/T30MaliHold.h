// SPDX-License-Identifier: BSD-2-Clause-Patent
// Display holds. WindowServer's compositor thread commits a frame with commitAndWaitUntilSubmitted, and with the Metal plugin's encoding
// thread that wait lasts until this thread has translated the whole frame: the two threads' work on a frame added up instead of
// overlapping (metal49: 13.5 ms and 15.5 ms, a frame each 26 ms, the GPU idle for a quarter of it). With a hold the commit returns at
// once: the plugin takes a hold (a ticket), WindowServer swaps, and the display waits for the hold's end before it asks for the GPU's
// fence. The plugin ends the hold once the frame's chains are with this driver. Protocol and tracker are upstream's (DisplayHold.h; the
// plugin's side is displayhold in NativeBridgeMetalFrontend.mm, the display's is NativeGopDisplay's gpuHoldSnapshot and waitGpuHold).
// This is the part between them, without IOKit, so the host test (tests/t30hold-host.cpp) runs what the driver runs.
// Every call under the driver's gate.
#pragma once
#include "gop/include/DisplayHold.h"

struct T30MaliHold {
  DisplayHoldTracker holds;
  uint32_t on = 1;      // kern.t30_hold: 0 refuses new holds, the plugin then waits for each frame's submission as before
  uint64_t taken = 0, refused = 0, ended = 0, abandoned = 0, orphaned = 0, synced = 0;
  uint64_t waits = 0, slept = 0, late = 0, waitNs = 0, maxNs = 0;      // the display's waits; slept: those that found the hold still open

  // The plugin's call: the ticket to answer (0: none). asked: this connection has asked before. The first question is the plugin's probe
  // whether there are holds at all; it asks once in its life, so the switch must not answer that one. wake: a wait may be over.
  uint64_t call(const void *owner, int32_t pid, bool *asked, uint64_t ticket, uint32_t op, bool *wake)
  {
    *wake = false;
    if (op == kDisplayHoldOpNoteSync) { synced++; return 0; }
    if (op == kDisplayHoldOpAbandon) { if (holds.abandon(owner, ticket)) { abandoned++; *wake = true; } return 0; }
    if (op != kDisplayHoldOpTakeOrEnd) return 0;
    if (ticket) { if (holds.end(owner, pid, ticket)) { ended++; *wake = true; } return 0; }
    if (*asked && !on) { refused++; return 0; }
    *asked = true;
    const uint64_t t = holds.take(owner, pid);
    if (t) taken++; else refused++;
    return t;
  }
  // A connection that closes, or whose process died, gives back what it still held: true when a wait may be over
  bool close(const void *owner)
  {
    const uint32_t n = holds.releaseOwner(owner);
    orphaned += n;
    return n;
  }
  // A chain was handed in by a process: what its holds' ends name. One ring: a fence here counts as passed when it and all before it are
  // done, whichever job slot they used.
  void submitted(int32_t pid, uint64_t fence) { if (pid > 0) holds.noteSubmit(pid, 0, uint32_t(fence)); }

  // The display's wait until every hold up to the watermark has ended. sleep() returns false when the time is up. now() in ns.
  template <typename Sleep, typename Now> bool wait(uint64_t watermark, Sleep sleep, Now now, DisplayHoldWaitResult *out)
  {
    *out = DisplayHoldWaitResult{};
    out->watermark = watermark;
    waits++;
    if (!holds.drained(watermark)) {
      const uint64_t began = now();
      slept++;
      bool more = true;
      while (more && !holds.drained(watermark)) more = sleep();
      const uint64_t ns = now() - began;
      waitNs += ns;
      if (ns > maxNs) maxNs = ns;
    }
    const bool ok = holds.drained(watermark);
    if (!ok) late++;
    out->timedOut = !ok;
    holds.collectFences(watermark, out->fences, &out->fenceCount);
    return ok;
  }
  void anew() { taken = refused = ended = abandoned = orphaned = synced = waits = slept = late = waitNs = maxNs = 0; }
};
