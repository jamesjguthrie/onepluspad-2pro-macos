// SPDX-License-Identifier: BSD-2-Clause-Patent
// The MT6789's radio part ("connsys"), the shell around T30Conn.h: it maps registers and the two reserved pieces of memory, holds the one lock,
// asks T30Battery for the power chip, and takes commands. NOTHING happens at boot: no register is read, nothing is mapped, until root writes
//   kern.t30_wifi = 1    look: read always-on registers and the radio's supplies. Writes nothing (but the PMIC wrapper's own command registers, by T30Battery)
//                   11   look, then fill, check and clear the two reserved pieces (5 MB and 6 MB), the radio held in reset and without power
//                   2    only after a good 11 since the start: supplies and power domain on, read the ids, everything off again. The reset stays held, no
//                        code of the radio runs, nothing can send
//                   3    only after a good 2 since the start: the radio's processor starts from its three files and does its calibration (kFile below), and stays on.
//                        No Wi-Fi and no Bluetooth is started, no network is looked for; whether the calibration radiates for a moment is not known
//                        It goes off by itself after kMinutes: nothing here watches its heat. 1 while it runs also asks whether the firmware is alive
//                   4    only while a 3 is in force: the Wi-Fi core's firmware starts from its file and tells what it can do (T30Wlan.h). No network is switched on, no
//                        scan, nothing is sent. The five minutes begin again. 1 then asks the Wi-Fi firmware too
//                   5    only while a 4 is in force: calibration data (kNvramFile), the limits for the United Kingdom, the network interface on, then it LISTENS on 22 channels
//                        (no probe is sent) and counts the networks. Again: listens again. macOS gets its interface en1, without a link
//                   6    after a good 5: joins the network whose name is in kProfile (WPA2-PSK). Sends from here on. The password is read by the supplicant only (user space);
//                        it brings the keys through the control socket, then the link of en1 comes up. The radio stays on for kern.t30_wifi_minutes from then
//                   7    leaves the network
//                   8    stay on: only while associated or connected; the time after which the radio goes off begins again (kern.t30_wifi_minutes). Says nothing, changes
//                        nothing that can be read but "left" below; EPERM when there is no connection
//                   9    en1 now, without the radio: reads the address from kNvramFile, touches no register. For a Wi-Fi menu that is there while Wi-Fi is off
//                   10   as 6, but the network that macOS asked for in its menu (kern.t30_wifi_menu 2); its password goes to the supplicant by the control socket, never to a file.
//                        ECANCELED: macOS asks for none (any more)
//   6 and 10 tell why by their error: ENETUNREACH the network was not heard, EPROTONOSUPPORT its protection is not supported, ECONNREFUSED the access point refuses or does not
//   answer, EIO a fault (also: the firmware does not give the channel), ENOENT a file
//                   0    off, from any state (not while another command is at work: then EBUSY)
//   reading it: 0 nothing done yet, 1 the last command was good, -N it ended with fault N of T30Conn.h, -40 - N with fault N of T30Wlan.h, -100 refused by this file
//   kern.t30_wifi_state  the last command's outcome and values as text
//   kern.t30_wifi_link   the connection in one line, without a wait for anything (struct Snapshot): v1 STATE gen= lost= reason= in= out= freed= dropped= undec= nack= chan= dbm= left= busy=
//                        STATE: off, radio (3), firmware (4), ready (5), associated, connected. busy=1: a command or a switching off is at work, all but left= is from before it.
//                        lost: connections that ended without a 0, a 7, the timer's 0 or a shutdown. reason: 802.11's for the last end, 0 none (also after a fault).
//                        chan, dbm: 0 without a connection. left: seconds until the timer switches off, 0 none
//   kern.t30_wifi_menu   what en1 is: 0 an Ethernet interface (as it always was), 1 a Wi-Fi interface that only shows, 2 a Wi-Fi interface that macOS steers (T30WifiMenu.h). Before the first
//                        5 or 9 only, then EBUSY (but 1 <-> 2). + 16: Wi-Fi is switched off in the menu. t30-wifi-menu=N, a boot argument: at most N
//   kern.t30_wifi_air    1: while connected, macOS's asks for a list are served too: two channels at a time (240 ms), nothing is sent meanwhile. 0 (at the start): such an ask gets the old list
//   kern.t30_wifi_menu_state   for the service: v1 mode= net= power= air= powers= asks= joins= want=   (numbers, want one word: off leave join scan stay -)
// The files are the vendor's and are not part of this project: root puts them into /private/var/t30wifi. Only the very files of this tablet are taken (size and CRC32).
//   t30-wifi=0   boot argument: this driver stays out completely
// At a restart or power off a running command is ended, and the radio is switched off if any command had run.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/thread_call.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include "T30Conn.h"
#include "T30Pmic.h"
#include "T30RootFile.h"
#include "T30WlanStation.h"

namespace {
__attribute__((format(printf, 1, 2))) void say(const char *format, ...)
{
  char line[300]; va_list list; va_start(list, format); vsnprintf(line, sizeof(line), format, list); va_end(list);
  IOLog("T30Conn: %s\n", line);
}

// The hardware behind T30Conn.h.
struct Bus {
  struct Place { uint32_t at, size; IOMemoryMap *map; };
  // The registers T30Conn.h names, in 4 KB blocks; the last three are the Wi-Fi core's. Mapping them reads nothing.
  Place block[16] = { { 0x10001000, 0x1000, nullptr }, { 0x10005000, 0x1000, nullptr }, { 0x10006000, 0x1000, nullptr }, { 0x10007000, 0x1000, nullptr }, { 0x11ea0000, 0x1000, nullptr },
                      { 0x1024c000, 0x1000, nullptr }, { 0x1100c000, 0x1000, nullptr }, { 0x18002000, 0x1000, nullptr }, { 0x18007000, 0x1000, nullptr }, { 0x180b1000, 0x1000, nullptr },
                      { 0x180c0000, 0x1000, nullptr }, { 0x180c1000, 0x1000, nullptr }, { 0x180c6000, 0x1000, nullptr },
                      { 0x18004000, 0x1000, nullptr }, { 0x18006000, 0x1000, nullptr }, { 0x18008000, 0x1000, nullptr } };
  Place piece[2] = { { t30conn::kConnBase, t30conn::kConnSize, nullptr }, { t30conn::kPoolBase, t30conn::kPoolSize, nullptr } };
  IOService *power = nullptr;      // T30Battery
  const OSSymbol *readName = nullptr, *writeName = nullptr;
  uint32_t strange = 0;            // accesses to a place that is not in the lists: a fault in our code

  static bool map(Place &p, IOOptionBits how)
  {
    if (p.map) return true;
    IODeviceMemory *range = IODeviceMemory::withRange(p.at, p.size);
    p.map = range ? range->map(how) : nullptr;
    OSSafeReleaseNULL(range);
    return p.map != nullptr;
  }
  bool open()      // the registers
  {
    if (!readName) readName = OSSymbol::withCString(kT30PmicRead);
    if (!writeName) writeName = OSSymbol::withCString(kT30PmicWrite);
    bool good = readName && writeName;
    for (Place &p : block) good = good && map(p, kIOMapInhibitCache);
    return good;
  }
  bool openMemory()      // the two pieces: normal memory, not cached. Only for a command that uses them: once mapped, the processor may read ahead in them
  {
    for (Place &p : piece) {
      if (p.map) continue;
      if (!map(p, kIOMapWriteCombineCache)) return false;
      const uintptr_t from = p.map->getVirtualAddress();
      for (uint32_t i = 0; i < p.size; i += 64) __asm__ volatile("dc civac, %0" :: "r"(from + i) : "memory");      // lines the bootloader may have left (as T30Vdec)
      __asm__ volatile("dsb sy" ::: "memory");
    }
    return true;
  }
  template <unsigned N> volatile uint32_t *find(Place (&list)[N], uint32_t pa)
  {
    if (!(pa & 3)) for (Place &p : list) if (p.map && pa >= p.at && pa - p.at < p.size) return reinterpret_cast<volatile uint32_t *>(p.map->getVirtualAddress() + (pa - p.at));
    if (strange++ < 8) say("access to %#x REFUSED: not in the lists", pa);
    return nullptr;
  }

