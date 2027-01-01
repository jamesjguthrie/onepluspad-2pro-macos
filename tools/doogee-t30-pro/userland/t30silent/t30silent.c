// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30silent.c   an audio output that plays nothing (Audio Server plug-in): 48 kHz, stereo, float. Without any output device the audio part of every
// video fails, and players give up (YouTube: "playback error"). Goes away once the speakers have a driver.
#include <CoreAudio/AudioServerPlugIn.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <unistd.h>
enum { PLUGIN = kAudioObjectPlugInObject, DEVICE = 2, STREAM = 3, PERIOD = 16384 };
#define RATE 48000.0
#define UID CFSTR("T30SilentOutput")
#define NAME CFSTR("Silent output (no speaker driver yet)")
static AudioServerPlugInHostRef host; static atomic_uint refs = 1; static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static UInt32 running; static UInt64 start, epoch; static double ticks;   // ticks: of mach_absolute_time, a frame
static AudioStreamBasicDescription format(void) { return (AudioStreamBasicDescription){ RATE, kAudioFormatLinearPCM, kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian | kAudioFormatFlagIsPacked, 8, 1, 8, 2, 32, 0 }; }

static HRESULT query(void *d, REFIID iid, LPVOID *out);
static ULONG addref(void *d) { return ++refs; }
static ULONG release(void *d) { return --refs; }
static OSStatus init(AudioServerPlugInDriverRef d, AudioServerPlugInHostRef h) { host = h; mach_timebase_info_data_t t; mach_timebase_info(&t); ticks = 1e9 * t.denom / t.numer / RATE; return 0; }
static OSStatus create(AudioServerPlugInDriverRef d, CFDictionaryRef x, const AudioServerPlugInClientInfo *c, AudioObjectID *o) { return kAudioHardwareUnsupportedOperationError; }
static OSStatus destroy(AudioServerPlugInDriverRef d, AudioObjectID o) { return kAudioHardwareUnsupportedOperationError; }
static OSStatus client(AudioServerPlugInDriverRef d, AudioObjectID o, const AudioServerPlugInClientInfo *c) { return o == DEVICE ? 0 : kAudioHardwareBadObjectError; }
static OSStatus change(AudioServerPlugInDriverRef d, AudioObjectID o, UInt64 a, void *i) { return o == DEVICE ? 0 : kAudioHardwareBadObjectError; }

