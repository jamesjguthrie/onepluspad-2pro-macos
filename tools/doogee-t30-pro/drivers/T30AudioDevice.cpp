// SPDX-License-Identifier: BSD-2-Clause-Patent
// The speaker as an IOAudio2 device: coreaudiod opens it itself, maps ring 1 and the time page, and needs no plug-in. Output only, cut down from upstream's
// drivers/soc/audio/Sm8750Audio/Sm8750AudioDevice.cpp (UniXNU; it comes from UniXNU-droidvm's DroidVMAudio.cpp, same licence; see UPSTREAM beside it).
// IOAudio2Family's class names are taken in the kernel collection, so our two classes get the family's as parents (reparent): coreaudiod finds the device by matching
// and its sandbox knows the client's class. The interface, as upstream found it:
//   registry   keys with spaces ("device UID", "output streams", ...); sample rates are 32.32 fixed point
//   open       IOServiceOpen type 0, only for coreaudiod and its like (t30AudioHost); IOConnectSetNotificationPort type 0
//   memory     type 0: the time page. +0 sample time, +8 its host time, +0x10 seed; read twice until equal; +0x20 macOS's write end. Type 0x10000001: ring 1
//   selectors  0 start, 1 stop, 2 set a control, 3 change of configuration, 4 sample rate, 5 stream format, 6 stream active, 10 and 11 start and stop with flags,
//              12 description of the client
//   sound      no call for each cycle: macOS writes the ring at the place that it works out from the time page
// Against upstream: input, the timer thread, the DSP's transport and the switches are gone. Changed: only a client that has started can stop (t30audio::Users); a start never
// waits for the hardware and does not fail because of it (T30Audio.cpp goes on with a silent clock). Added: the device can be taken away again.
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/OSKextLib.h>
#include <kern/ipc_mig.h>
#include <sys/proc.h>
#include "T30AudioDevice.h"
extern "C" void proc_selfname(char *buf, int size);

namespace {
using namespace t30audio;
enum : uint32_t {
  kStream = 1, kChannels = 2, kBytesPerFrame = 4,
  kBuiltIn = 0x626c746e, kLinear = 0x6c70636d, kSigned16 = 0x4 | 0x8, kSpeaker = 0x73706b72,      // 'bltn' 'lpcm', signed integers and packed, 'spkr'
  kStatusMemory = 0, kStreamMemory = 0x10000000,
  kVolumeControl = 1, kMuteControl = 2, kSourceControl = 3,
};
constexpr int64_t kFixedRate = int64_t(kRate) << 32;
constexpr const char *kUid = "T30Speaker";                             // never change it: macOS keeps the volume and the choice of the output under this name
const IOOptionBits kShared = IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryKernelUserShared);      // wired memory that a client maps

T30AudioDoor gDoor;
void count(uint32_t &n) { __atomic_fetch_add(&n, 1u, __ATOMIC_RELAXED); }
}

class T30AudioDevice : public IOService {
  OSDeclareDefaultStructors(T30AudioDevice)
public:
  bool prepare(const T30AudioPlayer &p, uint32_t frames, uint32_t level, bool silent, bool letIn);
  void free() override;
  bool start(IOService *provider) override;
  using IOService::newUserClient;
  IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties, IOUserClient **handler) override;
  using IOService::getProperty;
  OSObject *getProperty(const char *key) const override;
  using IOService::setProperties;
  IOReturn setProperties(OSObject *properties) override;
  IOReturn apply(OSObject *properties, IORegistryEntry *client);
  void forget(task_t task);                      // a client of this process is closed: it does not have the device for itself any more
  IOMemoryDescriptor *memory(uint32_t type) { return type == kStatusMemory ? status : type == kStreamMemory + kStream ? ring : nullptr; }
  void describe(IORegistryEntry *e);
  uint32_t session = 0;
  bool begin(User &u);
  void finish(User &u, bool closed);
  IOReturn control(uint32_t id, uint64_t raw, IORegistryEntry *client, uint32_t &applied);
