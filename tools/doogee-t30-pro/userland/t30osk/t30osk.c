// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30osk.c   macOS's Accessibility Keyboard on a tablet without a keyboard.   t30osk [state | windows | show | hide]   (as the user who is logged in)
// show and hide call what System Settings calls (UniversalAccessCore); windows lists what is on the screen now, so that one can see from afar whether the keyboard is there.
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
typedef Boolean (*Get)(void);
typedef void (*Set)(Boolean enabled, Boolean dwell, Boolean startStopAssistiveControl, Boolean startStopDwell);
#define UA "/System/Library/PrivateFrameworks/UniversalAccess.framework/Frameworks/UniversalAccessCore.framework/UniversalAccessCore"
#define UA_PREFS CFSTR("com.apple.universalaccess")
static long number(CFDictionaryRef d, CFStringRef k) { CFTypeRef v = d ? CFDictionaryGetValue(d, k) : NULL; long n = 0; if (v && CFGetTypeID(v) == CFNumberGetTypeID()) CFNumberGetValue(v, kCFNumberLongType, &n); else if (v && CFGetTypeID(v) == CFBooleanGetTypeID()) n = CFBooleanGetValue(v); return n; }
static int keyboardWindows(int print)      // how many windows of the keyboard's program are on the screen
{
  int n = 0; CFArrayRef a = CGWindowListCopyWindowInfo(kCGWindowListOptionAll, kCGNullWindowID); if (!a) { printf("no window list\n"); return -1; }
  for (CFIndex i = 0; i < CFArrayGetCount(a); i++) {
    CFDictionaryRef w = CFArrayGetValueAtIndex(a, i); char name[128] = "?"; CFStringRef s = CFDictionaryGetValue(w, kCGWindowOwnerName); if (s) CFStringGetCString(s, name, sizeof name, kCFStringEncodingUTF8);
    CGRect r = CGRectZero; CFDictionaryRef b = CFDictionaryGetValue(w, kCGWindowBounds); if (b) CGRectMakeWithDictionaryRepresentation(b, &r);
    const long on = number(w, kCGWindowIsOnscreen); const int ours = strstr(name, "Assistive") || strstr(name, "Keyboard"); double alpha = 1; CFNumberRef al = CFDictionaryGetValue(w, kCGWindowAlpha); if (al) CFNumberGetValue(al, kCFNumberDoubleType, &alpha);
    if (ours && on && alpha > 0.05 && r.size.width > 200 && r.size.height > 80) n++;
    if (print && (on || ours)) printf("%s %-24s layer %-11ld %5.0f,%-5.0f %5.0fx%-5.0f alpha %.2f\n", on ? "on " : "off", name, number(w, kCGWindowLayer), r.origin.x, r.origin.y, r.size.width, r.size.height, alpha);
  }
  CFRelease(a); return n;
}
static void state(Get enabled, Get switchControl)
{
  CFPreferencesAppSynchronize(UA_PREFS); const char *k[3] = { "virtualKeyboardOnOff", "AssistiveControlType", "virtualKeyboardEnabledByAccessibility" };
  for (int i = 0; i < 3; i++) { CFStringRef s = CFStringCreateWithCString(NULL, k[i], kCFStringEncodingUTF8); Boolean there; const CFIndex v = CFPreferencesGetAppIntegerValue(s, UA_PREFS, &there); printf("%s = %s%ld\n", k[i], there ? "" : "not set ", (long)v); CFRelease(s); }
  printf("enabled %d, switch control %d, keyboard windows on the screen %d\n", enabled(), switchControl ? switchControl() : -1, keyboardWindows(0));
}
int main(int argc, char **argv)
{
  const char *c = argc > 1 ? argv[1] : "state"; void *h = dlopen(UA, RTLD_LAZY); Get en = h ? (Get)dlsym(h, "UAVirtualKeyboardIsEnabled") : NULL, sw = h ? (Get)dlsym(h, "UASwitchControlIsEnabled") : NULL; Set set = h ? (Set)dlsym(h, "UAVirtualKeyboardSetEnabled") : NULL;
  if (!strcmp(c, "windows")) return keyboardWindows(1) < 0;
  if (!en || !set) { printf("UniversalAccessCore: %s\n", h ? "functions missing" : dlerror()); return 1; }
  if (!strcmp(c, "show") || !strcmp(c, "hide")) { set(c[0] == 's', false, true, true); for (int i = 0; i < 24 && (i < 8 || (keyboardWindows(0) > 0) != (c[0] == 's')); i++) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.25, false), usleep(50000); }      // it writes and tells others later: not to leave at once
  else if (strcmp(c, "state")) { printf("t30osk [state | windows | show | hide]\n"); return 2; }
  state(en, sw); return 0;
}
