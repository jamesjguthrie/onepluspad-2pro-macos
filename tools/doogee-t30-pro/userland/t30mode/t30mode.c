// SPDX-License-Identifier: MIT
// t30mode: the sizes macOS offers for the main display, and switching between them.
// t30mode                    list: number, points, pixels, rate, flags (* = now)
// t30mode set PW PH W H      the mode with PW x PH pixels and W x H points, for this session (a restart brings the old one back)
// t30mode set N              by its number in the list
#include <CoreGraphics/CoreGraphics.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc, char **argv)
{
  const CGDirectDisplayID d = CGMainDisplayID();
  const void *k[] = { kCGDisplayShowDuplicateLowResolutionModes }, *v[] = { kCFBooleanTrue };
  CFDictionaryRef o = CFDictionaryCreate(NULL, k, v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  CFArrayRef all = CGDisplayCopyAllDisplayModes(d, o); CGDisplayModeRef now = CGDisplayCopyDisplayMode(d);
  if (!all || !now) { printf("T30MODE: no modes (display %u)\n", d); return 1; }
  const long n = CFArrayGetCount(all); long found = -1;
  const int set = argc > 2 && !strcmp(argv[1], "set");
  for (long i = 0; i < n; i++) {
    CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(all, i);
    const size_t w = CGDisplayModeGetWidth(m), h = CGDisplayModeGetHeight(m), pw = CGDisplayModeGetPixelWidth(m), ph = CGDisplayModeGetPixelHeight(m);
    if (!set) printf("T30MODE %c %2ld: %4zu x %4zu points, %4zu x %4zu pixels, %.2f Hz, flags %#x, id %d, desktop %d\n", CFEqual(m, now) ? '*' : ' ', i, w, h, pw, ph, CGDisplayModeGetRefreshRate(m),
                     CGDisplayModeGetIOFlags(m), CGDisplayModeGetIODisplayModeID(m), CGDisplayModeIsUsableForDesktopGUI(m));
    else if (argc == 3 ? i == atol(argv[2]) : argc == 6 && pw == strtoul(argv[2], 0, 10) && ph == strtoul(argv[3], 0, 10) && w == strtoul(argv[4], 0, 10) && h == strtoul(argv[5], 0, 10)) { if (found < 0) found = i; }
  }
  if (!set) return 0;
  if (found < 0) { printf("T30MODE: no such mode\n"); return 1; }
  CGDisplayConfigRef c; CGError e = CGBeginDisplayConfiguration(&c);
  if (!e) e = CGConfigureDisplayWithDisplayMode(c, d, (CGDisplayModeRef)CFArrayGetValueAtIndex(all, found), NULL);
  if (!e) e = CGCompleteDisplayConfiguration(c, kCGConfigureForSession);
  CGDisplayModeRef then = CGDisplayCopyDisplayMode(d);
  printf("T30MODE: set %ld: error %d; now %zu x %zu points, %zu x %zu pixels\n", found, e, CGDisplayModeGetWidth(then), CGDisplayModeGetHeight(then), CGDisplayModeGetPixelWidth(then), CGDisplayModeGetPixelHeight(then));
  return e != 0;
}
