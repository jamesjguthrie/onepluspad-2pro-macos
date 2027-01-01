// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30station-host.cpp   T30WlanStation.h on the real T30Wlan.h and T30Conn.h, against the models of the chip, its Wi-Fi core and an access point (T30WlanAirModel.h).
//   clang++ -std=c++20 -O2 -Wall -Wextra -Werror t30station-host.cpp -o t && ./t
#include <memory>
#define main notThisOne
#include "t30wlan-host.cpp"
#undef main
#include "../T30WlanStation.h"
#include "../T30WlanAirModel.h"
using t30wlan::Join; using Bytes = std::vector<uint8_t>;
struct Host { std::vector<Bytes> frames, eapols; std::vector<int> links; std::vector<uint16_t> reasons; void frameIn(const uint8_t *p, uint32_t n) { frames.emplace_back(p, p + n); } void eapolIn(const uint8_t *p, uint32_t n) { eapols.emplace_back(p, p + n); } void linkIs(int s, uint16_t r) { links.push_back(s); reasons.push_back(r); } };
static std::vector<uint8_t> gImage;
struct Net {
  Lab l; Host host; t30wlanmodel::Air<decltype(Lab::core)> air { l.core }; std::unique_ptr<t30wlan::Room> room = std::make_unique<t30wlan::Room>();
  t30wlan::Station<decltype(Lab::wlan), Lab::C, Host> s { l.wlan, l.chip, host }; Bytes nv = Bytes(2048); using St = decltype(s)::State;
  Net() { air.bad = [this](const char *w, uint32_t v) { l.chip.breakRule(w, v); }; for (size_t i = 0; i < 2048; i++) nv[i] = uint8_t(i * 3); memcpy(&nv[4], air.own, 6); l.core.expect(gImage.data(), gImage.size()); radio(l); t30wlan::Ability a; ok(l.wlan.start(gImage.data(), gImage.size(), a), "no start"); l.log.clear(); l.core.outside = &air; s.use(room.get()); }
  bool ready() { return ok(s.prepare(nv.data()), "prepare: %s at %s", name(l.wlan.fault()), l.wlan.where()) && ok(s.listen(), "listen"); }
  Join join(const char *n = "test") { return s.join(reinterpret_cast<const uint8_t *>(n), uint32_t(strlen(n))); }
  void run(uint32_t ms) { for (uint32_t i = 0; i < 2 * ms; i++) { l.chip.delay(500); if (!s.pump()) return; } }
  bool keys() { uint8_t k[16] = { 7 }; return s.eapol(reinterpret_cast<const uint8_t *>("\2\3\0\4abcd"), 8) && s.key(false, 0, k, 16, 0) && s.key(true, 1, k, 16, 5) && s.open(); }
  bool online() { return ready() && ok(join() == Join::Good, "join: %s", l.log.substr(l.log.size() > 400 ? l.log.size() - 400 : 0).c_str()) && ok(keys(), "keys"); }
  void end(const char *who) { s.off(); clean(who, l); off(who, l); ok(s.state() == St::Off, "%s: state", who); ok(!l.said("test") && !l.said("11 22 33") && !l.said("aa 01"), "%s: a name or an address is in the log", who); }
};

static void online()
{
  begin("ONLINE");
  for (uint8_t channel : { 36, 1, 13, 48, 149, 165 }) for (int kind = 0; kind < 3; kind++) {
    auto n = std::make_unique<Net>(); auto &a = n->air; a.ap.channel = channel; if (kind == 1) a.ap.ht = false; if (kind == 2) a.ap.ht = a.ap.qos = false;
    if (!n->online()) continue;
    ok(n->host.eapols.size() == 1 && n->host.eapols[0].size() == 8, "%zu EAPOL", n->host.eapols.size()); ok(n->host.links == std::vector<int>({ 1, 2 }), "links"); ok(n->s.aid() == 5, "number %u", n->s.aid());
    Bytes mine = a.eth(a.ap.bssid, 0x0800, Bytes(100, 9)); memcpy(&mine[6], a.own, 6);
    for (int i = 0; i < 1000; i++) { mine[20] = uint8_t(i); ok(n->s.frame(mine.data(), uint32_t(mine.size())), "frame %d", i); n->run(1); }
    ok(a.fromStation.size() == 1001 && a.fromStation.back() == mine && !n->s.onTheirWay(), "%zu frames went, %u on their way", a.fromStation.size(), n->s.onTheirWay());
    const uint8_t all[6] = { 255, 255, 255, 255, 255, 255 };
    for (uint64_t i = 1; i <= 600; i++) { const Bytes f = a.eth(i % 3 ? a.own : all, 0x0800, Bytes(60 + i, uint8_t(i))); a.toStation(f, i & 1, true, i % 3 ? i : i + 5, i % 3 ? 0 : 1); if (i % 100 == 0) n->run(2); if (i % 100 == 0) ok(!n->host.frames.empty() && n->host.frames.back() == f, "frame %llu in", i); }
    ok(n->host.frames.size() == 600, "%zu frames in", n->host.frames.size());
    n->s.leave(3); ok(a.deauths == 1 && n->s.state() == Net::St::Ready && !a.active == false && !a.peerThere, "leave"); n->end("online");
  }
  end("6 channels, with and without HT and WMM: join, keys, 1000 frames out, 600 in, leave");
}

