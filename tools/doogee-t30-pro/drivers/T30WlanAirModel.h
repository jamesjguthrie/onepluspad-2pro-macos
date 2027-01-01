// SPDX-License-Identifier: BSD-2-Clause-Patent
// The firmware's side of a network and an access point behind it, for tests of T30WlanStation.h on a computer: checks order, length and content of every setting,
// that nothing goes on the air before calibration data and limits and only on a held, allowed channel, and answers as an access point does. Nothing is taken from
// T30WlanStation.h. Layouts: work/wifi/chip/commands.txt and descriptors.txt.
#ifndef T30_WLAN_AIR_MODEL_H
#define T30_WLAN_AIR_MODEL_H
#include <functional>
#include <vector>
#include "T30WlanModel.h"
namespace t30wlanmodel {
template <class C> struct Air : Outside {
  using Bytes = std::vector<uint8_t>;
  struct Ap { uint8_t bssid[6] = { 0x02, 0xaa, 1, 2, 3, 4 }; Bytes ssid = { 't', 'e', 's', 't' }; uint8_t channel = 36; int signal = -50; bool psk = true, pmf = false, secure = true, ht = true, qos = true; } ap;
  struct { bool stopIgnored = false, noGrant = false, silent = false, noAck = false, scanHangs = false; int silentFor = 0; uint16_t authState = 0, assocState = 0, aid = 0xc005; } fault;
  C &core; std::function<void(const char *, uint32_t)> bad;
  uint8_t own[6] = { 2, 0x11, 0x22, 0x33, 0x44, 0x55 };
  std::vector<uint8_t> orders; std::vector<Bytes> fromStation; std::vector<uint32_t> tokens; uint32_t onAir = 0, auths = 0, assocs = 0, deauths = 0, freed = 0; bool holdTokens = false;
  int countries = 0, limits = 0; bool nvram = false, sensing = false, active = false, held = false, peerThere = false, pair = false, connected = false, encrypted = false; uint8_t group[4] = {}, channel = 0, peerState = 9;
  uint64_t now = 0; struct Later { uint64_t due; std::function<void()> what; }; std::vector<Later> later;
  std::vector<Ap> others;
  explicit Air(C &c) : core(c) {}
  bool ready() const { return nvram && sensing && countries >= 6 && limits >= 6 && gb; }
  bool gb = false;
  bool elsewhere = false, stopping = false; uint32_t scanTurn = 0, stops = 0; std::vector<std::vector<uint8_t>> scans; uint64_t backAt = 0; uint32_t homeFrames = 0;      // elsewhere: the radio listens on other channels, so nothing may be sent. scans: the channels of each
  static uint32_t g16(const uint8_t *p) { return p[0] | p[1] << 8; }
  void time(uint64_t ns) override { now = ns; for (size_t i = 0; i < later.size();) if (later[i].due <= now) { auto w = later[i].what; later.erase(later.begin() + long(i)); w(); } else i++; }
  void in(uint32_t us, std::function<void()> f) { later.push_back({ now + uint64_t(us) * 1000, std::move(f) }); }

  void order(uint8_t id, const uint8_t *p, uint32_t n) override
  {
    orders.push_back(id);
    auto size = [&](uint32_t want) { if (n != want) bad("a setting with a wrong length", uint32_t(id) << 16 | n); };
    switch (id) {
      case 0x02: size(12); break;
      case 0x0f: {
        size(56); countries++; if (p[52] != 1) bad("2.4 GHz wider than 20 MHz", p[52]);
        const bool british = p[0] == 'B' && p[1] == 'G'; if (!british && (p[0] != '0' || p[1] != '0')) bad("country", g16(p)); if (british && !nvram) bad("GB before the calibration data", 0);
        if (g16(p + 2) == 0) { const uint8_t *q = p + 4; if (q[0] != 81 || q[1] != 1 || q[3] != 1 || q[4] != 13 || q[8] != 115 || q[9] != 2 || q[10] != 4 || q[11] != 36 || q[12] != 4) bad("the plan", q[4]); if (british) gb = true; }
        else if (g16(p + 2) != 1 || p[4] != 81 || p[7] != 12 || p[8] != 2) bad("the listening part of the plan", p[8]);
        break; }
      case 0x49: {
        size(1472); limits++; if (p[7] != 1) bad("limits: version", p[7]);
        if (p[4]) { if (p[6] != 7 || p[3]) bad("limits: second", p[6]); break; }
        if (p[3] != 14 + 8 + 7 + 23 + 9) bad("limits: count", p[3]);
        for (uint32_t i = 0; i < p[3]; i++) { const uint8_t *q = p + 8 + 12 * i; for (int k = 1; k < 10; k++) { const int most = q[0] <= 50 ? 46 : q[0] <= 64 ? 40 : q[0] <= 144 ? 60 : 28; if (int8_t(q[k]) > most || int8_t(q[k]) < 20) bad("a limit", uint32_t(q[0]) << 8 | q[k]); } }
        break; }
      case 0x48: size(2048); nvram = true; if (memcmp(p + 4, own, 6)) bad("calibration data changed", 0); break;
      case 0x70: size(284); sensing = p[4] == 1 && p[8] == 4 && g16(p + 10) == 272 && p[12] == 3 && !memcmp(p + 16, "EdccaAciCtrl", 13) && p[48] == '1' && !memcmp(p + 12 + 68 + 4, "EdccaTh5gBw20", 14) && !memcmp(p + 12 + 68 + 36, "0xFFB1", 7); if (!sensing) bad("0x70", p[12]); break;
      case 0x11: size(12); if (p[0] || p[2] || p[3] != 1) bad("0x11", p[3]); if (p[1]) { if (!ready()) bad("a network before the limits", 0); if (memcmp(p + 4, own, 6)) bad("0x11: address", 0); if (!(p[10] == 4)) bad("0x11: group index stops the firmware", p[10]); } active = p[1]; break;
      case 0x0a: size(68); if ((p[0] | g16(p + 1) << 8) != 0xd) bad("filter", p[0]); break;
      case 0x03: {
        size(1188); if (!ready() || !active) bad("a scan too early", 0); if (p[2] || p[5]) bad("an active scan", p[2]); if (p[3] != 1 || p[4] || p[7] != 1 || p[158] != 4 || !p[159] || p[159] > 32) bad("scan", p[159]);
        for (uint32_t i = 0; i < p[159]; i++) { const uint8_t b = p[160 + 2 * i], c = p[161 + 2 * i]; if (b != (c <= 14 ? 1 : 2)) bad("scan: band", c); const uint32_t turn = scanTurn + 1; for (const Ap &a : every()) if (a.channel == c) in(100000 * (i + 1), [this, a, turn] { if (turn == scanTurn) beacon(a); }); }
        { std::vector<uint8_t> c; for (uint32_t i = 0; i < p[159]; i++) { c.push_back(p[161 + 2 * i]); if (!(c[i] >= 1 && c[i] <= 13) && !(c[i] >= 36 && c[i] <= 48 && !(c[i] & 3)) && !(c[i] >= 149 && c[i] <= 165 && c[i] % 4 == 1)) bad("listens on a channel that is not on the list", c[i]); } scans.push_back(c); }
        if (elsewhere && !stopping) bad("a second scan during a scan", 0); if (connected) { if (p[159] > 2) bad("away for too long", p[159]); if (backAt && homeFrames > 40 && now - backAt < 990000000ull) bad("away again too soon while frames go", homeFrames); if (now - backAt < 290000000ull && backAt) bad("away again at once", 0); }
        elsewhere = true; stopping = false; scanTurn++; const uint8_t number = p[0]; const uint32_t turn = scanTurn; if (!fault.scanHangs) in(100000 * (p[159] + 1u), [this, number, turn] { if (turn == scanTurn) over(number); });
        break; }
      case 0x1b: { size(4); stops++; if (fault.stopIgnored) break; const uint8_t number = p[0]; stopping = true; const uint32_t turn = ++scanTurn; in(2000, [this, number, turn] { if (turn == scanTurn) over(number); }); break; }
      case 0x12: size(116); if (p[0] || p[0x3a] != 4 || p[0x5a] != 4) bad("0x12", p[0x3a]); connected = !p[1]; encrypted = p[0x36] == 6; if (connected && (memcmp(p + 0x24, ap.bssid, 6) || p[3] != ap.ssid.size() || p[0x30] || p[0x44 + 2] != ap.channel || p[0x44 + 1] != (ap.channel > 14 ? 2 : 1) || p[0x44 + 4])) bad("0x12 connected", p[0x46]); break;
      case 0x13: size(168); if (p[0] || p[1] != 0x41 || p[0x36] != 5 || p[0x37] != 255 || memcmp(p + 2, ap.bssid, 6) || !g16(p + 0xe)) bad("0x13", p[0x36]); if (p[0x14] == 2 && g16(p + 8) != (fault.aid & 0x3fffu)) bad("0x13: number", g16(p + 8)); if (ap.channel > 14 && g16(p + 0xe) & 0x3f) bad("rates of the other band", g16(p + 0xe)); peerThere = true; peerState = p[0x14]; break;
      case 0x5b: size(40); if (p[0] != 1 || !p[5] || p[6] > 40 || (ap.channel >= 149 && p[6] > 28)) bad("0x5b", p[6]); break;
      case 0x1c: { size(24); if (p[2]) { held = false; break; } if (!ready()) bad("a channel before the limits", 0); if (p[3] != ap.channel || p[5] != (p[3] > 14 ? 2 : 1) || p[6]) bad("channel", p[3]); uint8_t e[24]; memcpy(e, p, 24); if (!fault.noGrant) in(5000, [this, e] { held = true; channel = e[3]; core.tell(0x10, e, 24); }); break; }
      case 0x1d: size(44); if (p[40] || p[0] != 15 || p[20] != 7 || p[30] != 3) bad("0x1d", p[0]); break;
      case 0x16: size(12); if (p[1] == 0 || g16(p + 4) != 100) bad("0x16", p[1]); break;
      case 0x05: size(4); if (p[1]) bad("power saving", p[1]); break;
      case 0x07: size(64); if (p[0] != 1 || memcmp(p + 4, ap.bssid, 6) || p[0xb] != 4 || p[0xd] != 16 || p[0xa]) bad("0x07", p[0xb]); if (p[2]) { if (!p[1] || p[0xc] || p[0xe] != 5) bad("pair key", p[0xe]); pair = true; } else { if (p[1] || !p[0xc] || (p[0xe] != 4 && p[0xe] != 6)) bad("group key", p[0xe]); if (!pair) bad("group key before the pair key", 0); group[p[0xc] & 3] = p[0xe]; } break;
      case 0x17: size(4); break;
      case 0x14: size(4); if (p[0]) bad("0x14", p[0]); peerThere = pair = false; break;
      default: bad("a setting nobody knows", id);
    }
  }
  void over(uint8_t number) { elsewhere = stopping = false; backAt = now; homeFrames = 0; uint8_t e[60] = { number }; core.tell(0x0d, e, 60); }
  // Whether a management frame was confirmed. With no free buffer the chip keeps it until there is one, as in free()
  void sent() { if (!core.hasPlace(1)) return in(300, [this] { sent(); }); uint8_t e[32] = { 10, uint8_t(fault.silent || fault.noAck) }; core.tell(0x0f, e, 32); }
  std::vector<Ap> every() const { auto v = others; v.push_back(ap); return v; }
  void sending(const char *what) { onAir++; if (elsewhere) bad("SENDS WHILE THE RADIO IS ON ANOTHER CHANNEL", 0); if (!ready()) bad("SENDS BEFORE THE LIMITS", 0); if (!active || (!held && !connected)) bad(what, channel); }

  void manage(const uint32_t *t, const uint8_t *f, uint32_t n) override
  {
    sending("a management frame without a channel");
    if ((t[1] & 0xff) != 5 || (t[1] >> 26) != 1 || (t[1] >> 24 & 3) != 2 || (t[1] >> 13 & 3) != 2 || !(t[1] >> 15 & 1) || (t[1] >> 8 & 31) != 12 || !(t[2] >> 31) || (t[2] & 15) != (f[0] >> 4u) || (t[0] >> 16 & 0x7f) != 16 || (t[0] >> 26 & 31) != 1) bad("words of a management frame", t[1]);
    if (t[6] >> 16 != (ap.channel > 14 ? 0x4bu : 0)) bad("rate of a management frame", t[6]);
    if (!peerThere || memcmp(f + 4, ap.bssid, 6) || memcmp(f + 10, own, 6) || memcmp(f + 16, ap.bssid, 6) || g16(f + 22) >> 4 != (t[3] >> 16 & 0xfff)) bad("addresses of a management frame", f[4]);
    sent();
    if (fault.silent || fault.silentFor-- > 0) return;
    if (f[0] == 0xb0) { auths++; if (n != 30 || f[24] || f[25] || f[26] != 1 || f[27] || f[28] || f[29]) bad("authentication", n); const uint8_t b[6] = { 0, 0, 2, 0, uint8_t(fault.authState), 0 }; reply(0xb0, b, 6); }
    else if (f[0] == 0) {
      assocs++; if (peerState != 1) bad("association in state", peerState); bool rsn = false, name = false; uint32_t at = 28;
      while (at + 2 <= n && at + 2 + f[at + 1] <= n) { const uint8_t *e = f + at; if (e[0] == 48) { static const uint8_t want[22] = { 48, 20, 1, 0, 0, 0xf, 0xac, 4, 1, 0, 0, 0xf, 0xac, 4, 1, 0, 0, 0xf, 0xac, 2, 0, 0 }; rsn = !memcmp(e, want, 22); } if (e[0] == 0) name = e[1] == ap.ssid.size() && !memcmp(e + 2, ap.ssid.data(), e[1]); at += 2u + e[1]; }
      if (at != n || !rsn || !name || !(f[24] & 1) || !(f[24] & 0x10)) bad("association request", at);
      const uint8_t b[10] = { 0x11, 0, uint8_t(fault.assocState), 0, uint8_t(fault.aid), uint8_t(fault.aid >> 8), 1, 2, 0x8c, 0x98 }; reply(0x10, b, 10);
      if (!fault.assocState) toStationEapol({ 2, 3, 0, 4, 1, 1, 1, 1 });
    } else if (f[0] == 0xc0) { deauths++; if (n != 26 || !g16(f + 24)) bad("deauthentication", n); } else bad("a management frame nobody expects", f[0]);
  }
  void data(const uint32_t *t, const uint8_t *f, uint32_t n, uint32_t token) override
  {
    homeFrames++; sending("data without a channel"); if (!connected || peerState != 2) bad("data before the association", peerState);
    const bool eapol = f[12] == 0x88 && f[13] == 0x8e;
    if ((t[1] & 0xff) != 5 || (t[1] >> 13 & 3) || (t[1] >> 24 & 3) || !(t[1] & 0x1000) || (t[0] >> 16 & 0x7f) != 10) bad("words of a data frame", t[1]);
    if (!!(t[3] & 2) != pair) bad("protection", t[3]); if (!eapol && (!pair || !encrypted)) bad("DATA WITHOUT A KEY", f[12]);
    if (memcmp(f + 6, own, 6)) bad("from another address", f[6]);
    fromStation.emplace_back(f, f + n); tokens.push_back(token); if (!holdTokens) in(300, [this, token] { free({ token }); });
  }
  void free(const std::vector<uint32_t> &t, bool words = false) { if (!core.hasPlace(1)) return in(300, [this, t, words] { free(t, words); }); Bytes b(8); b[2] = uint8_t(t.size()); b[6] = words; for (uint32_t v : t) { b.push_back(uint8_t(v)); b.push_back(uint8_t(v >> 8)); if (words) { b.push_back(0); b.push_back(0); } } put32(b, 0, 6u << 29 | uint32_t(t.size()) << 16 | uint32_t(b.size())); freed += uint32_t(t.size()); core.arrive(1, b.data(), uint32_t(b.size())); }
  static void put32(Bytes &b, size_t at, uint32_t v) { for (int i = 0; i < 4; i++) b[at + size_t(i)] = uint8_t(v >> 8 * i); }

  // As the hardware hands a frame over. number: the packet number, 0 none; w1, w2: more bits
  uint16_t sequence = 0;
  void hand(const Bytes &f, uint32_t w1 = 0, uint32_t w2 = 0, uint64_t number = 0, uint16_t control = 0, int signal = -50, bool asEvent = false, bool pad = true)
  {
    Bytes b(20); auto add = [&](size_t n) { const size_t at = b.size(); b.resize(at + n); return at; };
    size_t g = add(16); b[g] = uint8_t(control); b[g + 1] = uint8_t(control >> 8); b[g + 8] = uint8_t(sequence << 4); b[g + 9] = uint8_t(sequence >> 4); sequence = (sequence + 1) & 0xfff;
    uint32_t groups = 1u << 28 | 1u << 27; if (number) { groups |= 1u << 25; g = add(16); for (int i = 0; i < 6; i++) b[g + size_t(i)] = uint8_t(number >> 8 * i); }
    g = add(24); b[g + 12] = uint8_t(signal * 2 + 220); if (pad) { add(2); w1 |= 1u << 22; }
    b.insert(b.end(), f.begin(), f.end()); put32(b, 0, uint32_t(b.size()) | groups | (asEvent ? 7u << 29 | 1u << 16 : 2u << 29)); put32(b, 4, w1 | uint32_t(ap.channel) << 8); put32(b, 8, w2);
    core.arrive(asEvent ? 1 : 0, b.data(), uint32_t(b.size()));
  }
  void reply(uint8_t type, const uint8_t *body, uint32_t n) { Bytes f(24); f[0] = type; memcpy(&f[4], own, 6); memcpy(&f[10], ap.bssid, 6); memcpy(&f[16], ap.bssid, 6); f.insert(f.end(), body, body + n); in(1000, [this, f] { hand(f, 0, 0, 0, f[0], -50, f[0] == 0x10); }); }
  void beacon(const Ap &a)
  {
    Bytes f(36); f[0] = 0x80; memset(&f[4], 0xff, 6); memcpy(&f[10], a.bssid, 6); memcpy(&f[16], a.bssid, 6); f[32] = 100; f[34] = uint8_t(a.secure ? 0x11 : 1);
    auto e = [&](uint8_t id, Bytes b) { f.push_back(id); f.push_back(uint8_t(b.size())); f.insert(f.end(), b.begin(), b.end()); };
    e(0, a.ssid); e(1, a.channel > 14 ? Bytes{ 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c } : Bytes{ 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 }); if (a.channel <= 14) { e(3, { a.channel }); e(50, { 0x30, 0x48, 0x60, 0x6c }); } e(5, { 0, 3, 0, 0 });
    if (a.secure) e(48, { 1, 0, 0, 0xf, 0xac, 4, 1, 0, 0, 0xf, 0xac, 4, 1, 0, 0, 0xf, 0xac, uint8_t(a.psk ? 2 : 8), uint8_t(a.pmf ? 0xc0 : 0), 0 });
    if (a.ht) { Bytes h(26); h[0] = 0xef; h[1] = 9; h[2] = 0x17; h[3] = h[4] = 0xff; e(45, h); Bytes o(22); o[0] = a.channel; e(61, o); }
    if (a.qos) e(221, { 0, 0x50, 0xf2, 2, 1, 1, 0x80, 0, 3, 0xa4, 0, 0, 0x27, 0xa4, 0, 0, 0x42, 0x43, 0x5e, 0, 0x62, 0x32, 0x2f, 0 });
    hand(f, 0, 0, 0, 0x80, a.signal);
  }
  // Data in from the access point: as Ethernet (the chip has turned it) or as it was on the air
  void toStation(const Bytes &eth, bool turned, bool encrypted_, uint64_t number, uint32_t key = 0, uint32_t w2 = 0, uint16_t control = 0x4208)
  {
    if (turned) return hand(eth, 1u << 23 | key << 6 | (eth[0] & 1 ? 2u : 1u) << 1, (encrypted_ ? 4u << 12 : 0) | w2, number, control);
    Bytes f(26); f[0] = 0x88; f[1] = uint8_t(2 | (encrypted_ ? 0x40 : 0)); memcpy(&f[4], &eth[0], 6); memcpy(&f[10], ap.bssid, 6); memcpy(&f[16], &eth[6], 6); f[22] = uint8_t(sequence << 4); f[23] = uint8_t(sequence >> 4);
    const uint8_t snap[6] = { 0xaa, 0xaa, 3, 0, 0, 0 }; f.insert(f.end(), snap, snap + 6); f.insert(f.end(), eth.begin() + 12, eth.end()); hand(f, key << 6, (encrypted_ ? 4u << 12 : 0) | w2, number, 0x0288);
  }
  Bytes eth(const uint8_t *to, uint16_t type, const Bytes &body) const { Bytes f(14); memcpy(&f[0], to, 6); memcpy(&f[6], ap.bssid, 6); f[12] = uint8_t(type >> 8); f[13] = uint8_t(type); f.insert(f.end(), body.begin(), body.end()); return f; }
  void toStationEapol(const Bytes &pdu) { in(1100, [this, pdu] { toStation(eth(own, 0x888e, pdu), false, false, 0); }); }
};
}
#endif