private:
  void publish(IORegistryEntry *e);              // lock held
  T30AudioPlayer player = {};
  IOBufferMemoryDescriptor *status = nullptr, *ring = nullptr;
  IOLock *lock = nullptr;                        // around the properties and the calls to the player, so that "is running" is what came last. Never taken by the timer
  OSString *grant = nullptr;
  uint32_t latency = 0, percent = 0;
  int32_t hog = -1; task_t hogTask = nullptr;    // the pid that has the device for itself, and the process that said so (only compared, never looked into)
  bool mute = false, playing = false;
};

class T30AudioClient : public IOUserClient {
  OSDeclareDefaultStructors(T30AudioClient)
public:
  bool start(IOService *provider) override;
  void free() override;
  IOReturn clientClose() override;
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *) override;
  IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override;
  using IOUserClient::registerNotificationPort;
  IOReturn registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t refCon) override;
  using IOUserClient::setProperties;
  IOReturn setProperties(OSObject *properties) override { return device ? device->apply(properties, this) : kIOReturnNotReady; }      // the registry shows a client before its start()
private:
  T30AudioDevice *device = nullptr;              // kept until free(): the client outlives the device for as long as somebody holds its port
  User user;                                     // under the player's lock
  task_t task = nullptr;                         // whose client it is (only compared)
  IOLock *portLock = nullptr;                    // a port may be exchanged while a volume change sends to it
  mach_port_t port = MACH_PORT_NULL;
  bool closed = false;                           // under portLock
  bool used = false;
  void tell(uint32_t control, uint32_t applied);
};

OSDefineMetaClassAndStructors(T30AudioDevice, IOService)
OSDefineMetaClassAndStructors(T30AudioClient, IOUserClient)