static void hostile()
{
  begin("HOSTILE"); auto n = std::make_unique<Net>(); auto &a = n->air; if (!n->online()) return; const uint8_t all[6] = { 255, 255, 255, 255, 255, 255 }; auto &in = n->host.frames;
  const Bytes f = a.eth(a.own, 0x0800, Bytes(80, 1)), g = a.eth(all, 0x0806, Bytes(50, 2));
  auto none = [&](const char *what) { n->run(2); ok(in.empty() && n->s.state() == Net::St::Open, "%s: taken", what); in.clear(); }; auto one = [&](const char *what) { n->run(2); ok(in.size() == 1, "%s: %zu", what, in.size()); in.clear(); };
  a.toStation(f, true, true, 10); one("first"); a.toStation(f, true, true, 10); none("the same number"); a.toStation(f, true, true, 9); none("an older number"); a.toStation(f, true, true, 11); one("the next");
  a.toStation(g, true, true, 5, 1); none("group number as told with the key"); a.toStation(g, true, true, 6, 1); one("group");
  a.toStation(f, true, false, 0); none("not encrypted, turned"); a.toStation(f, false, false, 0); none("not encrypted"); a.toStation(f, true, true, 20, 0, 1u << 18); none("says: not decrypted"); a.toStation(f, true, true, 21, 0, 1u << 20); none("wrong check"); a.toStation(f, true, true, 22, 0, 1u << 23); none("bad A-MSDU"); a.toStation(f, true, true, 0); none("without a number");
  a.toStation(a.eth(a.own, 0x888e, Bytes(8, 3)), true, false, 0); n->run(2); ok(n->host.eapols.size() == 1, "open EAPOL after the key");
  a.toStation(a.eth(a.own, 0x888e, { 2, 3, 0, 2, 9, 9, 0, 0, 0 }), true, true, 40); n->run(2); ok(n->host.eapols.size() == 2 && n->host.eapols.back() == Bytes({ 2, 3, 0, 2, 9, 9 }), "EAPOL under the key, without what follows it"); a.toStation(a.eth(a.own, 0x888e, { 2, 3, 0, 9, 9, 9 }), true, true, 41); n->run(2); ok(n->host.eapols.size() == 2, "EAPOL longer than its frame");
  // the parts of an A-MSDU have one number; a part of another one, or one after something else, is a replay
  auto part = [&](uint32_t which, uint64_t number, uint16_t s, uint16_t control = 0x4208) { a.sequence = s; a.hand(f, 1u << 23 | which << 24, 4u << 12, number, control); };
  part(3, 50, 7); part(2, 50, 7); part(2, 50, 7, 0x4a08); part(1, 50, 7); n->run(2); ok(in.size() == 4, "A-MSDU: %zu", in.size()); in.clear(); part(1, 50, 7); none("a part after the last"); part(3, 51, 8); one("first"); part(3, 51, 8); none("the first part again"); part(1, 51, 8); none("a last part after a refused first"); part(3, 52, 9); one("first"); part(2, 52, 10); none("a part with another sequence");
  { Bytes h = f; const uint8_t snap[6] = { 0xaa, 0xaa, 3, 0, 0, 0 }; memcpy(&h[0], snap, 6); a.hand(h, 1u << 23 | 3u << 24, 4u << 12, 60, 0x4208); none("a header taken for an address"); }
  a.toStation(f, true, true, 61, 0, 1u << 27); none("a piece"); a.toStation(f, true, true, 62, 0, 0, 0x4608); none("more pieces follow"); a.toStation(f, true, true, 63, 0, 0, 0x4108); none("not from an access point");
  a.sequence = 100; a.toStation(f, true, true, 64); one("before its copy"); a.sequence = 100; a.toStation(f, true, true, 65, 0, 0, 0x4a08); none("sent once more");
  { Bytes d(26); d[0] = 0xc0; memcpy(&d[4], a.own, 6); memcpy(&d[10], a.ap.bssid, 6); d[10] ^= 1; memcpy(&d[16], a.ap.bssid, 6); d[24] = 7; a.hand(d); none("sent away by another"); }
  // rubbish of every length and kind: nothing written outside, nothing taken as ours
  uint32_t r = 1; auto next = [&] { r = r * 1103515245 + 12345; return r >> 8; };
  for (int i = 0; i < 60000; i++) { const uint32_t size = 20 + next() % (i & 1 ? 2000 : 80); Bytes b(size); for (auto &v : b) v = uint8_t(next()); const uint32_t type = next() % 8; b[0] = uint8_t(size); b[1] = uint8_t(size >> 8); b[3] = uint8_t(type << 5 | (next() & 31)); if (type == 7 && (b[2] & 15) != 1 && size > 24 && (b[24] == 0xf0 || b[24] == 0x13)) b[24] = 0; a.core.arrive(i & 2 ? 0 : 1, b.data(), size); if (i % 50 == 0) { n->run(1); if (n->s.state() != Net::St::Open) break; } }
  ok(n->s.state() == Net::St::Open && n->l.wlan.fault() == Fault::None, "rubbish: state %d, %s", int(n->s.state()), name(n->l.wlan.fault()));
  in.clear(); a.toStation(f, true, true, 0xffffffffffff); n->run(3); ok(in.size() >= 1, "still in work after the rubbish");
  // all places taken: dropped, none lost; numbers never seen
  a.holdTokens = true; a.tokens.clear(); Bytes mine = f; memcpy(&mine[6], a.own, 6); uint32_t went = 0; for (int i = 0; i < 400; i++) { went += n->s.frame(mine.data(), uint32_t(mine.size())); if (i % 20 == 0) n->run(1); } ok(went == 256 && n->s.onTheirWay() == 256, "%u went", went); n->run(2);
  a.free({ 300, 0x7fff }); for (size_t i = 0; i < a.tokens.size(); i += 100) a.free(std::vector<uint32_t>(a.tokens.begin() + long(i), a.tokens.begin() + long(std::min(i + 100, a.tokens.size()))), i & 100); n->run(2); ok(!n->s.onTheirWay(), "%u kept", n->s.onTheirWay()); a.holdTokens = false; ok(n->s.frame(mine.data(), uint32_t(mine.size())), "frame after that"); n->run(2);
  n->end("hostile"); end("replays, frames without protection, 60000 pieces of rubbish, all places taken");
}

