// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30aks.c   asks the AppleKeyStore service directly and through MobileKeyBag, for tests of drivers/keystore
//   t30aks                      what macOS answers: unlocked since the start, locked now, grace period, and whether the key material can be seen
//   t30aks unlock UID PASSWORD  unlocks the device keybag as loginwindow does (needs the entitlement com.apple.keystore.device)
//   t30aks lock UID             locks it at once
//   t30aks wrap                 wraps a key for the system bag and unwraps it again (needs com.apple.keystore.access-keychain-keys); prints the blob
//   t30aks unwrap HEX           unwraps a blob from an earlier start
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <dlfcn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static io_connect_t service(void)
{
  io_connect_t c = 0; io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleKeyStore"));
  if (!s) { printf("no AppleKeyStore service\n"); exit(2); }
  const kern_return_t r = IOServiceOpen(s, mach_task_self(), 0, &c); IOObjectRelease(s);
  if (r) { printf("open: 0x%x\n", r); exit(2); }
  return c;
}

static void bag(io_connect_t c, const char *name, int64_t handle)
{
  uint64_t in = (uint64_t)handle, out = 99; uint32_t n = 1; unsigned char der[160]; size_t size = sizeof der;
  const kern_return_t a = IOConnectCallMethod(c, 7, &in, 1, NULL, 0, &out, &n, NULL, NULL), b = IOConnectCallMethod(c, 17, &in, 1, NULL, 0, NULL, NULL, der, &size);
  printf("bag %-14s lock state 0x%x: %llu (1 locked, 4 unlocked since the start); device state 0x%x, %zu bytes\n", name, a, a ? 0 : out, b, b ? 0 : size);
}

static int hex(const char *s, unsigned char *out, int most) { int n = 0; unsigned v; while (n < most && sscanf(s + 2 * n, "%2x", &v) == 1) out[n++] = (unsigned char)v; return n; }

static int unwrap(io_connect_t c, const unsigned char *blob, size_t n)
{
  uint64_t in[2] = { 0, 11 }; unsigned char plain[256]; size_t size = sizeof plain;
  const kern_return_t r = IOConnectCallMethod(c, 11, in, 2, blob, n, NULL, NULL, plain, &size); bool ok = !r && size == 32;
  for (size_t i = 0; ok && i < size; i++) ok = plain[i] == i;
  printf("unwrap: 0x%x, %s\n", r, ok ? "RIGHT" : "WRONG"); return ok ? 0 : 1;
}

int main(int n, char **v)
{
  const io_connect_t c = service(); const char *what = n > 1 ? v[1] : "state";
  if (!strcmp(what, "unlock") && n == 4) {
    const uint64_t in[4] = { (uint64_t)-atoll(v[2]), (uint64_t)(uintptr_t)v[3], strlen(v[3]), 0 };
    const kern_return_t r = IOConnectCallMethod(c, 9, in, 4, NULL, 0, NULL, NULL, NULL, NULL); printf("unlock: 0x%x\n", r); return r != 0;
  }
  if (!strcmp(what, "lock") && n == 3) {
    const uint64_t in = (uint64_t)-atoll(v[2]); const kern_return_t r = IOConnectCallMethod(c, 32, &in, 1, NULL, 0, NULL, NULL, NULL, NULL); printf("lock: 0x%x\n", r); return r != 0;
  }
  if (!strcmp(what, "wrap")) {
    uint64_t in[2] = { 0, 11 }, out = 0; uint32_t m = 1; unsigned char key[32], blob[300]; size_t size = sizeof blob; for (int i = 0; i < 32; i++) key[i] = (unsigned char)i;
    const kern_return_t r = IOConnectCallMethod(c, 10, in, 2, key, sizeof key, &out, &m, blob, &size); printf("wrap: 0x%x", r); if (r) { printf("\n"); return 1; }
    printf(", blob "); for (size_t i = 0; i < size; i++) printf("%02x", blob[i]); printf("\n"); return unwrap(c, blob, size);
  }
  if (!strcmp(what, "unwrap") && n == 3) { unsigned char blob[300]; return unwrap(c, blob, (size_t)hex(v[2], blob, sizeof blob)); }

  printf("uid %u\n", getuid()); bag(c, "system (0)", 0); bag(c, "session (-3)", -3); bag(c, "device (-6)", -6); bag(c, "user 501", -501);
  void *m = dlopen("/System/Library/PrivateFrameworks/MobileKeyBag.framework/MobileKeyBag", RTLD_LAZY); if (!m) { printf("MobileKeyBag: %s\n", dlerror()); return 1; }
  int (*since)(void) = (int (*)(void))dlsym(m, "MKBDeviceUnlockedSinceBoot"); int (*state)(CFDictionaryRef) = (int (*)(CFDictionaryRef))dlsym(m, "MKBGetDeviceLockState");
  if (since) printf("MKBDeviceUnlockedSinceBoot %d (1 yes, 0 no, below 0 an error)\n", since());
  if (state) {
    printf("MKBGetDeviceLockState %d (0 unlocked, 1 locked, 2 locking, 3 no password)\n", state(NULL));
    const int six = 6; CFNumberRef h = CFNumberCreate(NULL, kCFNumberIntType, &six); const void *k = CFSTR("DeviceHandle"), *o = h;
    CFDictionaryRef d = CFDictionaryCreate(NULL, &k, &o, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    printf("MKBGetDeviceLockState for daemons (handle 6) %d\n", state(d)); CFRelease(d); CFRelease(h);
  }
  io_registry_entry_t e = IORegistryEntryFromPath(kIOMainPortDefault, "IODeviceTree:/chosen"); CFTypeRef p = e ? IORegistryEntryCreateCFProperty(e, CFSTR("t30-keystore-id"), NULL, 0) : NULL;
  printf("key material in the registry: %s\n", !e ? "no /chosen" : p ? "VISIBLE" : "not there"); return 0;
}
