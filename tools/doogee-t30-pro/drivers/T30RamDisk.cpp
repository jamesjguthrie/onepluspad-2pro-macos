// SPDX-License-Identifier: BSD-2-Clause-Patent
// The boot image's disk (/chosen/memory-map RAMDisk) as an IOKit disk, so that APFS publishes its volumes in the registry, where macOS's
// own boot tasks look for them. The kernel's memory disk md0 has no registry entry. Changes stay in memory until the restart.
#include <IOKit/IOLib.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <IOKit/storage/IOStorageProtocolCharacteristics.h>
#include <libkern/c++/OSData.h>
#include <machine/machine_routines.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "RootVolume.h"

extern "C" { extern vm_offset_t gPhysBase; extern vm_size_t gPhysSize; }

class T30RamDisk : public IOBlockStorageDevice {
  OSDeclareDefaultStructors(T30RamDisk)
  uint8_t *memory;
  uint64_t blocks;
public:
  bool start(IOService *provider) override;
  IOReturn doEjectMedia() override { return kIOReturnUnsupported; }
  IOReturn doFormatMedia(UInt64) override { return kIOReturnUnsupported; }
  UInt32 doGetFormatCapacities(UInt64 *, UInt32) const override { return 0; }
  char *getVendorString() override { return const_cast<char *>("T30"); }
  char *getProductString() override { return const_cast<char *>("Boot image disk"); }
  char *getRevisionString() override { return const_cast<char *>("1.0"); }
  char *getAdditionalDeviceInfoString() override { return const_cast<char *>("in memory"); }
  IOReturn reportBlockSize(UInt64 *value) override { *value = 4096; return kIOReturnSuccess; }
  IOReturn reportEjectability(bool *value) override { *value = false; return kIOReturnSuccess; }
  IOReturn reportMaxValidBlock(UInt64 *value) override { *value = blocks - 1; return kIOReturnSuccess; }
  IOReturn reportMediaState(bool *present, bool *changed) override { *present = true; if (changed) *changed = false; return kIOReturnSuccess; }
  IOReturn reportRemovability(bool *value) override { *value = false; return kIOReturnSuccess; }
  IOReturn reportWriteProtection(bool *value) override { *value = false; return kIOReturnSuccess; }
  IOReturn doSynchronizeCache() override { return kIOReturnSuccess; }
  IOReturn doSynchronize(UInt64, UInt64, IOOptionBits) override { return kIOReturnSuccess; }
  IOReturn getWriteCacheState(bool *value) override { *value = false; return kIOReturnSuccess; }
  IOReturn setWriteCacheState(bool) override { return kIOReturnUnsupported; }
  IOReturn doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 count, IOStorageAttributes *, IOStorageCompletion *done) override;
};
OSDefineMetaClassAndStructors(T30RamDisk, IOBlockStorageDevice)

bool T30RamDisk::start(IOService *provider)
{
  uint64_t at[2] = {};
  if (!IOBlockStorageDevice::start(provider)) return false;
  if (IORegistryEntry *map = IORegistryEntry::fromPath("/chosen/memory-map", gIODTPlane)) {
    OSData *range = OSDynamicCast(OSData, map->getProperty("RAMDisk"));
    if (range && range->getLength() == sizeof(at)) memcpy(at, range->getBytesNoCopy(), sizeof(at));
    map->release();
  }
  if (!at[1] || ((at[0] | at[1]) & 4095) || at[0] < gPhysBase || at[1] > gPhysSize || at[0] - gPhysBase > gPhysSize - at[1]) {
    IOLog("T30RamDisk: no usable disk in the boot image (%#llx, %#llx bytes)\n", at[0], at[1]);
    return false;
  }
  memory = reinterpret_cast<uint8_t *>(ml_static_ptovirt(at[0]));
  blocks = at[1] / 4096;
  OSDictionary *protocol = OSDictionary::withCapacity(2);
  const OSSymbol *ram = OSSymbol::withCString(kIOPropertyPhysicalInterconnectTypeVirtual), *in = OSSymbol::withCString(kIOPropertyInternalKey);
  if (protocol && ram && in && protocol->setObject(kIOPropertyPhysicalInterconnectTypeKey, ram) &&
      protocol->setObject(kIOPropertyPhysicalInterconnectLocationKey, in)) setProperty(kIOPropertyProtocolCharacteristicsKey, protocol);
  OSSafeReleaseNULL(protocol); OSSafeReleaseNULL(ram); OSSafeReleaseNULL(in);
  // A disk without APFS and without a partition table is a test payload (a tar). diskarbitrationd would call it "not readable" and offer to
  // initialize it at every login; it leaves alone what is marked like an image attached with "hdiutil attach -nomount".
  const bool volumes = !memcmp(memory + 32, "NXSB", 4) || !memcmp(memory + 4096, "EFI PART", 8);
  if (!volumes) setProperty("autodiskmount", kOSBooleanFalse);
  IOLog("T30RamDisk: %llu MiB at %#llx, %s\n", at[1] >> 20, at[0], volumes ? "volumes" : "a payload, not for mounting");
  registerService();
  thread_t thread;
  if (kernel_thread_start(nameRoot, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
  return true;
}

IOReturn T30RamDisk::doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 count, IOStorageAttributes *, IOStorageCompletion *done)
{
  if (!buffer || !done || !done->action || !count || block >= blocks || count > blocks - block || buffer->getLength() < count * 4096)
    return kIOReturnBadArgument;
  uint8_t *p = memory + block * 4096;
  const uint64_t bytes = count * 4096;
  const uint64_t moved = buffer->getDirection() == kIODirectionIn ? buffer->writeBytes(0, p, bytes) : buffer->readBytes(0, p, bytes);
  IOStorage::complete(done, moved == bytes ? kIOReturnSuccess : kIOReturnIOError, moved);
  return kIOReturnSuccess;
}
