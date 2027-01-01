// SPDX-License-Identifier: BSD-2-Clause-Patent
// Between Apple's Wi-Fi menu and the radio driver (work/wifi/menu/REPORT.md): what macOS asked for, and what it is told. No kernel call but through Sys, so the test runs it as it is.
// The front end (wifi80211/, upstream's, adapted) calls it on the threads of airportd and on a timer; the driver tells it what happens, holding its own lock; the service t30wifid
// carries the wishes out by commands. So there is one hand on the radio, and the freeze guard of the service covers what macOS asks for too.
// Locks: `gate` is the last one. Nothing is called while it is held. The front end must never come to wait for the driver's lock: its own locks are held around our functions, and
// the driver calls into the front end (the link) while it holds the driver's.
// No name, address or password leaves here but to those who need it: line() has numbers only. A password is wiped as soon as its connection is over.
#ifndef T30_WIFI_MENU_H
#define T30_WIFI_MENU_H
#include <sys/errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "Sm8750WifiNet.h"
#include "wifi80211/WifiApple80211.h"

namespace t30menu {
// 0: en1 as an Ethernet interface, as before. 1: a Wi-Fi interface that shows and changes nothing: no wish of macOS is taken. 2: macOS decides.
enum Mode : uint32_t { kPlain = 0, kWatch = 1, kFull = 2, kPowerOff = 0x10 };      // kPowerOff: written with the mode, when Wi-Fi was off in the menu at the last end
enum class Step : uint8_t { None, Asked, Working, Associated, Open };             // of the join that macOS asked for
constexpr uint32_t kJoinTime = 20000, kScanTime = 12000, kScanTimeLinked = 18000, kOffTime = 5000;      // ms: nobody carried it out (Linked: beside a connection with traffic it takes longer; Apple80211Scan waits for 20 s)
constexpr uint32_t kFresh = 2000, kFreshNamed = 5000, kFreshLinked = 10000;       // ms: listened on so short a time ago, a channel is not listened on again (a name: we can not ask for it; connected: it costs the connection time)
constexpr uint32_t kFailed = 2, kNoAnswer = 9;                                    // ASSOCIATE_RESULT
using sm8750wifi::a80211::Bss;
constexpr uint32_t kChannels = sm8750wifi::a80211::kChannelCount, kAll = (1u << kChannels) - 1;      // sets of channels are bits, in the order of kChannelFreqs, which is the station's

struct Link { uint32_t state = 0, generation = 0, rate = 0; int32_t signal = 0; Bss network = {}; };      // state: 0 none, 1 associated, 2 the port is open

template <class Sys> class Menu {
public:
  explicit Menu(Sys &s) : sys(s) {}

  // ---- the mode ----
  // Before the interface exists: anything up to `most`. Afterwards only between 1 and 2, because what kind of interface it is can not be changed.
  int setMode(uint32_t v, uint32_t most)
  {
    const uint32_t m = v & 0xf;
    if (m > kFull || v & ~(0xfu | kPowerOff)) return EINVAL;
    if (m > most) return EPERM;
    Hold h(sys);
    if (published && (mode == kPlain) != (m == kPlain)) return EBUSY;
    if (published && mode == kPlain) return 0;
    if (!published || m != kFull) power = m != kFull || !(v & kPowerOff);
    if (m != kFull) { if (step == Step::Asked) fail(kFailed); wantLeave = stopped = false; endScans(EBUSY); }
    mode = m;
    return 0;
  }
  uint32_t modeNow() { Hold h(sys); return mode; }
  void isPublished() { Hold h(sys); published = true; }
  void isAdopted() { Hold h(sys); adopted = true; }                               // airportd has asked for the power state

  // ---- the driver tells (its lock is held) ----
  void radioIs(bool isUsable, bool isOff)
  {
    Hold h(sys);
    usable = isUsable; off = isOff;
    if (!isUsable) { endScans(ENXIO); for (uint64_t &v : heardAt) v = 0; }
  }
  void linkIs(const Link &l)      // each change, the signal too
  {
    Hold h(sys);
    if (link.state && (!l.state || l.generation != link.generation)) { ended(); link = {}; }
    if (l.state && !link.state) { if (step == Step::Working) { step = Step::Associated; joinGeneration = l.generation; } if (step != Step::Asked && !wantLeave) stopped = false; endScans(EBUSY); }
    if (l.state == 2 && link.state != 2 && step == Step::Associated && l.generation == joinGeneration) { step = Step::Open; result = 1; joins++; }
    if (l.state == 2 && link.state != 2 && step == Step::None) result = 1;          // the service's own join
    link = l;
  }
  // A listening on `channels` is over: n networks, get(i, to) gives them. asked: the serial at its beginning (scanSerial()); an ask that came later wants another one.
  template <class Get> void listIs(uint32_t asked, bool good, uint32_t n, Get get, uint32_t channels = kAll)
  {
    Hold h(sys);
    if (good) { list.count = n < sm8750wifi::kScanEntriesMax ? n : sm8750wifi::kScanEntriesMax; for (uint32_t i = 0; i < list.count; i++) get(i, list.bss[i]); lists++; listAt = sys.now(); for (uint32_t i = 0; i < kChannels; i++) if (channels >> i & 1) heardAt[i] = listAt; }
    if (int32_t(asked - scanDone) > 0) { scanDone = asked; scanResult = good ? 0 : EIO; }
    if (scanDone == scanAsked) wanted = 0;
  }
  uint32_t scanSerial() { Hold h(sys); return scanAsked; }
  // The same, and the channels that are asked for (all, if nobody asks): they are being listened on now.
  uint32_t takeScan(uint32_t &channels) { Hold h(sys); channels = wanted ? wanted : kAll; wanted = 0; return scanAsked; }
  // Connected: may the driver listen beside the connection (a switch), and is there something to listen on?
  void mayLook(bool may) { Hold h(sys); look = may; }
  bool takeLook(uint32_t &serial_, uint32_t &channels) { Hold h(sys); if (!look || link.state != 2 || scanAsked == scanDone) return false; channels = wanted ? wanted : kAll; wanted = 0; serial_ = scanAsked; return true; }

  // Command 10. False: nothing is asked for (any more).
  bool take(uint8_t *ssid, uint32_t &bytes, uint32_t &ticket)
  {
    Hold h(sys);
    late();
    if (step != Step::Asked) return false;
    memcpy(ssid, asked.ssid, asked.ssid_len); bytes = asked.ssid_len; ticket = serial; step = Step::Working;
    return true;
  }
  // The driver could not begin (another command was at work): the wish stands as before.
  void giveBack(uint32_t ticket) { Hold h(sys); if (ticket == serial && step == Step::Working) step = Step::Asked; }
  void joinFailed(uint32_t ticket, bool noAnswer) { Hold h(sys); if (ticket == serial && step == Step::Working) { fail(noAnswer ? kNoAnswer : kFailed); stopped = false; } }
  // For the supplicant, before the LINK message of the same generation. False: this connection is not one of macOS's wishes, the supplicant uses its file.
  bool profileFor(uint32_t generation, sm8750_wifi_8021x_profile &p)
  {
    Hold h(sys);
    if ((step != Step::Associated && step != Step::Open) || generation != joinGeneration) return false;
    memset(&p, 0, sizeof(p));
    p.version = SM8750_WIFI_8021X_PROFILE_VERSION; p.generation = generation; p.security = asked.security; p.ssid_len = asked.ssid_len; p.psk_len = asked.psk_len;
    memcpy(p.ssid, asked.ssid, sizeof(p.ssid)); memcpy(p.psk, asked.psk, sizeof(p.psk));
    return true;
  }
  // 0 and 7 are always taken. A start-up that the user has just switched off is not gone on with.
  bool refuses(int command) { Hold h(sys); return mode == kFull && !power && command >= 2 && command <= 10 && command != 7 && command != 8 && command != 9; }
  bool staysReady() { Hold h(sys); return mode == kFull && power; }                // command 8 is taken without a connection too

  // ---- macOS asks (no lock of the driver) ----
  int join(const sm8750_wifi_profile &p)
  {
    if (sm8750_wifi_profile_problem(&p, sizeof(p))) return EINVAL;
    if (p.security != Sm8750WifiSecWpa2Psk || p.flags & Sm8750WifiProfileMac) return EOPNOTSUPP;      // what this driver can not do is refused before anything is given up
    Hold h(sys);
    if (mode != kFull) return EPERM;
    if (!power) return ENXIO;
    const bool other = link.state || working || step == Step::Working;  // something is joined, or about to be: away with it first
    wipeAsked();
    asked = p; serial++; step = Step::Asked; result = 0; stopped = wantLeave = other; since = sys.now(); asks++;
    return 0;
  }
  int control(uint32_t what)      // SM8750_WIFI_USER_*. OFF waits until the radio is off, but not for ever: the wish stands
  {
    {
      Hold h(sys);
      if (mode != kFull) return what == SM8750_WIFI_USER_ON ? 0 : EPERM;
      if (what == SM8750_WIFI_USER_ON) { if (!power) { power = true; powers++; } return 0; }
      if (what != SM8750_WIFI_USER_LEAVE && what != SM8750_WIFI_USER_OFF) return EINVAL;
      if (step == Step::Asked || step == Step::Working) fail(kFailed);
      if (link.state || working) stopped = true;
      if (what == SM8750_WIFI_USER_LEAVE) { asks++; wantLeave = link.state != 0 || working; return 0; }
      power = wantLeave = false; endScans(ENXIO);
    }
    for (uint64_t from = sys.now(); sys.now() - from < kOffTime;) { { Hold h(sys); if (off || power) break; } sys.sleep(20); }
    return 0;
  }
  int scan(uint32_t &number, uint32_t channels = 0, bool named = false)      // channels: 0 all
  {
    Hold h(sys);
    if (!usable || !power || mode == kPlain) return ENXIO;
    const bool only = scanAsked == scanDone; const uint64_t t = sys.now(); if (!(channels &= kAll)) channels = kAll;
    number = ++scanAsked; scanSince = t;
    if (mode != kFull || (link.state && !(look && link.state == 2)) || step == Step::Asked || step == Step::Working) { endScans(EBUSY); return 0; }      // the list stays
    bool fresh = true; for (uint32_t i = 0; i < kChannels; i++) if (channels >> i & 1 && (!heardAt[i] || t - heardAt[i] >= (link.state ? kFreshLinked : named ? kFreshNamed : kFresh))) fresh = false;
    if (!fresh) wanted |= channels;
    else if (only) endScans(0);                                                   // the list is as good as a new one
    return 0;
  }
  uint32_t scansDone(int *how, uint32_t *published_)
  {
    Hold h(sys);
    if (scanAsked != scanDone && sys.now() - scanSince > (look && link.state == 2 ? kScanTimeLinked : kScanTime)) endScans(EIO);
    if (how) *how = scanResult;
    if (published_) *published_ = lists;
    return scanDone;
  }
  // With the age of each entry now. After an ask that could not be served they count as new, as always: else a connected tablet that may not listen would soon show no network at all.
  void copyList(sm8750wifi::a80211::ScanSnapshot &to) { Hold h(sys); to = list; const uint64_t more = sys.now() - listAt; for (uint32_t i = 0; i < to.count; i++) to.bss[i].ageMs = scanResult ? 0 : uint32_t(to.bss[i].ageMs + more); }
  bool radioUsable() { Hold h(sys); return usable && power; }
  void snapshot(struct sm8750_wifi_assoc_snapshot &o)
  {
    Hold h(sys);
    late();
    memset(&o, 0, sizeof(o));
    o.version = SM8750_WIFI_ASSOC_SNAPSHOT_VERSION; o.power = power; o.op_mode = 1; o.noise_dbm = -95; o.join_generation = serial; o.user_stop = stopped || !power;
    o.associate_result = power ? result : kFailed;
    if (o.user_stop || !link.state) { if (o.associate_result == 1) o.associate_result = kFailed; return; }
    o.associated = 1; o.authorized = link.state == 2; o.state = o.authorized ? 4 : 3;
    if (o.associate_result == 1 && !o.authorized) o.associate_result = 0;
    const Bss &b = link.network;
    o.ssid_length = b.ssidLength; memcpy(o.ssid, b.ssid, sizeof(o.ssid)); memcpy(o.bssid, b.bssid, 6);
    o.channel = b.channel; o.frequency_mhz = b.freq; o.rssi_dbm = link.signal ? link.signal : b.rssi; o.rate_mbps = link.rate;
    o.auth_type = SM8750_WIFI_AUTH_WPA2_PSK; o.cipher = 4; o.link_generation = link.generation;
    o.phy_kind = link.rate > 54; o.bandwidth_mhz = 20; o.nss = 1; o.mcs = link.rate > 54 ? 7 : 0; o.guard_interval_ns = 800;
  }

  // ---- for the service: numbers only. want: what it should do next, one word ----
  struct Said { uint32_t mode, published, power, adopted, powers, asks, joins; const char *want; };
  Said said()
  {
    Hold h(sys);
    late();
    const bool scanning = scanAsked != scanDone;
    return { mode, published, power, adopted, powers, asks, joins,
             mode != kFull ? "-" : !power ? "off" : wantLeave && (link.state || working) ? "leave" : step == Step::Asked ? "join" : scanning ? "scan" : stopped ? "stay" : "-" };
  }
  void commandBegins() { Hold h(sys); working = true; }
  void commandEnds() { Hold h(sys); working = false; if (!link.state) wantLeave = false; }      // a 7 that was refused leaves the wish standing

private:
  struct Hold { Sys &s; explicit Hold(Sys &x) : s(x) { s.lock(); } ~Hold() { s.unlock(); } Hold(const Hold &) = delete; };
  Sys &sys;
  uint32_t mode = kPlain; bool published = false, adopted = false, power = true, usable = false, off = true, working = false;
  bool stopped = false, wantLeave = false;      // stopped: the user left, or another network was asked for: what is still there is not shown
  Step step = Step::None; sm8750_wifi_profile asked = {}; uint32_t serial = 0, joinGeneration = 0, result = 0; uint64_t since = 0;
  uint32_t powers = 0, asks = 0, joins = 0;
  uint32_t scanAsked = 0, scanDone = 0, lists = 0; int scanResult = 0; uint64_t scanSince = 0;
  uint32_t wanted = 0; uint64_t heardAt[kChannels] = {}, listAt = 0; bool look = false;
  Link link; sm8750wifi::a80211::ScanSnapshot list;

  void wipeAsked() { sm8750_wifi_profile_wipe(&asked); }
  void fail(uint32_t why) { result = why; step = Step::None; wipeAsked(); }
  void ended()      // the connection is over, whoever ended it
  {
    if (step == Step::Associated || step == Step::Open) fail(kFailed);
    else if (step == Step::None) result = kFailed;
    wantLeave = false;
  }
  void late() { if (step == Step::Asked && sys.now() - since > kJoinTime) { fail(kNoAnswer); if (!link.state) stopped = false; } }
  void endScans(int how) { if (scanDone != scanAsked) { scanDone = scanAsked; scanResult = how; wanted = 0; } }
};
}  // namespace t30menu
#endif
