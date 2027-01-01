// SPDX-License-Identifier: BSD-2-Clause-Patent
// menu.cpp   drivers/T30WifiMenu.h, the requests of wifi80211/WifiApple80211.h and the real service t30wifid.h together, on a Mac, against the invented driver of userland/t30wifi/test.cpp and
// an invented airportd. Nothing here says anything about Apple's airportd: what it does in truth is only seen on the tablet.
//   menu rules | menu days SEED N
#define main serviceTestMain
#include "test.cpp"
#undef main
#include "T30WifiMenu.h"
#include <atomic>
#include <mutex>
#include <thread>
using namespace t30menu; namespace ap = sm8750wifi::a80211;

struct HostSys {
  std::mutex m; bool held = false; std::atomic<uint64_t> t { 1000 }; std::function<void(uint32_t)> onSleep;
  void lock() { m.lock(); held = true; }
  void unlock() { held = false; m.unlock(); }
  uint64_t now() { return t; }
  void sleep(uint32_t ms) { if (held) fail("sleeps with the lock", __LINE__); t += ms; if (onSleep) onSleep(ms); }
};
using M = Menu<HostSys>;
static sm8750_wifi_profile want(const std::string &name, const std::string &psk = "not-a-real-one")
{
  sm8750_wifi_profile p = {}; p.magic = SM8750_WIFI_PROFILE_MAGIC; p.version = SM8750_WIFI_PROFILE_VERSION; p.security = Sm8750WifiSecWpa2Psk;
  p.ssid_len = uint8_t(name.size()); memcpy(p.ssid, name.data(), std::min<size_t>(name.size(), 32)); p.psk_len = uint8_t(psk.size()); memcpy(p.psk, psk.data(), std::min<size_t>(psk.size(), 64)); return p;
}
static struct sm8750_wifi_assoc_snapshot shot(M &m) { struct sm8750_wifi_assoc_snapshot s; m.snapshot(s); return s; }
static Link linkOf(uint32_t state, uint32_t gen, const std::string &name = "test") { Link l; l.state = state; l.generation = gen; l.signal = -50; l.rate = 72; l.network.ssidLength = uint8_t(name.size()); memcpy(l.network.ssid, name.data(), name.size()); l.network.channel = 36; l.network.freq = 5180; return l; }
static bool holds(const void *p, size_t n, const char *s) { return memmem(p, n, s, strlen(s)) != nullptr; }