namespace {
bool setNumber(OSDictionary *d, const char *key, uint64_t value, unsigned bits = 32)
{
  OSNumber *n = OSNumber::withNumber(value, bits);
  const bool good = n && d->setObject(key, n);
  OSSafeReleaseNULL(n);
  return good;
}
void setNumber(IORegistryEntry *e, const char *key, uint64_t value, unsigned bits = 32) { if (OSNumber *n = OSNumber::withNumber(value, bits)) { e->setProperty(key, n); n->release(); } }
OSDictionary *format()
{
  OSDictionary *f = OSDictionary::withCapacity(10);
  if (!f) return nullptr;
  setNumber(f, "sample rate", uint64_t(kFixedRate), 64);
  setNumber(f, "format ID", kLinear);
  setNumber(f, "format flags", kSigned16);
  setNumber(f, "bytes per packet", kBytesPerFrame);
  setNumber(f, "frames per packet", 1);
  setNumber(f, "bytes per frame", kBytesPerFrame);
  setNumber(f, "channels per frame", kChannels);
  setNumber(f, "bits per channel", 16);
  return f;
}
OSArray *streams()
{
  OSDictionary *stream = OSDictionary::withCapacity(8), *current = format(), *range = format();
  OSArray *available = OSArray::withCapacity(1), *list = OSArray::withCapacity(1);
  if (stream && current && range && available && list) {
    setNumber(range, "min sample rate", uint64_t(kFixedRate), 64);
    setNumber(range, "max sample rate", uint64_t(kFixedRate), 64);
    available->setObject(range);
    setNumber(stream, "stream ID", kStream);
    setNumber(stream, "starting channel", 1);
    setNumber(stream, "latency", 0);
    setNumber(stream, "terminal type", kSpeaker);
    stream->setObject("current format", current);
    stream->setObject("available formats", available);
    list->setObject(stream);
  }
  OSSafeReleaseNULL(stream); OSSafeReleaseNULL(current); OSSafeReleaseNULL(range); OSSafeReleaseNULL(available);
  return list;
}
OSArray *numbers(const uint32_t *v, uint32_t n)
{
  OSArray *a = OSArray::withCapacity(n);
  if (a) for (uint32_t i = 0; i < n; i++) if (OSNumber *o = OSNumber::withNumber(v[i], 32)) { a->setObject(o); o->release(); }
  return a;
}
// The volume or the mute.
OSDictionary *makeControl(uint32_t id, uint32_t base, uint32_t sub, uint32_t value)
{
  const bool isMute = id == kMuteControl;
  OSDictionary *d = OSDictionary::withCapacity(32);
  if (!d) return nullptr;
  setNumber(d, "control ID", id);
  setNumber(d, "UsageCase", isMute ? 2 : 1);
  setNumber(d, "SampleRate", uint64_t(kFixedRate), 64);
  setNumber(d, "IOAudioEngineDescription", 0);
  setNumber(d, "base class", base);
  setNumber(d, "class", sub);
  setNumber(d, "scope", kT30Output);
  setNumber(d, "element", 0);
  d->setObject("read only", kOSBooleanFalse);
  setNumber(d, "value", value);
  const uint32_t what[] = { 0x6376616c, 0x63726e67 };      // 'cval' 'crng'
  if (OSArray *a = numbers(what, 2)) { d->setObject("property selectors", a); a->release(); }
  bool good = true;
  if (isMute) {
    setNumber(d, "minimum value", 0);
    setNumber(d, "maximum value", 1);
    setNumber(d, "integer steps", 1);
    setNumber(d, "left value", value);
    setNumber(d, "center value", value);
    setNumber(d, "right value", value);
    setNumber(d, "left channel", 1);
    setNumber(d, "right channel", kChannels);
  } else good = t30AudioLevelMap<OSDictionary, OSArray>(d, value, [](OSDictionary *to, const char *key, uint64_t v, unsigned bits) { setNumber(to, key, v, bits); });
  if (!good) { d->release(); return nullptr; }
  setNumber(d, "selectors", 0);
  setNumber(d, "mapping options", 0);
  setNumber(d, "descriptor", 0);
  return d;
}
// The one route there is, by name (upstream: AudioDataSource.h).
OSDictionary *makeSource()
{
  const uint32_t internal = 0x6973706b, what[] = { 0x73636369, 0x73636169, 0x7363696e };      // 'ispk'; 'scci' 'scai' 'scin'
  OSDictionary *d = OSDictionary::withCapacity(9), *item = OSDictionary::withCapacity(2);
  OSArray *items = OSArray::withCapacity(1), *selectors = numbers(what, 3);
  OSString *name = OSString::withCString("Internal Speakers");
  const bool good = d && item && items && selectors && name;
  if (good) {
    setNumber(d, "control ID", kSourceControl);
    setNumber(d, "base class", 0x736c6374);      // 'slct'
    setNumber(d, "class", 0x64737263);           // 'dsrc'
    setNumber(d, "scope", kT30Output);
    setNumber(d, "element", 0);
    d->setObject("read only", kOSBooleanTrue);
    setNumber(d, "value", internal);
    d->setObject("property selectors", selectors);
    setNumber(item, "value", internal);
    item->setObject("name", name);
    items->setObject(item);
    d->setObject("selectors", items);
  }
  OSSafeReleaseNULL(item); OSSafeReleaseNULL(items); OSSafeReleaseNULL(selectors); OSSafeReleaseNULL(name);
  if (!good) OSSafeReleaseNULL(d);
  return d;
}
}

bool T30AudioDevice::prepare(const T30AudioPlayer &p, uint32_t frames, uint32_t level, bool silent, bool letIn)
{
  if (!IOService::init(nullptr)) return false;
  player = p; latency = frames; percent = level > 100 ? 100 : level; mute = silent;
  lock = IOLockAlloc();
  status = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kShared, page_size, page_size);
  ring = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kShared, kInFrames * kBytesPerFrame, page_size);
  if (letIn) grant = OSString::withCString("coreaudiod");
  if (!lock || !status || !ring || (letIn && !grant)) return false;
  bzero(status->getBytesNoCopy(), page_size);
  bzero(ring->getBytesNoCopy(), ring->getLength());
  return true;
}

void T30AudioDevice::free()
{
  OSSafeReleaseNULL(status); OSSafeReleaseNULL(ring); OSSafeReleaseNULL(grant);
  if (lock) IOLockFree(lock);
  lock = nullptr;
  IOService::free();
}

