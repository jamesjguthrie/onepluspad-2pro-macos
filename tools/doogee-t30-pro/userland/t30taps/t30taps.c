// SPDX-License-Identifier: MIT
// t30taps   lists the event taps (reads only): which program looks at or filters which input events, and how long that takes
#include <CoreGraphics/CoreGraphics.h>
#include <libproc.h>
#include <stdio.h>
#include <stdlib.h>
int main(void)
{
  uint32_t n = 0; CGGetEventTapList(0, NULL, &n); if (!n) { puts("no taps"); return 0; }
  CGEventTapInformation *t = calloc(n, sizeof(*t)); CGGetEventTapList(n, t, &n);
  for (uint32_t i = 0; i < n; i++) {
    char by[256] = "?", of[256] = "all"; proc_name(t[i].tappingProcess, by, sizeof(by)); if (t[i].processBeingTapped) proc_name(t[i].processBeingTapped, of, sizeof(of));
    printf("tap %u: %s (%d), %s, place %u, events %#llx, of %s, %s, us min %.0f mean %.0f max %.0f\n", t[i].eventTapID, by, t[i].tappingProcess, t[i].options ? "listens" : "FILTERS",
      t[i].tapPoint, (unsigned long long)t[i].eventsOfInterest, of, t[i].enabled ? "on" : "off", t[i].minUsecLatency, t[i].avgUsecLatency, t[i].maxUsecLatency);
  }
  return 0;
}