static void units()
{
  uint8_t name[32]; uint32_t n = 0, ticket = 0;
  { group = "mode"; HostSys s; M m(s); CHECK(m.setMode(3, 2) == EINVAL); CHECK(m.setMode(0x22, 2) == EINVAL); CHECK(m.setMode(2, 1) == EPERM); CHECK(m.setMode(1, 1) == 0); CHECK(m.setMode(0, 0) == 0); CHECK(m.setMode(0x12, 2) == 0); CHECK(!m.said().power); CHECK(m.setMode(2, 2) == 0); CHECK(m.said().power);
    m.isPublished(); CHECK(m.setMode(0, 2) == EBUSY); CHECK(m.setMode(1, 2) == 0); CHECK(m.setMode(2, 2) == 0); CHECK(m.modeNow() == 2);
    HostSys s2; M p(s2); p.isPublished(); CHECK(p.setMode(1, 2) == EBUSY); CHECK(p.setMode(0, 2) == 0); }
  { group = "watch"; HostSys s; M m(s); m.setMode(1, 2); m.isPublished(); m.radioIs(true, false); CHECK(m.join(want("test")) == EPERM); CHECK(m.control(SM8750_WIFI_USER_OFF) == EPERM); CHECK(m.control(SM8750_WIFI_USER_LEAVE) == EPERM); CHECK(m.control(SM8750_WIFI_USER_ON) == 0); CHECK(!strcmp(m.said().want, "-")); CHECK(!m.refuses(6)); CHECK(!m.staysReady());
    uint32_t k; CHECK(m.scan(k) == 0); int how; uint32_t p; CHECK(m.scansDone(&how, &p) == k && how == EBUSY); m.linkIs(linkOf(1, 1)); m.linkIs(linkOf(2, 1)); auto a = shot(m); CHECK(a.associated && a.authorized && a.power && a.associate_result == 1 && a.rssi_dbm == -50 && a.ssid_length == 4 && !a.user_stop); m.linkIs(linkOf(0, 1)); a = shot(m); CHECK(!a.associated && !a.ssid_length && a.associate_result == 2); }
  { group = "join"; HostSys s; M m(s); m.setMode(2, 2); m.isPublished(); m.radioIs(true, false);
    for (const std::string &x : { std::string("test"), std::string("a\nb\r\"=\\"), std::string("\0\1\xff", 3), std::string(32, '\n'), std::string("psk=x\nssid=y") }) {
      CHECK(m.join(want(x)) == 0); CHECK(shot(m).associate_result == 0); CHECK(!strcmp(m.said().want, "join")); CHECK(m.take(name, n, ticket)); CHECK(n == x.size() && !memcmp(name, x.data(), n)); CHECK(!m.take(name, n, ticket));
      static uint32_t gen = 10; gen++; m.linkIs(linkOf(1, gen, x)); sm8750_wifi_8021x_profile p; CHECK(!m.profileFor(gen + 1, p)); CHECK(m.profileFor(gen, p) && p.generation == gen && p.ssid_len == x.size() && !memcmp(p.ssid, x.data(), x.size()) && p.psk_len == 14 && !memcmp(p.psk, "not-a-real-one", 14));
      CHECK(shot(m).associate_result == 0 && !shot(m).authorized); m.linkIs(linkOf(2, gen, x)); CHECK(shot(m).associate_result == 1); CHECK(m.profileFor(gen, p)); m.linkIs(linkOf(0, gen)); CHECK(!m.profileFor(gen, p)); CHECK(!holds(&m, sizeof m, "not-a-real-one")); CHECK(shot(m).associate_result == 2); }
    CHECK(m.said().joins == 5 && m.said().asks == 5);
    // passwords and names that must be refused, and nothing is asked for then
    CHECK(m.join(want("test", "short")) == EINVAL); CHECK(m.join(want("test", std::string(64, 'g'))) == EINVAL); CHECK(m.join(want("test", "with\nbreak--")) == EINVAL); CHECK(m.join(want("")) == EINVAL); CHECK(m.join(want("test", std::string(64, 'a'))) == 0); CHECK(m.join(want("test", std::string(63, '~'))) == 0);
    { auto p = want("test"); p.ssid_len = 33; CHECK(m.join(p) == EINVAL); p = want("test", ""); p.security = Sm8750WifiSecOpen; CHECK(m.join(p) == EOPNOTSUPP); p = want("test"); p.security = Sm8750WifiSecSae; CHECK(m.join(p) == EOPNOTSUPP); p = want("test", ""); p.security = Sm8750WifiSecWpa2Enterprise; CHECK(m.join(p) == EOPNOTSUPP); p = want("test"); p.magic++; CHECK(m.join(p) == EINVAL); } }
  { group = "answers"; HostSys s; M m(s); m.setMode(2, 2); m.isPublished(); m.radioIs(true, false);
    m.join(want("a")); m.take(name, n, ticket); m.joinFailed(ticket, true); CHECK(shot(m).associate_result == 9); CHECK(!holds(&m, sizeof m, "not-a-real-one")); m.join(want("a")); m.take(name, n, ticket); m.joinFailed(ticket, false); CHECK(shot(m).associate_result == 2);
    // a second wish while the first is at work: the end of the first says nothing about the second
    m.join(want("a")); m.take(name, n, ticket); const uint32_t old = ticket; m.join(want("bb")); m.joinFailed(old, true); CHECK(shot(m).associate_result == 0); CHECK(m.take(name, n, ticket) && n == 2);
    m.giveBack(old); CHECK(!m.take(name, n, ticket)); m.giveBack(ticket); CHECK(m.take(name, n, ticket)); m.joinFailed(old, true); CHECK(shot(m).associate_result == 0);
    // the first gets through after all: its password is gone, the second is still to be done, and what is joined is not shown
    m.join(want("a", "first-password")); m.take(name, n, ticket); m.join(want("bb")); m.commandBegins(); m.linkIs(linkOf(1, 5, "a")); sm8750_wifi_8021x_profile p; CHECK(!m.profileFor(5, p)); CHECK(!shot(m).associated && shot(m).user_stop); CHECK(!strcmp(m.said().want, "leave")); m.linkIs(linkOf(0, 5)); m.commandEnds(); CHECK(!strcmp(m.said().want, "join")); CHECK(m.take(name, n, ticket) && n == 2); CHECK(!holds(&m, sizeof m, "first-password"));
    // nobody carries it out
    m.joinFailed(ticket, false); m.join(want("a")); s.t += kJoinTime + 1; CHECK(!m.take(name, n, ticket)); CHECK(shot(m).associate_result == 9 && !holds(&m, sizeof m, "not-a-real-one")); }
  { group = "leave and off"; HostSys s; M m(s); m.setMode(2, 2); m.isPublished(); m.radioIs(true, false); m.join(want("a")); m.take(name, n, ticket); m.linkIs(linkOf(1, 1)); m.linkIs(linkOf(2, 1)); CHECK(m.control(SM8750_WIFI_USER_LEAVE) == 0); CHECK(shot(m).user_stop && !shot(m).associated && shot(m).associate_result != 1); CHECK(!strcmp(m.said().want, "leave")); m.commandBegins(); m.commandEnds(); CHECK(!strcmp(m.said().want, "leave")); m.linkIs(linkOf(0, 1)); CHECK(!strcmp(m.said().want, "stay"));
    m.join(want("a")); CHECK(m.control(77) == EINVAL); const uint64_t before = s.t; CHECK(m.control(SM8750_WIFI_USER_OFF) == 0); CHECK(s.t - before >= kOffTime && s.t - before < kOffTime + 100); CHECK(!strcmp(m.said().want, "off")); CHECK(!holds(&m, sizeof m, "not-a-real-one")); CHECK(m.refuses(6) && m.refuses(10) && m.refuses(3) && !m.refuses(0) && !m.refuses(7) && !m.refuses(9)); CHECK(m.join(want("a")) == ENXIO); uint32_t k; CHECK(m.scan(k) == ENXIO); CHECK(!shot(m).power && !m.radioUsable() && !m.staysReady());
    m.control(SM8750_WIFI_USER_ON); CHECK(m.said().powers == 1); m.control(SM8750_WIFI_USER_ON); CHECK(m.said().powers == 1); int turns = 0; s.onSleep = [&](uint32_t) { if (++turns == 3) m.radioIs(false, true); }; const uint64_t t0 = s.t; m.control(SM8750_WIFI_USER_OFF); CHECK(s.t - t0 < 100); }
  { group = "scan"; HostSys s; M m(s); m.setMode(2, 2); m.isPublished(); uint32_t a, b, p; int how; CHECK(m.scan(a) == ENXIO); m.radioIs(true, false); CHECK(m.scan(a) == 0); CHECK(!strcmp(m.said().want, "scan")); const uint32_t at = m.scanSerial(); m.scan(b); const auto fill = [](uint32_t i, Bss &x) { x = {}; x.ssidLength = 1; x.ssid[0] = uint8_t(i); };
    m.listIs(at, true, 70, fill); CHECK(m.scansDone(&how, &p) == a && how == 0 && p == 1); CHECK(!strcmp(m.said().want, "scan")); static ap::ScanSnapshot l; m.copyList(l); CHECK(l.count == 64 && l.bss[63].ssid[0] == 63); m.listIs(m.scanSerial(), false, 0, fill); CHECK(m.scansDone(&how, &p) == b && how == EIO && p == 1); m.copyList(l); CHECK(l.count == 64);
    s.t += kFresh; m.scan(a); s.t += kScanTime + 1; CHECK(m.scansDone(&how, &p) == a && how == EIO); m.scan(a); m.radioIs(false, true); CHECK(m.scansDone(&how, &p) == a && how == ENXIO); m.radioIs(true, false); m.linkIs(linkOf(1, 1)); m.scan(a); CHECK(m.scansDone(&how, &p) == a && how == EBUSY); }
  { group = "channels"; HostSys s; M m(s); m.setMode(2, 2); m.isPublished(); m.radioIs(true, false); uint32_t a, b, c, d, set = 0, p; int how; const uint32_t two = 0x1fff, five = kAll & ~two; const auto old = [](uint32_t, Bss &x) { x = {}; x.ssidLength = 1; x.ageMs = 100; }; static ap::ScanSnapshot l;
    m.scan(a, two); CHECK(m.takeScan(set) == a && set == two); m.scan(b, five); m.listIs(a, true, 1, old, two); CHECK(m.scansDone(&how, &p) == a && !how); CHECK(!strcmp(m.said().want, "scan")); CHECK(m.takeScan(set) == b && set == five); m.listIs(b, true, 1, old, five); CHECK(m.scansDone(&how, &p) == b); CHECK(!strcmp(m.said().want, "-"));
    // the hidden names of the menu, right after: at once, and the list says how old it is
    s.t += 3000; m.scan(c, 0, true); CHECK(m.scansDone(&how, &p) == c && !how && p == 2); m.copyList(l); CHECK(l.bss[0].ageMs == 3100); m.scan(c, two); CHECK(m.scansDone(&how, &p) == b + 1 && !strcmp(m.said().want, "scan")); m.scan(d, 0, true); CHECK(m.scansDone(&how, &p) == b + 1); CHECK(m.takeScan(set) == d && (set & two) == two); m.listIs(d, true, 1, old, set); CHECK(m.scansDone(&how, &p) == d);
    CHECK(m.takeScan(set) == d && set == kAll);      // nobody asks: all
    // connected: only with the switch; then a list younger than ten seconds is enough
    m.linkIs(linkOf(1, 1)); m.linkIs(linkOf(2, 1)); s.t += 60000; m.scan(a, two); CHECK(m.scansDone(&how, &p) == a && how == EBUSY); m.copyList(l); CHECK(!l.bss[0].ageMs); CHECK(!m.takeLook(b, set)); m.mayLook(true); CHECK(!m.takeLook(b, set)); m.scan(a, five); CHECK(m.takeLook(b, set) && b == a && set == five); m.listIs(b, true, 1, old, five); CHECK(m.scansDone(&how, &p) == a && !how); s.t += 9000; m.scan(a, five); CHECK(m.scansDone(&how, &p) == a && !how && !m.takeLook(b, set)); m.copyList(l); CHECK(l.bss[0].ageMs == 9100); s.t += 2000; m.scan(a, five); CHECK(m.takeLook(b, set)); s.t += 17000; CHECK(int32_t(m.scansDone(&how, &p) - a) < 0); s.t += 1500; CHECK(m.scansDone(&how, &p) == a && how == EIO); m.scan(a, five); CHECK(m.takeLook(b, set));      // beside a connection with traffic a round takes up to 14 s
    m.linkIs(linkOf(0, 1)); CHECK(!strcmp(m.said().want, "scan") && m.takeScan(set) == a && set == kAll); m.radioIs(false, true); CHECK(m.scansDone(&how, &p) == a && how == ENXIO); }
  { group = "two hands"; HostSys s; M m(s); m.setMode(2, 2); m.isPublished(); m.radioIs(true, false); std::atomic<bool> stop { false }; std::atomic<uint32_t> torn { 0 }; std::vector<std::thread> t;      // for the thread sanitizer: everything at once
    t.emplace_back([&] { while (!stop) { m.join(want(std::string(1 + rand() % 32, 'x'))); m.control(SM8750_WIFI_USER_LEAVE); uint32_t k; m.scan(k); } });
    t.emplace_back([&] { static ap::ScanSnapshot l; while (!stop) { auto x = shot(m); if (x.ssid_length && x.ssid[0] != x.ssid[x.ssid_length - 1]) torn++; m.copyList(l); m.said(); } });
    for (uint32_t g = 1; g < 20000; g++) { uint8_t nm[32]; uint32_t b, k; if (m.take(nm, b, k)) { for (uint32_t i = 0; i < b; i++) if (nm[i] != 'x') torn++; m.linkIs(linkOf(1, g, std::string(b, 'y'))); sm8750_wifi_8021x_profile p; m.profileFor(g, p); m.linkIs(linkOf(2, g, std::string(b, 'y'))); m.linkIs(linkOf(0, g)); } }
    stop = true; for (auto &x : t) x.join(); CHECK(!torn); }
}