bool T30AudioDevice::start(IOService *provider)
{
  if (!IOService::start(provider)) return false;
  // From here on the player holds the two pieces of memory; it lets go of them when the driver detaches, which is before the last reference to this device goes.
  session = player.attach(player.context, static_cast<uint32_t *>(ring->getBytesNoCopy()), static_cast<TimePage *>(status->getBytesNoCopy()));
  player.level(player.context, session, percent, mute);
  describe(this);
  setProperty("IOUserClientClass", "T30AudioClient");
  registerService();
  return true;
}

// On the device and on each client: macOS reads some keys through the one, some through the other.
void T30AudioDevice::describe(IORegistryEntry *e) { IOLockLock(lock); publish(e); IOLockUnlock(lock); }
void T30AudioDevice::publish(IORegistryEntry *e)
{
  e->setProperty("device UID", kUid);
  e->setProperty("device name", "Speaker");
  e->setProperty("device manufacturer", "Doogee");
  e->setProperty("model UID", kUid);
  setNumber(e, "transport type", kBuiltIn);
  setNumber(e, "clock domain", 1);               // macOS warns that a built-in device in clock domain 0 is unusual
  setNumber(e, "output latency", latency);
  setNumber(e, "input latency", 0);
  setNumber(e, "output safety offset", kSafety);
  setNumber(e, "input safety offset", 0);
  setNumber(e, "io buffer frame size", kInFrames);      // macOS writes modulo this
  setNumber(e, "sample rate", uint64_t(kFixedRate), 64);
  setNumber(e, "exclusive access owner", uint32_t(hog));
  e->setProperty("is running", playing ? kOSBooleanTrue : kOSBooleanFalse);
  e->setProperty("is private", kOSBooleanFalse);
  e->setProperty("supports prewarming", kOSBooleanFalse);
  e->setProperty("supports client description", kOSBooleanFalse);
  e->setProperty("wants output trap", kOSBooleanFalse);
  e->setProperty("wants input trap", kOSBooleanFalse);
  e->setProperty("can be system default", kOSBooleanTrue);      // without these three nobody can choose it by hand either
  e->setProperty("can be content default", kOSBooleanTrue);
  e->setProperty("can be default", kOSBooleanTrue);
  if (OSArray *a = streams()) { e->setProperty("output streams", a); a->release(); }
  if (OSArray *a = OSArray::withCapacity(3)) {
    OSDictionary *all[] = { makeControl(kVolumeControl, kT30Level, kT30Volume, percent), makeControl(kMuteControl, kT30Toggle, kT30Mute, mute), makeSource() };
    for (OSDictionary *d : all) if (d) { a->setObject(d); d->release(); }
    e->setProperty("controls", a);
    a->release();
  }
}

// The kernel asks this at each open; the process whose name it gets skips the sandbox's verdict (T30Mali.cpp says more). Without the grant nobody does, and the question
// is only counted. The test in newUserClient stands in either case.
OSObject *T30AudioDevice::getProperty(const char *key) const
{
  if (!key || strcmp(key, "NativeSandboxGrantProcess")) return IOService::getProperty(key);
  count(gDoor.asked);
  if (!grant) return nullptr;
  char name[17] = {};
  proc_selfname(name, sizeof(name));
  return strncmp(name, "coreaudiod", 16) ? nullptr : grant;
}

IOReturn T30AudioDevice::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties, IOUserClient **handler)
{
  if (!handler) return kIOReturnBadArgument;
  *handler = nullptr;
  const T30AudioHost host = t30AudioHost(owningTask);
  if (!host.allowed()) {
    count(gDoor.refused);
    static uint32_t said;
    if (__atomic_add_fetch(&said, 1u, __ATOMIC_RELAXED) <= 8) IOLog("T30Audio: open refused: pid %d entitlement %d platform %d\n", proc_selfpid(), host.entitled, host.platform);
    return kIOReturnNotPrivileged;
  }
  if (isInactive()) return kIOReturnOffline;     // being taken away
  const IOReturn r = IOService::newUserClient(owningTask, securityID, type, properties, handler);
  if (r == kIOReturnSuccess) count(gDoor.let);
  return r;
}

