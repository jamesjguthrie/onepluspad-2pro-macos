// SPDX-License-Identifier: MIT
// t30out            lists the sound outputs: id, name, UID, * = the default one
// t30out UID SEC    plays a quiet 440 Hz tone for SEC seconds straight into that output (the default stays as it is) and says how its clock ran
#include <CoreAudio/CoreAudio.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static double first = -1, last, phase; static unsigned calls, back, jumps, frames;
static struct { uint64_t in, out; double now, to; uint64_t nowHost, toHost; } rec[6000];
static AudioObjectPropertyAddress at(UInt32 s, UInt32 scope) { return (AudioObjectPropertyAddress){ s, scope, kAudioObjectPropertyElementMain }; }
static void text(AudioObjectID d, UInt32 s, char *to, size_t n) { CFStringRef c = NULL; UInt32 z = sizeof(c); AudioObjectPropertyAddress a = at(s, kAudioObjectPropertyScopeGlobal); *to = 0; if (!AudioObjectGetPropertyData(d, &a, 0, NULL, &z, &c) && c) { CFStringGetCString(c, to, n, kCFStringEncodingUTF8); CFRelease(c); } }
static OSStatus feed(AudioObjectID d, const AudioTimeStamp *now, const AudioBufferList *in, const AudioTimeStamp *it, AudioBufferList *out, const AudioTimeStamp *ot, void *me)
{
  unsigned k = calls < 6000 ? calls : 5999; rec[k].in = mach_absolute_time(); rec[k].now = now->mSampleTime; rec[k].nowHost = now->mHostTime; rec[k].to = ot->mSampleTime; rec[k].toHost = ot->mHostTime;
  double t = ot->mSampleTime; if (first < 0) first = t; else { if (t < last) back++; else if (frames && fabs(t - last - frames) > 1) jumps++; } last = t; calls++;
  for (UInt32 b = 0; b < out->mNumberBuffers; b++) { float *p = out->mBuffers[b].mData; UInt32 ch = out->mBuffers[b].mNumberChannels, n = out->mBuffers[b].mDataByteSize / 4 / ch; frames = n;
    for (UInt32 i = 0; i < n; i++) { float v = 0.003f * (float)sin(phase); phase += 2 * M_PI * 440 / 48000; for (UInt32 c = 0; c < ch; c++) *p++ = v; } }
  rec[k].out = mach_absolute_time(); return 0;
}
int main(int c, char **v)
{
  AudioObjectPropertyAddress a = at(kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal), def = at(kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal);
  AudioObjectID list[32], now = 0, use = 0; UInt32 z = sizeof(list), y = sizeof(now); OSStatus e = AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &z, list);
  if (e) { printf("no list: %d\n", (int)e); return 1; }
  AudioObjectGetPropertyData(kAudioObjectSystemObject, &def, 0, NULL, &y, &now);
  for (UInt32 i = 0; i < z / 4; i++) { char n[100], u[100]; Float64 r = 0; UInt32 x = 8; AudioObjectPropertyAddress ra = at(kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal); AudioObjectGetPropertyData(list[i], &ra, 0, NULL, &x, &r); text(list[i], kAudioObjectPropertyName, n, 100); text(list[i], kAudioDevicePropertyDeviceUID, u, 100); printf("%c %u \"%s\" %s %.0f Hz\n", list[i] == now ? '*' : ' ', list[i], n, u, r); if (c > 2 && !strcmp(u, v[1])) use = list[i]; }
  if (c < 3) return 0;
  if (!use) { printf("no such output\n"); return 2; }
  AudioDeviceIOProcID id; e = AudioDeviceCreateIOProcID(use, feed, NULL, &id); if (!e) e = AudioDeviceStart(use, id); if (e) { printf("start: %d\n", (int)e); return 3; }
  int s = atoi(v[2]); if (s < 1 || s > 60) s = 5; sleep((unsigned)s); AudioDeviceStop(use, id); AudioDeviceDestroyIOProcID(use, id);
  mach_timebase_info_data_t tb; mach_timebase_info(&tb); double us = (double)tb.numer / tb.denom / 1000;
  if (c > 3) for (unsigned i = 1; i < calls && i < 6000 && i < 140; i++) printf("%3u since the last %7.0f us, in it %5.0f us, woken %7.0f us after its time stamp, %7.0f us before the output time, sample %+6.0f\n", i, (rec[i].in - rec[i - 1].in) * us, (rec[i].out - rec[i].in) * us, ((double)rec[i].in - (double)rec[i].nowHost) * us, ((double)rec[i].toHost - (double)rec[i].in) * us, rec[i].to - rec[i - 1].to);
  printf("%u calls of %u frames, %.0f frames in %d s, backwards %u, jumps %u\n", calls, frames, last - first, s, back, jumps); return calls ? 0 : 4;
}
