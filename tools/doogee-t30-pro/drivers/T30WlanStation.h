// SPDX-License-Identifier: BSD-2-Clause-Patent AND BSD-3-Clause-Clear
// One station on top of T30Wlan.h: calibration data, country, listening for networks, joining one with WPA2-PSK (the keys come from outside), frames both
// ways, leaving. 20 MHz, one stream, no aggregation on receive (then nothing arrives out of order).
// The order and content of the commands, the header words of frames to send, the two channel plans and the power limits follow yunluo's open driver for this chip
// (mt76/mt7615/mt6789*.c, BSD-3-Clause-Clear, limits: Copyright (C) 2016 MediaTek Inc.); that part keeps its licence. Lengths and offsets were compared with the
// tablet's own module (work/wifi/chip/commands.txt). The rest is ours. Everything that comes in is untrusted.
// Rules: NOTHING is sent before calibration data and the country's limits are with the firmware (allowed); a channel is only used for sending if it is on the short
// list below (no radar channel) and the network has been heard on it. No name, address or key goes into a log.
//   Host: frameIn(eth, n), eapolIn(pdu, n), linkIs(state, reason), told under the caller's lock.
#ifndef T30_WLAN_STATION_H
#define T30_WLAN_STATION_H
#include "T30Wlan.h"