  uint32_t read(uint32_t pa)
  {
    volatile uint32_t *p = find(block, pa);
    if (!p) return 0;
    const uint32_t v = *p;
    __asm__ volatile("dsb sy" ::: "memory");
    return v;
  }
  void write(uint32_t pa, uint32_t v)
  {
    volatile uint32_t *p = find(block, pa);
    if (!p) return;
    __asm__ volatile("dsb sy" ::: "memory");
    *p = v;
    __asm__ volatile("dsb sy" ::: "memory");
  }
  // The serial link's data register only.
  uint8_t readByte(uint32_t pa)
  {
    volatile uint32_t *p = find(block, pa);
    if (!p) return 0;
    const uint8_t v = *reinterpret_cast<volatile uint8_t *>(p);
    __asm__ volatile("dsb sy" ::: "memory");
    return v;
  }
  void writeByte(uint32_t pa, uint8_t v)
  {
    volatile uint32_t *p = find(block, pa);
    if (!p) return;
    __asm__ volatile("dsb sy" ::: "memory");
    *reinterpret_cast<volatile uint8_t *>(p) = v;
    __asm__ volatile("dsb sy" ::: "memory");
  }
  uint32_t memRead(uint32_t pa) { volatile uint32_t *p = find(piece, pa); return p ? *p : 0; }
  void memWrite(uint32_t pa, uint32_t v) { if (volatile uint32_t *p = find(piece, pa)) *p = v; }
  void barrier() { __asm__ volatile("dsb sy" ::: "memory"); }
  int32_t pmicRead(uint16_t adr)
  {
    int32_t v = -1;
    if (!power || power->callPlatformFunction(readName, false, reinterpret_cast<void *>(uintptr_t(adr)), &v, nullptr, nullptr) != kIOReturnSuccess) return -1;
    return v;
  }
  bool pmicWrite(uint16_t adr, uint16_t v)
  {
    return power && power->callPlatformFunction(writeName, false, reinterpret_cast<void *>(uintptr_t(adr)), reinterpret_cast<void *>(uintptr_t(v)), nullptr, nullptr) == kIOReturnSuccess;
  }
  void delay(uint32_t us) { if (us >= 1000) IOSleep((us + 999) / 1000); else IODelay(us); }
  uint64_t now() { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000; }
  __attribute__((format(printf, 2, 3))) void note(const char *format, ...)
  {
    char line[300]; va_list list; va_start(list, format); vsnprintf(line, sizeof(line), format, list); va_end(list);
    IOLog("T30Conn: %s\n", line);
  }
};

constexpr int kRefused = -100;
constexpr uint32_t kMinutes = 5;                                       // after 3, 4 and 5
static int joinedMinutes = 120;                                        // after 6; kern.t30_wifi_minutes, 1 to 720. Nothing here watches the radio's heat
constexpr size_t kText = 1200;

// What kern.t30_wifi_link shows. One writes (who has the driver's lock), anybody reads without a lock. Two pages: the writer fills the one that is not shown, then turns.
// A writer that is interrupted in the middle therefore holds up nobody; a reader begins again only if a whole new page came while it copied.
// The page of turn s is written again only after turn s + 1 was stored, and each word is stored with release and read with acquire: who has read a word of the later
// writing also sees that the turn has changed.
enum LinkWord : uint32_t { kState, kBusy, kGeneration, kLost, kReason, kIn, kOut, kFreed, kDropped, kUndecrypted, kNotConfirmed, kChannel, kDbm, kLinkWords };
enum LinkState : uint32_t { kOff, kRadio, kFirmware, kReady, kAssociated, kConnected };
struct Snapshot {
  uint32_t page[2][kLinkWords] = {}, turn = 0;
  void write(const uint32_t (&from)[kLinkWords])
  {
    const uint32_t next = __atomic_load_n(&turn, __ATOMIC_RELAXED) + 1;
    for (uint32_t i = 0; i < kLinkWords; i++) __atomic_store_n(&page[next & 1][i], from[i], __ATOMIC_RELEASE);
    __atomic_store_n(&turn, next, __ATOMIC_RELEASE);
  }
  void read(uint32_t (&to)[kLinkWords]) const
  {
    for (;;) {
      const uint32_t t = __atomic_load_n(&turn, __ATOMIC_ACQUIRE);
      for (uint32_t i = 0; i < kLinkWords; i++) to[i] = __atomic_load_n(&page[t & 1][i], __ATOMIC_ACQUIRE);
      if (__atomic_load_n(&turn, __ATOMIC_ACQUIRE) == t) return;
    }
  }
};

// The set "1d" for the A-die 0x6631. The files have no sum of their own.
struct FirmwareFile { const char *path; uint32_t size, crc; };
constexpr FirmwareFile kFile[3] = { { "/private/var/t30wifi/soc2_2_ram_mcu_1d_1_hdr.bin", 198008, 0x0644f770 },
                                    { "/private/var/t30wifi/soc2_2_ram_bt_1d_1_hdr.bin", 689252, 0xcbe57507 },
                                    { "/private/var/t30wifi/soc2_2_ram_wifi_1d_1_hdr.bin", 241416, 0x398f9526 } };
constexpr FirmwareFile kImage = { "/private/var/t30wifi/WIFI_RAM_CODE_soc2_2_1d_1.bin", 695828, 0xc4315777 };      // the Wi-Fi core's own, for command 4. The CRC32 is of all but the last 4 bytes, which hold it: over the whole file any good file gives 0x2144df1c
struct Image {
  uint8_t *data = nullptr;
  bool read()
  {
    const char *why = nullptr;
    data = readRootFile(kImage.path, kImage.size, why);
    if (data && t30conn::crc32(data, kImage.size - 4) != kImage.crc) why = "is not this tablet's file (CRC32)";
    if (why) say("%s: %s", kImage.path, why);
    return !why;
  }
  ~Image() { if (data) IOFreeData(data, kImage.size); }
};
constexpr const char *kNvramFile = "/private/var/t30wifi/WIFI", *kProfile = "/private/var/t30wifi/profile";
constexpr uint32_t kNvramFileBytes = 2050;                             // 2048, 0xaa, a sum over them (work/wifi/firmware/nvram.txt)
struct Nvram {
  uint8_t *data = nullptr;
  bool read()
  {
    const char *why = nullptr;
    data = readRootFile(kNvramFile, kNvramFileBytes, why);
    if (data) { uint8_t c = 0; for (uint32_t i = 0; i < 2048; i++) c = i & 1 ? c ^ data[i] : uint8_t(c + data[i]); if (data[2048] != 0xaa || data[2049] != c) why = "has a wrong sum"; }
    if (why) say("%s: %s", kNvramFile, why);
    return !why;
  }
  ~Nvram() { if (data) { for (uint32_t i = 0; i < kNvramFileBytes; i++) const_cast<volatile uint8_t *>(data)[i] = 0; IOFreeData(data, kNvramFileBytes); } }
};
// The name only; the password's line is passed over and the copy wiped.
struct Name {
  uint8_t ssid[32]; uint32_t bytes = 0;
  bool read()
  {
    const char *why = nullptr; uint32_t size = 0;
    uint8_t *p = readRootFile(kProfile, 0, why, &size);
    if (!p) { say("%s: %s", kProfile, why); return false; }
    for (uint32_t at = 0; at < size;) {
      uint32_t end = at; while (end < size && p[end] != '\n') end++;
      if (end - at > 5 && !memcmp(p + at, "ssid=", 5)) { uint32_t n = end - at - 5; if (n && p[end - 1] == '\r') n--; if (n <= 32) { memcpy(ssid, p + at + 5, n); bytes = n; } }
      at = end + 1;
    }
    for (uint32_t i = 0; i < size; i++) const_cast<volatile uint8_t *>(p)[i] = 0;
    IOFreeData(p, size);
    if (!bytes) say("%s: no line ssid= with 1 to 32 bytes", kProfile);
    return bytes != 0;
  }
};
struct Firmware {
  uint8_t *data[3] = {};
  bool read()
  {
    for (int i = 0; i < 3; i++) {
      const char *why = nullptr;
      data[i] = readRootFile(kFile[i].path, kFile[i].size, why);
      if (data[i] && t30conn::crc32(data[i], kFile[i].size) != kFile[i].crc) why = "is not this tablet's file (CRC32)";
      if (why) { say("%s: %s", kFile[i].path, why); return false; }
    }
    return true;
  }
  ~Firmware() { for (int i = 0; i < 3; i++) if (data[i]) IOFreeData(data[i], kFile[i].size); }
};
}

