// SPDX-License-Identifier: BSD-2-Clause-Patent
// The tablet behind T30AudioReal.h and T30AudioHw.h: registers, the power chip through T30Battery's lock (T30Pmic.h, work/audio/build/pmic.patch), the two i2c controllers
// of the amplifiers, and ring 2. Nothing is mapped before the first command. The i2c part is a copy of T30Battery.cpp's, as each driver has its own controllers;
// i2c6 is T30Battery's too, but only once, long before a command can come (T30Battery::secondary).
// tests/t30audiobus-host.cpp runs this file against an invented i2c controller.
#ifndef T30_AUDIO_BUS_H
#define T30_AUDIO_BUS_H
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/mach_time.h>
#include <stdarg.h>
#include "T30Pmic.h"
#ifndef kT30PmicSoundUpdate
#error "T30Pmic.h has no calls for the speakers yet: apply work/audio/build/pmic.patch"
#endif

namespace {
struct Bus {
  struct Place { uint32_t at; IOMemoryMap *map; };
  // 4 KB each. Mapping them reads nothing; the two of the AFE (0x1121....) may only be touched behind T30AudioHw.h's questions
  Place block[10] = { { 0x10000000, nullptr }, { 0x10001000, nullptr }, { 0x10005000, nullptr }, { 0x10006000, nullptr }, { 0x11210000, nullptr }, { 0x11211000, nullptr },
                      { 0x11e01000, nullptr }, { 0x11e02000, nullptr }, { 0x1101a000, nullptr }, { 0x1101b000, nullptr } };
  static constexpr uint32_t kI2c1 = 0x11e01000, kI2c6 = 0x1101a000, kRing = 0x30000;
  IOService *power = nullptr;                    // T30Battery
  const OSSymbol *readName = nullptr, *updateName = nullptr;
  IOLock *i2cOnly = nullptr;
  IOBufferMemoryDescriptor *ringMemory = nullptr; uint64_t ringAt = 0;
  bool ready = false; uint32_t strange = 0;      // strange: accesses outside the list, a fault in our code

