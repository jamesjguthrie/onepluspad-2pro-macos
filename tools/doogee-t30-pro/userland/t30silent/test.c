// SPDX-License-Identifier: BSD-2-Clause-Patent
// test.c BUNDLE   loads the plug-in as coreaudiod does and asks for everything; nothing is installed
#include <CoreAudio/AudioServerPlugIn.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#define CHECK(X) do { n++; if (!(X)) { bad++; printf("WRONG line %d: %s\n", __LINE__, #X); } } while (0)
int main(int c, char **v) { int n = 0, bad = 0; CFURLRef u = CFURLCreateFromFileSystemRepresentation(0, (UInt8 *)v[1], strlen(v[1]), 1); CFPlugInRef p = CFPlugInCreate(0, u); CHECK(p); CFArrayRef f = CFPlugInFindFactoriesForPlugInTypeInPlugIn(kAudioServerPlugInTypeUUID, p); CHECK(f && CFArrayGetCount(f) == 1); if (bad) return 1;
	IUnknownVTbl **k = CFPlugInInstanceCreate(0, CFArrayGetValueAtIndex(f, 0), kAudioServerPlugInTypeUUID); CHECK(k); AudioServerPlugInDriverRef d = 0; CHECK((*k)->QueryInterface(k, CFUUIDGetUUIDBytes(kAudioServerPlugInDriverInterfaceUUID), (void **)&d) == 0 && d); CHECK((*d)->Initialize(d, 0) == 0);
	static const char *sel[] = { "bcls", "clas", "stdv", "lnam", "lmak", "ownd", "dev#", "bidx", "rsrc", "uidd", "uid ", "muid", "tran", "akin", "clkd", "livn", "goin", "dflt", "sflt", "ltnc", "stm#", "ctrl", "saft", "nsrt", "nsr#", "hidn", "dch2", "srnd", "ring", "sact", "sdir", "term", "schn", "sfmt", "sfma", "pft ", "pfta", "cust" }; int have[4] = { 0 };
	for (AudioObjectID o = 1; o < 4; o++) for (unsigned s = 0; s < sizeof sel / sizeof *sel; s++) for (int sc = 0; sc < 3; sc++) { const char *e = sel[s]; AudioObjectPropertyAddress a = { e[0] << 24 | e[1] << 16 | e[2] << 8 | e[3], (UInt32[]){ 'glob', 'outp', 'inpt' }[sc], 0 }; if (!(*d)->HasProperty(d, o, 0, &a)) continue; have[o]++; UInt32 z = 9999, g = 0; CFStringRef q = CFSTR("T30SilentOutput"); CHECK((*d)->GetPropertyDataSize(d, o, 0, &a, 8, &q, &z) == 0 && z < 300); UInt8 b[400]; memset(b, 0xA5, 400); CHECK((*d)->GetPropertyData(d, o, 0, &a, 8, &q, z, &g, b) == 0); CHECK(g == z); CHECK(b[z] == 0xA5); if (z > 1 && a.mSelector != 'ownd' && a.mSelector != 'dev#' && a.mSelector != 'akin' && a.mSelector != 'stm#') { CHECK((*d)->GetPropertyData(d, o, 0, &a, 8, &q, z - 1, &g, b) != 0); } }
	CHECK(have[1] > 20 && have[2] > 50 && have[3] > 20); CHECK((*d)->StartIO(d, 2, 1) == 0); Float64 s0, s1; UInt64 t0, t1, e; mach_timebase_info_data_t tb; mach_timebase_info(&tb); CHECK((*d)->GetZeroTimeStamp(d, 2, 1, &s0, &t0, &e) == 0 && s0 == 0); usleep(1100000); CHECK((*d)->GetZeroTimeStamp(d, 2, 1, &s1, &t1, &e) == 0); CHECK(s1 == 3 * 16384.); double sec = (double)(t1 - t0) * tb.numer / tb.denom / 1e9; CHECK(sec > 1.02399 && sec < 1.02401); CHECK((*d)->StopIO(d, 2, 1) == 0);
	printf("%s: %d checks, %d wrong; properties %d %d %d\n", bad ? "FAILED" : "GOOD", n, bad, have[1], have[2], have[3]); return bad != 0; }