static void faultsOf()
{
  begin("NOT GOOD"); using A = t30wlanmodel::Air<decltype(Lab::core)>;
  struct Case { const char *name; Join want; std::function<void(A &)> set; };
  for (const Case &k : std::vector<Case> { { "no such name", Join::NotFound, [](A &a) { a.ap.ssid = { 'x' }; } }, { "WPA3 only", Join::Unsupported, [](A &a) { a.ap.psk = false; } }, { "open", Join::Unsupported, [](A &a) { a.ap.secure = false; } }, { "wants protected management", Join::Unsupported, [](A &a) { a.ap.pmf = true; } },
    { "radar channel", Join::NotFound, [](A &a) { a.ap.channel = 52; } }, { "no channel", Join::NoChannel, [](A &a) { a.fault.noGrant = true; } }, { "silent", Join::NoAnswer, [](A &a) { a.fault.silent = true; } }, { "refuses 1", Join::Refused, [](A &a) { a.fault.authState = 1; } }, { "refuses 2", Join::Refused, [](A &a) { a.fault.assocState = 17; } }, { "number 0", Join::NoAnswer, [](A &a) { a.fault.aid = 0; } }, { "slow", Join::Good, [](A &a) { a.fault.silentFor = 2; } } }) {
    auto n = std::make_unique<Net>(); k.set(n->air); if (!n->ready()) continue; const Join j = n->join(); ok(j == k.want, "%s: %s", k.name, name(j)); ok(n->l.wlan.fault() == Fault::None, "%s: a fault of the radio", k.name);
    if (k.want == Join::NotFound || k.want == Join::Unsupported) ok(!n->air.onAir, "%s: sent something", k.name);
    if (j != Join::Good) { ok(n->s.state() == Net::St::Ready && n->host.links.empty(), "%s: state", k.name); n->air.fault = {}; n->air.ap = A::Ap(); ok(n->s.listen() && n->join() == Join::Good && n->keys(), "%s: a good join afterwards", k.name); }
    n->end(k.name); }
  { auto n = std::make_unique<Net>(); ok(n->s.listen() == false && n->join() == Join::Order && !n->air.onAir && n->air.orders.empty(), "before the settings"); n->nv[4] = 1; ok(!n->s.prepare(n->nv.data()) && n->air.orders.empty(), "a group address"); memset(&n->nv[4], 0, 6); ok(!n->s.prepare(n->nv.data()), "no address"); n->end("order"); }
  { auto n = std::make_unique<Net>(); n->air.fault.scanHangs = true; ok(n->s.prepare(n->nv.data()) && !n->s.listen() && n->l.wlan.fault() == Fault::None, "a scan without end"); n->air.fault = {}; ok(n->s.listen(), "the next"); n->end("scan"); }
  // the access point sends us away, or is gone; then again
  for (int how = 0; how < 2; how++) { auto n = std::make_unique<Net>(); if (!n->online()) continue; if (how) { uint8_t e[4] = {}; n->l.core.tell(0x13, e, 4); } else { const uint8_t r[2] = { 7, 0 }; n->air.reply(0xc0, r, 2); } n->run(5); ok(n->s.state() == Net::St::Ready && n->host.links.back() == 0 && n->host.reasons.back() == (how ? 4 : 7), "sent away %d", how); ok(!n->s.frame(n->nv.data(), 100), "a frame after that"); ok(n->s.listen() && n->join() == Join::Good && n->keys(), "again"); n->end("again"); }
  // two networks of one name: 5 GHz is taken unless weak; a second group key
  for (int weak = 0; weak < 2; weak++) { auto n = std::make_unique<Net>(); auto o = n->air.ap; o.bssid[5] = 9; o.channel = 6; o.signal = -45; n->air.others = { o }; n->air.ap.signal = weak ? -80 : -60; if (weak) std::swap(n->air.ap, n->air.others[0]); if (!n->online()) continue; ok(n->s.network().channel == (weak ? 6 : 36), "channel %u", n->s.network().channel); uint8_t k[16] = { 3 }; ok(n->s.key(true, 2, k, 16, 0) && n->air.group[2] == 6 && n->air.group[1] == 4, "second group key"); ok(n->s.key(true, 1, k, 16, 0) && n->air.group[1] == 4, "first again"); n->end("two"); }
  { auto n = std::make_unique<Net>(); if (n->ready() && n->join() == Join::Good) { uint8_t k[16] = {}; ok(!n->s.open() && !n->s.key(true, 1, k, 16, 0) && !n->s.key(false, 1, k, 16, 0) && !n->s.key(false, 0, k, 15, 0), "wrong keys"); Bytes f(60, 1); ok(!n->s.frame(f.data(), 60), "data before the keys"); } n->end("keys"); }
  end("what an access point can refuse, order, a scan without end, sent away, two of one name, wrong keys");
}