// One place knows every property: its size, and its value when out is given. room: bytes there are.
static OSStatus property(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 qs, const void *q, UInt32 room, UInt32 *size, void *out) {
#define GIVE(T, ...) do { T v_ = __VA_ARGS__; *size = sizeof v_; if (out) { if (room < sizeof v_) return kAudioHardwareBadPropertySizeError; memcpy(out, &v_, sizeof v_); } return 0; } while (0)
#define STRING(S) do { *size = sizeof(CFStringRef); if (out) { if (room < *size) return kAudioHardwareBadPropertySizeError; *(CFStringRef *)out = (CFStringRef)CFRetain(S); } return 0; } while (0)
#define NONE do { *size = 0; return 0; } while (0)
#define LIST(ID) do { *size = sizeof(AudioObjectID); if (out) { if (room < sizeof(AudioObjectID)) *size = 0; else *(AudioObjectID *)out = ID; } return 0; } while (0)
	const bool in = a->mScope == kAudioObjectPropertyScopeInput; const AudioObjectPropertySelector s = a->mSelector;
	if (o != PLUGIN && o != DEVICE && o != STREAM) return kAudioHardwareBadObjectError;
	if (s == kAudioObjectPropertyBaseClass) GIVE(AudioClassID, kAudioObjectClassID);
	if (s == kAudioObjectPropertyClass) GIVE(AudioClassID, o == PLUGIN ? kAudioPlugInClassID : o == DEVICE ? kAudioDeviceClassID : kAudioStreamClassID);
	if (s == kAudioObjectPropertyOwner) GIVE(AudioObjectID, o == PLUGIN ? kAudioObjectUnknown : o == DEVICE ? PLUGIN : DEVICE);
	if (s == kAudioObjectPropertyManufacturer && o != STREAM) STRING(CFSTR("T30"));
	if (s == kAudioObjectPropertyName) STRING(NAME);
	if (s == kAudioObjectPropertyOwnedObjects) { if (o == PLUGIN) LIST(DEVICE); if (o == DEVICE && !in) LIST(STREAM); NONE; }
	if (s == kAudioObjectPropertyControlList && o == DEVICE) NONE;
	if (s == kAudioObjectPropertyCustomPropertyInfoList) NONE;
	if (o == PLUGIN) switch (s) {
	case kAudioPlugInPropertyDeviceList: LIST(DEVICE);
	case kAudioPlugInPropertyBoxList: NONE;
	case kAudioPlugInPropertyResourceBundle: STRING(CFSTR(""));
	case kAudioPlugInPropertyTranslateUIDToDevice: if (out && (qs != sizeof(CFStringRef) || !q)) return kAudioHardwareBadPropertySizeError; GIVE(AudioObjectID, out && *(CFStringRef *)q && CFEqual(*(CFStringRef *)q, UID) ? DEVICE : kAudioObjectUnknown);
	case kAudioPlugInPropertyTranslateUIDToBox: GIVE(AudioObjectID, kAudioObjectUnknown);
	} else if (o == DEVICE) switch (s) {
	case kAudioDevicePropertyDeviceUID: STRING(UID);
	case kAudioDevicePropertyModelUID: STRING(CFSTR("T30SilentOutputModel"));
	case kAudioDevicePropertyTransportType: GIVE(UInt32, kAudioDeviceTransportTypeVirtual);
	case kAudioDevicePropertyRelatedDevices: LIST(DEVICE);
	case kAudioDevicePropertyClockDomain: GIVE(UInt32, 0);
	case kAudioDevicePropertyDeviceIsAlive: GIVE(UInt32, 1);
	case kAudioDevicePropertyDeviceIsRunning: GIVE(UInt32, running > 0);
	case kAudioDevicePropertyDeviceCanBeDefaultDevice: case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice: GIVE(UInt32, !in);
	case kAudioDevicePropertyLatency: case kAudioDevicePropertySafetyOffset: case kAudioDevicePropertyIsHidden: GIVE(UInt32, 0);
	case kAudioDevicePropertyStreams: if (in) NONE; LIST(STREAM);
	case kAudioDevicePropertyNominalSampleRate: GIVE(Float64, RATE);
	case kAudioDevicePropertyAvailableNominalSampleRates: GIVE(AudioValueRange, { RATE, RATE });
	case kAudioDevicePropertyZeroTimeStampPeriod: GIVE(UInt32, PERIOD);
	case kAudioDevicePropertyPreferredChannelsForStereo: { struct two { UInt32 l, r; }; GIVE(struct two, { 1, 2 }); }
	case kAudioDevicePropertyPreferredChannelLayout: { struct { UInt32 tag, map, n; AudioChannelDescription c[2]; } l = { kAudioChannelLayoutTag_UseChannelDescriptions, 0, 2, { { kAudioChannelLabel_Left }, { kAudioChannelLabel_Right } } }; *size = sizeof l; if (out) { if (room < sizeof l) return kAudioHardwareBadPropertySizeError; memcpy(out, &l, sizeof l); } return 0; }
	} else switch (s) {
	case kAudioStreamPropertyIsActive: GIVE(UInt32, 1);
	case kAudioStreamPropertyDirection: GIVE(UInt32, 0);                    // 0: output
	case kAudioStreamPropertyTerminalType: GIVE(UInt32, kAudioStreamTerminalTypeSpeaker);
	case kAudioStreamPropertyStartingChannel: GIVE(UInt32, 1);
	case kAudioStreamPropertyLatency: GIVE(UInt32, 0);
	case kAudioStreamPropertyVirtualFormat: case kAudioStreamPropertyPhysicalFormat: GIVE(AudioStreamBasicDescription, format());
	case kAudioStreamPropertyAvailableVirtualFormats: case kAudioStreamPropertyAvailablePhysicalFormats: GIVE(AudioStreamRangedDescription, { format(), { RATE, RATE } });
	}
	return kAudioHardwareUnknownPropertyError;
}
static bool settable(AudioObjectID o, const AudioObjectPropertyAddress *a) { return (o == DEVICE && a->mSelector == kAudioDevicePropertyNominalSampleRate) || (o == STREAM && (a->mSelector == kAudioStreamPropertyVirtualFormat || a->mSelector == kAudioStreamPropertyPhysicalFormat || a->mSelector == kAudioStreamPropertyIsActive)); }
static Boolean has(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t p, const AudioObjectPropertyAddress *a) { UInt32 s; return property(o, a, 0, 0, 0, &s, 0) == 0; }
static OSStatus can(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t p, const AudioObjectPropertyAddress *a, Boolean *yes) { UInt32 s; OSStatus r = property(o, a, 0, 0, 0, &s, 0); *yes = r == 0 && settable(o, a); return r; }
static OSStatus size(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t p, const AudioObjectPropertyAddress *a, UInt32 qs, const void *q, UInt32 *s) { return property(o, a, qs, q, 0, s, 0); }
static OSStatus get(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t p, const AudioObjectPropertyAddress *a, UInt32 qs, const void *q, UInt32 room, UInt32 *s, void *out) { return property(o, a, qs, q, room, s, out); }
static OSStatus set(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t p, const AudioObjectPropertyAddress *a, UInt32 qs, const void *q, UInt32 n, const void *v) {
	UInt32 s; OSStatus r = property(o, a, 0, 0, 0, &s, 0); if (r) return r; if (!settable(o, a)) return kAudioHardwareUnsupportedOperationError; if (n != s) return kAudioHardwareBadPropertySizeError;
	if (a->mSelector == kAudioStreamPropertyIsActive) return 0;
	if (o == DEVICE) return *(const Float64 *)v == RATE ? 0 : kAudioHardwareIllegalOperationError;
	const AudioStreamBasicDescription *f = v; return f->mSampleRate == RATE && f->mFormatID == kAudioFormatLinearPCM && f->mChannelsPerFrame == 2 && f->mBitsPerChannel == 32 && (f->mFormatFlags & kAudioFormatFlagIsFloat) ? 0 : kAudioDeviceUnsupportedFormatError; }

