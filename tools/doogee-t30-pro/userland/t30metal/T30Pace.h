// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30Pace.h   when WindowServer starts its next update: the pace word "steady" (T30MaliMetalPlugin.mm). Slots lie one refresh of the panel apart, at a
// fixed place in it; each slot is for one start. A start that comes late uses up its own slot, so the next one is due less than a refresh later: a late
// timer or a late picture costs nothing afterwards ("last start + a refresh" adds every delay up). All times are seconds of the host's clock.
// -nextWakeupTime is one question with three meanings; what SkyLight calls just before tells them apart:
//   the scheduler (nothing before it): when may the next update start?     the next free slot, or now
//   a pass (-canUpdateWithFlags:, then -vblDelta): it only compares        more than 1.25 refreshes after the last update, or the pass is put off
//   the timer's callback and others (-vblDelta): the time of the picture   the end of the slot, as QuartzCore's own answer is the next refresh
// CoreAnimation draws its animations at the picture's time. So it must grow by whole refreshes, and must not be past: an animation committed after it
// shows its end for one picture (work/metal63/pace/frametime.mm).
// No system calls: work/metal63/pace/pacetest.cpp and pacesim.cpp run this file.
#pragma once
#include <math.h>

struct T30Pace {
  static constexpr double kDelay=0.0005;      // SkyLight's updater delay: it adds this to the answers it takes as times
  static constexpr double kEarly=0.001;       // a start this little before a slot belongs to it
  static constexpr double kTiming=0.0003;     // from -vblDelta to the ask that belongs to it (33 instructions; one timer reads a preference between them)
  static constexpr double kPass=0.005;        // from the callback's ask to "can update" and from there to the pass's ask; a new pass says both again
  static constexpr double kPrepare=0.030;     // from there to the update's begin (3.5 ms in a window drag)
  double period=1.0/60,phase=0;               // one refresh; where in it the slots lie
  double tick=0; bool panel=false;            // a refresh, any one; the panel's own (else QuartzCore's grid, taken from its answers)
  double start=0,began=0;                     // the last update's start and begin
  double timing=0,callback=0;                 // the last -vblDelta; the last ask for a picture's time
  double pass=0,refused=0; bool compare=false;  // the start of the pass that may update; the last "can update: no"; the pass has yet to compare

  void refresh(double at,double length) {tick=at;period=length;panel=true;}
  void noRefresh(double length) {period=length;panel=false;}
  void canUpdate(bool yes,double now) {
    compare=yes;refused=yes?0:now;
    pass=!yes?0:now-callback<kPass?callback:now;      // the callback's own ask, so that the picture's time and the slot used up are of the same slot
  }
  void begin(double now) {start=pass && now-pass<kPrepare?pass:now;began=now;pass=0;}
  // The first slot after the one that `at` belongs to.
  double after(double at) const {
    const double first=tick+phase;
    return first+period*(floor((at+kEarly-first)/period)+1);
  }
  double next() const {return after(start);}
  // The answer to -nextWakeupTime; grid is QuartzCore's own.
  double answer(double grid,double now) {
    const bool picture=now-timing<kTiming;
    timing=0;
    if(!panel)tick=grid;
    if(grid<=0 || !start)return grid;                       // off, or no update seen yet
    // A still desktop: the slot that has begun counts as used, so the first update waits as long as for QuartzCore's grid, and what comes in several parts stays together.
    if(now-start>1)start=now-kEarly+kDelay;
    const double due=next()-kDelay;
    if(picture && compare && now-pass<kPass) {
      compare=false;
      return now<due?due:fmax(now,began+1.25*period+0.001);
    }
    if(picture) {callback=now;return after(now)-kDelay;}
    if(now<due)return due;
    if(refused && now-refused<kPass)return now+0.002;       // no free buffer: the one that comes back starts the update by itself, the timer only makes sure
    return now;                                             // late: at once
  }
};
