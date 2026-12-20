// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30Net: the tablet's built-in en0, with no hardware behind it yet (link always down, anything sent is dropped).
// Why it exists: IOTimeSyncClockManager registers itself only once it finds a built-in Ethernet-class interface, whose MAC
// becomes its clock identifier (IOTimeSyncFamily 26C5035r: start -> findTimeSyncTimeClockID; with none it only arms matched
// notifications for IOEthernetInterface / TSNInterface, then interfaceMatched -> delayedClockIDLookup -> registerService).
// clocksyncd waits for that service, and WindowServer waits for clocksyncd (getSyncEntityManagerWithReply). The tablet has no
// network interface at all, so without this the login screen never comes. Upstream (macOS-DroidVM / the OnePlus project)
// meets the same need with its Wi-Fi's controller, Sm8750WifiEthernet, which publishes en0 at boot whatever the radio does;
// this follows its pattern (drivers/soc/wifi/Sm8750Wifi/Sm8750WifiEthernet.cpp and Sm8750Wifi::start).
// The tablet's Wi-Fi (MT6789 connsys) or a USB network function can later carry this interface's frames.
//   T30NetPort  on IOResources: the provider a Mac's device tree would give (built-in, network-interface-unit-en = 0,
//               local-mac-address); IONetworkInterface takes IOBuiltin from it, configd's InterfaceNamer the unit.
//   T30Net      the IOEthernetController on it, with its own work loop (Sm8750WifiEthernet: without one, enable() never ran).
// Boot arguments: t30-net=0 leaves en0 out. The address is locally administered (02:54:33:30:00:01, "T30"), never the tablet's
// own Wi-Fi address (user, 2026-12-19); t30-net-mac=0xNNNNNNNNNNNN replaces it (the 0x02 bit is forced on, 0x01 off).
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-anon-enum-enum-conversion"   // the family's headers mix anonymous enums
#define __PRIVATE_SPI__   // the shipped family uses IONetworkController's reserved slots (upstream's vendored headers)
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IONetworkMedium.h>
#pragma clang diagnostic pop

namespace {
void note(const char *format, ...) __attribute__((format(printf, 1, 2)));
void note(const char *format, ...)
{
  char line[256];
  va_list a;
  va_start(a, format);
  vsnprintf(line, sizeof(line), format, a);
  va_end(a);
  IOLog("T30Net: %s\n", line);
}
}  // namespace

class T30NetPort : public IOService {
  OSDeclareDefaultStructors(T30NetPort)
 public:
  bool start(IOService *provider) override;
};
OSDefineMetaClassAndStructors(T30NetPort, IOService)

bool T30NetPort::start(IOService *provider)
{
  uint32_t on = 1;
  PE_parse_boot_argn("t30-net", &on, sizeof(on));
  if (!on) return false;
  if (!IOService::start(provider)) return false;
  uint8_t mac[6] = {0x02, 0x54, 0x33, 0x30, 0x00, 0x01};
  uint64_t chosen = 0;
  if (PE_parse_boot_argn("t30-net-mac", &chosen, sizeof(chosen)) && chosen)
    for (int i = 0; i < 6; i++) mac[i] = uint8_t(chosen >> (8 * (5 - i)));
  mac[0] = uint8_t((mac[0] | 0x02) & ~0x01);   // locally administered, unicast
  const uint32_t unit = 0;
  OSData *builtIn = OSData::withCapacity(0);
  OSData *unitEn = OSData::withBytes(&unit, sizeof(unit));
  OSData *address = OSData::withBytes(mac, sizeof(mac));
  if (builtIn) setProperty("built-in", builtIn);
  if (unitEn) setProperty("network-interface-unit-en", unitEn);
  if (address) setProperty("local-mac-address", address);
  OSSafeReleaseNULL(builtIn);
  OSSafeReleaseNULL(unitEn);
  OSSafeReleaseNULL(address);
  note("port up: built in, unit en0 reserved, address %02x:%02x:%02x:%02x:%02x:%02x (locally administered)", mac[0], mac[1],
       mac[2], mac[3], mac[4], mac[5]);
  registerService();
  return true;
}