// Apple80211's requests as bytes, up to the driver's boundary: what airportd would send (upstream's captured layout of 27.3), then the wish in the menu.
struct Bytes80211 {
  static constexpr uint64_t base = 0x16f000000ull; std::vector<uint8_t> mem = std::vector<uint8_t>(8192); std::vector<uint8_t> scratch = std::vector<uint8_t>(ap::kScratchBytes); ap::State st; uint32_t gone = ~0u;      // gone: the client's memory ends here
  static int in(void *c, uint64_t from, void *to, uint32_t n) { auto &u = *static_cast<Bytes80211 *>(c); if (from < base || from + n > base + std::min<uint64_t>(u.mem.size(), u.gone)) return EFAULT; memcpy(to, &u.mem[from - base], n); return 0; }
  static int out(void *c, const void *from, uint64_t to, uint32_t n) { auto &u = *static_cast<Bytes80211 *>(c); if (to < base || to + n > base + std::min<uint64_t>(u.mem.size(), u.gone)) return EFAULT; memcpy(&u.mem[to - base], from, n); return 0; }
  ap::Answer ask(bool set, int32_t type, uint32_t length) { ap::Req r = {}; strcpy(r.name, "en1"); r.type = type; r.length = length; r.data = base; const ap::UserIo io = { this, in, out }; static const ap::Identity id = { "v", "h", "d" }; return ap::handle(st, id, set, r, io, scratch.data(), nullptr); }
  ap::Answer join(const std::string &name, const std::string &psk, uint32_t flags = 8, uint32_t cipher = 10)
  {
    std::fill(mem.begin(), mem.end(), 0); auto u32 = [&](uint32_t at, uint32_t v) { memcpy(&mem[at], &v, 4); }; u32(0, 1); u32(8, 1); u32(0xc, flags); u32(0x10, uint32_t(name.size())); memcpy(&mem[0x14], name.data(), std::min<size_t>(name.size(), 32));
    if (psk.size()) { u32(0x3c, 1); u32(0x40, uint32_t(psk.size())); u32(0x44, cipher); memcpy(&mem[0x4c], psk.data(), std::min<size_t>(psk.size(), 64)); }
    return ask(true, 20, 656);
  }
};
static void requests()
{
  group = "requests"; HostSys s; M m(s); m.setMode(2, 2); m.isPublished(); m.radioIs(true, false); Bytes80211 b; uint8_t name[32]; uint32_t n, k;
  for (const std::string &x : { std::string("net"), std::string("line\nbreak"), std::string("\0zero", 5), std::string(32, '\xff') }) { auto a = b.join(x, "a password~!"); CHECK(!a.error && a.associationProfile); CHECK(m.join(a.associationProfileData) == 0); CHECK(m.take(name, n, k) && std::string(reinterpret_cast<char *>(name), n) == x); m.joinFailed(k, false); }
  { std::string raw(32, 0); for (int i = 0; i < 32; i++) raw[size_t(i)] = char(i * 9); auto a = b.join("net", raw, 8, 6); CHECK(a.associationProfile && a.associationProfileData.psk_len == 64 && m.join(a.associationProfileData) == 0); }
  { const ap::Caller nobody, root { false, false, true }, entitled { false, true, false }, kernel { true, false, false };      // who may read what
    int open = 0; for (int32_t type = 0; type < 1000; type++) { const bool where = type == ap::kSsid || type == ap::kBssid || type == ap::kScanResult || type == ap::kCurrentNetwork || type == ap::kCipherKey || type == ap::kPmkCache || type == ap::kCurPmk;
      CHECK(ap::mayRequest(nobody, false, type) == (where ? EACCES : 0)); open += !ap::mayRequest(nobody, false, type); CHECK(!ap::mayRequest(root, false, type) && !ap::mayRequest(entitled, false, type) && !ap::mayRequest(kernel, false, type)); CHECK(ap::mayRequest(nobody, true, type) == EACCES); }
    // and the other way round: with a network joined and one in the list, no get that is open to everybody has a name or an address in its answer
    static const uint8_t mark[6] = { 0x02, 0xd1, 0xd2, 0xd3, 0xd4, 0xd5 }; int hidden = 0;
    for (int32_t type = 0; type < 1000; type++) for (uint32_t length : { 6u, 32u, 64u, 2280u, 8000u }) { Bytes80211 g; ap::reset(g.st); g.st.power = true; auto &x = g.st.association; x.associated = true; x.authorized = true; x.authType = 8; x.ssidLength = 7; memcpy(x.ssid, "MARKNET", 7); memcpy(x.bssid, mark, 6); memcpy(g.st.mac, mark, 6);
        g.st.scan.count = 1; g.st.scan.bss[0].ssidLength = 7; memcpy(g.st.scan.bss[0].ssid, "MARKNET", 7); memcpy(g.st.scan.bss[0].bssid, mark, 6); g.ask(false, type, length); const bool seen = holds(g.mem.data(), g.mem.size(), "MARKNET") || memmem(g.mem.data(), g.mem.size(), mark, 6);
        if (seen) hidden++; if (seen && !ap::mayRequest(nobody, false, type)) { printf("  get %d shows a name or an address to everybody\n", type); CHECK(false); } }
    CHECK(hidden >= 4 && open == 993); }
  CHECK(!b.join("", "a password").associationProfile); CHECK(!b.join(std::string(33, 'x'), "a password").associationProfile); CHECK(!b.join("net", "short").associationProfile); CHECK(!b.join("net", std::string(65, 'x')).associationProfile); CHECK(!b.join("net", "tab\tinside").associationProfile);
  { auto a = b.join("net", "a password", 0x1000); CHECK(a.associationProfile && m.join(a.associationProfileData) == EOPNOTSUPP); a = b.join("net", "", 0); CHECK(a.associationProfile && m.join(a.associationProfileData) == EOPNOTSUPP); }
  for (uint32_t end = 0; end < 656; end += 7) { b.gone = end; auto a = b.join("net", "a password"); CHECK(a.error && !a.associationProfile); } b.gone = ~0u;      // the client went away in the middle
  // the channels of a scan, as Apple's framework writes them; anything odd means all
  for (int multi = 0; multi < 2; multi++) { const uint32_t at = multi ? 0x210 : 0x44, len = multi ? 5352 : 5528; auto u32 = [&](uint32_t o, uint32_t v) { memcpy(&b.mem[o], &v, 4); };
    auto read = [&](std::vector<std::pair<uint32_t, uint32_t>> ch, uint32_t length, uint32_t version = 1) { std::fill(b.mem.begin(), b.mem.end(), 0); u32(0, 1); u32(at, uint32_t(ch.size())); for (size_t i = 0; i < ch.size(); i++) { u32(at + 4 + 12 * uint32_t(i), version); u32(at + 8 + 12 * uint32_t(i), ch[i].first); u32(at + 12 + 12 * uint32_t(i), ch[i].second); } ap::Req r = {}; r.type = multi ? ap::kScanReqMultiple : ap::kScanReq; r.length = length; r.data = b.base; const ap::UserIo io = { &b, Bytes80211::in, Bytes80211::out }; ap::ScanAsk k; ap::scanReqInfo(r, io, k, b.scratch.data()); return k; };
    std::vector<std::pair<uint32_t, uint32_t>> two, five, six = { { 1, 0x2002 }, { 37, 0x2002 } }; for (uint32_t i = 1; i <= 13; i++) two.push_back({ i, 10 }); for (uint32_t i : { 36, 40, 44, 48, 52, 100, 149, 153, 157, 161, 165 }) five.push_back({ i, 0x12 });
    auto k = read(two, len); CHECK(k.channels == 0x1fff && !k.elsewhere); k = read(five, len); CHECK(k.channels == 0x3fe000 && !k.elsewhere); k = read(six, len); CHECK(!k.channels && k.elsewhere); k = read({}, len); CHECK(!k.channels && !k.elsewhere); k = read({ { 6, 0 } }, len); CHECK(k.channels == 32);
    k = read(two, len, 7); CHECK(!k.channels && !k.elsewhere); k = read({ { 6, 8 }, { 0, 8 } }, len); CHECK(!k.channels && !k.elsewhere); k = read(two, at + 4 + 12 * 12); CHECK(!k.channels && !k.elsewhere); k = read(std::vector<std::pair<uint32_t, uint32_t>>(401, { 6, 8 }), len + 100); CHECK(!k.channels && !k.elsewhere); k = read(std::vector<std::pair<uint32_t, uint32_t>>(400, { 6, 8 }), len); CHECK(k.channels == 32); b.gone = at + 8; k = read(two, len); CHECK(!k.channels && !k.elsewhere); b.gone = ~0u; }
  for (uint32_t i = 0; i < ap::kChannelCount; i++) CHECK(ap::kChannelFreqs[i] == (i < 13 ? 2412 + 5 * i : i < 17 ? 5180 + 20 * (i - 13) : 5745 + 20 * (i - 17)));
  World w; w.seed = 77; for (int i = 0; i < 300000; i++) { for (auto &x : b.mem) { if (w.one(3)) x = uint8_t(w.chance()); } const bool set = w.one(2); const int32_t type = int32_t(w.in(0, 420)); b.gone = w.one(8) ? uint32_t(w.in(0, 900)) : ~0u; auto a = b.ask(set, type, w.one(4) ? uint32_t(w.in(0, 8192)) : uint32_t(w.in(0, 700))); if (a.associationProfile) m.join(a.associationProfileData); checks++; ap::reset(b.st); if (i % 100) i += 9; }
}

