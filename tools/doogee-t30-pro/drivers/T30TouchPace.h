// SPDX-License-Identifier: BSD-2-Clause-Patent
// When a finger's move goes to macOS. The controller reads the finger every 9 ms, about twice a refresh of the panel, and each move costs WindowServer
// some 2.4 ms (the on-screen keyboard filters every pointer event): one move a refresh is enough, the newest place at a fixed time of the refresh, so
// that every picture gets a new one. A finger put down or lifted goes at once. All times in microseconds. No kernel calls: tests/t30touchpace-host.cpp.
#pragma once
#include <stdint.h>

namespace t30touch {
struct Clock { const uint64_t *lastRefresh; uint64_t periodNs; };      // from the display driver; mach time of the last refresh it saw, 0 = none yet
constexpr const char *kClockFunction = "t30-refresh-clock";
constexpr uint32_t kPhase = 12000;      // WindowServer starts a picture 5.5 ms after a refresh; the keyboard's filter keeps an event for about 6 ms

// The start of the slot `at` lies in: slots begin `phase` after each refresh, `refresh` is any one of them.
static inline uint64_t slotStart(uint64_t refresh, uint64_t period, uint64_t phase, uint64_t at)
{
  const uint64_t first = (refresh + phase) % period, into = (at + period - first) % period;
  return at - into;      // may wrap just after the clock's zero; with a period added it is right again
}

// The refresh times are taken in an interrupt handler and are not exactly a period apart: a move sent this little before a slot belongs to it, or
// that refresh would get two.
constexpr uint32_t kJitter = 1000;

struct Pace {
  uint64_t sent = 0;      // when the last move went, 0 = none since the finger came down
  // The time from which the next move may go. Without a refresh to go by: one period after the last.
  uint64_t due(uint64_t refresh, uint64_t period, uint64_t phase) const
  {
    if (!sent) return 0;
    return refresh ? slotStart(refresh, period, phase, sent + kJitter) + period : sent + period;
  }
};
}