class T30Net : public IOEthernetController {
  OSDeclareDefaultStructors(T30Net)
  IOWorkLoop *fWorkLoop = nullptr;
  IOEthernetInterface *fInterface = nullptr;
  IOEthernetAddress fAddress = {};
  UInt64 fDropped = 0;

 protected:
  bool createWorkLoop() override
  {
    fWorkLoop = IOWorkLoop::workLoop();
    return fWorkLoop != nullptr;
  }
  void free() override
  {
    OSSafeReleaseNULL(fWorkLoop);
    IOEthernetController::free();
  }

 public:
  IOWorkLoop *getWorkLoop() const override { return fWorkLoop; }
  bool start(IOService *provider) override;
  void stop(IOService *provider) override;
  IOReturn getHardwareAddress(IOEthernetAddress *address) override
  {
    *address = fAddress;
    return kIOReturnSuccess;
  }
  IOReturn enable(IONetworkInterface *) override
  {
    note("en0 brought up (no link: nothing behind it yet)");
    return kIOReturnSuccess;
  }
  IOReturn disable(IONetworkInterface *) override
  {
    note("en0 taken down (%llu frames dropped)", fDropped);
    return kIOReturnSuccess;
  }
  UInt32 getFeatures() const override { return kIONetworkFeatureNoBSDWait; }
  UInt32 outputPacket(mbuf_t packet, void *) override
  {
    __atomic_add_fetch(&fDropped, 1, __ATOMIC_RELAXED);
    freePacket(packet);
    return ENETDOWN;   // no output queue: direct callers take an errno (Sm8750WifiEthernet's fTxErrno)
  }
  IOReturn setPromiscuousMode(bool) override { return kIOReturnSuccess; }
  IOReturn setMulticastMode(bool) override { return kIOReturnSuccess; }
  IOReturn setMulticastList(IOEthernetAddress *, UInt32) override { return kIOReturnSuccess; }
};
OSDefineMetaClassAndStructors(T30Net, IOEthernetController)

bool T30Net::start(IOService *provider)
{
  OSData *mac = OSDynamicCast(OSData, provider->getProperty("local-mac-address"));
  if (!mac || mac->getLength() != sizeof(fAddress.bytes)) {
    note("the port has no address");
    return false;
  }
  memcpy(fAddress.bytes, mac->getBytesNoCopy(), sizeof(fAddress.bytes));
  if (!IOEthernetController::start(provider)) return false;
  OSDictionary *media = OSDictionary::withCapacity(1);
  IONetworkMedium *medium = IONetworkMedium::medium(IOMediumType(kIOMediumEthernetAuto) | IOMediumType(kIOMediumOptionFullDuplex), 0);
  if (!media || !medium || !IONetworkMedium::addMedium(media, medium) || !publishMediumDictionary(media)) {
    OSSafeReleaseNULL(media);
    OSSafeReleaseNULL(medium);
    note("cannot publish the medium");
    return false;
  }
  setSelectedMedium(medium);
  setLinkStatus(kIONetworkLinkValid, medium, 0);   // valid, never active: there is no link
  media->release();
  medium->release();
  if (!attachInterface(reinterpret_cast<IONetworkInterface **>(&fInterface), false)) {
    note("cannot attach the interface");
    return false;
  }
  fInterface->registerService(kIOServiceSynchronous);   // configd names it en0 (the port reserves unit 0)
  note("interface published (%s, link down, own work loop %s)",
       fInterface->getProperty(kIOBuiltin) == kOSBooleanTrue ? "built in" : "NOT built in", fWorkLoop ? "running" : "MISSING");
  return true;
}

void T30Net::stop(IOService *provider)
{
  if (fInterface) {
    detachInterface(fInterface);
    OSSafeReleaseNULL(fInterface);
  }
  IOEthernetController::stop(provider);
}