#include "T30WifiGlue.h"

class T30Conn;
struct Host {      // where the station tells what happens; under the driver's lock
  T30Conn *owner;
  void frameIn(const uint8_t *p, uint32_t n) { t30glue::netInput(p, n); }
  void eapolIn(const uint8_t *pdu, uint32_t n);
  void linkIs(int state, uint16_t reason);
};
static int wifiSwitch(struct sysctl_oid *, void *, int, struct sysctl_req *);
static int wifiState(struct sysctl_oid *, void *, int, struct sysctl_req *);
static int wifiLink(struct sysctl_oid *, void *, int, struct sysctl_req *);

class T30Conn : public IOService {
  OSDeclareDefaultStructors(T30Conn)
public:
  bool start(IOService *provider) override;
  void systemWillShutdown(IOOptionBits specifier) override;
  int command(int what, bool late = false);      // an errno
  int result() const { return __atomic_load_n(&last, __ATOMIC_ACQUIRE); }
  void text(char *to, size_t size);
  void linkLine(char *to, size_t size) const;    // takes no lock
private:
  Bus bus;
  t30conn::Conn<Bus> conn { bus };
  t30wlan::Wlan<t30conn::Conn<Bus>, Bus> wlan { conn, bus };      // under the same lock; stopped before every conn.off() (allOff)
  Host host { this };
  using Station = t30wlan::Station<t30wlan::Wlan<t30conn::Conn<Bus>, Bus>, Bus, Host>;
  Station station { wlan, bus, host };      // under the same lock; off before wlan.stop()
  friend struct Host;
  uint32_t generation = 0, told = 0;
  Snapshot link;
  uint32_t linkNow[kLinkWords] = {};             // what link shows; under the lock
  uint32_t lostCount = 0, endReason = 0;
  bool joined = false;                           // the association of this generation is not over
  int ending = 0;                                // a 0, a 7 is on its way or at work: a connection that ends then is not lost
  struct Ending { int *n = nullptr; void begin(int &count) { if (!n) { n = &count; __atomic_fetch_add(n, 1, __ATOMIC_ACQ_REL); } } ~Ending() { if (n) __atomic_fetch_sub(n, 1, __ATOMIC_ACQ_REL); } };
  bool connected() const { return station.state() == Station::State::Associated || station.state() == Station::State::Open; }
  void publish(bool busy = false);
  void linkEnds(uint16_t reason);
  int waiting = 0;             // who wants the lock from it
  void tellMenu(uint32_t state);
  void tellList(uint32_t asked, bool good, uint32_t channels = Station::kAll);
  void lookAround();
  uint32_t lookSerial = 0;     // the ask of macOS that the listening beside the connection is for
  uint64_t offAt = 0;          // when the late call is to come; an earlier one that was already on its way does nothing
  bool serving = false;        // the thread that owns the running connection
  void tellLink(uint32_t state, uint16_t reason, bool withProfile = false);
  void obey(const t30glue::Order &o);
  static void serve(void *me, wait_result_t);
  IOLock *lock = nullptr;      // around every call of conn and wlan but stop()
  IOLock *textLock = nullptr;  // only while the outcome is copied: who reads it does not wait for a command
  thread_call_t tooLong = nullptr;
  bool used = false;           // a command came as far as the hardware
  bool memoryGood = false;     // command 11 since the start
  bool chipGood = false;       // command 2 since the start
  bool left = false;           // something is on that a 0 can switch off: for the timer, which has no lock
  uint32_t supplyTries = 0;
  void note() { __atomic_store_n(&left, conn.on() || (conn.supplied() && !conn.isStuck()), __ATOMIC_RELEASE); }
  uint32_t strangeBefore = 0;  // bus.strange when the command began
  bool strange() const { return bus.strange != strangeBefore; }
  bool leaving = false;        // the system goes down: no more commands
  int last = 0;
  char state[kText] = {};      // being written, under lock
  char shown[kText] = "nothing done yet";      // under textLock

  bool reachable();
  static bool ours(uint32_t base, uint32_t size);
  bool allOff();
  void tell(int what, const char *outcome, const t30conn::Look *l, const t30conn::Ids *ids);
  int refuse(const char *why, int error);
  void show();
  static void timeIsUp(thread_call_param_t me, thread_call_param_t);
  void offAgainIn(uint32_t seconds) { uint64_t when; clock_interval_to_deadline(seconds, NSEC_PER_SEC, &when); __atomic_store_n(&offAt, when, __ATOMIC_RELEASE); thread_call_enter_delayed(tooLong, when); }
  // For the late call, which has no lock. Between its look at offAt and its entering, a command may have set and entered another time, perhaps an earlier one: the kernel keeps the
  // time entered last, so it looks again until what it entered is what counts. A command that sets its time after that look enters itself after us.
  void enterLate(uint64_t when)
  {
    for (;;) {
      thread_call_enter_delayed(tooLong, when);
      const uint64_t set = __atomic_load_n(&offAt, __ATOMIC_ACQUIRE);
      if (set == when) return;
      when = set;
    }
  }
  // For the late call too: a time that a command has set since (it was `was`) counts, not this one.
  void tryAgainIn(uint32_t seconds, uint64_t was)
  {
    uint64_t when; clock_interval_to_deadline(seconds, NSEC_PER_SEC, &when);
    enterLate(__atomic_compare_exchange_n(&offAt, &was, when, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) ? when : was);
  }
  bool moved(uint64_t &at) const { at = __atomic_load_n(&offAt, __ATOMIC_ACQUIRE); return mach_absolute_time() < at; }
};
OSDefineMetaClassAndStructors(T30Conn, IOService)

static T30Conn *owner;
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_wifi, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, wifiSwitch, "I", "radio: 1 look, 11 look and memory test, 2 on, ids and off, 3 start with firmware, 4 Wi-Fi firmware, 5 listen, 6 join, 7 leave, 8 stay on, 9 interface only, 10 join for macOS, 0 off; reads the last outcome");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_wifi_state, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, wifiState, "A", "radio: the last command's outcome and values");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_wifi_link, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, wifiLink, "A", "radio: the connection in one line");