  bool open()                                    // under the command's lock, so never twice at a time
  {
    if (ready) return true;
    if (!readName) readName = OSSymbol::withCString(kT30PmicSoundRead);
    if (!updateName) updateName = OSSymbol::withCString(kT30PmicSoundUpdate);
    if (!i2cOnly) i2cOnly = IOLockAlloc();
    bool good = readName && updateName && i2cOnly;
    for (Place &p : block) if (good && !p.map) {
      IODeviceMemory *range = IODeviceMemory::withRange(p.at, 0x1000);
      p.map = range ? range->map(kIOMapInhibitCache) : nullptr;
      OSSafeReleaseNULL(range);
      good = p.map != nullptr;
    }
    if (good && !power) {
      OSDictionary *m = IOService::serviceMatching("T30Battery");
      power = m ? IOService::waitForMatchingService(m, 1000000000ull) : nullptr;      // kept
      OSSafeReleaseNULL(m);
      good = power != nullptr;
    }
    __atomic_store_n(&ready, good, __ATOMIC_RELEASE);
    if (!good) note("registers, or T30Battery, not to be had");
    return good;
  }
  uint32_t *openRing(uint64_t &physical)
  {
    if (!ringMemory) {
      ringMemory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous) | IOOptionBits(kIOMapWriteCombineCache),
                                                                     kRing, 0x3fffff000ull);
      if (!ringMemory || ringMemory->prepare() != kIOReturnSuccess) { OSSafeReleaseNULL(ringMemory); return nullptr; }
      IOByteCount piece = 0; ringAt = ringMemory->getPhysicalSegment(0, &piece, kIOMemoryMapperNone);
      uint8_t *const at = static_cast<uint8_t *>(ringMemory->getBytesNoCopy());
      if (!at || piece < kRing) ringAt = 0;      // not in one piece: refused by setRing()
      if (at) {
        for (uint32_t i = 0; i < kRing; i += 4) reinterpret_cast<volatile uint32_t *>(at)[i / 4] = 0;
        for (uint32_t i = 0; i < kRing; i += 64) __asm__ volatile("dc civac, %0" :: "r"(at + i) : "memory");      // the allocator's own zeros may sit dirty in the cache, over sound written later
        barrier();
      }
    }
    physical = ringAt; return static_cast<uint32_t *>(ringMemory->getBytesNoCopy());
  }

  uint32_t read(uint32_t pa)
  {
    volatile uint32_t *p = find(pa);
    if (!p) return 0;
    const uint32_t v = get(p);
    barrier(); return v;
  }
  void write(uint32_t pa, uint32_t v)
  {
    volatile uint32_t *p = find(pa);
    if (!p) return;
    barrier(); put(p, v); barrier();               // the first also sends off what was written into the ring
  }
  int32_t pmicRead(uint32_t adr)
  {
    int32_t v = -1;
    if (!power || power->callPlatformFunction(readName, false, reinterpret_cast<void *>(uintptr_t(adr)), &v, nullptr, nullptr) != kIOReturnSuccess) return -1;
    return v;
  }
  bool pmicUpdate(uint32_t adr, uint32_t mask, uint32_t v)
  {
    return power && power->callPlatformFunction(updateName, false, reinterpret_cast<void *>(uintptr_t(adr)), reinterpret_cast<void *>(uintptr_t(mask)), reinterpret_cast<void *>(uintptr_t(v)), nullptr) == kIOReturnSuccess;
  }

  void i2cLock() { IOLockLock(i2cOnly); }
  void i2cUnlock() { IOLockUnlock(i2cOnly); }
  // What T30Battery::setUp calculates for 400 kHz, by the clock that feeds the controllers (0x100000b0 bits 9:8). The host test calculates it again.
  struct Timing { uint32_t div, htiming, ltiming, ext, sda; };
  static constexpr Timing kTiming[3] = { { 0, 0x1b, 0x25, 0x1301, 0x100a }, { 0, 0x40c, 0x114, 0x3201, 0x1005 }, { 0, 0x419, 0x123, 0x5801, 0x100a } };
  bool i2cSetUp(unsigned controller)             // as T30Battery::setUp: polled, no DMA
  {
    const uint32_t a = controller == 1 ? kI2c1 : kI2c6, sel = read(0x100000b0) >> 8 & 3;
    if (sel == 3) { note("i2c%u: unknown clock", controller); return false; }
    const Timing &t = kTiming[sel];
    i2cLock();
    write(a + 0x24, 0); write(a + 0x0c, read(a + 0x0c));
    write(a + 0x50, 1); IODelay(50);
    write(a + 0x34, 3);
    write(a + 0x48, t.div); write(a + 0x90, 0); write(a + 0x3c, t.sda); write(a + 0x20, t.htiming); write(a + 0x30, 0); write(a + 0x2c, t.ltiming);
    write(a + 0x28, t.ext); write(a + 0x10, 0x28); write(a + 0x1c, 2); write(a + 0x08, 0);
    const uint32_t high = read(a + 0x20), low = read(a + 0x2c);
    i2cUnlock();
    note("i2c%u set up for 400 kHz, clock %u: %#x %#x, wanted %#x %#x", controller, sel, high, low, t.htiming, t.ltiming);      // only told: whether all bits read back is not known
    return true;
  }
  int i2c(unsigned controller, uint8_t address, const uint8_t *out, unsigned outBytes, uint8_t *in, unsigned inBytes)      // 0, -1 no answer, -2 bus lost, -3 time out, -4 refused
  {
    if ((controller != 1 && controller != 6) || (address != 0x58 && address != 0x59) || outBytes > 16 || inBytes > 16 || !outBytes) return -4;      // on i2c6 also live the panel's bias chip and a charger
    const uint32_t a = controller == 1 ? kI2c1 : kI2c6;
    volatile uint32_t *const data = find(a);
    if (!data) return -4;
    write(a + 0x10, 0x28 | (inBytes ? 0x12 : 0));
    write(a + 0x94, uint32_t(address) << 1);
    write(a + 0x0c, 0x1f); write(a + 0x38, 1);
    write(a + 0x14, outBytes); write(a + 0x44, inBytes); write(a + 0x18, inBytes ? 2 : 1);
    for (unsigned i = 0; i < outBytes; i++) { barrier(); putByte(data, out[i]); }
    write(a + 0x24, 1);
    uint32_t stat = 0; const uint64_t until = now() + 20000;
    while (!((stat = read(a + 0x0c)) & 0xf) && now() < until) IODelay(5);
    if (!(stat & 0xf)) stat = read(a + 0x0c);      // the thread may have been held up between the last look and the clock: the transfer has long ended then
    write(a + 0x0c, stat & 0x1f);
    if (stat & 6) return -1;
    if (stat & 8) return -2;
    if (!(stat & 1)) { write(a + 0x50, 1); IODelay(50); return -3; }
    for (unsigned i = 0; i < inBytes; i++) { in[i] = getByte(data); barrier(); }
    return 0;
  }

  void ringWrite(uint32_t frame, uint32_t word) { if (frame < kRing / 4) reinterpret_cast<volatile uint32_t *>(ringMemory->getBytesNoCopy())[frame] = word; }
  void delay(uint32_t us) { if (us >= 1000) IOSleep((us + 999) / 1000); else if (us) IODelay(us); }
  uint64_t now() const { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000; }
  __attribute__((format(printf, 2, 3))) void note(const char *format, ...)
  {
    char line[300]; va_list list; va_start(list, format); vsnprintf(line, sizeof(line), format, list); va_end(list);
    IOLog("T30Audio: %s\n", line);
  }

private:
#ifndef T30_AUDIO_BUS_TEST                       // the test has its own four
  static uint32_t get(const volatile uint32_t *p) { return *p; }
  static void put(volatile uint32_t *p, uint32_t v) { *p = v; }
  static uint8_t getByte(volatile uint32_t *p) { return *reinterpret_cast<volatile uint8_t *>(p); }      // the i2c controllers' data register
  static void putByte(volatile uint32_t *p, uint8_t v) { *reinterpret_cast<volatile uint8_t *>(p) = v; }
#endif
  static void barrier() { __asm__ volatile("dsb sy" ::: "memory"); }
  volatile uint32_t *find(uint32_t pa)
  {
    if (!(pa & 3)) for (Place &p : block) if (p.map && pa - p.at < 0x1000) return reinterpret_cast<volatile uint32_t *>(p.map->getVirtualAddress() + (pa - p.at));
    if (__atomic_fetch_add(&strange, 1, __ATOMIC_RELAXED) < 8) note("access to %#x REFUSED: not in the list", pa);
    return nullptr;
  }
};
}
#endif