static void strengths()
{
  begin("STRENGTH"); auto n = std::make_unique<Net>(); auto &a = n->air; auto &s = n->s; a.ap.signal = -63; ok(!s.strength(), "before the join"); if (!n->ready()) return; ok(!s.strength(), "after listening: %d", s.strength()); if (n->join() != Join::Good || !n->keys()) { ok(false, "join"); return; } ok(s.strength() == -50, "after the join: %d", s.strength());
  const Bytes f = a.eth(a.own, 0x0800, Bytes(80, 1)); uint64_t number = 1; auto is = [&](int want, const char *what) { n->run(2); ok(s.strength() == want, "%s: %d, wanted %d", what, s.strength(), want); };
  auto turned = [&](int signal, bool ours) { a.hand(f, 1u << 23 | 1u << 1, ours ? 4u << 12 : 0, ours ? number++ : 0, 0x4208, signal); };
  auto beacon = [&](uint8_t last, int signal) { Bytes b(40); b[0] = 0x80; memset(&b[4], 0xff, 6); memcpy(&b[10], a.ap.bssid, 6); b[15] = last; memcpy(&b[16], &b[10], 6); a.hand(b, 0, 0, 0, 0x80, signal); };
  turned(-71, true); is(-71, "a frame with our key"); turned(-20, false); is(-71, "a frame without it"); beacon(a.ap.bssid[5], -66); is(-66, "our beacon"); beacon(77, -30); is(-66, "another's beacon"); beacon(a.ap.bssid[5], -110); is(-66, "not measured"); beacon(a.ap.bssid[5], 5); is(-66, "no strength at all");
  { Bytes r(34); r[0] = 0x08; r[1] = 2; memcpy(&r[4], a.own, 6); memcpy(&r[10], a.ap.bssid, 6); memcpy(&r[16], a.ap.bssid, 6); const uint8_t snap[8] = { 0xaa, 0xaa, 3, 0, 0, 0, 8, 0 }; memcpy(&r[24], snap, 8); a.hand(r, 0, 0, 0, 0x0208, -58); is(-58, "as it was on the air"); r[15] ^= 1; a.hand(r, 0, 0, 0, 0x0208, -33); is(-58, "the same from another"); }
  s.leave(3); a.ap.signal = -80; ok(s.listen() && n->join() == Join::Good && s.strength() == -50, "a new join: %d", s.strength()); s.off(); ok(!s.strength(), "after off"); n->end("strength"); end("the strength of our access point's last frame, of nobody else's");
}