namespace t30wlan {
static constexpr uint32_t kNvram = 2048;
static constexpr uint32_t kNetworks = 64;
enum class Join : uint8_t { Good, NotFound, Unsupported, NoChannel, NoAnswer, Refused, Order, Fault };
static inline const char *name(Join j)
{
  constexpr const char *n[] = { "good", "no network of this name was heard on a channel we may use", "its kind of protection is not supported (WPA2-PSK with CCMP only)", "the firmware does not give the channel", "the access point does not answer", "the access point refuses", "not in this order", "fault" };
  return n[size_t(j)];
}

struct Network {
  uint8_t bssid[6], ssid[32], ssidLength, channel, rsn[64], rsnLength, rates[16], rateCount, htCap[26], dtim, wmm[18];
  uint16_t capability, interval; int16_t signal; bool ht, qos, rsnFits, pmfNeeded, short20; uint32_t heard;
  uint64_t at; uint8_t missed;                                         // when it was heard last; how many listenings on its channel since did not hear it
};

// Too much for a kernel object: the owner has it made and cleared, and gives it before prepare().
struct Room { Network list[kNetworks]; uint8_t big[1472], eth[2048]; };

template <class Radio, class Bus, class Host> class Station {
public:
  void use(Room *r) { if (now == State::Off) room = r; }
  enum class State : uint8_t { Off, Ready, Joining, Associated, Open };
  static constexpr uint8_t kBss = 0, kOwnMac = 1, kOwnEntry = 4, kPeerEntry = 5, kSecondGroup = 6, kPeer = 0;
  Station(Radio &r, Bus &b, Host &h) : radio(r), bus(b), host(h) {}
  State state() const { return now; }
  const uint8_t *own() const { return mac; }
  const Network &network() const { return ap; }
  uint32_t networks() const { return count; }
  const Network &network(uint32_t i) const { return room->list[i]; }
  uint16_t aid() const { return id; }
  int16_t strength() const { return heard; }                           // dBm of the last frame of our access point, 0: not known
  const uint8_t *ownRsn() const { return kRsn; }
  static constexpr uint32_t kRsnBytes = 22;
  struct Numbers { uint32_t in, out, freed, dropped, replayed, undecrypted, badFrames, sentNoAck, sentAck; } numbers = {};
  // Sets of channels are bits, in the order of this list. It is all that is ever listened on or sent on.
  static constexpr uint32_t kChannels = 22, kAll = (1u << kChannels) - 1;
  static constexpr uint8_t channelOf(uint32_t bit) { return uint8_t(bit < 13 ? bit + 1 : bit < 17 ? 36 + 4 * (bit - 13) : 149 + 4 * (bit - 17)); }
  static constexpr uint32_t bitOf(uint8_t channel) { for (uint32_t i = 0; i < kChannels; i++) if (channelOf(i) == channel) return 1u << i; return 0; }
  bool mayUse(uint8_t channel) const { return bitOf(channel) != 0; }

  // Everything the firmware wants before it may send. gb: the United Kingdom, else the lowest limits of all countries. After it the network interface is on, connected to nothing.
  bool prepare(const uint8_t *nvram)
  {
    if (now != State::Off || !radio.on() || !room) return false;
    allowed = false;
    if (nvram[4] & 1 || !(nvram[4] | nvram[5] | nvram[6] | nvram[7] | nvram[8] | nvram[9])) { bus.note("station: the calibration data have no usable address"); return false; }
    for (int i = 0; i < 6; i++) mac[i] = nvram[4 + i];
    uint8_t zero[12] = {};
    if (!radio.order(0x02, zero, 12) || !country(false) || !radio.order(0x48, nvram, kNvram) || !sensing() || !country(false) || !country(true) || !radio.taken()) return false;
    Ability a;
    if (!radio.alive(a)) { bus.note("station: the firmware does not answer after its settings"); return false; }      // it has worked through all of them, and lives
    allowed = true;
    bus.note("station: calibration data and limits for GB are with the firmware");
    uint8_t p[12] = { kBss, 1, 0, kOwnMac }; copy(p + 4, mac, 6); p[10] = kOwnEntry;
    if (!radio.order(0x11, p, 12) || !bssInfo(false, false) || !filter() || !radio.taken()) { allowed = false; return false; }
    now = State::Ready;
    return true;
  }

  // Listens only: no name in the request, no probe. At most 22 channels, none with radar rules; those that are used most come first. What was heard before stays in the list for a
  // while: an access point sends about one beacon in the time we stay on its channel, and that one gets lost now and then.
  bool listen(uint32_t channels = kAll)
  {
    if (now != State::Ready || !(channels &= kAll)) return false;
    const uint64_t from = bus.now();
    if (!ask(channels)) return false;
    if (!waitFor(12000, [&] { return scanDone; })) { if (radio.fault() == Fault::None) { bus.note("station: the scan does not end; %u networks so far", count); stopAsking(); } return false; }
    for (uint32_t i = 0; i < kChannels; i++) if (channels >> i & 1) listenedAt[i] = from;
    age(channels, from);
    uint32_t n = 0; for (uint32_t b = channels; b; b &= b - 1) n++;
    bus.note("station: listened on %u channels: %u networks", n, count);
    return true;
  }
  // Where this name was heard in the last `ms`; 0: nowhere, or too long ago.
  uint32_t channelsWith(const uint8_t *ssid, uint32_t bytes, uint32_t ms) const
  {
    uint32_t set = 0;
    for (uint32_t i = 0; i < count; i++) { const Network &w = room->list[i]; if (w.ssidLength == bytes && same(w.ssid, ssid, bytes) && !w.missed && bus.now() - w.at < uint64_t(ms) * 1000) set |= bitOf(w.channel); }
    return set;
  }
  // What a join has to listen on. Only the channels of this name, if ALL channels were listened on a moment ago: the menu asks band by band, and who has heard only the channel of a far
  // access point must not take it for the only one. After a connection has ended always all: the tablet may have been carried away.
  uint32_t joinChannels(const uint8_t *ssid, uint32_t bytes) const
  {
    if (moved) return kAll;
    for (uint64_t v : listenedAt) if (!v || bus.now() - v >= kRecent) return kAll;
    const uint32_t set = channelsWith(ssid, bytes, kRecent / 1000);
    return set ? set : kAll;
  }
  // Where it was heard in the last listening. A channel of joinChannels() that is missing here: its beacon got lost, or it is gone; then listen on all.
  uint32_t heardNow(const uint8_t *ssid, uint32_t bytes) const
  {
    uint32_t set = 0;
    for (uint32_t i = 0; i < count; i++) { const Network &w = room->list[i]; if (w.ssidLength == bytes && same(w.ssid, ssid, bytes) && justHeard(w)) set |= bitOf(w.channel); }
    return set;
  }
  uint32_t agoMs(uint32_t i) const { return uint32_t((bus.now() - room->list[i].at) / 1000); }

  // ---- listening while connected: two channels at a time, never waiting. The owner's thread calls lookOn() each time it comes by. While the radio is away nothing is sent: neither
  // frames (mayFrame) nor the supplicant's messages (the owner asks away()), so nothing can go out on another channel.
  // That the access point keeps our frames meanwhile is the firmware's work: neither the vendor's driver nor mt76 sends the notice for it from the host; seen on the tablet it was not yet.
  bool look(uint32_t channels)
  {
    if (now != State::Open || looking() || !(channels &= kAll)) return false;
    lookAll = lookLeft = channels; lookBad = false; lookFrom = bus.now();
    return true;
  }
  bool looking() const { return lookAll != 0; }
  bool away() const { return gone; }
  // Once after the last channel. False: it is not over, or the connection ended meanwhile.
  bool lookOver(uint32_t &channels, bool &good) { if (!lookEnded) return false; lookEnded = false; channels = lookDid; good = !lookBad; return true; }
  void lookOn()
  {
    if (now != State::Open || !lookAll) return;
    const uint64_t t = bus.now();
    if (gone) {
      if (!scanDone && t - sliceAt < kSliceMost) return;
      if (!scanDone && !lookBad) { bus.note("station: listening while connected does not end: broken off"); lookBad = true; lookLeft = 0; return stopAsking(); }
      if (!scanDone && t - sliceAt < kSliceMost + 300000) return;
      if (!scanDone) { bus.note("station: the radio does not say that it is back: the connection is given up"); lostReason = 4; return leave(0); }      // never a frame on a channel we do not know
      gone = false; homeAt = t + kHome; homeFrames = numbers.in + numbers.out;
    }
    if (!lookLeft) { if (!lookBad) age(lookAll, lookFrom); lookDid = lookAll; lookAll = 0; lookEnded = true; clearing = 0; return; }
    if (homeAt && t < homeAt - kHome + kHomeBusy && numbers.in + numbers.out - homeFrames > kFew) { clearing = 0; return; }      // somebody uses the connection: a longer time at home
    if (t < homeAt || eapolsOut || t - openAt < kSettle || t - eapolAt < kSettle / 4) { clearing = 0; return; }      // not in the first seconds, not while keys are changed
    if (!clearing) clearing = t;
    if (out && t - clearing < 100000) return;                          // what is on its way goes first
    uint32_t slice = 0; for (uint32_t n = 0; n < kSlice && lookLeft; n++) { const uint32_t bit = first(lookLeft); slice |= bit; lookLeft &= ~bit; }
    clearing = 0; gone = true; sliceAt = t;
    if (!ask(slice)) gone = false;                                     // a fault of the radio: pump() tells
  }
  void tellList() const
  {
    for (uint32_t i = 0; i < count; i++) { const Network &w = room->list[i]; bus.note("station: network %u: channel %u, %d dBm, name of %u bytes, %s%s%s, heard %u times", i, w.channel, w.signal, w.ssidLength, !w.rsnLength ? w.capability & 16 ? "old protection" : "open" : w.rsnFits ? "WPA2-PSK" : "other WPA", w.pmfNeeded ? ", wants protected management" : "", w.ht ? ", HT" : "", w.heard); }
  }

  // Up to the association. The four messages then go through eapol(), key() and open().
  Join join(const uint8_t *ssid, uint32_t bytes)
  {
    if (now != State::Ready || !allowed || !bytes || bytes > 32) return Join::Order;
    const Network *best = nullptr; bool other = false;
    for (uint32_t i = 0; i < count; i++) {
      const Network &w = room->list[i];
      if (w.ssidLength != bytes || !same(w.ssid, ssid, bytes) || !mayUse(w.channel) || !justHeard(w)) continue;      // the others are only for the menu: their strength is of another time, perhaps of another room
      if (!w.rsnFits || w.pmfNeeded) { other = true; continue; }
      const int bonus = w.channel > 14 && w.signal > -72 ? 40 : 0, had = best ? best->signal + (best->channel > 14 && best->signal > -72 ? 40 : 0) : -999;
      if (!best || w.signal + bonus > had) best = &w;
    }
    if (!best) return other ? Join::Unsupported : Join::NotFound;
    ap = *best; now = State::Joining; id = 0; serial = 0; keyed = lost = false; lostReason = 0; heard = ap.signal; groupKey[0] = groupKey[1] = groupKey[2] = groupKey[3] = 0; for (uint64_t &v : pairSeen) v = 0; for (uint64_t &v : groupSeen) v = 0; for (uint16_t &v : lastSequence) v = 0xffff; parts = {};
    bus.note("station: joining on channel %u, %d dBm", ap.channel, ap.signal);
    const Join r = go();
    if (r != Join::Good) leave(0); else moved = false;
    return r;
  }

  // An EAPOL packet of the supplicant (802.1X header first).
  bool eapol(const uint8_t *pdu, uint32_t n)
  {
    if ((now != State::Associated && now != State::Open) || n < 4 || n > 1500 || !radio.roomForData()) return false;
    const int t = grab(); if (t < 0) return false;
    uint8_t head[14]; copy(head, ap.bssid, 6); copy(head + 6, mac, 6); head[12] = 0x88; head[13] = 0x8e;
    store(t, 0, head, 14, pdu, n);
    return launch(uint32_t(t), 14 + n, 3, true, true);
  }
  // Not before the last EAPOL packet has gone: with the key in place it would be encrypted.
  bool eapolGone() { return waitFor(400, [&] { return !eapolsOut; }); }
  bool key(bool group, uint8_t index, const uint8_t *k, uint32_t n, uint64_t counter)
  {
    if ((now != State::Associated && now != State::Open) || n != 16 || index > 3 || (!group && index) || (group && (!index || !keyed))) return false;
    if (!eapolGone()) bus.note("station: the last EAPOL packet was not reported as gone");
    if (now != State::Associated && now != State::Open) return false;  // lost while waiting
    uint8_t p[64] = { 1, uint8_t(!group), uint8_t(!group) }; copy(p + 4, ap.bssid, 6); p[0xa] = kBss; p[0xb] = 4; p[0xc] = index; p[0xd] = 16;
    if (group && !groupKey[index]) { bool taken = false; for (uint8_t g : groupKey) taken = taken || g == kOwnEntry; groupKey[index] = taken ? kSecondGroup : kOwnEntry; }
    p[0xe] = group ? groupKey[index] : kPeerEntry; copy(p + 0x10, k, 16);
    const bool good = radio.order(0x07, p, 64);
    clear(p, 64);
    if (!good || !radio.taken()) return false;
    if (group) { groupSeen[index] = counter & 0xffffffffffffull; return true; }
    for (uint64_t &v : pairSeen) v = 0;
    keyed = true;
    return bssInfo(true, true);
  }
  bool open()
  {
    if (now != State::Associated || !keyed) return false;
    if (!channel(false)) return false;
    now = State::Open; openAt = bus.now(); host.linkIs(2, 0);
    bus.note("station: the port is open");
    return true;
  }
  // From any state but Off. reason 0: nothing is sent to the access point.
  void leave(uint16_t reason)
  {
    if (now == State::Off || now == State::Ready) return;
    const bool there = now == State::Associated || now == State::Open;
    now = State::Ready; if (there) moved = true;
    if (radio.on() && radio.fault() == Fault::None) {
      bool home = true;
      if (gone) { stopAsking(); home = waitFor(200, [&] { return scanDone; }); }      // else the goodbye would go out on another channel
      if (there && home && reason && allowed) { uint8_t f[26]; header(f, 0xc0); put16(f + 24, reason); if (management(f, 26) && radio.taken()) bus.delay(20000); }
      const uint8_t abort[4] = { kBss }, gone[4] = { 0, kPeer, kBss };
      if (there) { radio.order(0x17, abort, 4); bssInfo(false, false); }
      radio.order(0x14, gone, 4); channel(false); radio.taken();
    }
    keyed = gone = lookEnded = false; lookAll = lookLeft = 0; clearing = homeAt = 0;
    if (there) host.linkIs(0, reason ? reason : lostReason);
  }
  // Before the radio goes off, or after it is gone.
  void off()
  {
    if (now == State::Off) return;
    leave(3);
    if (radio.on() && radio.fault() == Fault::None) { uint8_t p[12] = { kBss, 0, 0, kOwnMac }; p[10] = kOwnEntry; radio.order(0x11, p, 12); radio.taken(); }
    now = State::Off; allowed = indexProven = false; count = 0; heard = 0; clear(mac, 6); moved = false; for (uint64_t &v : listenedAt) v = 0;
    for (uint32_t i = 0; i < kTokens; i++) used[i] = 0;
    eapolsOut = out = 0;
  }

  // ---- data, from the owner's thread ----
  int grab() { for (uint32_t i = 0; i < kTokens; i++) { const uint32_t t = (nextToken + i) % kTokens; if (!used[t]) { used[t] = 1; nextToken = t + 1; return int(t); } } return -1; }
  uint32_t onTheirWay() const { return out; }
  bool mayFrame() { return !gone && !clearing && onTheirWay() < 200 && radio.roomForData(); }      // never waits
  bool frame(const uint8_t *eth, uint32_t n)
  {
    if (now != State::Open || n < 14 || n > 1514) return false;
    const int t = grab(); if (t < 0) { numbers.dropped++; return false; }
    store(t, 0, eth, n, nullptr, 0);
    return launch(uint32_t(t), n, 1, false, false);
  }
  // Everything that has come in. False: a fault, the radio is to be switched off.
  bool pump(uint32_t most = 256)
  {
    for (uint32_t i = 0; i < most; i++) {
      const typename Radio::In in = radio.receive();
      if (in == Radio::In::None) break;
      if (in == Radio::In::Event) event(); else if (in == Radio::In::Frame) incoming(); else if (in == Radio::In::Freed) freed();
      if (awaited && answered) break;                                  // what follows the answer (the first EAPOL packet) waits until we are associated
    }
    if (lost) { lost = false; bus.note("station: the connection has ended, reason %u", lostReason); leave(0); }
    return radio.fault() == Fault::None;
  }

private:
  Radio &radio; Bus &bus; Host &host;
  State now = State::Off;
  bool allowed = false, scanDone = false, granted = false, keyed = false, lost = false, answered = false;
  uint8_t mac[6] = {}, scanNumber = 0, channelNumber = 0, awaited = 0, groupKey[4] = {};
  bool indexProven = false;                                            // a turned broadcast has come with the index of a key we were given: the chip does tell it
  uint16_t id = 0, serial = 0, answer = 0, lostReason = 0, lastSequence[17] = {}; uint64_t grantedAt = 0; struct { bool open; uint64_t number; uint16_t sequence; uint8_t tid; } parts = {};      // parts: an A-MSDU whose next part may come
  uint32_t count = 0, nextToken = 0, eapolsOut = 0, out = 0; uint8_t used[kTokens] = {};      // 1 grabbed, 2 out, 3 out and EAPOL
  uint64_t pairSeen[17] = {}, groupSeen[4] = {};
  int16_t heard = 0;
  Network ap = {}; Room *room = nullptr;
  static constexpr uint32_t kDwell = 120;
  // us. Away for 240 ms, then at least 300 ms on the own channel, a whole second if more than kFew frames went or came in it: 22 channels take about 6 s, or 14 s with traffic
  static constexpr uint32_t kSlice = 2, kHome = 300000, kHomeBusy = 1000000, kFew = 10, kRecent = 8000000, kSliceMost = 1500000, kSettle = 8000000, kOld = 30000000, kVeryOld = 120000000;
  uint32_t lookAll = 0, lookLeft = 0, lookDid = 0; bool gone = false, lookBad = false, lookEnded = false; uint64_t lookFrom = 0, sliceAt = 0, homeAt = 0, clearing = 0, openAt = 0, eapolAt = 0, askedAt = 0;
  uint64_t listenedAt[kChannels] = {}; bool moved = false; uint32_t homeFrames = 0;      // moved: a connection has ended, and none was made since
  // version 1, group CCMP, one pair cipher CCMP, one key management PSK, no abilities
  static constexpr uint8_t kRsn[kRsnBytes] = { 48, 20, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 2, 0, 0 };

  static void copy(uint8_t *to, const uint8_t *from, uint32_t n) { for (uint32_t i = 0; i < n; i++) to[i] = from[i]; }
  static void clear(uint8_t *p, uint32_t n) { volatile uint8_t *v = p; while (n--) *v++ = 0; }
  static bool same(const uint8_t *a, const uint8_t *b, uint32_t n) { for (uint32_t i = 0; i < n; i++) if (a[i] != b[i]) return false; return true; }
  static void put16(uint8_t *p, uint32_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); }
  static uint16_t get16(const uint8_t *p) { return uint16_t(p[0] | p[1] << 8); }
  static uint32_t get32(const uint8_t *p) { return p[0] | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
  bool wide() const { return ap.channel > 14; }

  template <class Done> bool waitFor(uint32_t ms, Done done)
  {
    const uint64_t from = bus.now();
    for (;;) {
      const bool late = bus.now() - from >= uint64_t(ms) * 1000;
      const State before = now;
      if (!pump()) return false;
      if (done()) return true;
      if (late || radio.stopping() || (before != now && now == State::Ready)) return false;
      bus.delay(500);
    }
  }

  // ---- listening ----
  bool justHeard(const Network &w) const { return w.at >= askedAt && bus.now() - w.at < kRecent; }
  static uint32_t first(uint32_t set)      // 1, 6 and 11, then as in the list
  {
    for (uint32_t c = 0; c <= 10; c += 5) if (set >> c & 1) return 1u << c;
    return set & ~(set - 1);
  }
  bool ask(uint32_t set)
  {
    scanDone = false; askedAt = bus.now();
    uint8_t *const p = room->big; clear(p, 1188);
    if (!++scanNumber || scanNumber > 0x7f) scanNumber = 1;
    p[0] = scanNumber; p[1] = kBss; p[2] = 0; p[3] = 1; p[7] = 1;
    uint32_t n = 0;
    while (set) { const uint32_t bit = first(set); set &= ~bit; uint32_t i = 0; while (bit >> i != 1) i++; const uint8_t c = channelOf(i); p[160 + 2 * n] = c <= 14 ? 1 : 2; p[161 + 2 * n] = c; n++; }
    put16(p + 154, kDwell); put16(p + 156, n * kDwell); p[158] = 4; p[159] = uint8_t(n); put16(p + 0x33c, kDwell);
    return radio.order(0x03, p, 1188);
  }
  void stopAsking() { const uint8_t c[4] = { scanNumber }; radio.order(0x1b, c, 4); }
  // After a listening on `set` that began at `from`: who was not heard twice, or not for half a minute, goes; and what was heard long ago on the channels that nobody listens on.
  void age(uint32_t set, uint64_t from)
  {
    const uint64_t t = bus.now(); uint32_t keep = 0;
    for (uint32_t i = 0; i < count; i++) {
      Network &w = room->list[i]; const bool ours = now != State::Ready && same(w.bssid, ap.bssid, 6), here = bitOf(w.channel) & set;
      if (w.at >= from) w.missed = 0; else if (here && w.missed < 255) w.missed++;
      if (!ours && w.at < from && ((here && (w.missed >= 2 || t - w.at > kOld)) || t - w.at > kVeryOld)) continue;
      if (keep != i) room->list[keep] = w;
      keep++;
    }
    count = keep;
  }

  // ---- country ----
  struct Block { uint8_t cls, band, span, first, count; };
  bool domain(bool gb, bool passive)
  {
    static constexpr Block kPassive[6] = { { 81, 1, 1, 12, 2 }, { 82, 1, 1, 14, 1 }, { 115, 2, 4, 36, 4 }, { 118, 2, 4, 52, 4 }, { 121, 2, 4, 100, 12 }, { 125, 2, 4, 149, 5 } };
    static constexpr Block kPlan[6] = { { 81, 1, 1, 1, 13 }, { 115, 2, 4, 36, 4 }, { 118, 2, 4, 52, 4 }, { 121, 2, 4, 100, 12 }, { 125, 2, 4, 149, 5 }, {} };
    uint8_t p[56] = {};
    countryWord(p, gb); p[2] = passive;
    for (uint32_t i = 0; i < 6; i++) {
      Block b = passive ? kPassive[i] : kPlan[i];
      if (!passive && gb && i == 3) b.count = 11;
      uint8_t *q = p + 4 + 8 * i; q[0] = b.cls; q[1] = b.band; q[2] = b.span; q[3] = b.first; q[4] = b.count;
    }
    p[52] = 1;                                                         // 2.4 GHz: 20 MHz only
    return radio.order(0x0f, p, 56);
  }
  static void countryWord(uint8_t *p, bool gb) { p[0] = gb ? 'B' : '0'; p[1] = gb ? 'G' : '0'; }
  // 0.5 dBm. "00": the lowest of all countries, also those for single channels. GB: the vendor's row, and never more than Ofcom's 20 dBm (52-64) and 27 dBm (100-144).
  bool power(bool gb)
  {
    static constexpr struct { uint8_t first, last, step; int8_t world, gb; } kRange[5] = { { 1, 14, 1, 40, 40 }, { 36, 50, 2, 32, 46 }, { 52, 64, 2, 40, 40 }, { 100, 144, 2, 40, 54 }, { 149, 165, 2, 28, 28 } };
    static constexpr struct { uint8_t channel; int8_t limit[9]; } kSingle[] = {
      { 1, { 39, 34, 32, 60, 60, 60, 60, 60, 60 } }, { 11, { 39, 33, 32, 60, 60, 60, 60, 60, 60 } }, { 3, { 60, 60, 60, 31, 30, 60, 60, 60, 60 } }, { 9, { 60, 60, 60, 31, 30, 60, 60, 60, 60 } },
      { 36, { 48, 36, 36, 48, 48, 48, 48, 48, 48 } }, { 64, { 48, 36, 36, 48, 48, 48, 48, 48, 48 } }, { 100, { 48, 37, 37, 48, 48, 48, 48, 48, 48 } }, { 38, { 48, 48, 48, 27, 27, 48, 48, 48, 48 } }, { 62, { 48, 48, 48, 28, 28, 48, 48, 48, 48 } },
      { 102, { 48, 48, 48, 29, 29, 48, 48, 48, 48 } }, { 42, { 48, 48, 48, 48, 48, 24, 24, 48, 48 } }, { 58, { 48, 48, 48, 48, 48, 26, 26, 48, 48 } }, { 106, { 48, 48, 48, 48, 48, 25, 25, 48, 48 } }, { 50, { 48, 48, 48, 48, 48, 48, 48, 24, 24 } }, { 114, { 48, 48, 48, 48, 48, 48, 48, 24, 24 } } };
    uint8_t *const p = room->big; clear(p, 1472);
    countryWord(p, gb); p[7] = 1;
    uint32_t n = 0;
    for (const auto &r : kRange) for (uint32_t c = r.first; c <= r.last; c += r.step, n++) {
      uint8_t *q = p + 8 + 12 * n; q[0] = uint8_t(c);
      for (uint32_t k = 0; k < 9; k++) {
        int8_t v = gb ? r.gb : r.world;
        if (!gb) for (const auto &s : kSingle) if (s.channel == c && s.limit[k] < v) v = s.limit[k];
        q[1 + k] = uint8_t(v);
      }
    }
    p[3] = uint8_t(n);
    if (!radio.order(0x49, p, 1472)) return false;
    clear(p, 1472); p[4] = 1; p[6] = 7; p[7] = 1;                      // none of their own for the antennas
    return radio.order(0x49, p, 1472);
  }
  bool country(bool gb) { return domain(gb, true) && domain(gb, false) && power(gb); }
  // When a channel counts as busy: belongs to the limits
  bool sensing()
  {
    static constexpr const char *kText[4][2] = { { "EdccaAciCtrl", "1" }, { "EdccaTh5gBw20", "0xFFB1" }, { "EdccaTh5gBw40", "0xFFB2" }, { "EdccaTh5gBw80", "0xFFB2" } };
    uint8_t *const p = room->big; clear(p, 284);
    p[4] = 1; p[8] = 4; put16(p + 10, 4 * 68);
    for (uint32_t i = 0; i < 4; i++) { uint8_t *q = p + 12 + 68 * i; q[0] = 3; for (uint32_t w = 0; w < 2; w++) { uint8_t n = 0; for (const char *t = kText[i][w]; t[n]; n++) q[4 + 32 * w + n] = uint8_t(t[n]); q[1 + w] = n; } }
    return radio.order(0x70, p, 284);
  }

  // ---- the network and its access point, as the firmware wants them ----
  bool filter() { uint8_t p[68] = {}; p[0] = 1 | 4 | 8; return radio.order(0x0a, p, 68); }      // to us, any group, to all
  // As bits: 1 2 5.5 11 - - 6 9 12 18 24 36 48 54
  uint16_t rateBits(bool basicOnly) const
  {
    static constexpr uint8_t kRate[14] = { 2, 4, 11, 22, 0, 0, 12, 18, 24, 36, 48, 72, 96, 108 };
    uint16_t v = 0;
    for (uint32_t i = 0; i < ap.rateCount; i++) for (uint32_t k = wide() ? 6 : 0; k < 14; k++) if (kRate[k] && (ap.rates[i] & 0x7f) == kRate[k] && (!basicOnly || ap.rates[i] & 0x80)) v |= uint16_t(1u << k);
    return v ? v : wide() ? 0x540 : 0xf;
  }
  uint8_t phy() const { return uint8_t((wide() ? 8 : (rateBits(false) & 0xf ? 1 : 0) | (rateBits(false) >> 6 ? 2 : 0)) | (ap.ht ? 16 : 0)); }
  uint16_t slowest() const      // the lowest rate every station there has to know, as the chip counts them: the others may be switched off
  {
    static constexpr uint8_t kChip[14] = { 0, 1, 2, 3, 0, 0, 0x4b, 0x4f, 0x4a, 0x4e, 0x49, 0x4d, 0x48, 0x4c };
    const uint16_t v = rateBits(true); uint32_t i = 0; while (i < 13 && !(v >> i & 1)) i++;
    return kChip[i];
  }
  bool bssInfo(bool connected, bool encrypted)
  {
    uint8_t p[116] = {};
    p[0] = kBss; p[1] = !connected; p[0x30] = 0xfe; p[0x36] = 1; p[0x3a] = kOwnEntry; p[0x5a] = 4; p[0x5d] = 1;
    if (connected) {
      p[3] = ap.ssidLength; copy(p + 4, ap.ssid, ap.ssidLength); copy(p + 0x24, ap.bssid, 6); p[0x2a] = ap.qos;
      put16(p + 0x2c, rateBits(false)); put16(p + 0x2e, rateBits(true)); p[0x30] = kPeer; put16(p + 0x32, slowest());
      p[0x34] = wide() ? 3 : phy() & 2 ? 1 : 0; if (encrypted) { p[0x35] = 7; p[0x36] = 6; } p[0x37] = phy();
      uint8_t *q = p + 0x44; q[0] = kBss; q[1] = wide() ? 2 : 1; q[2] = ap.channel; q[7] = 1; q[13] = ap.capability >> 5 & 1; q[14] = wide() || ap.capability >> 10 & 1; put16(q + 18, rateBits(true)); q[20] = q[21] = 1;
    }
    return radio.order(0x12, p, 116);
  }
  bool peer(uint8_t state)
  {
    uint8_t p[168] = {};
    p[0] = kPeer; p[1] = 0x41; copy(p + 2, ap.bssid, 6); if (state == 2) put16(p + 8, id); p[0xa] = 10; p[0xc] = kBss; p[0xd] = phy(); put16(p + 0xe, rateBits(false)); put16(p + 0x10, rateBits(true));
    p[0x12] = ap.qos; p[0x14] = state; p[0x32] = 120; p[0x33] = state == 2; p[0x36] = kPeerEntry; p[0x37] = 255; p[0x44] = 3; put16(p + 0x4a, slowest());
    p[0x4c] = 1; p[0x5c] = 64; p[0x5d] = 64;                           // aggregation when sending only (0x4d, 0x80, 0x81 stay 0)
    if (ap.ht) { p[0x15] = p[0x18] = ap.htCap[3]; put16(p + 0x28, get16(ap.htCap) & ~0x3d3u); p[0x30] = ap.htCap[2] & 31; }      // what both can: one stream, no 40 MHz, LDPC, STBC, greenfield
    return radio.order(0x13, p, 168);
  }
  bool channel(bool ask)
  {
    uint8_t p[24] = {}; p[0] = kBss; p[2] = !ask; p[10] = 4;
    if (ask) { channelNumber++; granted = false; p[3] = ap.channel; p[5] = wide() ? 2 : 1; p[12] = uint8_t(kHold); p[13] = uint8_t(kHold >> 8); }
    p[1] = channelNumber;
    return radio.order(0x1c, p, 24);
  }
  static constexpr uint32_t kHold = 4000;                              // ms, as the open driver
  bool media()      // the access point's own values, or the standard's
  {
    static constexpr uint8_t kOrder[4] = { 0, 1, 2, 3 };               // best effort, background, video, voice: also the order in the element
    static constexpr uint16_t kUsual[4][4] = { { 15, 1023, 0, 3 }, { 15, 1023, 0, 7 }, { 7, 15, 94, 2 }, { 3, 7, 47, 2 } };
    uint8_t p[44] = {};
    for (uint32_t i : kOrder) {
      uint8_t *q = p + 10 * i; const uint8_t *w = ap.wmm + 2 + 4 * i; const bool there = ap.wmm[0] && (w[0] & 15) >= 2;
      put16(q, there ? (1u << (w[1] & 15)) - 1 : kUsual[i][0]); put16(q + 2, there ? (1u << (w[1] >> 4)) - 1 : kUsual[i][1]); put16(q + 4, there ? get16(w + 2) : kUsual[i][2]); put16(q + 6, there ? w[0] & 15 : kUsual[i][3]); q[9] = there && w[0] & 16;
    }
    p[40] = kBss; p[41] = ap.qos;
    return radio.order(0x1d, p, 44);
  }

  // ---- joining ----
  void header(uint8_t *f, uint8_t type) { clear(f, 24); f[0] = type; copy(f + 4, ap.bssid, 6); copy(f + 10, mac, 6); copy(f + 16, ap.bssid, 6); serial = (serial + 1) & 0xfff; put16(f + 22, uint32_t(serial) << 4); }
  bool management(const uint8_t *f, uint32_t n)
  {
    if (!allowed || !mayUse(ap.channel)) return false;
    const uint32_t t[8] = { (n + 32) | 16u << 16 | 1u << 26 | 1u << 31, kPeerEntry | 12u << 8 | 2u << 13 | 1u << 15 | 2u << 24 | uint32_t(kOwnMac) << 26, uint32_t(f[0] >> 4) | 61u << 16 | 1u << 31,
                            30u << 11 | uint32_t(get16(f + 22) >> 4) << 16 | 1u << 31, 0, 10u | 1u << 9, uint32_t(slowest()) << 16, 0 };
    return radio.manage(t, f, n);
  }
  Join takeChannel()
  {
    if (!channel(true)) return Join::Fault;
    return waitFor(4000, [&] { return granted; }) ? Join::Good : radio.fault() != Fault::None ? Join::Fault : Join::NoChannel;
  }
  Join exchange(const char *what, uint8_t *f, uint32_t n, uint8_t want)
  {
    for (int turn = 0; turn < 4; turn++) {
      awaited = want; answered = false;
      if (turn) { f[1] |= 8; serial = (serial + 1) & 0xfff; put16(f + 22, uint32_t(serial) << 4); }
      if (!management(f, n)) return Join::Fault;
      if (waitFor(400, [&] { return answered; })) { awaited = 0; bus.note("station: %s answered with state %u", what, answer); return answer ? Join::Refused : Join::Good; }
      if (radio.fault() != Fault::None) return Join::Fault;
      if (radio.stopping() || now != State::Joining) break;
    }
    awaited = 0; bus.note("station: %s: no answer (sent and confirmed %u, not confirmed %u)", what, numbers.sentAck, numbers.sentNoAck);
    return Join::NoAnswer;
  }
  uint32_t request(uint8_t *f)
  {
    header(f, 0); uint32_t at = 24;
    put16(f + at, 1u | (ap.capability & 0x10) | (wide() ? 0 : ap.capability & 0x420)); put16(f + at + 2, 10); at += 4;
    f[at++] = 0; f[at++] = ap.ssidLength; copy(f + at, ap.ssid, ap.ssidLength); at += ap.ssidLength;
    uint8_t mine[16]; uint32_t n = 0; for (uint32_t i = 0; i < ap.rateCount && n < 16; i++) if (known(ap.rates[i])) mine[n++] = ap.rates[i];
    if (!n) { static constexpr uint8_t a[3] = { 0x8c, 0x98, 0xb0 }, b[4] = { 0x82, 0x84, 0x8b, 0x96 }; n = wide() ? 3 : 4; copy(mine, wide() ? a : b, n); }
    const uint32_t few = n > 8 ? 8 : n;
    f[at++] = 1; f[at++] = uint8_t(few); copy(f + at, mine, few); at += few;
    if (n > few) { f[at++] = 50; f[at++] = uint8_t(n - few); copy(f + at, mine + few, n - few); at += n - few; }
    copy(f + at, kRsn, kRsnBytes); at += kRsnBytes;
    if (ap.ht) { f[at++] = 45; f[at++] = 26; clear(f + at, 26); put16(f + at, 0x0c | 0x20); f[at + 3] = 0xff; at += 26; }      // 20 MHz, never asleep, short pause, one stream
    if (ap.qos) { static constexpr uint8_t w[9] = { 221, 7, 0, 0x50, 0xf2, 2, 0, 1, 0 }; copy(f + at, w, 9); at += 9; }
    return at;
  }
  bool known(uint8_t r) const { r &= 0x7f; return r == 12 || r == 18 || r == 24 || r == 36 || r == 48 || r == 72 || r == 96 || r == 108 || (!wide() && (r == 2 || r == 4 || r == 11 || r == 22)); }
  Join go()
  {
    uint8_t limit[40] = { 1, 0, 0, 0, kBss, 1, uint8_t(ap.channel >= 149 ? 28 : 40), 16 };
    if (!peer(0) || !radio.order(0x5b, limit, 40)) return Join::Fault;
    if (const Join c = takeChannel(); c != Join::Good) return c;
    uint8_t f[300];
    header(f, 0xb0); put16(f + 24, 0); put16(f + 26, 1); put16(f + 28, 0);
    Join r = exchange("authentication", f, 30, 0xb0);
    if (r != Join::Good) return r;
    if (!peer(1)) return Join::Fault;
    if (bus.now() - grantedAt > 1000000) {                             // the four messages need time on it too
      if (!channel(false)) return Join::Fault;
      if (const Join c = takeChannel(); c != Join::Good) return c;
    }
    r = exchange("association", f, request(f), 0x10);
    if (r != Join::Good) return r;
    uint8_t c[12] = { kBss, ap.dtim ? ap.dtim : uint8_t(1) }; put16(c + 2, id); put16(c + 4, ap.interval);
    const uint8_t awake[4] = { kBss };
    now = State::Associated;
    if (!media() || !bssInfo(true, false) || !peer(2) || !radio.order(0x16, c, 12) || !radio.order(0x05, awake, 4) || !radio.taken()) return Join::Fault;
    host.linkIs(1, 0);
    return Join::Good;
  }

  // ---- sending data ----
  void store(int token, uint32_t at, const uint8_t *a, uint32_t n, const uint8_t *b, uint32_t m)      // a then b, as words
  {
    const uint32_t to = Radio::place(uint32_t(token)) + kHead + at;
    auto byte = [&](uint32_t i) -> uint32_t { return i < n ? a[i] : i < n + m ? b[i - n] : 0; };
    for (uint32_t i = 0; i < n + m; i += 4) bus.memWrite(to + i, byte(i) | byte(i + 1) << 8 | byte(i + 2) << 16 | byte(i + 3) << 24);
    kind = uint16_t(byte(12) << 8 | byte(13));
  }
  uint16_t kind = 0;
  bool launch(uint32_t token, uint32_t n, uint32_t queue, bool slow, bool isEapol)
  {
    if (!allowed) { used[token] = 0; return false; }
    const uint32_t t[8] = { (n + 32) | 10u << 16 | queue << 26, kPeerEntry | (kind >= 0x600 ? 16u << 8 : 0) | 1u << 15 | (queue == 3 ? 6u << 21 : 0) | uint32_t(kOwnMac) << 26, slow ? 1u << 31 : 0,
                            30u << 11 | (keyed ? 2u : 0), 0, isEapol ? 11u | 1u << 9 : 0, slow ? uint32_t(slowest()) << 16 : 0, 0 };
    used[token] = isEapol ? 3 : 2; out++; if (isEapol) eapolsOut++;
    if (!radio.send(token, t, n)) return false;
    numbers.out++;
    return true;
  }
  void freed()
  {
    const uint8_t *p = radio.packet(); const uint32_t n = radio.packetBytes(), many = get16(p + 2) & 0x7f; const bool words = (p[6] & 7) == 1;
    const uint32_t each = words ? 4 : 2;
    for (uint32_t i = 0; i < many && 8 + (i + 1) * each <= n; i++) {
      const uint32_t t = get16(p + 8 + i * each) & 0x7fff;
      if (t >= kTokens || used[t] < 2) { numbers.badFrames++; continue; }
      if (used[t] == 3) eapolsOut--;
      used[t] = 0; out--; numbers.freed++;
    }
  }

  // ---- receiving ----
  void event()
  {
    const uint8_t *p = radio.packet() + kRxHead + 12; const uint32_t n = radio.packetBytes() > kRxHead + 12 ? radio.packetBytes() - kRxHead - 12 : 0;
    switch (radio.packet()[kRxHead + 4]) {
      case 0x0d: if (n && p[0] == scanNumber) scanDone = true; break;
      case 0x10: if (n >= 24 && p[1] == channelNumber && !p[2]) { granted = true; grantedAt = bus.now(); } break;
      case 0x0f: if (n >= 16 && (p[0] == 10 || p[0] == 11)) { if (p[1]) numbers.sentNoAck++; else numbers.sentAck++; } break;
      case 0x13: if (now == State::Associated || now == State::Open) { lost = true; lostReason = 4; bus.note("station: the access point is not heard any more"); } break;
      default: break;
    }
  }
  void incoming()
  {
    const uint8_t *p = radio.packet(); const uint32_t n = radio.packetBytes(), w0 = get32(p), w1 = get32(p + 4), w2 = get32(p + 8);
    uint32_t at = kRxHead; const uint8_t *number = nullptr; uint16_t control = 0, quality = 0, sequence = 0; int16_t signal = -110; bool measured = false;
    if (w0 >> 28 & 1) { if (at + 16 > n) return bad(); control = get16(p + at); sequence = get16(p + at + 8); quality = get16(p + at + 10); at += 16; }
    if (w0 >> 25 & 1) { if (at + 16 > n) return bad(); number = p + at; at += 16; }
    if (w0 >> 26 & 1) at += 8;
    if (w0 >> 27 & 1) { if (at + 24 > n) return bad(); signal = int16_t((int(p[at + 12]) - 220) / 2); measured = p[at + 12] && signal < 0; at += 24; }
    if (w1 >> 22 & 1) at += 2;
    if (at + 14 > n || w2 & (1u << 17 | 1u << 20 | 1u << 21 | 1u << 23 | 1u << 24)) return bad();      // too short; sum, integrity, A-MSDU, length
    const uint8_t *f = p + at; const uint32_t m = n - at;
    const uint32_t cipher = w2 >> 12 & 15; const bool clear = cipher && !(w2 & (1u << 18 | 1u << 19)); const uint32_t keyIndex = w1 >> 6 & 3;
    if (w1 >> 23 & 1) {                                                // the chip has made an Ethernet frame of it
      if (w2 & (1u << 18 | 1u << 25)) return bad();
      if (!(w0 >> 28 & 1) || (control & 0x300) != 0x200 || w2 >> 27 & 1 || control >> 10 & 1 || sequence & 15) return bad();      // not told what it was, not from an access point, in pieces
      if (clear && measured) heard = signal;                           // with our key: from our access point
      return dataIn(f, m, clear, number, keyIndex, (control & 0x80) ? quality & 15 : 16, control, sequence, w1 >> 24 & 3, (w1 >> 1 & 3) != 1 && w1 >> 1 & 3);
    }
    if (m < 24) return bad();
    const uint8_t type = f[0];
    if ((type & 0x0c) == 0 && measured && same(f + 10, ap.bssid, 6)) heard = signal;
    if ((type & 0x0c) == 0) return managementIn(f, m, uint8_t(w1 >> 8), signal, clear);
    if ((type & 0x0c) != 8 || type & 0x40 || w2 >> 27 & 1 || f[1] & 4 || get16(f + 22) & 15) return;      // control, empty, in pieces
    if ((f[1] & 3) != 2 || !same(f + 10, ap.bssid, 6)) return;
    if (measured) heard = signal;
    const uint32_t head = type & 0x80 ? 26 : 24;
    static constexpr uint8_t kSnap[6] = { 0xaa, 0xaa, 3, 0, 0, 0 };
    if (m < head + 8 || !same(f + head, kSnap, 6) || m - head > 1530 || (type & 0x80 && f[24] & 0x80)) return bad();
    if (f[1] & 0x40 && !clear) { numbers.undecrypted++; return; }
    uint8_t *const eth = room->eth;
    copy(eth, f + 4, 6); copy(eth + 6, f + 16, 6); copy(eth + 12, f + head + 6, m - head - 6);
    dataIn(eth, m - head - 6 + 12, clear, number, keyIndex, type & 0x80 ? f[24] & 15 : 16, uint16_t(f[0] | f[1] << 8), get16(f + 22), 0, f[4] & 1);
  }
  void bad() { numbers.badFrames++; }
  void dataIn(const uint8_t *e, uint32_t n, bool clear, const uint8_t *number, uint32_t keyIndex, uint32_t tid, uint16_t control, uint16_t sequence, uint32_t part, bool shared)
  {
    if (now != State::Associated && now != State::Open) return;
    if (n < 14 || n > 1536) return bad();
    uint64_t v = 0; if (number) for (int i = 5; i >= 0; i--) v = v << 8 | number[i];
    // The chip makes an Ethernet frame of each part of an A-MSDU (3 first, 2 middle, 1 last); all have one packet number and one sequence number.
    const bool more = (part == 1 || part == 2) && parts.open && parts.number == v && parts.sequence == sequence && parts.tid == tid;
    if (!more) {
      parts.open = false;
      if (part == 1 || part == 2) { numbers.replayed++; return; }
      if (!shared && control >> 11 & 1 && sequence == lastSequence[tid]) return;      // the same once more: our confirmation got lost
    }
    if (!shared) lastSequence[tid] = sequence;
    const bool group = e[0] & 1;
    static constexpr uint8_t kSnap[6] = { 0xaa, 0xaa, 3, 0, 0, 0 };
    if (part && same(e, kSnap, 6)) { parts.open = false; return bad(); }      // a frame made to be read as an A-MSDU
    if (same(e + 6, mac, 6)) return;                                   // our own, given back by the access point
    if (clear) {
      if (!number) return bad();
      // Nobody takes the old connection's group keys out of the chip, so it may still open a frame of that time. An index without a key in this connection is refused, but only
      // once the chip has shown that its index is the key's: if it gave 0 for all, every broadcast would be lost.
      if (shared) { if (groupKey[keyIndex]) indexProven = true; else if (indexProven) { numbers.replayed++; return; } }
      uint64_t &had = shared ? groupSeen[keyIndex] : pairSeen[tid];
      if (!more && v <= had) { numbers.replayed++; return; }
      had = v;
    }
    parts.open = part >= 2; parts.number = v; parts.sequence = sequence; parts.tid = uint8_t(tid);
    if (e[12] == 0x88 && e[13] == 0x8e) {
      if (group || !same(e, mac, 6) || (keyed && !clear && now == State::Open)) return bad();
      const uint32_t pdu = n < 18 ? 0 : 4u + (uint32_t(e[16]) << 8 | e[17]);      // without what may follow it: the sum is over this
      if (!pdu || pdu > n - 14) return bad();
      eapolAt = bus.now();
      return host.eapolIn(e + 14, pdu);
    }
    if (!clear) { numbers.undecrypted++; return; }
    if (now != State::Open) return;
    numbers.in++;
    host.frameIn(e, n);
  }
  void managementIn(const uint8_t *f, uint32_t n, uint8_t channelByte, int16_t signal, bool clear)
  {
    const uint8_t type = f[0] & 0xf0;
    if (type == 0x80 || type == 0x50) return beacon(f, n, channelByte, signal);
    if (!same(f + 4, mac, 6) || !same(f + 10, ap.bssid, 6) || !same(f + 16, ap.bssid, 6)) return;
    if (awaited && type == awaited && !answered) {
      if (n < 30) return bad();
      if (type == 0xb0) { if (get16(f + 24) || get16(f + 26) != 2) return bad(); answer = get16(f + 28); }
      else { answer = get16(f + 26); id = get16(f + 28) & 0x3fff; if (!answer && (!id || id > 2007)) return bad(); }
      answered = true;
    } else if ((type == 0xc0 || type == 0xa0) && n >= 26 && now >= State::Joining) {
      if (now == State::Joining) { bus.note("station: sent away while joining, reason %u", get16(f + 24)); return; }
      (void)clear; lost = true; lostReason = get16(f + 24);
    }
  }
  void beacon(const uint8_t *f, uint32_t n, uint8_t channelByte, int16_t signal)
  {
    if ((now != State::Ready && !gone) || n < 36 || f[16] & 1) return;
    Network w = {}; copy(w.bssid, f + 16, 6); w.interval = get16(f + 32); w.capability = get16(f + 34); w.signal = signal; w.channel = channelByte; w.heard = 1; w.at = bus.now();
    for (uint32_t at = 36; at + 2 <= n;) {
      const uint8_t e = f[at], len = f[at + 1]; const uint8_t *b = f + at + 2;
      if (at + 2 + len > n) break;
      if (e == 0 && len <= 32) { w.ssidLength = len; copy(w.ssid, b, len); }
      if (e == 1 || e == 50) for (uint32_t i = 0; i < len && w.rateCount < 16; i++) w.rates[w.rateCount++] = b[i];
      if (e == 3 && len == 1) w.channel = b[0];
      if (e == 5 && len >= 2) w.dtim = b[1];
      if (e == 45 && len == 26) { copy(w.htCap, b, 26); w.ht = b[3] != 0; }
      if (e == 61 && len >= 1) w.channel = b[0];
      if (e == 48 && len <= 62) { copy(w.rsn, f + at, len + 2u); w.rsnLength = uint8_t(len + 2); rsn(w, b, len); }
      if (e == 221 && len >= 7 && b[0] == 0 && b[1] == 0x50 && b[2] == 0xf2 && b[3] == 2) { w.qos = true; if (b[4] == 1 && len >= 24) copy(w.wmm, b + 6, 18), w.wmm[0] = 1; }
      at += 2u + len;
    }
    if (!w.qos) w.ht = false;                                          // HT needs it
    for (uint32_t i = 0; i < count; i++) if (Network &old = room->list[i]; same(old.bssid, w.bssid, 6)) { w.heard = old.heard + 1; if (!w.ssidLength && old.ssidLength) { old.at = w.at; old.missed = 0; return; } if (w.signal < old.signal && old.at >= askedAt) w.signal = old.signal; old = w; return; }
    if (count < kNetworks) { room->list[count++] = w; return; }
    uint32_t oldest = 0; for (uint32_t i = 1; i < count; i++) if (room->list[i].at < room->list[oldest].at) oldest = i;
    if (room->list[oldest].at < askedAt) room->list[oldest] = w;       // full: for the one that was heard longest ago, but not one of this listening
  }
  static void rsn(Network &w, const uint8_t *b, uint32_t n)
  {
    static constexpr uint8_t kOui[3] = { 0, 0x0f, 0xac };
    if (n < 8 || get16(b) != 1 || !same(b + 2, kOui, 3)) return;
    bool group = b[5] == 4, pair = false, psk = false; uint32_t at = 6;
    for (uint32_t list = 0; list < 2; list++) {
      if (at + 2 > n) return;
      const uint32_t k = get16(b + at); at += 2;
      if (k > 16 || at + 4 * k > n) return;
      for (uint32_t i = 0; i < k; i++, at += 4) if (same(b + at, kOui, 3)) { if (!list && b[at + 3] == 4) pair = true; if (list && b[at + 3] == 2) psk = true; }
    }
    w.rsnFits = group && pair && psk;
    w.pmfNeeded = at + 2 <= n && b[at] & 0x40;
  }
};
template <class R, class B, class H> constexpr uint8_t Station<R, B, H>::kRsn[];
}
#endif
