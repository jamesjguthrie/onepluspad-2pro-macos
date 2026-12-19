// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30-hidwatch: open the touch screen (HID digitizer, usage page 13 / usage 4) through IOKit's HID manager, from userland,
// and print each report it sends: which fingers touch and where. Checks that touches reach programs, without a window server.
// NOT WORKING YET (2026-12-19): finds 0 devices, because the HID manager opens a device through IOHIDFamily.kext/Contents/PlugIns/IOHIDLib.plugin,
// which is not on the tablet's system disk.
// Build: clang -arch arm64e -O2 -o t30-hidwatch t30-hidwatch.c -framework IOKit -framework CoreFoundation; codesign -f -s - t30-hidwatch
// Usage: t30-hidwatch [SECONDS]   (default 30)
#include <IOKit/hid/IOHIDManager.h>
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned reports, touching, lifts;

static void report(void *ctx, IOReturn result, void *sender, IOHIDReportType type, uint32_t id, uint8_t *b, CFIndex n)
{
  (void)ctx; (void)sender; (void)type;
  reports++;
  if (result != kIOReturnSuccess || id != 1 || n < 62) { printf("HIDWATCH| report %u: result 0x%x, id %u, %ld bytes\n", reports, result, id, (long)n); return; }
  // Layout (drivers/T30Touch.cpp): report id, then 10 x {tip|range<<1, contact id, x lo, x hi, y lo, y hi}, then the contact count
  const unsigned count = b[61];
  char line[512]; int at = snprintf(line, sizeof(line), "HIDWATCH| report %u: %u contacts:", reports, count);
  for (unsigned i = 0; i < 10 && i < count; i++) {
    const uint8_t *c = b + 1 + 6 * i;
    at += snprintf(line + at, sizeof(line) - at, " [%u %s %u,%u]", c[1], c[0] & 1 ? "down" : "up", c[2] | c[3] << 8, c[4] | c[5] << 8);
    if (c[0] & 1) touching++; else lifts++;
  }
  if (reports <= 400 || reports % 50 == 0) puts(line);
}

int main(int argc, char **argv)
{
  const double seconds = argc > 1 ? atof(argv[1]) : 30;
  setvbuf(stdout, NULL, _IOLBF, 0);
  IOHIDManagerRef m = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
  int page = 13, usage = 4;
  CFNumberRef p = CFNumberCreate(NULL, kCFNumberIntType, &page), u = CFNumberCreate(NULL, kCFNumberIntType, &usage);
  const void *k[] = { CFSTR(kIOHIDDeviceUsagePageKey), CFSTR(kIOHIDDeviceUsageKey) }, *v[] = { p, u };
  CFDictionaryRef match = CFDictionaryCreate(NULL, k, v, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  IOHIDManagerSetDeviceMatching(m, match);
  IOHIDManagerScheduleWithRunLoop(m, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
  IOReturn r = IOHIDManagerOpen(m, kIOHIDOptionsTypeNone);
  CFSetRef set = IOHIDManagerCopyDevices(m);
  const CFIndex devices = set ? CFSetGetCount(set) : 0;
  printf("HIDWATCH| open: 0x%x, %ld touch screens\n", r, (long)devices);
  if (!devices) { puts("HIDWATCH: FAILED, no touch screen found"); return 1; }
  IOHIDDeviceRef d[4]; CFSetGetValues(set, (const void **)d);
  for (CFIndex i = 0; i < devices && i < 4; i++) {
    CFStringRef name = IOHIDDeviceGetProperty(d[i], CFSTR(kIOHIDProductKey));
    char s[128] = "?"; if (name) CFStringGetCString(name, s, sizeof(s), kCFStringEncodingUTF8);
    printf("HIDWATCH| device %ld: %s\n", (long)i, s);
    uint8_t *buffer = malloc(64);
    IOHIDDeviceRegisterInputReportCallback(d[i], buffer, 64, report, NULL);
  }
  printf("HIDWATCH| watching for %.0f s: touch the screen\n", seconds);
  CFRunLoopRunInMode(kCFRunLoopDefaultMode, seconds, false);
  printf("HIDWATCH: %s, %u reports (%u finger-down slots, %u lifts)\n", reports ? "PASSED" : "NO REPORTS", reports, touching, lifts);
  return reports ? 0 : 2;
}