// Lost and joined again: told once, with the reason, and nothing is used up
static void lostAgain()
{
  begin("LOST"); auto n = std::make_unique<Net>(); auto &a = n->air; auto &s = n->s; auto &links = n->host.links; auto &why = n->host.reasons; if (!n->online()) return; uint8_t beaconLoss[4] = {}, k[16] = { 7 };
  Bytes mine = a.eth(a.ap.bssid, 0x0800, Bytes(100, 9)); memcpy(&mine[6], a.own, 6); const uint8_t all[6] = { 255, 255, 255, 255, 255, 255 }; auto away = [&](uint8_t r) { const uint8_t b[2] = { r, 0 }; a.reply(0xc0, b, 2); };
  for (uint32_t i = 1; i <= 80; i++) {
    const size_t out = a.fromStation.size(), in = n->host.frames.size(); for (int j = 0; j < 30; j++) ok(s.frame(mine.data(), uint32_t(mine.size())), "round %u: frame", i); for (uint32_t j = 1; j <= 10; j++) a.toStation(a.eth(j & 1 ? a.own : all, 0x0800, Bytes(60, 1)), j & 2, true, j + (j & 1 ? 0 : 5), j & 1 ? 0 : 1); n->run(3);      // the packet numbers begin again with new keys
    ok(a.fromStation.size() == out + 30 && n->host.frames.size() == in + 10, "round %u: %zu out, %zu in", i, a.fromStation.size() - out, n->host.frames.size() - in);
    a.tokens.clear(); a.holdTokens = i % 3 == 0; if (a.holdTokens) { for (int j = 0; j < 50; j++) s.frame(mine.data(), uint32_t(mine.size())); n->run(1); ok(s.onTheirWay() == 50, "round %u: held", i); }
    size_t told = links.size(); uint16_t reason = 0; const uint32_t deauths = a.deauths;
    switch (i % 5) {
      case 0: away(7); reason = 7; n->run(5); break;
      case 1: n->l.core.tell(0x13, beaconLoss, 4); reason = 4; n->run(5); break;
      case 2: n->l.core.tell(0x13, beaconLoss, 4); { Bytes d(26); d[0] = 0xa0; memcpy(&d[4], a.own, 6); memcpy(&d[10], a.ap.bssid, 6); memcpy(&d[16], a.ap.bssid, 6); d[24] = 8; a.hand(d); } n->run(5); reason = why.back(); ok(reason == 8 || reason == 4, "both at once: %u", reason); break;      // told once
      case 3: s.leave(15); reason = 15; ok(a.deauths == deauths + 1, "the access point is not told"); break;
      default: {                                                       // at the second message: its packet is not reported as gone, the pair key waits, we are sent away
        s.leave(3); ok(s.listen() && n->join() == Join::Good, "round %u: join", i); told = links.size(); const bool kept = a.holdTokens; if (!kept) a.tokens.clear(); a.holdTokens = true; ok(s.eapol(reinterpret_cast<const uint8_t *>("\2\3\0\4abcd"), 8), "the second message"); away(2); reason = 2;
        ok(!s.key(false, 0, k, 16, 0) && s.state() == Net::St::Ready && !a.pair && !s.open() && !s.eapol(k, 8) && !s.key(true, 1, k, 16, 0), "round %u: a key or a packet after the end", i); break; }
    }
    ok(links.size() == told + 1 && links.back() == 0 && why.back() == reason && s.state() == Net::St::Ready, "round %u: told %zu times, reason %u, wanted %u", i, links.size() - told, why.back(), reason); ok(!s.frame(mine.data(), 100), "round %u: a frame after it", i);
    n->run(5); ok(links.size() == told + 1, "round %u: told again", i); if (a.holdTokens) { a.holdTokens = false; if (a.tokens.size()) a.free(a.tokens); a.tokens.clear(); n->run(2); } ok(!s.onTheirWay(), "round %u: %u numbers kept", i, s.onTheirWay());
    const uint64_t from = n->l.chip.now(); ok(s.listen() && n->join() == Join::Good, "round %u: again", i); const uint64_t before = n->l.chip.now(); ok(n->keys() && n->l.chip.now() - before < 100000, "round %u: the keys take %llu us (the join %llu)", i, n->l.chip.now() - before, before - from);
  }
  // all 256 numbers are there
  a.holdTokens = true; a.tokens.clear(); uint32_t went = 0; for (int i = 0; i < 300; i++) { went += s.frame(mine.data(), uint32_t(mine.size())); if (i % 20 == 0) n->run(1); } ok(went == 256, "%u places are left", went); n->run(1); a.holdTokens = false; for (size_t i = 0; i < a.tokens.size(); i += 100) a.free(std::vector<uint32_t>(a.tokens.begin() + long(i), a.tokens.begin() + long(std::min(i + 100, a.tokens.size())))); n->run(3); n->end("lost");
  // a join that fails after the association does not tell the reason of the connection before it
  uint32_t waits = 0, seen = 0; for (uint32_t back = 0; back < 40; back++) { auto m = std::make_unique<Net>(); if (!m->online()) return; const uint8_t b[2] = { 7, 0 }; m->air.reply(0xc0, b, 2); m->run(5); ok(m->host.reasons.back() == 7 && m->s.listen(), "sent away"); uint32_t w = 0; if (back) m->l.onWait = [&] { if (++w == waits + 1 - back) m->l.conn.stop(); }; else m->l.onWait = [&] { waits++; }; const size_t told = m->host.links.size(); m->join(); m->l.onWait = nullptr; if (back && m->host.links.size() == told + 1 && !m->host.links.back()) { seen++; ok(!m->host.reasons.back(), "wait %u: an old reason %u", waits + 1 - back, m->host.reasons.back()); } m->s.off(); m->l.wlan.stop(); m->l.conn.off(); }
  ok(seen, "no join failed after its association"); end("80 times: sent away, not heard, both, given up, at the second message; all numbers come back");
}

// The chip keeps the old connection's group keys: what it still opens with one of them is not of this connection
static void oldGroupKey()
{
  begin("OLD GROUP KEY"); const uint8_t all[6] = { 255, 255, 255, 255, 255, 255 }; uint8_t k[16] = { 3 };
  auto n = std::make_unique<Net>(); auto &a = n->air; auto &in = n->host.frames; if (!n->online()) return; const Bytes g = a.eth(all, 0x0806, Bytes(50, 2));
  auto came = [&](uint64_t number, uint32_t index, size_t want, const char *what) { const uint32_t was = n->s.numbers.replayed; a.toStation(g, true, true, number, index); n->run(2); ok(in.size() == want && n->s.numbers.replayed == was + !want, "%s: %zu taken", what, in.size()); in.clear(); };
  came(6, 1, 1, "first key"); came(1, 2, 0, "an index before its key"); ok(n->s.key(true, 2, k, 16, 0), "second key"); came(9, 2, 1, "second key"); came(7, 1, 1, "first key, beside the second");
  const uint8_t r[2] = { 7, 0 }; a.reply(0xc0, r, 2); n->run(5); ok(n->s.state() == Net::St::Ready && n->s.listen() && n->join() == Join::Good && n->keys(), "again");
  came(8, 2, 0, "an old frame of the key that this connection never got"); came(10, 2, 0, "a new number under it"); came(6, 1, 1, "the new connection's own"); ok(n->s.key(true, 2, k, 16, 0), "second key again"); came(1, 2, 1, "now it has one"); n->end("old group key");
  // a chip that would tell 0 for every frame: its broadcasts are not lost
  auto m = std::make_unique<Net>(); if (!m->online()) return; for (uint64_t i = 1; i < 4; i++) m->air.toStation(m->air.eth(all, 0x0806, Bytes(50, 2)), true, true, i, 0); m->run(2); ok(m->host.frames.size() == 3, "index always 0: %zu", m->host.frames.size()); m->end("index 0");
  end("a group key of the connection before: not taken; a chip without the index: all taken");
}