// macOS writes "exclusive access owner" (the pid that has the device for itself, or -1) and gives the device up if that is refused. Everything else is passed over.
// The registry lets any process call the device's own setProperties: the owner is taken only from one that may open the device.
IOReturn T30AudioDevice::setProperties(OSObject *properties)
{
  OSDictionary *d = OSDynamicCast(OSDictionary, properties);
  if (d && d->getObject("exclusive access owner") && !t30AudioHost(current_task()).allowed()) return kIOReturnNotPrivileged;
  return apply(properties, nullptr);
}
IOReturn T30AudioDevice::apply(OSObject *properties, IORegistryEntry *client)
{
  OSDictionary *d = OSDynamicCast(OSDictionary, properties);
  if (!d) return kIOReturnBadArgument;
  if (OSNumber *n = OSDynamicCast(OSNumber, d->getObject("exclusive access owner"))) {
    IOLockLock(lock);
    hog = int32_t(n->unsigned32BitValue());
    hogTask = hog == -1 ? nullptr : current_task();
    setNumber(this, "exclusive access owner", uint32_t(hog));
    if (client) setNumber(client, "exclusive access owner", uint32_t(hog));
    IOLockUnlock(lock);
  }
  return kIOReturnSuccess;
}

void T30AudioDevice::forget(task_t task)
{
  IOLockLock(lock);
  if (task && task == hogTask) { hog = -1; hogTask = nullptr; setNumber(this, "exclusive access owner", uint32_t(hog)); }
  IOLockUnlock(lock);
}

bool T30AudioDevice::begin(User &u)
{
  IOLockLock(lock);
  const bool good = player.start(player.context, u);
  if (good && !playing) { playing = true; setProperty("is running", kOSBooleanTrue); }
  IOLockUnlock(lock);
  if (good) count(gDoor.starts);
  return good;
}
void T30AudioDevice::finish(User &u, bool closed)
{
  IOLockLock(lock);
  const bool still = closed ? player.close(player.context, u) : player.stop(player.context, u);
  if (playing && !still) { playing = false; setProperty("is running", kOSBooleanFalse); }
  IOLockUnlock(lock);
  if (!closed) count(gDoor.stops);
}

IOReturn T30AudioDevice::control(uint32_t id, uint64_t raw, IORegistryEntry *client, uint32_t &applied)
{
  if ((id != kVolumeControl && id != kMuteControl) || raw > (id == kVolumeControl ? 100 : 1)) return kIOReturnBadArgument;
  IOLockLock(lock);
  if (id == kVolumeControl) percent = uint32_t(raw); else mute = raw != 0;
  applied = id == kVolumeControl ? percent : mute;
  player.level(player.context, session, percent, mute);
  publish(this);                                 // macOS reads the value from the list of controls
  publish(client);
  IOLockUnlock(lock);
  return kIOReturnSuccess;
}

bool T30AudioClient::start(IOService *provider)
{
  T30AudioDevice *d = OSDynamicCast(T30AudioDevice, provider);
  if (!d || !(portLock = IOLockAlloc()) || !IOUserClient::start(provider)) return false;
  device = d; device->retain();
  task = current_task();                         // the process that opens the device
  user.session = device->session;
  device->describe(this);
  return true;
}

// From coreaudiod's own close, from the kernel when it dies (clientDied), and from the kernel when the sandbox refuses the open after start(). In any order, more than
// once, and while another thread of the same process is in externalMethod: after it the player takes no start from this client any more.
IOReturn T30AudioClient::clientClose()
{
  if (device) {
    device->finish(user, true);
    device->forget(task);
    IOLockLock(portLock);
    const mach_port_t old = port; port = MACH_PORT_NULL;
    const bool first = !closed; closed = true;
    IOLockUnlock(portLock);
    if (old != MACH_PORT_NULL) IOUserClient::releaseNotificationPort(old);
    if (first) { count(gDoor.closed); if (!__atomic_load_n(&used, __ATOMIC_RELAXED)) count(gDoor.unused); }
  }
  if (!isInactive()) terminate();
  return kIOReturnSuccess;
}