static int wifiMinutes(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  int v = __atomic_load_n(&joinedMinutes, __ATOMIC_RELAXED);
  const int error = sysctl_handle_int(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  if (v < 1 || v > 720) return EINVAL;
  __atomic_store_n(&joinedMinutes, v, __ATOMIC_RELAXED);
  return 0;
}
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_wifi_minutes, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, wifiMinutes, "I", "radio: how long it stays on after a join");
static uint32_t menuMost = t30menu::kFull;
static int wifiMenu(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  int v = int(t30glue::menu.modeNow());
  const int error = sysctl_handle_int(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  return t30glue::menu.setMode(uint32_t(v), menuMost);
}
static int wifiMenuState(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  char line[160]; const auto s = t30glue::menu.said();
  snprintf(line, sizeof(line), "v1 mode=%u net=%u power=%u air=%u powers=%u asks=%u joins=%u want=%s", s.mode, s.published, s.power, s.adopted, s.powers, s.asks, s.joins, s.want);
  return sysctl_handle_string(oidp, line, sizeof(line), req);
}
static int besideOn;      // off until it was tried on the tablet
static int wifiAir(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  int v = __atomic_load_n(&besideOn, __ATOMIC_RELAXED);
  const int error = sysctl_handle_int(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  if (v < 0 || v > 1) return EINVAL;
  __atomic_store_n(&besideOn, v, __ATOMIC_RELAXED);
  t30glue::menu.mayLook(v & 1);
  return 0;
}
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_wifi_air, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, wifiAir, "I", "radio: 1 while connected it also listens on other channels, a few at a time, when macOS wants a list");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_wifi_menu, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, wifiMenu, "I", "radio: en1 is 0 Ethernet, 1 Wi-Fi to look at, 2 Wi-Fi steered by macOS");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_wifi_menu_state, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, wifiMenuState, "A", "radio: what macOS's menu asks for");
static int wifiSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  int v = owner->result();
  const int error = sysctl_handle_int(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  return owner->command(v);
}
static int wifiState(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  char *copy = static_cast<char *>(IOMallocZeroData(kText));
  if (!copy) return ENOMEM;
  owner->text(copy, kText);
  const int error = sysctl_handle_string(oidp, copy, kText, req);
  IOFreeData(copy, kText);
  return error;
}
static int wifiLink(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  char line[256];
  owner->linkLine(line, sizeof(line));
  return sysctl_handle_string(oidp, line, sizeof(line), req);
}

bool T30Conn::start(IOService *provider)
{
  uint32_t on = 1;
  PE_parse_boot_argn("t30-wifi", &on, sizeof(on));
  if (!on || owner || !IOService::start(provider)) return false;
  lock = IOLockAlloc(); textLock = IOLockAlloc(); tooLong = thread_call_allocate_with_priority(timeIsUp, this, THREAD_CALL_PRIORITY_KERNEL);
  t30glue::menuSys.gate = IOLockAlloc();
  if (!lock || !textLock || !tooLong || !t30glue::menuSys.gate) return false;
  PE_parse_boot_argn("t30-wifi-menu", &menuMost, sizeof(menuMost));
  static IOPMPowerState states[2] = { { kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },      // into the power plane, so that systemWillShutdown comes (as T30Ufs)
                                      { kIOPMPowerStateVersion1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 } };
  PMinit();
  if (IOService *root = getPMRootDomain()) root->joinPMtree(this);
  if (registerPowerDriver(this, states, 2) != kIOReturnSuccess) { say("no power management, so no switching off at a restart: no commands"); PMstop(); return false; }
  owner = this;
  retain();                    // the two commands stay for good
  sysctl_register_oid(&sysctl__kern_t30_wifi);
  sysctl_register_oid(&sysctl__kern_t30_wifi_state);
  sysctl_register_oid(&sysctl__kern_t30_wifi_minutes);
  sysctl_register_oid(&sysctl__kern_t30_wifi_link);
  sysctl_register_oid(&sysctl__kern_t30_wifi_menu);
  sysctl_register_oid(&sysctl__kern_t30_wifi_air);
  sysctl_register_oid(&sysctl__kern_t30_wifi_menu_state);
  say("ready for commands (kern.t30_wifi); the radio was not touched");
  registerService();
  return true;
}

// The loader lists every free piece of RAM below the kernel's own window in /chosen/darwinboot-memory-outside, as (base, size), and the kernel takes
// them. A piece that overlaps none of them and has one above it is therefore not macOS's. What the loader holds for others (video decoder, console,
// framebuffer) is not in the list either: so the hole must also have exactly our size, one entry ending where it begins and one beginning where it ends.
bool T30Conn::ours(uint32_t base, uint32_t size)
{
  IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
  OSObject *object = chosen ? chosen->copyProperty("darwinboot-memory-outside") : nullptr;
  OSData *list = OSDynamicCast(OSData, object);
  bool overlap = false, below = false, above = false; uint32_t pairs = 0;
  if (list) for (unsigned i = 0; i + 16 <= list->getLength(); i += 16) {
    uint64_t v[2]; memcpy(v, static_cast<const uint8_t *>(list->getBytesNoCopy()) + i, 16);
    if (!v[1]) continue;
    pairs++;
    if (v[0] < uint64_t(base) + size && base < v[0] + v[1]) overlap = true;
    if (v[0] + v[1] == base) below = true;
    if (v[0] == uint64_t(base) + size) above = true;
  }
  OSSafeReleaseNULL(object); OSSafeReleaseNULL(chosen);
  const bool good = !overlap && below && above;
  if (!good) say("%#x + %#x is not the hole it should be (%u pieces listed, %s): NOT TOUCHED", base, size, pairs, overlap ? "overlap" : "another size");
  return good;
}

// Before the first access: is this the tablet, is its power chip there, are the two pieces free, is all mapped.
bool T30Conn::reachable()
{
  if (!bus.power) {
    OSDictionary *m = IOService::serviceMatching("T30Battery");
    bus.power = m ? IOService::waitForMatchingService(m, 1000000000ull) : nullptr;      // kept
    OSSafeReleaseNULL(m);
  }
  if (!bus.power) { say("no T30Battery, so no power chip"); return false; }
  if (!ours(t30conn::kConnBase, t30conn::kConnSize) || !ours(t30conn::kPoolBase, t30conn::kPoolSize)) return false;
  if (!bus.open()) { say("not everything could be mapped"); return false; }
  if (bus.pmicRead(t30conn::kVcn18) < 0) { say("T30Battery does not read the power chip (yet)"); return false; }      // also in the emulator, where none of our registers exist
  return true;
}

bool T30Conn::allOff()      // lock held
{
  station.off();               // tells the access point, if it can
  if (!wlan.stop()) say("the Wi-Fi core was not stopped cleanly (%s): switching off all the same", t30wlan::name(wlan.fault()));      // first: with a transfer under way the bus does not close
  bool good = conn.off();
  for (int i = 0; i < 3 && conn.supplied() && !conn.isStuck(); i++)      // a supply whose write got lost. Not for a domain that stays on: each try takes a second, and a restart has 30
  { IOSleep(10); good = conn.off(); }
  if (good) wlan.gone();
  return good && !conn.supplied();
}

void T30Conn::show()
{
  IOLockLock(textLock);
  strlcpy(shown, state, sizeof(shown));
  IOLockUnlock(textLock);
}