// Listening beside a connection (work/wifi/roam): slices, nothing sent meanwhile, the connection's end in the middle, a scan that never ends, keys, who stays in the list
static void besides()
{
  begin("BESIDE"); using A = t30wlanmodel::Air<decltype(Lab::core)>; using S = decltype(Net::s); uint8_t k[16] = { 9 };
  { uint32_t n = 0; for (int c = 0; c < 256; c++) if (S::bitOf(uint8_t(c))) n++; ok(n == 22 && !S::bitOf(0) && !S::bitOf(14) && !S::bitOf(52) && !S::bitOf(100) && !S::bitOf(144) && !S::bitOf(169), "channels: %u", n); for (uint32_t i = 0; i < 22; i++) ok(S::bitOf(S::channelOf(i)) == 1u << i, "bit %u", i); }
  // only what is asked for, 1 6 11 first; what lies outside the list is never listened on
  { auto n = std::make_unique<Net>(); auto &a = n->air; ok(n->s.prepare(n->nv.data()) && n->s.listen(0x1fff), "2.4 GHz"); ok(a.scans.back() == std::vector<uint8_t>({ 1, 6, 11, 2, 3, 4, 5, 7, 8, 9, 10, 12, 13 }), "order"); ok(!n->s.networks(), "the network on 36"); ok(n->s.listen(0x3fe000) && a.scans.back() == std::vector<uint8_t>({ 36, 40, 44, 48, 149, 153, 157, 161, 165 }) && n->s.networks() == 1, "5 GHz"); ok(!n->s.listen(0) && !n->s.listen(0xffc00000) && a.scans.size() == 2, "no channel of ours"); n->end("bands"); }
  // the list: not heard once stays (but nobody joins it), twice goes; a network of a channel that was not listened on stays
  { auto n = std::make_unique<Net>(); auto &a = n->air; A::Ap o = a.ap; o.bssid[5] = 9; o.channel = 6; a.others = { o }; if (!n->ready()) return; ok(n->s.networks() == 2, "two"); a.others.clear(); ok(n->s.listen() && n->s.networks() == 2, "not heard once"); ok(n->s.channelsWith(reinterpret_cast<const uint8_t *>("test"), 4, 100000) == S::bitOf(36), "where it can be joined"); ok(n->s.listen(S::bitOf(36)) && n->s.networks() == 2, "another channel"); ok(n->s.listen() && n->s.networks() == 1, "not heard twice"); a.ap.signal = -80; ok(n->s.listen() && n->s.network(0).signal == -80, "the old strength is kept: %d", n->s.network(0).signal); n->end("list"); }
  { auto n = std::make_unique<Net>(); auto &a = n->air; A::Ap o = a.ap; o.bssid[5] = 9; o.channel = 149; o.signal = -20; a.others = { o }; if (!n->ready()) return; a.others.clear(); ok(n->s.listen() && n->s.networks() == 2 && n->join() == Join::Good && n->s.network().channel == 36, "joins one that is not there any more"); ok(n->keys(), "keys"); n->end("not there"); }
  { auto n = std::make_unique<Net>(); auto &a = n->air; for (int i = 0; i < 70; i++) { A::Ap o = a.ap; o.bssid[4] = 7; o.bssid[5] = uint8_t(i); o.channel = uint8_t(1 + i % 13); a.others.push_back(o); } if (!n->ready()) return; ok(n->s.networks() == 64, "full: %u", n->s.networks()); a.others.resize(3); n->run(1000); ok(n->s.listen(), "again"); bool ours = false; for (uint32_t i = 0; i < n->s.networks(); i++) ours |= n->s.network(i).channel == 36; ok(ours, "a new one found no place in a full list of old ones"); n->end("full"); }
  // a whole round while frames go out as fast as they are taken; the model says whenever something is sent while the radio is away
  auto turn = [&](Net &n, uint32_t ms, bool traffic) { Bytes mine = n.air.eth(n.air.ap.bssid, 0x0800, Bytes(100, 9)); memcpy(&mine[6], n.air.own, 6); uint32_t went = 0; for (uint32_t i = 0; i < 2 * ms && n.s.state() == Net::St::Open; i++) { n.l.chip.delay(500); if (!n.s.pump()) break; n.s.lookOn(); if (traffic && n.s.mayFrame()) went += n.s.frame(mine.data(), uint32_t(mine.size())); } return went; };
  { auto n = std::make_unique<Net>(); auto &a = n->air; A::Ap o = a.ap; o.bssid[5] = 9; o.channel = 6; o.signal = -40; a.others = { o }; if (!n->online()) return; n->s.look(S::kAll); ok(!n->s.look(S::kAll), "two at once"); const size_t was = a.scans.size(); turn(*n, 7000, true); ok(a.scans.size() == was, "in the first seconds"); uint32_t channels = 0; bool good = false; ok(!n->s.lookOver(channels, good), "over too soon"); const uint32_t went = turn(*n, 14500, true); ok(n->s.lookOver(channels, good) && good && channels == S::kAll && !n->s.looking(), "the round"); ok(!n->s.lookOver(channels, good), "told twice"); ok(a.scans.size() == was + 11, "%zu slices", a.scans.size() - was); std::vector<uint8_t> all; for (size_t i = was; i < a.scans.size(); i++) all.insert(all.end(), a.scans[i].begin(), a.scans[i].end()); std::sort(all.begin(), all.end()); ok(all.size() == 22 && std::unique(all.begin(), all.end()) == all.end(), "channels"); ok(went > 2000, "%u frames", went); ok(n->s.networks() == 2 && n->s.state() == Net::St::Open && n->host.links == std::vector<int>({ 1, 2 }), "the connection"); ok(n->s.network().channel == 36, "the network of the connection has changed"); n->end("round"); }
  { auto n = std::make_unique<Net>(); if (!n->online()) return; n->run(9000); n->s.look(S::kAll); turn(*n, 7000, false); uint32_t c; bool g; ok(n->s.lookOver(c, g) && g, "a round without traffic takes longer than 7 s"); n->end("quiet round"); }
  // the connection ends while the radio is away, in each way, at many moments
  for (int how = 0; how < 5; how++) for (uint32_t at = 0; at < 700; at += 23) { auto n = std::make_unique<Net>(); auto &a = n->air; if (!n->online()) return; n->run(9000); n->s.look(S::kAll); turn(*n, 1 + at, at & 1); const uint32_t deauths = a.deauths; a.fault.stopIgnored = how == 4;
    if (how == 0) { uint8_t e[4] = {}; n->l.core.tell(0x13, e, 4); turn(*n, 300, false); } else if (how == 1) { const uint8_t r[2] = { 7, 0 }; a.reply(0xc0, r, 2); turn(*n, 300, false); } else if (how == 2 || how == 4) n->s.leave(3); else n->s.off();
    ok(n->host.links.back() == 0 && n->host.links.size() == 3, "end %d at %u: told %zu", how, at, n->host.links.size()); ok(!n->s.looking() && !n->s.away(), "end %d at %u: still looking", how, at); uint32_t c; bool g; ok(!n->s.lookOver(c, g), "end %d at %u: a list", how, at); if (how == 2) ok(a.deauths == deauths + 1, "no goodbye");
    a.fault = {}; if (how == 4) a.elsewhere = false; if (how != 3) { ok(n->s.listen() && n->join() == Join::Good && n->keys(), "end %d at %u: again", how, at); } n->end("end"); }
  // a slice that does not end: given up after 1.5 s, the connection stays, the round is called bad, and frames go again
  { auto n = std::make_unique<Net>(); auto &a = n->air; if (!n->online()) return; n->run(9000); a.fault.scanHangs = true; n->s.look(S::kAll); turn(*n, 1000, true); ok(n->s.away(), "away"); turn(*n, 1000, true); uint32_t c; bool g = true; ok(!n->s.away() && a.stops == 1 && n->s.lookOver(c, g) && !g, "given up"); ok(n->s.state() == Net::St::Open && turn(*n, 100, true) > 50, "frames after it"); a.fault = {}; n->s.look(1); turn(*n, 1000, false); ok(n->s.lookOver(c, g) && g && c == 1, "the next one"); n->end("hangs"); }
  { auto n = std::make_unique<Net>(); auto &a = n->air; if (!n->online()) return; n->run(9000); a.fault.scanHangs = a.fault.stopIgnored = true; const uint32_t deauths = a.deauths; n->s.look(S::kAll); turn(*n, 3000, true); ok(n->s.state() == Net::St::Ready && n->host.links.back() == 0 && n->host.reasons.back() == 4 && a.deauths == deauths, "a radio that never comes back"); a.elsewhere = false; n->end("never back"); }
  // new keys: no slice begins within two seconds of an EAPOL packet
  { auto n = std::make_unique<Net>(); auto &a = n->air; if (!n->online()) return; n->run(9000); const size_t was = a.scans.size(); a.toStation(a.eth(a.own, 0x888e, { 2, 3, 0, 2, 9, 9 }), true, true, 40); n->run(2); n->s.look(S::kAll); turn(*n, 1800, true); ok(a.scans.size() == was && n->s.mayFrame(), "a slice during the keys"); ok(n->s.key(true, 2, k, 16, 0), "the key"); turn(*n, 1000, true); ok(a.scans.size() > was, "none after them"); n->end("rekey"); }
  end("channel sets, the list's memory, a round with traffic, 5 kinds of end at 31 moments, a slice without end, new keys");
}