void T30AudioClient::free()
{
  if (device) {                                  // normally closed long ago; a client that never was must not go on playing, its memory is gone after this
    device->finish(user, true);
    device->forget(task);
    if (port != MACH_PORT_NULL) IOUserClient::releaseNotificationPort(port);
    port = MACH_PORT_NULL;
    OSSafeReleaseNULL(device);
  }
  if (portLock) IOLockFree(portLock);
  portLock = nullptr;
  IOUserClient::free();
}

IOReturn T30AudioClient::externalMethod(uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *)
{
  if (!device) return kIOReturnNotReady;
  __atomic_store_n(&used, true, __ATOMIC_RELAXED);
  switch (selector) {
    case 0: case 10:
      if (selector == 10 && a->scalarOutputCount >= 1) { a->scalarOutput[0] = 0; a->scalarOutputCount = 1; }
      return device->begin(user) ? kIOReturnSuccess : kIOReturnOffline;
    case 1: case 11:
      device->finish(user, false);
      return kIOReturnSuccess;
    case 2: {                                    // which control, and its raw whole number
      if (a->scalarInputCount < 2 || a->scalarInput[0] > UINT32_MAX) return kIOReturnBadArgument;
      const uint32_t id = uint32_t(a->scalarInput[0]); uint32_t applied = 0;
      const IOReturn r = device->control(id, a->scalarInput[1], this, applied);
      if (r != kIOReturnSuccess) return r;
      tell(id, applied);
      if (a->scalarOutputCount >= 1) { a->scalarOutput[0] = applied; a->scalarOutputCount = 1; }
      return kIOReturnSuccess;
    }
    case 4: {                                    // there is one rate
      int64_t rate = 0;
      if (a->structureInput && a->structureInputSize == sizeof(rate)) memcpy(&rate, a->structureInput, sizeof(rate));
      return rate == kFixedRate ? kIOReturnSuccess : kIOReturnUnsupported;
    }
    case 5: {                                    // and one format
      struct { int64_t rate; uint32_t id, flags, bytesPerPacket, framesPerPacket, bytesPerFrame, channels, bits, reserved; } f;
      if (a->scalarInputCount < 1 || !a->structureInput || a->structureInputSize != sizeof(f)) return kIOReturnBadArgument;
      memcpy(&f, a->structureInput, sizeof(f));
      // Every field: quiet sound that is read in another format than it was written in is noise near full scale. Of the flags those that change the samples: float 1, big
      // endian 2, signed 4, one channel after the other 0x20. Others are let through and named in the log.
      const bool good = a->scalarInput[0] == kStream && f.rate == kFixedRate && f.id == kLinear && f.channels == kChannels && f.bits == 16 &&
                        f.bytesPerFrame == kBytesPerFrame && f.bytesPerPacket == kBytesPerFrame && f.framesPerPacket == 1 && (f.flags & 0x27) == 0x4;
      static uint32_t said;
      if ((!good || f.flags != kSigned16) && __atomic_add_fetch(&said, 1u, __ATOMIC_RELAXED) <= 4)
        IOLog("T30Audio: format %s: stream %llu, rate %llu, id %#x, flags %#x, %u bytes and %u frames a packet, %u bytes a frame, %u channels, %u bits\n", good ? "taken" : "REFUSED",
              a->scalarInput[0], uint64_t(f.rate) >> 32, f.id, f.flags, f.bytesPerPacket, f.framesPerPacket, f.bytesPerFrame, f.channels, f.bits);
      return good ? kIOReturnSuccess : kIOReturnUnsupported;
    }
    case 3: case 6: case 12: return kIOReturnSuccess;      // never asked for; there is one stream; not needed
    default: return kIOReturnUnsupported;
  }
}

IOReturn T30AudioClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory)
{
  IOMemoryDescriptor *m = device ? device->memory(type) : nullptr;
  if (!m) return kIOReturnBadArgument;
  __atomic_store_n(&used, true, __ATOMIC_RELAXED);
  m->retain();
  *memory = m; *options = 0;
  return kIOReturnSuccess;
}

// Lock held while sending: a send from the kernel does not wait for room in the port.
void T30AudioClient::tell(uint32_t control, uint32_t applied)
{
  IOLockLock(portLock);
  if (port != MACH_PORT_NULL) {
    T30AudioNotice m;
    t30AudioNotice(m, port, control, applied);
    mach_msg_send_from_kernel(&m.header, m.header.msgh_size);
  }
  IOLockUnlock(portLock);
}