// Lock held. busy: something begins that takes long; the rest stays as it was until it is over. Else: how things are now.
void T30Conn::publish(bool busy)
{
  uint32_t v[kLinkWords];
  memcpy(v, linkNow, sizeof(v));
  v[kBusy] = busy;
  if (!busy) {
    const Station::State s = station.state(); const auto &c = station.numbers; const bool there = conn.on() && connected();
    v[kState] = !conn.on() ? kOff : !wlan.on() ? kRadio : s == Station::State::Off ? kFirmware : s == Station::State::Open ? kConnected : s == Station::State::Associated ? kAssociated : kReady;
    v[kGeneration] = generation; v[kLost] = lostCount; v[kReason] = endReason;
    v[kIn] = c.in; v[kOut] = c.out; v[kFreed] = c.freed; v[kDropped] = c.dropped; v[kUndecrypted] = c.undecrypted; v[kNotConfirmed] = c.sentNoAck;
    tellMenu(there ? s == Station::State::Open ? 2 : 1 : 0);
    v[kChannel] = there ? station.network().channel : 0; v[kDbm] = there ? uint32_t(int32_t(station.strength())) : 0;
  }
  if (!memcmp(v, linkNow, sizeof(v))) return;
  memcpy(linkNow, v, sizeof(v));
  link.write(v);
}

// Lock held. What macOS's menu may show of the connection.
void T30Conn::tellMenu(uint32_t state)
{
  t30menu::Link l; l.state = state; l.generation = generation;
  if (state) { l.signal = station.strength(); l.rate = station.network().ht ? 72 : 54; t30glue::bssOf(station.network(), l.network); }
  t30glue::menu.radioIs(conn.on() && wlan.on() && station.state() != Station::State::Off, !conn.on());
  t30glue::menu.linkIs(l);
}
void T30Conn::tellList(uint32_t asked, bool good, uint32_t channels) { t30glue::menu.listIs(asked, good, station.networks(), [this](uint32_t i, sm8750wifi::a80211::Bss &b) { t30glue::bssOf(station.network(i), b); b.ageMs = station.agoMs(i); }, channels); }
// Lock held, never waits: macOS wants a list while we are connected (kern.t30_wifi_air).
void T30Conn::lookAround()
{
  uint32_t channels; bool good;
  if (station.state() == Station::State::Open && !station.looking() && t30glue::menu.takeLook(lookSerial, channels)) station.look(channels);
  station.lookOn();
  if (station.lookOver(channels, good)) tellList(lookSerial, good, channels);
}

void T30Conn::linkLine(char *to, size_t size) const
{
  constexpr const char *kName[] = { "off", "radio", "firmware", "ready", "associated", "connected" };
  uint32_t v[kLinkWords];
  link.read(v);
  uint64_t seconds = 0;
  if (__atomic_load_n(&left, __ATOMIC_ACQUIRE)) {                      // else an old time may still be set, with nothing to do
    const uint64_t at = __atomic_load_n(&offAt, __ATOMIC_ACQUIRE), now = mach_absolute_time(); uint64_t ns = 0;
    if (at > now) absolutetime_to_nanoseconds(at - now, &ns);
    seconds = (ns + NSEC_PER_SEC - 1) / NSEC_PER_SEC;
    if (!seconds && v[kState] != kOff) seconds = 1;                    // the call is just coming
  }
  snprintf(to, size, "v1 %s gen=%u lost=%u reason=%u in=%u out=%u freed=%u dropped=%u undec=%u nack=%u chan=%u dbm=%d left=%u busy=%u", kName[v[kState]], v[kGeneration], v[kLost], v[kReason],
      v[kIn], v[kOut], v[kFreed], v[kDropped], v[kUndecrypted], v[kNotConfirmed], v[kChannel], int(v[kDbm]), uint32_t(seconds), v[kBusy]);
}

// kMinutes after a good 3. The call is taken back by nothing: if the processor is off by then, this finds nothing to do.
void T30Conn::timeIsUp(thread_call_param_t me, thread_call_param_t)
{
  T30Conn *t = static_cast<T30Conn *>(me);
  if (!__atomic_load_n(&t->left, __ATOMIC_ACQUIRE)) return;
  uint64_t at;
  if (t->moved(at)) { t->enterLate(at); return; }      // a command has just set a later time
  say(t->conn.on() ? "its time is over: switching the radio off" : "a supply is still on after the radio's time: switching it off");
  t->command(0, true);
  uint64_t later;
  if (t->conn.on() && t->moved(later)) { say("its time was set anew meanwhile: it stays on"); t->enterLate(later); }
  else if (t->conn.on()) t->tryAgainIn(5, at);
  else if (__atomic_load_n(&t->left, __ATOMIC_ACQUIRE) && __atomic_fetch_add(&t->supplyTries, 1, __ATOMIC_RELAXED) < 30) t->tryAgainIn(60, at);      // the domain is off, a supply is not: the power chip did not answer
  // on(): whatever the reason (a look at work, a lost read): off() ends `on` as soon as it begins, also a shutdown's
}

int T30Conn::refuse(const char *why, int error)
{
  say("command refused: %s", why);
  snprintf(state, sizeof(state), "refused: %s", why);
  show();
  __atomic_store_n(&last, kRefused, __ATOMIC_RELEASE);
  return error;
}

void T30Conn::tell(int what, const char *outcome, const t30conn::Look *l, const t30conn::Ids *ids)
{
  int n = snprintf(state, sizeof(state), "command %d: %s; fault: %s%s%s", what, outcome, t30conn::name(conn.fault()), conn.where()[0] ? " at " : "", conn.where());
  auto more = [&] { return n > 0 && size_t(n) < sizeof(state); };
  if (l && more()) n += snprintf(state + n, sizeof(state) - n,
      "\ndomain %s, reset %s, VCN18 %s\nstatus %#x %#x domain %#x reset %#x protect %#x %#x ccif %#x btif %#x\nwindows %#x %#x pins %#x %#x %#x spm %#x\nVCN18 %#x state %#x volt %#x; VCN33 %#x state %#x volt %#x; VCN28 %#x state %#x",
      l->domainOff() ? "off" : "ON", l->resetHeld() ? "held" : "NOT HELD", l->volt18() ? "1.8 V" : "NOT 1.8 V", l->status, l->status2, l->domain, l->reset, l->protect, l->protect2, l->ccif, l->btif,
      l->remapEmi, l->remapPeri, l->pins, l->pins2, l->drive, l->spm, l->vcn18, l->vcn18State, l->vcn18Volt, l->vcn33, l->vcn33State, l->vcn33Volt, l->vcn28, l->vcn28State);
  if ((what == 4 || wlan.fault() != t30wlan::Fault::None) && more()) n += snprintf(state + n, sizeof(state) - n, "\nWi-Fi: %s%s%s%s", wlan.on() ? "the firmware runs; fault: " : "off; fault: ", t30wlan::name(wlan.fault()), wlan.where()[0] ? " at " : "", wlan.where());
  if (what <= 1 && wlan.on() && more()) n += snprintf(state + n, sizeof(state) - n, "\nthe Wi-Fi firmware was started by command 4; events %u, frames %u, others %u, pieces %u", wlan.counts().events, wlan.counts().frames, wlan.counts().others, wlan.counts().pieces);
  if (station.state() != Station::State::Off && more()) { const auto &c = station.numbers; n += snprintf(state + n, sizeof(state) - n, "\nstation: %s; %u networks; frames in %u, out %u, given back %u, dropped %u, seen before %u, not decrypted %u, bad %u; confirmed %u, not %u",
      station.state() == Station::State::Ready ? "ready" : station.state() == Station::State::Open ? "CONNECTED" : "associated, port closed", station.networks(), c.in, c.out, c.freed, c.dropped, c.replayed, c.undecrypted, c.badFrames, c.sentAck, c.sentNoAck); }
  if (what <= 1 && conn.on() && more()) n += snprintf(state + n, sizeof(state) - n, "\nit was switched on by command 3");
  if (what == 3 && conn.on() && conn.missed() && more()) n += snprintf(state + n, sizeof(state) - n, "\ncommands without a good answer (bits): %#x", conn.missed());
  if (what == 3 && conn.on() && more()) n += snprintf(state + n, sizeof(state) - n, "\nready after %u ms, calibration %u ms", conn.readyMs(), conn.calibrationMs());
  if (ids && more()) n += snprintf(state + n, sizeof(state) - n, "\nchip %#x configuration %#x versions %#x %#x A-die %#x", ids->chip, ids->config, ids->hw, ids->fw, ids->adie);
  if (strange() && more()) snprintf(state + n, sizeof(state) - n, "\n%u accesses outside the lists were refused", bus.strange - strangeBefore);
  show();
  char *line = state;      // the same into the log, line by line
  for (char *p = state;; p++) if (*p == '\n' || !*p) { say("%.*s", int(p - line), line); line = p + 1; if (!*p) break; }
}