// After the service has cut a dead connection: the join that follows goes to the strongest access point of that name on a channel that may be used, and stays where it was if there is no other
static void rooms()
{
  begin("ROOMS"); using A = t30wlanmodel::Air<decltype(Lab::core)>;
  auto cut = [&](const char *who, std::vector<A::Ap> now, int16_t old, uint8_t wanted, uint8_t stray = 0) { auto n = std::make_unique<Net>(); auto &a = n->air; if (!n->online()) return; n->run(1000); n->s.leave(3); a.ap.signal = old;      // the model answers for one: the one that should be taken
    for (A::Ap &o : now) if (o.channel == wanted) std::swap(o, a.ap);
    a.others = now;
    ok(n->s.listen(), "%s: listen", who); if (stray) { A::Ap o = a.ap; o.bssid[5] = 0x77; o.channel = stray; o.signal = -20; const bool e = a.elsewhere; a.beacon(o); a.elsewhere = e; n->run(5); }
    const bool good = n->join() == Join::Good; ok(good, "%s: join", who); if (good) { ok(n->s.network().channel == wanted, "%s: joined on channel %u", who, n->s.network().channel); ok(n->keys(), "%s: keys", who); }
    for (const auto &c : a.scans) for (uint8_t v : c) ok(v != 14 && !(v > 48 && v < 149), "%s: listened on %u", who, v); n->end(who); };
  auto at = [](uint8_t channel, int16_t signal, uint8_t last) { Lab l; A x(l.core); A::Ap o = x.ap; o.channel = channel; o.signal = signal; o.bssid[5] = last; return o; };
  cut("near one on 6", { at(6, -45, 9) }, -88, 6); cut("near one on 149", { at(149, -50, 9) }, -88, 149); cut("the only one", {}, -88, 36);
  cut("a better one on 52", { at(52, -30, 9) }, -88, 36); cut("a better one on 14", { at(14, -30, 9) }, -88, 36); cut("three", { at(11, -80, 8), at(6, -60, 9), at(1, -70, 7) }, -90, 6);
  // The strength in the list is of another time. Joined at -45 on 44, carried away within a minute (-87 there now), and only 2.4 GHz is listened on: the old entry stays for the menu, but is no candidate
  { auto n = std::make_unique<Net>(); auto &a = n->air; a.ap.channel = 44; a.ap.signal = -45; if (!n->online()) return; n->run(60000); n->s.leave(3); A::Ap far = a.ap; far.signal = -87; a.ap = at(6, -56, 9); a.others = { far };
    ok(n->s.listen(0x1fff) && n->s.networks() == 2, "the old entry has left the list"); ok(n->join() == Join::Good && n->s.network().channel == 6, "an old entry was joined: channel %u", n->s.network().channel); n->end("an old strength"); }
  { auto n = std::make_unique<Net>(); if (!n->ready()) return; n->run(20000); ok(n->join() == Join::NotFound, "joined what was heard 20 s ago"); ok(n->s.listen() && n->join() == Join::Good, "after listening"); n->end("old"); }
  // which channels a join listens on
  { auto n = std::make_unique<Net>(); auto &a = n->air; using S = decltype(Net::s); const uint8_t *id = reinterpret_cast<const uint8_t *>("test"); ok(n->s.prepare(n->nv.data()), "prepare"); const uint32_t six = S::bitOf(6), own = S::bitOf(36); A::Ap o = at(6, -80, 9); a.others = { o };
    ok(n->s.joinChannels(id, 4) == S::kAll, "nothing heard yet"); n->s.listen(0x1fff); ok(n->s.joinChannels(id, 4) == S::kAll, "2.4 GHz alone is enough"); n->s.listen(0x3fe000); ok(n->s.joinChannels(id, 4) == (six | own), "both bands just now"); ok(n->s.joinChannels(id, 3) == S::kAll, "another name");
    a.others.clear(); n->s.listen(six | own); ok(n->s.heardNow(id, 4) == own, "a lost beacon is not seen"); a.others = { o }; n->s.listen(); n->run(8100); ok(n->s.joinChannels(id, 4) == S::kAll, "too long ago");
    n->s.listen(); ok(n->join() == Join::Good && n->keys(), "join"); n->s.leave(3); n->s.listen(); ok(n->s.joinChannels(id, 4) == S::kAll, "the first join after a connection"); n->s.listen(); ok(n->join() == Join::Good && n->keys(), "again"); n->s.off(); ok(n->s.prepare(n->nv.data()) && n->s.joinChannels(id, 4) == S::kAll, "after off"); n->end("join channels"); }
  cut("heard on 14 while on 13", {}, -88, 36, 14); cut("weaker elsewhere", { at(6, -90, 9) }, -60, 36);
  end("a near one, a single one, a better one on a channel that is not ours, three, a weaker one, old strengths, the channels of a join");
}