IOReturn T30AudioClient::registerNotificationPort(mach_port_t p, UInt32 type, io_user_reference_t)
{
  if (type || !device) return kIOReturnBadArgument;      // the caller then lets go of the port
  IOLockLock(portLock);
  if (closed) { IOLockUnlock(portLock); return kIOReturnNotOpen; }
  const mach_port_t old = port; port = p;
  IOLockUnlock(portLock);
  if (old != MACH_PORT_NULL) IOUserClient::releaseNotificationPort(old);
  return kIOReturnSuccess;
}

// ---- upstream: the link to the superclass is the third word of a metaclass (libkern/c++/OSMetaClass.h: vtable, reserved, superClassLink). The new parent must derive from
// the one we were defined with, so every cast that C++ allows stays true. Before the first object of the class, as both keep count of their objects.
static bool reparent(const OSMetaClass *meta, const OSMetaClass *defined, const char *family)
{
  const OSSymbol *name = OSSymbol::withCString(family);
  const OSMetaClass *parent = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
  OSSafeReleaseNULL(name);
  const OSMetaClass **link = reinterpret_cast<const OSMetaClass **>(const_cast<OSMetaClass *>(meta)) + 2;
  if (parent && *link == parent) return true;    // done by an earlier command
  bool derives = false;
  for (const OSMetaClass *c = parent; c && !derives; c = c->getSuperClass()) derives = c == defined;
  if (!parent || *link != defined || !derives) return false;
  *link = parent;
  return true;
}

static IOService *gNub;
static T30AudioDevice *gDevice;

bool t30AudioPublish(const T30AudioPlayer &player, uint32_t latency, uint32_t percent, bool mute, bool grant, const char *&why)
{
  if (gDevice || gNub) { why = "there is one already"; return false; }
  OSKextLoadKextWithIdentifier("com.apple.iokit.IOAudio2Family");
  if (!reparent(T30AudioDevice::metaClass, IOService::metaClass, "IOAudio2Device") || !reparent(T30AudioClient::metaClass, IOUserClient::metaClass, "IOAudio2DeviceUserClient")) {
    why = "IOAudio2Family's classes are not there, or not as expected";
    return false;
  }
  IOService *resources = IOService::getResourceService();
  for (uint32_t *n = &gDoor.asked; n <= &gDoor.stops; n++) __atomic_store_n(n, 0u, __ATOMIC_RELAXED);
  why = "no memory";
  gNub = OSTypeAlloc(IOService);
  bool there = gNub && gNub->init(static_cast<OSDictionary *>(nullptr));
  if (there) { gNub->setName("t30-speaker"); gNub->setProperty("built-in", kOSBooleanTrue); }
  there = there && resources && gNub->attach(resources);
  if (there) {
    gNub->registerService();
    gDevice = OSTypeAlloc(T30AudioDevice);
    bool attached = false;
    if (gDevice && gDevice->prepare(player, latency, percent, mute, grant) && (attached = gDevice->attach(gNub)) && gDevice->start(gNub)) { why = nullptr; return true; }
    if (attached) gDevice->detach(gNub);
    OSSafeReleaseNULL(gDevice);
    gNub->terminate();
  }
  OSSafeReleaseNULL(gNub);
  return false;
}

// coreaudiod hears of it as of any device that is pulled out.
void t30AudioTakeAway() { if (gNub && !gNub->isInactive()) gNub->terminate(); }

bool t30AudioGone()
{
  if (!gNub) return true;
  if (!gNub->isInactive() || gDevice->getProvider() || gNub->getProvider()) return false;      // the kernel's termination thread detaches the one, then the other
  OSSafeReleaseNULL(gDevice); OSSafeReleaseNULL(gNub);
  return true;
}

void t30AudioDoor(T30AudioDoor &d)
{
  const uint32_t *from = &gDoor.asked; uint32_t *to = &d.asked;
  for (uint32_t i = 0; i < sizeof(d) / 4; i++) to[i] = __atomic_load_n(from + i, __ATOMIC_RELAXED);
}