static OSStatus startio(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 c) { if (o != DEVICE) return kAudioHardwareBadObjectError; pthread_mutex_lock(&lock); if (running++ == 0) { start = mach_absolute_time(); epoch++; } pthread_mutex_unlock(&lock); return 0; }
static OSStatus stopio(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 c) { if (o != DEVICE) return kAudioHardwareBadObjectError; pthread_mutex_lock(&lock); if (running) running--; pthread_mutex_unlock(&lock); return 0; }
static OSStatus stamp(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 c, Float64 *sample, UInt64 *at, UInt64 *seed) { if (o != DEVICE) return kAudioHardwareBadObjectError; pthread_mutex_lock(&lock); double each = ticks * PERIOD; UInt64 n = (UInt64)((mach_absolute_time() - start) / each); *sample = (double)n * PERIOD; *at = start + (UInt64)(n * each); *seed = epoch; pthread_mutex_unlock(&lock); return 0; }
static OSStatus will(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 c, UInt32 op, Boolean *yes, Boolean *place) { if (o != DEVICE) return kAudioHardwareBadObjectError; *yes = op == kAudioServerPlugInIOOperationWriteMix; *place = true; return 0; }
static OSStatus beginend(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 c, UInt32 op, UInt32 n, const AudioServerPlugInIOCycleInfo *i) { return o == DEVICE ? 0 : kAudioHardwareBadObjectError; }
static OSStatus doio(AudioServerPlugInDriverRef d, AudioObjectID o, AudioObjectID s, UInt32 c, UInt32 op, UInt32 n, const AudioServerPlugInIOCycleInfo *i, void *m, void *e) { return o == DEVICE && s == STREAM ? 0 : kAudioHardwareBadObjectError; }
static AudioServerPlugInDriverInterface table = { NULL, query, addref, release, init, create, destroy, client, client, change, change, has, can, size, get, set, startio, stopio, stamp, will, beginend, doio, beginend };
static AudioServerPlugInDriverInterface *driver = &table;
static HRESULT query(void *d, REFIID iid, LPVOID *out) { CFUUIDRef u = CFUUIDCreateFromUUIDBytes(NULL, iid); bool ok = CFEqual(u, IUnknownUUID) || CFEqual(u, kAudioServerPlugInDriverInterfaceUUID); CFRelease(u); *out = ok ? &driver : NULL; if (ok) refs++; return ok ? 0 : E_NOINTERFACE; }
__attribute__((visibility("default"))) void *T30Silent_Create(CFAllocatorRef a, CFUUIDRef type) { return CFEqual(type, kAudioServerPlugInTypeUUID) ? &driver : NULL; }