void Host::eapolIn(const uint8_t *pdu, uint32_t n)
{
  if (n > SM8750_WIFI_8021X_EAPOL_MAX) return;
  sm8750_wifi_8021x_eapol e = {}; e.generation = owner->generation; memcpy(e.peer, owner->station.network().bssid, 6); e.pdu_len = uint16_t(n);
  if (!t30glue::tellPort(SM8750_WIFI_8021X_EAPOL_RX, ++owner->told, &e, sizeof(e), pdu, n)) say("a packet of the four messages came, but no supplicant takes it");
}
void Host::linkIs(int state, uint16_t reason)
{
  if (state == 1) { owner->generation++; owner->joined = true; }
  if (!state) owner->linkEnds(reason);
  if (!owner->linkNow[kBusy]) owner->publish();                        // a command tells it at its end
  owner->tellMenu(uint32_t(state));                                    // before the supplicant and the interface: both ask it at once
  t30glue::netLink(state == 2);
  owner->tellLink(uint32_t(state), reason, state == 1);
}
void T30Conn::linkEnds(uint16_t reason)
{
  if (!joined) return;                                                 // it failed before it was told as associated
  joined = false;
  endReason = wlan.fault() == t30wlan::Fault::None ? reason : 0;
  if (!__atomic_load_n(&ending, __ATOMIC_ACQUIRE) && !conn.stopAsked()) lostCount++;      // stopAsked: a shutdown waits for the lock
}
void T30Conn::tellLink(uint32_t state, uint16_t reason, bool withProfile)      // withProfile: a new connection, or a supplicant that may be new
{
  if (sm8750_wifi_8021x_profile p; state && withProfile && t30glue::menu.profileFor(generation, p)) {
    if (!t30glue::tellPort(SM8750_WIFI_8021X_PROFILE, ++told, &p, sizeof(p), nullptr, 0)) say("no supplicant takes the password of macOS's join");
    t30glue::wipe(&p, sizeof(p));
  }
  sm8750_wifi_8021x_link l = {};
  l.version = SM8750_WIFI_8021X_VERSION; l.state = state; l.generation = generation; l.reason = reason;
  const t30wlan::Network &w = station.network();
  if (state) {
    memcpy(l.own, station.own(), 6); memcpy(l.bssid, w.bssid, 6); l.aid = station.aid(); l.freq = uint16_t(w.channel > 14 ? 5000 + 5 * w.channel : 2407 + 5 * w.channel);
    l.security = 1; l.pairwise = 4; l.group = 4; l.akm = 2; l.ap_rsn_len = w.rsnLength; memcpy(l.ap_rsn, w.rsn, w.rsnLength); l.own_rsn_len = Station::kRsnBytes; memcpy(l.own_rsn, station.ownRsn(), Station::kRsnBytes);
  }
  if (!t30glue::tellPort(SM8750_WIFI_8021X_LINK, ++told, &l, sizeof(l), nullptr, 0) && state == 1) say("associated, but no supplicant is connected");
}

// One message of the supplicant, under the lock. Its lengths are its own words: checked.
void T30Conn::obey(const t30glue::Order &o)
{
  sm8750_wifi_8021x_hdr h; memcpy(&h, o.data, sizeof(h));
  const uint8_t *body = o.data + sizeof(h); const uint32_t n = o.n - uint32_t(sizeof(h));
  uint32_t which = 0; if (n >= 4) memcpy(&which, body, 4);
  const bool live = station.state() == Station::State::Associated || station.state() == Station::State::Open;
  int status = EINVAL;
  if (h.type == SM8750_WIFI_8021X_LINK_QUERY) { tellLink(live ? station.state() == Station::State::Open ? 2 : 1 : 0, 0, true); return; }
  if (h.length != o.n) status = EINVAL;
  else if (!live) status = ENOTCONN;
  else if (which != generation) status = ESTALE;
  else if (h.type == SM8750_WIFI_8021X_EAPOL_TX && n >= sizeof(sm8750_wifi_8021x_eapol)) {
    sm8750_wifi_8021x_eapol e; memcpy(&e, body, sizeof(e));
    if (e.pdu_len <= n - sizeof(e)) status = station.eapol(body + sizeof(e), e.pdu_len) ? 0 : EIO;
    if (!status) return;
  } else if (h.type == SM8750_WIFI_8021X_KEY && n >= sizeof(sm8750_wifi_8021x_key)) {
    sm8750_wifi_8021x_key k; memcpy(&k, body, sizeof(k));
    if (k.cipher == 4 && k.group <= 1) status = station.key(k.group, k.index, k.key, k.key_len, k.rsc) ? 0 : EIO;
    t30glue::wipe(&k, sizeof(k));
    say("%s key: %s", k.group ? "group" : "pair", status ? "NOT TAKEN" : "with the firmware");
  } else if (h.type == SM8750_WIFI_8021X_AUTHORIZE) status = station.state() == Station::State::Open || station.open() ? 0 : EIO;
  else if (h.type == SM8750_WIFI_8021X_LEAVE && n >= sizeof(sm8750_wifi_8021x_request)) {
    sm8750_wifi_8021x_request q; memcpy(&q, body, sizeof(q));
    say("the supplicant gives up, reason %u (15: a wrong password, most often)", q.reason);
    station.leave(q.reason ? q.reason : 3); status = 0;
  }
  if (status) say("message %u of the supplicant: error %d", h.type, status);
  sm8750_wifi_8021x_result a = { h.type, int16_t(status), 0, generation };
  t30glue::tellPort(SM8750_WIFI_8021X_RESULT, h.seq, &a, sizeof(a), nullptr, 0);
}