static void stopsOf(uint32_t part, uint32_t parts)
{
  begin("STOP"); uint32_t waits = 0; { auto n = std::make_unique<Net>(); n->l.onWait = [&] { waits++; }; n->online(); n->s.leave(3); }
  uint32_t step = std::max(1u, waits / 400);
  for (uint32_t w = 1 + part * step; w <= waits; w += step * parts) for (int dies = 0; dies < 2; dies++) {
    auto n = std::make_unique<Net>(); uint32_t i = 0, uses = 0; n->l.onWait = [&] { if (++i == w) { if (dies) n->l.chip.dies(3), uses = n->l.chip.connUses; else n->l.conn.stop(); } }; uint8_t k[16] = {};
    if (n->s.prepare(n->nv.data()) && n->s.listen() && n->join() == Join::Good) { n->s.eapol(n->nv.data(), 8); n->s.key(false, 0, k, 16, 0); n->s.key(true, 1, k, 16, 0); n->s.open(); }
    n->s.off(); if (dies && i >= w) ok(n->l.chip.connUses == uses, "dead at wait %u: %u accesses more", w, n->l.chip.connUses - uses); ok(!n->l.chip.broken, "wait %u: %s (%#x)", w, n->l.chip.firstBroken, n->l.chip.brokenNumber); n->l.wlan.stop(); ok(n->l.conn.off() || dies, "off"); }
  end("a stop and a dead domain at 400 places of a whole connection");
}
int main(int argc, char **argv)
{
  gImage = makeImage({ { 0x77000, 5000, 0x27 }, { 0xf02f0000, 400, 0x80 } }); const uint32_t part = argc > 1 ? uint32_t(atoi(argv[1])) : 0, parts = argc > 2 ? uint32_t(atoi(argv[2])) : 1;
  if (!part) { online(); hostile(); faultsOf(); strengths(); lostAgain(); oldGroupKey(); besides(); rooms(); }
  stopsOf(part, parts); printf("%s: %u checks, %u failed\n", failures ? "FAILED" : "ALL GOOD", checks, failures); return failures ? 1 : 0;
}