// ---- the service, the menu and the driver together ----
struct Tablet : Case {
  HostSys hs; std::unique_ptr<M> menu; int wish = 2, menuTrying = 0; uint32_t files = 0, kicks = 0, nine = 0, ten = 0, six = 0, badSix = 0; bool airportd = true; std::string joined, there = "home"; uint64_t adoptAt = 0; bool freezeAt9 = false; int freezeAt3 = 0; bool panicOnce = false, panicSoon = false;
  explicit Tablet(const char *name, int w = 2) : Case(name) { wish = w; menu = std::make_unique<M>(hs); anew(); before = [this](int c) { if (c == 3 && freezeAt3) { freezeAt3--; throw Froze(); } }; }
  static Tablet &of(void *p) { World &x = World::w(p); return static_cast<Tablet &>(static_cast<Case &>(x)); }
  // macOS goes down hard 20 s after the connection
  void goPanic(uint64_t ms) { panicOnce = true; go(ms); }
  void see()      // what T30Conn::publish and Host::linkIs tell the menu
  {
    if (panicSoon && st == T30W_R_CONNECTED) { panicSoon = panicOnce = false; panicAt = t + 20000; }
    hs.t = t; const uint32_t state = st == T30W_R_CONNECTED ? 2 : st == T30W_R_ASSOCIATED ? 1 : 0;
    menu->radioIs(st >= T30W_R_READY, st == T30W_R_OFF); menu->linkIs(state ? linkOf(state, uint32_t(gen), joined) : linkOf(0, uint32_t(gen)));
    if (airportd && adoptAt && t >= adoptAt) menu->isAdopted();
  }
  t30w_sys all()
  {
    t30w_sys y = sys();
    y.command = [](void *p, int c) -> int {
      Tablet &a = of(p); a.see(); M &m = *a.menu; if (m.refuses(c)) return ECANCELED;
      if (c == 9) { a.nine++; if (a.menuTrying != a.boot) fail("9 without the guard", __LINE__); if (a.freezeAt9) throw Froze(); m.isPublished(); a.adoptAt = a.t + 3000; return 0; }
      if (c == 8 && a.st == T30W_R_READY && m.staysReady()) { a.offAt = a.t + uint64_t(a.mins) * 60000; a.count[8]++; return 0; }
      if (c == 6 && m.modeNow() == 2 && m.said().asks) a.badSix++;
      m.commandBegins(); uint8_t nm[32]; uint32_t n = 0, k = 0, asked = m.scanSerial(); int e;
      if (c == 10) { a.ten++; if (a.st != T30W_R_READY) e = EPERM; else if (!m.take(nm, n, k)) e = ECANCELED; else { const std::string x(reinterpret_cast<char *>(nm), n); const bool net = a.network, stored = a.stored; a.network = net && x == a.there; a.stored = true; a.joined = x; e = a.World::command(6); a.network = net; a.stored = stored; if (e) m.joinFailed(k, e == ENETUNREACH); } }
      else { if (c == 6) a.six++, a.joined = "home"; e = a.World::command(c); }
      if (a.panicOnce && a.st == T30W_R_ASSOCIATED) a.panicSoon = true;
      a.hs.t = a.t; if (c == 5 || c == 6 || c == 10) m.listIs(asked, !e || a.st == T30W_R_READY, 1, [](uint32_t, Bss &b) { b = {}; });
      a.see(); m.commandEnds(); return e; };
    y.menu = [](void *p, char *to, size_t n) { Tablet &a = of(p); a.see(); const auto s = a.menu->said(); snprintf(to, n, "v1 mode=%u net=%u power=%u air=%u powers=%u asks=%u joins=%u want=%s", s.mode, s.published, s.power, s.adopted, s.powers, s.asks, s.joins, s.want); return true; };
    y.menuWish = [](void *p) { return of(p).wish; }; y.menuSet = [](void *p, int v) { return of(p).menu->setMode(uint32_t(v), 2); };
    y.menuGuard = [](void *p) { Tablet &a = of(p); return !a.menuTrying ? 0 : a.menuTrying == a.boot ? 1 : 2; }; y.menuSame = [](void *p) { Tablet &a = of(p); return a.menuTrying && a.menuTrying == a.trying && a.trying != a.boot; }; y.menuGuardSet = [](void *p) { Tablet &a = of(p); a.menuTrying = a.boot; return true; }; y.menuGuardClear = [](void *p) { of(p).menuTrying = 0; };
    y.menuFlags = [](void *p) { return of(p).files; }; y.menuFlag = [](void *p, uint32_t f, bool on) { Tablet &a = of(p); a.files = on ? a.files | f : a.files & ~f; }; y.menuKick = [](void *p) { Tablet &a = of(p); a.kicks++; a.airportd = true; a.adoptAt = a.t + 1000; };
    return y;
  }
  void anew() { t30w_sys y = all(); t30w_init(&s, &y, 120000); }
  void boots() { hard(); menu = std::make_unique<M>(hs); adoptAt = 0; hs.t = t; anew(); }
  void restartAll() { t30w_end(&s, false); boots(); }
  bool open(const std::string &x) { return until([&] { see(); return st == T30W_R_CONNECTED && joined == x; }, 60000); }
  bool power(bool on) { see(); return !menu->control(on ? SM8750_WIFI_USER_ON : SM8750_WIFI_USER_OFF); }
};
static void together()
{
  { Tablet c("plain", 0); CHECK(c.connect()); CHECK(c.order() == "11 2 3 4 5 6 "); CHECK(!c.nine && !c.menuTrying && !c.told.menu); }
  { Tablet c("look only", 1); CHECK(c.connect()); CHECK(c.nine == 1 && c.told.menu == 1 && c.menuTrying == 1); c.go(5000); CHECK(c.told.adopted && !c.kicks); c.see(); CHECK(c.menu->join(want("home")) == EPERM); c.go(900000); CHECK(c.menuTrying == c.boot); c.end(3); CHECK(c.connect()); CHECK(c.times(6).size() == 2); CHECK(!c.files);
    c.wish = 2; c.go(2000); CHECK(c.told.menu == 2 && c.st == T30W_R_CONNECTED); c.wish = 0; c.go(5000); CHECK(c.told.menu == 2); c.restartAll(); CHECK(c.connect()); CHECK(!c.told.menu); }
  { Tablet c("macOS joins"); CHECK(c.connect()); c.go(3000); c.there = "other\nnet"; c.see(); CHECK(!c.menu->join(want("other\nnet"))); CHECK(c.open("other\nnet")); CHECK(c.ten == 1 && c.count[7] == 1); c.go(1000); CHECK(c.files == T30W_F_OWNER); CHECK(shot(*c.menu).associate_result == 1);
    c.menu->control(SM8750_WIFI_USER_LEAVE); c.go(2000); CHECK(c.st == T30W_R_READY && c.state(T30W_IDLE)); c.go(3600000); CHECK(c.st == T30W_R_READY && c.count[3] == 1); CHECK(c.badSix == 0 && c.six == 1);      // the radio stays on for the menu, and nobody joins behind macOS's back
    c.see(); uint32_t k; c.menu->scan(k); c.go(6000); CHECK(c.menu->scansDone(nullptr, nullptr) == k); CHECK(!c.menu->join(want("not there"))); c.go(8000); CHECK(shot(*c.menu).associate_result == 9 && c.st == T30W_R_READY);
    c.menu->join(want("other\nnet")); CHECK(c.open("other\nnet")); c.power(false); c.go(1500); CHECK(c.st == T30W_R_OFF && c.files == 3 && c.state(T30W_OFF)); c.go(3600000); CHECK(c.st == T30W_R_OFF);
    c.restartAll(); c.go(400000); CHECK(c.st == T30W_R_OFF && !c.menu->said().power && c.told.menu == 2); c.power(true); CHECK(c.until([&] { return c.st == T30W_R_READY; }, 30000)); c.go(1000); CHECK(c.files == T30W_F_OWNER); c.go(900000); CHECK(c.six == 1 && c.st == T30W_R_READY); }
  { Tablet c("a wrong password in the menu"); CHECK(c.connect()); c.go(3000); c.rightPassword = false; c.see(); c.menu->join(want("home", "wrong-password")); c.go(20000); CHECK(c.st == T30W_R_READY && shot(*c.menu).associate_result == 2 && !holds(c.menu.get(), sizeof(M), "wrong-password")); c.go(3000); CHECK(!(c.files & T30W_F_OWNER)); }
  { Tablet c("airportd is asleep"); c.airportd = false; CHECK(c.connect()); c.go(60000); CHECK(c.kicks == 1 && c.told.adopted); }
  { Tablet c("macOS is the owner, but airportd is not there"); c.airportd = false; c.files = T30W_F_OWNER; auto y = c.all(); y.menuKick = [](void *p) { Tablet::of(p).kicks++; }; t30w_init(&c.s, &y, 120000); c.go(200000); CHECK(c.st == T30W_R_READY); CHECK(c.connect()); CHECK(c.kicks == 1); }
  { Tablet c("the guard"); c.freezeAt9 = true; bool froze = false; try { c.go(200000); } catch (Froze &) { froze = true; } CHECK(froze && c.sent.empty()); c.freezeAt9 = false; c.boots(); CHECK(c.connect()); CHECK(c.nine == 1 && !c.told.menu && c.menuTrying == 1); c.restartAll(); CHECK(c.connect()); CHECK(c.nine == 1); c.menuTrying = 0; c.restartAll(); CHECK(c.connect()); CHECK(c.nine == 2 && c.told.menu == 2); }
  // the radio and the interface are both new when macOS goes down: once at 3, once 20 s after connecting. The next start has Ethernet and Wi-Fi works; and it stays so
  for (int kind = 0; kind < 2; kind++) for (int wish = 1; wish <= 2; wish++) { Tablet c(kind ? "panic after connecting" : "freeze at 3", wish); bool froze = false; c.freezeAt3 = !kind; try { if (kind) c.goPanic(400000); else c.go(400000); } catch (Froze &) { froze = true; } CHECK(froze && c.trying == 1 && c.menuTrying == 1);
    c.boots(); CHECK(c.connect()); CHECK(!c.told.menu && c.nine == 1); c.go(120000); CHECK(!c.trying && c.menuTrying == 1); c.restartAll(); CHECK(c.connect()); CHECK(!c.told.menu); }
  // a crash long after the start: one, then Ethernet; not the same again in every start. An orderly restart leaves nothing behind, also while a command is at work
  for (int wish = 1; wish <= 2; wish++) for (uint64_t late : { 100000, 170000, 200000, 400000, 700000, 3600000 }) { Tablet c("a late crash", wish); int bad = 0; for (int i = 0; i < 5; i++) { CHECK(c.connect()); if (!c.told.menu) break; c.go(late); bad++; c.boots(); } CHECK(bad == 1 && !c.told.menu && c.st == T30W_R_CONNECTED); }
  { Tablet c("a service that came anew, then a crash", 1); CHECK(c.connect()); c.go(20000); t30w_end(&c.s, false); CHECK(!c.menuTrying); c.anew(); c.go(5000); CHECK(c.menuTrying == c.boot); c.boots(); CHECK(c.connect()); CHECK(!c.told.menu); }
  { Tablet c("orderly restart with a command at work", 1); CHECK(c.connect()); c.go(30000); t30w_end(&c.s, true); c.boots(); CHECK(c.connect()); CHECK(c.told.menu == 1 && c.nine == 2); }
  { Tablet c("orderly restarts", 1); for (int i = 0; i < 4; i++) { CHECK(c.connect()); CHECK(c.told.menu == 1); c.go(700000); c.restartAll(); } }
  { Tablet c("the radio itself freezes", 1); c.freezeAt3 = 99; int n = 0; for (int i = 0; i < 6; i++) { try { c.go(400000); } catch (Froze &) { n++; } c.boots(); } CHECK(n == 2); c.go(5000); CHECK(c.state(T30W_FROZEN)); c.freezeAt3 = 0; c.trying = 0; CHECK(c.connect()); }      // the second time without the interface: then it is the radio
  { Tablet c("frozen without a menu", 0); c.freezeAt3 = 1; bool froze = false; try { c.go(400000); } catch (Froze &) { froze = true; } CHECK(froze); c.boots(); c.go(400000); CHECK(c.state(T30W_FROZEN) && c.sent.empty()); }
  // joined by command 6, the service comes again before the keys are there, then the messages get lost three times: it was the right password
  for (int wish = 0; wish <= 1; wish++) { Tablet c("a new service between join and open", wish); CHECK(c.until([&] { return c.st == T30W_R_ASSOCIATED; }, 400000)); c.anew(); CHECK(c.connect()); CHECK(c.saved.good); c.rightPassword = false; c.end(15); c.go(300000); CHECK(!c.state(T30W_PASSWORD) && !c.saved.password); c.rightPassword = true; c.go(400000); CHECK(c.st == T30W_R_CONNECTED); }
  { Tablet c("a service that comes again"); CHECK(c.connect()); c.go(300000); c.see(); c.menu->join(want("home")); CHECK(c.open("home")); c.anew(); c.go(600000); CHECK(c.st == T30W_R_CONNECTED && c.nine == 1 && c.badSix == 0 && !c.kicks); }
  { Tablet c("hot"); CHECK(c.connect()); c.temperature = 4600; c.go(12000); CHECK(c.st == T30W_R_OFF && c.menu->said().power); c.temperature = 3000; c.go(400000); CHECK(c.st == T30W_R_CONNECTED); }
  { Tablet c("no network stored"); c.stored = false; c.go(300000); CHECK(c.st == T30W_R_READY); c.see(); c.menu->join(want("home")); CHECK(c.open("home")); }
}