// Begins with a good 6 and ends when the station is off. Looks into the rings at least every 4 ms, every 0.5 ms while there is traffic.
void T30Conn::serve(void *me, wait_result_t)
{
  T30Conn *t = static_cast<T30Conn *>(me);
  static t30glue::Order order;
  uint64_t last = 0;
  for (;;) {
    IOLockLock(t->lock);
    Station &s = t->station;
    if (s.state() == Station::State::Off || t->leaving) { t30glue::listenTo(false); __atomic_store_n(&t->serving, false, __ATOMIC_RELEASE); IOLockUnlock(t->lock); break; }
    const uint32_t before = s.numbers.in + s.numbers.out;
    bool good = s.pump(), full = false;
    t30glue::netFlush();
    if (t30glue::linkAsked()) { const bool live = s.state() == Station::State::Associated || s.state() == Station::State::Open; t->tellLink(live ? s.state() == Station::State::Open ? 2 : 1 : 0, 0, true); }
    if (good) { t->lookAround(); good = t->wlan.fault() == t30wlan::Fault::None; }
    for (int i = 0; good && i < 4 && !s.away() && t30glue::nextOrder(order); i++) { t->obey(order); t30glue::wipe(&order, sizeof(order)); good = t->wlan.fault() == t30wlan::Fault::None; }
    for (int i = 0; good && i < 32; i++) { const t30glue::Slot *f = t30glue::nextSlot(); if (!f || (full = !s.mayFrame())) break; s.frame(f->data, f->n); t30glue::slotDone(); good = t->wlan.fault() == t30wlan::Fault::None; }
    const uint64_t now = t->bus.now(); const bool away = s.away();
    if (s.numbers.in + s.numbers.out != before) last = now;
    if (!good) {
      say("the running radio has a fault (%s): switching it off", t30wlan::name(t->wlan.fault()));
      t->publish(true);
      const bool off = t->allOff();
      snprintf(t->state, sizeof(t->state), "the connection ended with a fault: %s at %s; %s", t30wlan::name(t->wlan.fault()), t->wlan.where(), off ? "everything is off" : "NOT OFF: write 0"); t->show();
      __atomic_store_n(&t->last, -40 - int(t->wlan.fault()), __ATOMIC_RELEASE);
      t->chipGood = false; t->note();
      if (!off) { __atomic_store_n(&t->supplyTries, 0, __ATOMIC_RELAXED); t->offAgainIn(5); }
    }
    t->publish();
    IOLockUnlock(t->lock);
    while (__atomic_load_n(&t->waiting, __ATOMIC_ACQUIRE)) IOSleep(1);      // a command or the shutdown wants the lock
    if (away) IOSleep(2);        // not rest(): it does not sleep while an order waits, and orders wait until the radio is back
    else t30glue::rest(now - last < 50000 ? 500 : 4000, full);
  }
  t30glue::endThread();
}

