// SPDX-License-Identifier: BSD-2-Clause-Patent
// The power chip (MT6366) for the radio's driver. The wrapper in front of it has ONE software channel, and even a read writes its command
// and clear registers, so everything goes through T30Battery and its lock: T30Conn asks with callPlatformFunction and never touches the wrapper itself.
//   kT30PmicRead   p1 = address, p2 = int32_t *value      kIOReturnSuccess, NotReady (gauge not up), Timeout, NotPermitted
//   kT30PmicWrite  p1 = address, p2 = value               as above; only what radioMayWrite() allows
// The speakers' driver (T30Audio) has its own two calls and its own list; the radio's calls refuse its registers and the other way round:
//   kT30PmicSoundRead   p1 = address, p2 = int32_t *value              as kT30PmicRead; only what soundMayRead() allows
//   kT30PmicSoundUpdate p1 = address, p2 = mask, p3 = value            as kT30PmicWrite; only what soundMayUpdate() allows. Read, change and write in one hold of the lock;
//                       a read that fails ends it (Timeout) and nothing is written: -1 would switch on every bit. mask 0xffff writes without reading.
#ifndef T30_PMIC_H
#define T30_PMIC_H
#include <stdint.h>
#define kT30PmicRead "t30-pmic-read"
#define kT30PmicWrite "t30-pmic-write"
#define kT30PmicSoundRead "t30-pmic-sound-read"
#define kT30PmicSoundUpdate "t30-pmic-sound-update"

namespace t30pmic {
// VCN18, VCN33 and (read only) VCN28: enable, operation, state, voltage. work/wifi/STUDY.md section 3
static inline bool radioMayRead(uint32_t a)
{
  switch (a) {
    case 0x1c58: case 0x1c5a: case 0x1c60: case 0x1c66: case 0x1e8c: case 0x1d1c: case 0x1d1e: case 0x1d24: case 0x1d2c: case 0x1e28: case 0x1d88: case 0x1d96: return true;
    default: return false;
  }
}
// is: what the register holds now (looked at only for the voltage of VCN33, where two bits are ours). The same list as in T30Conn.h, kept a second time on purpose.
static inline bool radioMayWrite(uint32_t a, uint32_t v, int32_t is)
{
  switch (a) {
    case 0x1c58: case 0x1d1c: return v <= 1;
    case 0x1c5a: case 0x1d1e: return v == 3;
    case 0x1c60: case 0x1d24: return v == 2;
    case 0x1e28: return is >= 0 && v <= 0xffff && ((uint32_t(is) ^ v) & ~0x300u) == 0 && (v & 0x300) == 0x100;
    default: return false;
  }
}

// The codec part of the chip: the 35 registers of work/audio/STUDY.md section 6. mask: bits that may change; ones: bits that may be set (all that the start and stop ever set).
// 0x7ac also holds other clock buffers, among them perhaps the tablet's own 26 MHz clock: only bit 13. 0x2290 bit 0 = 1 would make the codec play its own tone.
struct SoundRegister { uint16_t address, mask, ones; };
static constexpr SoundRegister kSound[] = {
  { 0x0030, 0x0ff0, 0x0ff0 }, { 0x0088, 0x0f00, 0 }, { 0x00d8, 0xffff, 0x0249 }, { 0x00da, 0xffff, 0x0249 }, { 0x00dc, 0x01f8, 0x01f8 }, { 0x07ac, 0x2000, 0x2000 },
  { 0x220c, 0x0066, 0x0066 }, { 0x223a, 0xffff, 0x0001 }, { 0x223c, 0xffff, 0x0001 }, { 0x223e, 0xffff, 0x002c }, { 0x2240, 0xffff, 0x0001 }, { 0x2242, 0xffff, 0x0002 },
  { 0x2288, 0x0001, 0x0001 }, { 0x228a, 0x0001, 0x0001 }, { 0x2290, 0x0001, 0 }, { 0x2292, 0x00c4, 0x00c4 }, { 0x2296, 0xffff, 0xcba1 }, { 0x229a, 0xffff, 0x000f },
  { 0x2394, 0x0003, 0x0001 }, { 0x2408, 0xffff, 0x3aff }, { 0x240a, 0xffff, 0x3fff }, { 0x240c, 0xffff, 0xc033 }, { 0x2410, 0x0047, 0x0047 }, { 0x2414, 0x0010, 0x0010 }, { 0x2416, 0x0010, 0x0010 },
  { 0x241a, 0xffff, 0xfe01 }, { 0x241c, 0xffff, 0 }, { 0x241e, 0xff87, 0x4905 }, { 0x2420, 0xffff, 0x0155 }, { 0x2422, 0x0011, 0x0011 }, { 0x2424, 0x1055, 0x1055 }, { 0x2426, 0xffff, 0x0001 },
  { 0x242a, 0xffff, 0 }, { 0x2488, 0xffff, 0x010b }, { 0x248c, 0xffff, 0x0f9f },
};
static inline const SoundRegister *sound(uint32_t a)
{
  for (const SoundRegister &r : kSound) if (r.address == a) return &r;
  return nullptr;
}
static inline bool soundMayRead(uint32_t a) { return sound(a) || a == 0x1ac4 || a == 0x1ad2; }      // the last two: vaud28, read only
static inline bool soundMayUpdate(uint32_t a, uint32_t mask, uint32_t v)
{
  const SoundRegister *const r = sound(a);
  if (!r || !mask || mask & ~uint32_t(r->mask) || v & ~mask || v & ~uint32_t(r->ones)) return false;
  if (a != 0x248c) return true;
  // the gain of the outputs, 1 dB down a step, 0 = +8 dB: both sides at once, from 0a (-2 dB, Android's) to 12 (-10 dB). Louder is refused here too
  const uint32_t left = v & 0x1f, right = v >> 7 & 0x1f;
  return (mask == 0xffff || mask == 0x0f9f) && left >= 0x0a && left <= 0x12 && right >= 0x0a && right <= 0x12;
}
// 0xda sets and 0xdc clears bits of 0xd8. What a read of them gives is not known, so their value is written as it is
static inline bool soundWritesPlain(uint32_t a, uint32_t mask) { return mask == 0xffff || a == 0x00da || a == 0x00dc; }
}
#endif