static int days(uint64_t seed, uint64_t number, int)
{
  Tablet w("days"); w.seed = seed * 7919 + 1; w.keep = false; w.busyOdds = 40; w.faultOdds = 60; uint64_t joinsAsked = 0, good = 0, offs = 0, starts = 0, freezes = 0, leaves = 0, at3 = 0, panics = 0, alive = 0;
  const uint64_t many = number * 300;
  for (uint64_t i = 0; i < many; i++) {
    try {
      w.see(); M &m = *w.menu;
      switch (w.in(0, 13)) {
        case 0: case 1: case 2: { const bool real = w.in(0, 3); w.rightPassword = w.in(0, 5); w.there = "home"; w.faultOdds = w.busyOdds = 0; const bool can = m.said().mode == 2 && m.said().power && m.radioUsable(); if (!m.join(want(real ? "home" : "gone"))) { joinsAsked++; const bool should = real && w.rightPassword && can; w.go(25000); w.see(); const auto a = shot(m);
          checks++; if (a.associate_result == 0) fail("a join has no end after 25 s", __LINE__); if (should) { checks++; if (a.associate_result != 1) fail("a good join failed", __LINE__); else good++; } if (!real && a.associate_result == 1) fail("a network that is not there was joined", __LINE__); } w.rightPassword = true; w.busyOdds = 40; w.faultOdds = 60; break; }
        case 3: if (!m.control(SM8750_WIFI_USER_LEAVE)) { leaves++; const bool asked = m.said().mode == 2; w.go(8000); w.see(); checks++; if (asked && w.st >= T30W_R_ASSOCIATED) fail("still joined 8 s after a leave", __LINE__); } break;
        case 4: if (w.power(false)) { offs++; w.faultOdds = 0; w.go(30000); checks++; if (m.said().mode == 2 && w.st != T30W_R_OFF) fail("the radio is on 30 s after off", __LINE__); w.faultOdds = 60; } break;
        case 5: case 6: w.power(true); break;
        case 7: { uint32_t k; if (!m.scan(k)) { w.go(15000); w.see(); checks++; if (int32_t(m.scansDone(nullptr, nullptr) - k) < 0) fail("a scan has no end", __LINE__); } break; }
        case 8: if (w.one(4)) { starts++; w.restartAll(); } break;
        case 9: if (w.st >= T30W_R_ASSOCIATED) w.end(w.in(1, 15)); break;
        case 10: if (w.one(6)) w.wish = w.one(3) ? int(w.in(0, 1)) : 2; if (w.one(5)) w.anew(); break;
        case 12: case 13: if (w.one(15)) {      // macOS goes down hard: at 3, or 20 s after a connection
          w.restartAll(); w.faultOdds = w.busyOdds = 0; const bool both = w.wish && !w.menuTrying, late = w.one(2); bool froze = false; w.panicOnce = late; w.freezeAt3 = !late; try { w.go(400000); } catch (Froze &) { froze = true; } w.panicOnce = w.panicSoon = false; w.freezeAt3 = 0;
          if (froze) { (late ? panics : at3)++; w.boots(); w.go(400000); checks++; if (both ? w.st != T30W_R_CONNECTED || w.told.menu : !w.state(T30W_FROZEN)) fail(both ? "no Wi-Fi in the start after a panic with a new interface" : "a radio that froze is started again", __LINE__); w.trying = w.menuTrying = 0; }
          w.faultOdds = 60; w.busyOdds = 40; } break;
        case 11: if (w.one(30)) { w.freezeAt9 = true; w.restartAll(); try { w.go(200000); } catch (Froze &) { freezes++; } w.freezeAt9 = false; const uint32_t nine = w.nine; w.boots(); w.go(200000); checks++; if (w.menuTrying && w.menuTrying != w.boot && w.nine != nine) fail("9 again after a freeze", __LINE__); w.trying = w.menuTrying = 0; } break;
      }
      w.go(w.one(5) ? w.in(1, 1200000) : w.in(1, 30000));
    } catch (Froze &) { freezes++; w.boots(); }
    if (w.trying && w.trying != w.boot && w.one(3)) w.trying = 0;      // somebody says `t30wifi on`: else the rest of the days would test nothing
    alive += w.st != T30W_R_OFF;
    checks++; if (w.badSix) { fail("the service joined although macOS decides", __LINE__); w.badSix = 0; }
  }
  printf("menu days: seed %llu, %llu joins asked (%llu good ones got through), %llu leaves, %llu offs, %llu starts of macOS, %llu freezes, %llu at 3, %llu after connecting; %ld checks, %ld wrong\n", (unsigned long long)seed, (unsigned long long)joinsAsked, (unsigned long long)good, (unsigned long long)leaves, (unsigned long long)offs, (unsigned long long)starts, (unsigned long long)freezes, (unsigned long long)at3, (unsigned long long)panics, checks, wrong);
  if (alive * 3 < many) { printf("  WRONG (days): the radio was on in only %llu of %llu looks: this tests too little\n", (unsigned long long)alive, (unsigned long long)many); return 1; }
  return wrong != 0 || !good || !offs || !leaves;
}
int main(int argc, char **argv)
{
  if (argc == 2 && !strcmp(argv[1], "rules")) { units(); requests(); together(); printf("menu rules: %ld checks, %ld wrong\n", checks, wrong); return wrong != 0; }
  if (argc == 4 && !strcmp(argv[1], "days")) return days(strtoull(argv[2], nullptr, 10), strtoull(argv[3], nullptr, 10), 0);
  puts("usage: menu rules | days SEED N"); return 64;
}