int T30Conn::command(int what, bool late)
{
  if (what < 0 || what > 11) return EINVAL;
  if (t30glue::menu.refuses(what)) return ECANCELED;                   // switched off in the menu
  Ending ends;
  if ((what == 0 && !late) || what == 7) ends.begin(ending);           // from here on, also while it waits for the lock
  Nvram nvram;
  Name name;
  Firmware files;              // read before the lock: a restart waits for the lock, and the disk is gone by then
  Image image;
  const bool haveFiles = (what == 3 && files.read()) || (what == 4 && image.read()) || ((what == 5 || what == 9) && nvram.read()) || (what == 6 && name.read()) || what == 10;
  if (!IOLockTryLock(lock)) {
    if (!__atomic_load_n(&serving, __ATOMIC_ACQUIRE)) return what == 8 ? EPERM : EBUSY;      // no thread: no connection
    __atomic_fetch_add(&waiting, 1, __ATOMIC_ACQ_REL);                 // the thread of a running connection holds it for moments only, and lets us go first
    bool mine = false;
    for (int i = 0; i < 500 && !mine; i++) { IOSleep(1); mine = IOLockTryLock(lock); }
    __atomic_fetch_sub(&waiting, 1, __ATOMIC_ACQ_REL);
    if (!mine) return EBUSY;
  }
  if (late && mach_absolute_time() < __atomic_load_n(&offAt, __ATOMIC_ACQUIRE)) { IOLockUnlock(lock); return 0; }
  if (what == 8) {                                                     // no line, no text, nothing of the radio
    const bool may = !leaving && (connected() || (station.state() == Station::State::Ready && t30glue::menu.staysReady()));
    if (may) { __atomic_store_n(&supplyTries, 0, __ATOMIC_RELAXED); offAgainIn(uint32_t(__atomic_load_n(&joinedMinutes, __ATOMIC_RELAXED)) * 60); }
    IOLockUnlock(lock);
    return may ? 0 : EPERM;
  }
  if (what == 9) {                                                     // the interface alone: nothing of the radio, so none of its rules
    const uint8_t *mac = haveFiles ? nvram.data + 4 : nullptr;
    const int e = leaving ? EBUSY : !mac || mac[0] & 1 || !(mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) ? ENOENT : t30glue::openPort() && t30glue::publish(this, mac) ? 0 : EIO;
    IOLockUnlock(lock);
    return e;
  }
  if (what == 0) ends.begin(ending);
  t30glue::menu.commandBegins();
  publish(true);
  int error = 0, why = EIO;
  const bool joins = what == 6 || what == 10, air = joins || what == 5 || what == 7;
  uint32_t ticket = 0; bool taken = false;
  if (leaving) error = refuse("the system goes down", EBUSY);
  else if (what == 4 && !conn.on()) error = refuse("command 3 has not started the radio's processor", EPERM);
  else if (what == 4 && wlan.on()) error = refuse("the Wi-Fi firmware runs already", EBUSY);
  else if (air && !wlan.on()) error = refuse("command 4 has not started the Wi-Fi firmware", EPERM);
  else if (what == 7 && station.state() == Station::State::Off) error = refuse("command 5 has not passed", EPERM);
  else if (what == 5 && station.state() != Station::State::Off && station.state() != Station::State::Ready) error = refuse("connected: write 7 first", EBUSY);
  else if ((joins && station.state() != Station::State::Ready)) error = refuse("command 5 has not passed, or already connected", EPERM);
  else if (conn.on() && what > 1 && what != 4 && !air) error = refuse("the radio's processor runs: write 0 first", EBUSY);
  else if (what == 3 && !(memoryGood && chipGood)) error = refuse("command 2 has not passed since the start", EPERM);
  else if (what >= 3 && what <= 6 && !haveFiles) error = refuse("a file is not there or not the right one (see the log)", ENOENT);
  else if (!(what == 0 && used) && !reachable())      // off needs no answer of the power chip to begin with: the domain goes off without it
    error = refuse("not the tablet, or not ready (see the log)", ENXIO);
  else if (what == 2 && !memoryGood) error = refuse("command 11 has not passed since the start", EPERM);
  else {
    used = true;
    conn.forget(); wlan.forget();
    say("command %d", what);
    snprintf(state, sizeof(state), "command %d is at work", what);
    show();
    if (what == 11) memoryGood = chipGood = false;
    if (what == 2) chipGood = false;
    strangeBefore = bus.strange;
    t30conn::Look l = {}; t30conn::Ids ids = {};
    bool good = false;
    if (what == 0) { good = allOff() && !strange(); tell(what, good ? "off" : conn.supplied() && !conn.isStuck() ? "NOT OFF: only the supplies are left on, write 0 again" : "NOT OFF", nullptr, nullptr); }
    else if (what == 2) {
      good = conn.probe(ids) && !strange();
      const bool off = allOff();
      tell(what, !off ? "NOT OFF: write 0" : good ? "good, everything off again" : "NOT GOOD; everything is off again", nullptr, &ids);
      good = good && off;
      chipGood = good;
    } else if (what == 3) {
      good = bus.openMemory();
      if (!good) say("the memory could not be mapped");
      good = good && conn.start({ files.data[0], files.data[1], files.data[2], kFile[0].size, kFile[1].size, kFile[2].size }, ids);
      if (strange()) good = false;
      if (!good) chipGood = false;      // look at the chip again before the next try
      const bool off = good || allOff();
      if (good) { __atomic_store_n(&supplyTries, 0, __ATOMIC_RELAXED); offAgainIn(kMinutes * 60); }
      tell(what, good ? "good, the processor runs and is calibrated" : off ? "NOT GOOD; everything is off again" : "NOT OFF: write 0", nullptr, &ids);
    } else if (what == 4) {
      t30wlan::Ability can;
      good = wlan.start(image.data, kImage.size, can) && !strange();
      if (!good) chipGood = false;      // as after a bad 3
      const bool off = good || allOff();
      if (good) { __atomic_store_n(&supplyTries, 0, __ATOMIC_RELAXED); offAgainIn(kMinutes * 60); }
      tell(what, good ? "good, the Wi-Fi firmware runs and answers" : off ? "NOT GOOD; everything is off again" : "NOT OFF: write 0", nullptr, nullptr);
    } else if (air) {
      const char *said = "good, the network is left";
      if (what == 5) {
        station.use(t30glue::room());
        good = t30glue::openPort() && (station.state() != Station::State::Off || station.prepare(nvram.data));
        if (good && !t30glue::publish(this, station.own())) say("the network interface could not be published");
        uint32_t channels = Station::kAll; const uint32_t asked = t30glue::menu.takeScan(channels);
        good = good && station.listen(channels);
        tellList(asked, good, channels);
        if (good && t30glue::menu.modeNow() == t30menu::kPlain) station.tellList();      // with a menu it listens often: that would fill the log
        said = "good, calibration data and limits are set, it has listened";
      } else if (joins) {
        // The menu has often just listened on all channels: then only those are listened on again where the network was heard (Station::joinChannels).
        const bool nobody = what == 10 && !(taken = t30glue::menu.take(name.ssid, name.bytes, ticket));
        const uint32_t few = nobody ? 0 : station.joinChannels(name.ssid, name.bytes);
        bool all = few == Station::kAll;
        good = true;
        if (few && !all) { good = station.listen(few); if (good) tellList(0, good, few); all = good && station.heardNow(name.ssid, name.bytes) != few; }
        if (all) { const uint32_t asked = t30glue::menu.scanSerial(); good = station.listen(); tellList(asked, good); }
        const t30wlan::Join j = nobody ? t30wlan::Join::Order : good ? station.join(name.ssid, name.bytes) : t30wlan::Join::Fault;
        good = j == t30wlan::Join::Good;
        said = good ? "good, associated; the supplicant's turn" : t30wlan::name(j);
        why = j == t30wlan::Join::NotFound ? ENETUNREACH : j == t30wlan::Join::Unsupported ? EPROTONOSUPPORT : j == t30wlan::Join::NoAnswer || j == t30wlan::Join::Refused ? ECONNREFUSED : nobody ? ECANCELED : EIO;
        if (taken && !good) t30glue::menu.joinFailed(ticket, j == t30wlan::Join::NotFound || j == t30wlan::Join::NoAnswer);
        if (good) t30glue::listenTo(true);
        if (good && !serving) { serving = true; if (!t30glue::startThread(serve, this)) { serving = false; good = false; t30glue::listenTo(false); said = "no thread"; station.leave(3); } }
      } else { station.leave(3); good = true; }
      if (strange()) good = false;
      const bool broken = wlan.fault() != t30wlan::Fault::None || conn.fault() != t30conn::Fault::None || strange() || station.state() == Station::State::Off;      // a network that is not there is no fault
      if (broken) { good = chipGood = false; why = EIO; }
      const bool off = broken ? allOff() : true;
      if (!off) { __atomic_store_n(&supplyTries, 0, __ATOMIC_RELAXED); offAgainIn(5); }
      if (!broken) { __atomic_store_n(&supplyTries, 0, __ATOMIC_RELAXED); offAgainIn((joins && good ? uint32_t(__atomic_load_n(&joinedMinutes, __ATOMIC_RELAXED)) : kMinutes) * 60); }
      tell(what, broken ? off ? "NOT GOOD; everything is off again" : "NOT OFF: write 0" : said, nullptr, nullptr);
    } else {
      good = conn.look(l) && (conn.on() ? !l.domainOff() && !l.resetHeld() : l.domainOff() && l.resetHeld()) && l.volt18();
      bool asked = false;
      if (good && conn.on()) {
        asked = true;
        t30conn::Alive a;
        good = conn.alive(a);
        say("firmware: %s, %#x, state %#x, program counter %#x %#x, windows %#x %#x, log %#x %#x %#x %#x, %u bytes were waiting: %02x %02x %02x %02x %02x %02x %02x %02x", a.answers ? "answers" : "DOES NOT ANSWER", a.ready, a.state, a.program[0], a.program[1], a.remapEmi, a.remapPeri,
            a.logged[0], a.logged[1], a.logged[2], a.logged[3], a.waiting, a.first[0], a.first[1], a.first[2], a.first[3], a.first[4], a.first[5], a.first[6], a.first[7]);
      }
      if (good && wlan.on()) { t30wlan::Ability can; good = station.state() > Station::State::Ready || station.onTheirWay() ? wlan.reachable() : wlan.alive(can); }      // a question would swallow what comes in
      if (strange()) good = false;
      if (!good || what == 1) tell(what, good ? conn.on() ? "good, the firmware answers" : "good" : conn.on() ? asked ? "THE FIRMWARE IS NOT WELL, it is still on: write 0" : "NOT AS EXPECTED, it was not switched off: write 0" : "NOT AS EXPECTED", &l, nullptr);
      else {
        uint32_t wrong[2] = {}; const uint64_t from = bus.now();
        good = bus.openMemory();
        if (!good) say("the memory could not be mapped");
        good = good && conn.testMemory(t30conn::kConnBase, t30conn::kConnSize, wrong[0]);
        good = good && conn.testMemory(t30conn::kPoolBase, t30conn::kPoolSize, wrong[1]);
        good = good && !strange();
        memoryGood = good;
        say("memory: 5 MB: %u differences, 6 MB: %u differences%s, %llu ms", wrong[0], wrong[1], good ? "" : " (NOT PASSED)", (bus.now() - from) / 1000);
        tell(what, good ? "good, 5 MB and 6 MB: 0 differences" : "MEMORY NOT GOOD", &l, nullptr);
      }
    }
    if (strange()) good = false;
    note();
    const t30conn::Fault f = conn.fault();
    const t30wlan::Fault w = wlan.fault();
    __atomic_store_n(&last, good ? 1 : f != t30conn::Fault::None ? -int(f) : w != t30wlan::Fault::None ? -40 - int(w) : kRefused, __ATOMIC_RELEASE);
    if (!good) error = why;
  }
  t30glue::menu.commandEnds();
  publish();
  IOLockUnlock(lock);
  return error;
}

void T30Conn::text(char *to, size_t size)
{
  IOLockLock(textLock);
  strlcpy(to, shown, size);
  IOLockUnlock(textLock);
}

void T30Conn::systemWillShutdown(IOOptionBits specifier)
{
  conn.stop();                 // a command at work ends at its next wait
  __atomic_fetch_add(&waiting, 1, __ATOMIC_ACQ_REL);
  IOLockLock(lock);
  __atomic_fetch_sub(&waiting, 1, __ATOMIC_ACQ_REL);
  leaving = true;
  publish(true);
  if (used) say("shutdown: the radio is %s", allOff() ? "off" : "NOT OFF");
  note();
  publish();
  IOLockUnlock(lock);
  IOService::systemWillShutdown(specifier);
}
