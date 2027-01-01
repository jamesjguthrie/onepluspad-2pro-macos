// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang (the parts from upstream: the client test, the controls, the notification)
// The border between macOS's side of the speaker (T30AudioDevice.cpp) and the driver that plays (T30Audio.cpp), and the pieces of upstream's audio headers that the
// device needs, cut down to output: AudioDriverHost.h, OutputVolume.h, AudioControl.h and AudioControlNotification.h of upstream's drivers/soc/audio.
#ifndef T30_AUDIO_DEVICE_H
#define T30_AUDIO_DEVICE_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <IOKit/IOUserClient.h>
#include <kern/task.h>
#include <mach/message.h>
#include "T30AudioModel.h"

// What the device asks of the driver. None of these waits for hardware or for a command: they take the engine's lock for less than a millisecond.
struct T30AudioPlayer {
  void *context;
  uint32_t (*attach)(void *context, uint32_t *ring, t30audio::TimePage *page);      // a new device; its session number
  bool (*start)(void *context, t30audio::User &user);      // false only for a client that is closed or whose device was taken away
  bool (*stop)(void *context, t30audio::User &user);       // these two: does anybody still play?
  bool (*close)(void *context, t30audio::User &user);
  void (*level)(void *context, uint32_t session, uint32_t percent, bool mute);      // of a device that is not the present one: does nothing
};

// What happened at the door, for kern.t30_audio_state. asked: how often the kernel asked the device for its sandbox grant, one to three
// times for each open by anybody; a number here with none in let and refused = the sandbox refused before the device had a say. unused: let in, and closed without ever
// having asked for anything = most likely refused by the sandbox right after (the kernel's log then has "failed MACF").
struct T30AudioDoor { uint32_t asked, let, refused, closed, unused, starts, stops; };

// One device at a time, called one after the other (the driver's command lock). grant: coreaudiod may open it whatever its sandbox says (as T30Mali.cpp does for the GPU).
bool t30AudioPublish(const T30AudioPlayer &player, uint32_t latency, uint32_t percent, bool mute, bool grant, const char *&why);
void t30AudioTakeAway();      // begins the end of the device. Its clients may live on for as long as somebody holds their port: they get nothing any more
bool t30AudioGone();          // the kernel has finished with it
void t30AudioDoor(T30AudioDoor &door);

// ---- upstream: AudioDriverHost.h
// IOAudio2Device::newUserClient's test in macOS 27.3. Platform code too: under a development boot policy a com.apple.private entitlement alone does not prove an Apple
// binary. coreaudiod and Core-Audio-Driver-Service hold the entitlement and are in the system trust cache.
#define T30_AUDIO_HOST_ENTITLEMENT "com.apple.private.audio.driver-host"
struct T30AudioHost {
  bool entitled, platform;
  bool allowed() const { return entitled && platform; }
};
inline T30AudioHost t30AudioHost(task_t task)
{
  OSObject *value = IOUserClient::copyClientEntitlement(task, T30_AUDIO_HOST_ENTITLEMENT);
  const bool entitled = value && value != kOSBooleanFalse;
  if (value) value->release();
  return { entitled, task_get_platform_binary(task) != 0 };
}

// ---- upstream: AudioControl.h. The base class is the control's type, the class its subtype: the volume is levl/vlme, the mute togl/mute.
enum : uint32_t {
  kT30Level = 0x6c65766c, kT30Volume = 0x766c6d65, kT30Toggle = 0x746f676c, kT30Mute = 0x6d757465, kT30Output = 0x6f757470,      // 'levl' 'vlme' 'togl' 'mute' 'outp'
};

// ---- upstream: OutputVolume.h. The range map that macOS proved to accept: ONE range, 0 to 100, straight from -60 to 0 dB. The driver's own curve (kVolume) is Android's
// and is up to 8 dB above it in the middle; only a program that shows decibels sees the difference.
template <class Dictionary, class Array, class SetNumber>
static bool t30AudioLevelMap(Dictionary *d, uint32_t value, SetNumber number)
{
  Dictionary *range = Dictionary::withCapacity(4);
  Array *map = Array::withCapacity(1);
  if (!range || !map) {
    if (range) range->release();
    if (map) map->release();
    return false;
  }
  number(range, "start int value", 0, 32);
  number(range, "start db value", uint64_t(int64_t(-60)) << 32, 64);
  number(range, "integer steps", 100, 32);
  number(range, "db per step", ((uint64_t(60) << 24) / 100) << 8, 64);      // rounded down to 24 bits, so that the end stays at or below 0 dB as a Float32
  map->setObject(range);
  d->setObject("range map", map);
  range->release();
  map->release();
  number(d, "minimum value", 0, 32);
  number(d, "maximum value", 100, 32);
  number(d, "transfer function", 0, 32);
  number(d, "left value", value, 32);
  number(d, "center value", value, 32);
  number(d, "right value", value, 32);
  number(d, "left channel", 1, 32);
  number(d, "right channel", 2, 32);
  return true;
}

// ---- upstream: AudioControlNotification.h. IOAudio2's port of type 0: counted records of 32 bytes. For 'cval' the record's value is the applied raw number.
struct T30AudioNotice {
  mach_msg_header_t header;
  uint32_t reserved, count;
  struct { uint32_t control, event; int32_t value; uint32_t reserved[5]; } entry;
};
// The kernel's header is 8 bytes longer than the one a program sees (ports are pointers); what follows is the same: 64 bytes in all over there.
static_assert(sizeof(T30AudioNotice) == sizeof(mach_msg_header_t) + 40 && offsetof(T30AudioNotice, count) == sizeof(mach_msg_header_t) + 4 &&
              offsetof(T30AudioNotice, entry) == sizeof(mach_msg_header_t) + 8, "the message as macOS reads it");
inline void t30AudioNotice(T30AudioNotice &m, mach_port_t port, uint32_t control, uint32_t applied)
{
  memset(&m, 0, sizeof m);
  m.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
  m.header.msgh_size = sizeof m;
  m.header.msgh_remote_port = port;
  m.count = 1;
  m.entry.control = control;
  m.entry.event = 0x6376616c;      // 'cval'
  m.entry.value = int32_t(applied);
}
#endif
