// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30wlan-host.cpp   T30Wlan.h on top of the real T30Conn.h, against the models of the chip (T30ConnModel.h) and its Wi-Fi core (T30WlanModel.h).
//   clang++ -std=c++20 -O2 -Wall -Wextra -Werror t30wlan-host.cpp -o t && ./t [WIFI_RAM_CODE file]      (the file is the vendor's: only on one's own computer)
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "../T30ConnModel.h"
#include "../T30Wlan.h"
#include "../T30WlanModel.h"
using t30wlan::Fault; using ConnFault = t30conn::Fault;

static uint32_t checks = 0, failures = 0, groupFailures = 0, groupChecks = 0; static const char *group = "";
static bool ok(bool good, const char *f, ...) __printflike(2, 3);
static bool ok(bool good, const char *f, ...)
{
  checks++; groupChecks++; if (good) return true;
  failures++; if (groupFailures++ < 10) { printf("  WRONG %s: ", group); va_list a; va_start(a, f); vprintf(f, a); va_end(a); puts(""); } return false;
}
static void begin(const char *g) { group = g; groupFailures = groupChecks = 0; }
static void end(const char *what) { printf("%-9s %s: %u checks, %s\n", group, what, groupChecks, groupFailures ? "FAILED" : "good"); fflush(stdout); }

static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = uint8_t(v >> 8 * i); }
static std::vector<uint8_t> ram(uint32_t type, uint32_t at, size_t bytes)
{
  std::vector<uint8_t> f(48 + bytes); for (size_t i = 0; i < f.size(); i++) f[i] = uint8_t(i * 7 + type);
  memcpy(&f[16], "ALPS\x8a\x00\x8a\x00", 8); f[24] = 0x11; f[25] = uint8_t(at >> 8); f[26] = uint8_t(at >> 16); f[27] = 0xf0; f[28] = f[29] = f[30] = 0; f[31] = uint8_t(type); return f;
}
struct Part { uint32_t at, bytes; uint8_t feature; };
static const std::vector<Part> kLikeReal = { { 0x77000, 0xdf0, 0x27 }, { 0x2013400, 0x110, 7 }, { 0x40100000, 0x2660, 7 }, { 0xf02f0000, 0x7ec80, 0x80 }, { 0xf0386000, 0x27ac0, 0x80 } };
static std::vector<uint8_t> makeImage(const std::vector<Part> &parts)
{
  std::vector<uint8_t> f; uint32_t s = 12345; for (auto &p : parts) for (uint32_t i = 0; i < p.bytes; i++) { s = s * 1103515245 + 12345; f.push_back(uint8_t(s >> 16)); }
  f.resize(f.size() + 0x88); for (auto &p : parts) { uint8_t r[40] = {}; put32(r + 16, p.at); put32(r + 20, p.bytes); r[24] = p.feature; f.insert(f.end(), r, r + 40); }
  uint8_t t[36] = { 0x0e, 0, uint8_t(parts.size()), 2, 1 }; memcpy(t + 7, "test_00001", 10); memcpy(t + 17, "20260101000000 ", 15); f.insert(f.end(), t, t + 36);
  put32(&f[f.size() - 4], t30conn::crc32(f.data(), f.size() - 4)); return f;
}

struct Lab {
  using C = t30connmodel::Chip<Lab>;
  std::vector<uint32_t> five = std::vector<uint32_t>(0x500000 / 4), six = std::vector<uint32_t>(0x600000 / 4);
  C chip; t30wlanmodel::Core<C> core; t30conn::Conn<C> conn; t30wlan::Wlan<t30conn::Conn<C>, C> wlan;
  std::string log; std::function<void()> onWait;
  explicit Lab(uint32_t fill = 0) : chip(*this, fill), core(chip, six.data(), five.data()), conn(chip), wlan(conn, chip) { chip.set(0x10006000, chip.get(0x10006000) | 1); for (auto &w : six) w = 0xa5a5a5a5; }
  uint32_t *connMemory() { return five.data(); } uint32_t *poolMemory() { return six.data(); } const uint32_t *expected() { return five.data(); }      // the copy itself is t30conn-host's subject
  void did(t30connmodel::What, uint32_t, uint32_t, uint32_t) {} void command(const uint8_t *, uint32_t) {} void firstTouch(uint32_t) {}
  void waits() { if (onWait) onWait(); }
  void say(const char *f, va_list a) { char b[600]; vsnprintf(b, sizeof b, f, a); log += b; log += '\n'; }
  bool said(const char *t) const { return log.find(t) != log.npos; }
};
static std::vector<uint8_t> gMcu = ram(4, 0, 4000), gBt = ram(0, 0x170000, 5001), gWifi = ram(3, 0x2A0000, 6000);
static bool radio(Lab &l) { t30conn::Ids ids; return ok(l.conn.start({ gMcu.data(), gBt.data(), gWifi.data(), gMcu.size(), gBt.size(), gWifi.size() }, ids), "the radio does not start: %s at %s", t30conn::name(l.conn.fault()), l.conn.where()); }
static void clean(const char *who, Lab &l) { ok(!l.chip.broken, "%s: %u broken rules, first: %s (%#x)", who, l.chip.broken, l.chip.firstBroken ? l.chip.firstBroken : "", l.chip.brokenNumber); ok(!l.conn.refusedCalls(), "%s: two calls at a time", who); }
static void off(const char *who, Lab &l, bool stops = true) { ok(l.wlan.stop() == stops, "%s: stop() says %d", who, !stops); ok(!l.core.on(), "%s: the engine is on after stop()", who); ok(l.conn.off() && l.chip.allOff(), "%s: the radio does not go off", who); clean(who, l); }

static void good(const std::vector<uint8_t> &file, const char *what)
{
  begin("GOOD");
  for (uint32_t fill : { 0u, ~0u }) {
    auto l = std::make_unique<Lab>(fill); l->core.expect(file.data(), file.size()); t30wlan::Ability a;
    if (!radio(*l)) continue;
    for (int again = 0; again < 3; again++) {
      ok(l->wlan.start(file.data(), file.size(), a), "start: %s at %s; %s", name(l->wlan.fault()), l->wlan.where(), l->log.substr(l->log.size() > 900 ? l->log.size() - 900 : 0).c_str());
      ok(l->wlan.on() && l->core.ready && l->core.on(), "it does not run"); ok(l->core.received == 0x3560 - 0 || file.size() != 695828, "%u bytes sent", l->core.received);
      ok(a.parts == 6 && a.address && a.hardware == 0x13121110 && a.software == 0x23222120 && a.adie == 0x34333231 && a.phyBytes == 12 && a.phy[4] == 5 && a.tags == 0x1001e1, "abilities: %u %#x %#x %#x %#x", a.parts, a.hardware, a.software, a.adie, a.tags);
      ok(!l->said("d1 d2") && !l->said("d2d3") && l->said("address present, 6 bytes"), "the address is in the log");
      ok(!l->wlan.start(file.data(), file.size(), a) && l->wlan.fault() == Fault::Order && l->wlan.on() && l->core.on(), "a second start");
      l->wlan.forget();
      for (int i = 0; i < 300; i++) if (!ok(l->wlan.alive(a) && a.parts == 6, "alive %d: %s", i, name(l->wlan.fault()))) break;      // every ring goes round, the numbers too
      clean("good", *l); off("good", *l); ok(l->wlan.stop(), "stop twice"); l->core.received = 0;
      ok(!l->wlan.start(file.data(), file.size(), a) && l->wlan.fault() == Fault::Order, "start on a radio that is off"); ok(!l->wlan.alive(a), "alive when off");
      radio(*l);
    }
    off("end", *l); ok(l->core.starts == l->core.stops, "%u starts, %u stops", l->core.starts, l->core.stops);
    for (size_t i = 0x100000 / 4; i < l->six.size(); i++) if (!ok(l->six[i] == 0xa5a5a5a5, "written behind the used part")) break;
  }
  end(what);
}

static void faults(const std::vector<uint8_t> &file)
{
  begin("FAULTS"); using F = t30wlanmodel::Faults;
  struct Case { const char *name; Fault want; std::function<void(F &)> set; bool stops = true; };
  for (const Case &k : std::vector<Case> {
    { "the firmware keeps the registers", Fault::Own, [](F &f) { f.keepsOwn = true; } }, { "blocks are not taken", Fault::Send, [](F &f) { f.blocksStuck = true; } }, { "commands are not taken", Fault::NoAnswer, [](F &f) { f.commandsStuck = true; } },
    { "no answer to 1", Fault::NoAnswer, [](F &f) { f.silentAt = 1; } }, { "no answer to 3", Fault::NoAnswer, [](F &f) { f.silentAt = 3; } }, { "no answer to the start", Fault::NoAnswer, [](F &f) { f.silentAt = 4; } }, { "no abilities", Fault::NoAnswer, [](F &f) { f.silentAt = 5; } },
    { "refused", Fault::Refused, [](F &f) { f.stateAt = 2; } }, { "start refused", Fault::Refused, [](F &f) { f.stateAt = 4; } }, { "another id", Fault::Answer, [](F &f) { f.idAt = 1; } }, { "another number", Fault::NoAnswer, [](F &f) { f.numberAt = 1; } }, { "an answer cut short", Fault::NoAnswer, [](F &f) { f.shortAt = 1; } },
    { "a head of 16 bytes", Fault::NoAnswer, [](F &f) { f.head = 16; } }, { "never ready", Fault::NotReady, [](F &f) { f.neverReady = true; } }, { "crash", Fault::Crashed, [](F &f) { f.crash = true; } },
    { "none", Fault::Answer, [](F &f) { f.abilities = 1; } }, { "a part too long", Fault::Answer, [](F &f) { f.abilities = 2; } }, { "fewer than counted", Fault::Answer, [](F &f) { f.abilities = 3; } }, { "a part of 4 GB", Fault::Answer, [](F &f) { f.abilities = 4; } }, { "only 2 bytes", Fault::Answer, [](F &f) { f.abilities = 6; } },
    { "the engine stays busy", Fault::NoAnswer, [](F &f) { f.busyStays = true; f.silentAt = 1; }, false }, { "its bus does not answer, and no answer", Fault::NoAnswer, [](F &f) { f.guardSilent = true; f.silentAt = 1; }, false } }) {
    auto l = std::make_unique<Lab>(); l->core.expect(file.data(), file.size()); if (!radio(*l)) continue; k.set(l->core.fault); t30wlan::Ability a;
    const uint64_t from = l->chip.now(); ok(!l->wlan.start(file.data(), file.size(), a) && l->wlan.fault() == k.want && !l->wlan.on(), "%s: %s at %s", k.name, name(l->wlan.fault()), l->wlan.where()); ok(l->chip.now() - from < 12000000, "%s: takes %llu ms", k.name, (l->chip.now() - from) / 1000);
    ok(l->said(k.stops ? "FAULT" : "NOT IDLE"), "%s: log", k.name); off(k.name, *l);
    l->core.fault = F(); if (!radio(*l)) continue; ok(l->wlan.start(file.data(), file.size(), a), "%s: a good start afterwards: %s", k.name, name(l->wlan.fault())); off(k.name, *l);
  }
  // passed over
  for (int i = 0; i < 6; i++) { auto l = std::make_unique<Lab>(); l->core.expect(file.data(), file.size()); radio(*l); F &f = l->core.fault; t30wlan::Ability a;
    if (i == 0) f.events = 3; if (i == 1) f.frames = 5; if (i == 2) f.pieces = 2; if (i == 3) f.abilities = 5; if (i == 4) f.guardSilent = true; if (i == 5) { f.events = 20; f.frames = 20; f.pieces = 3; }
    ok(l->wlan.start(file.data(), file.size(), a) && a.address == (i != 3), "passed over %d: %s", i, name(l->wlan.fault())); const auto &c = l->wlan.counts(); ok(c.events == 5 + 5 * f.events && c.frames == 4 * f.frames && /* those with the last answer are still in their ring */ c.pieces == 10 * f.pieces && !c.others, "counts %u %u %u %u", c.events, c.frames, c.others, c.pieces);
    for (int n = 0; n < 40; n++) ok(l->wlan.alive(a), "passed over %d: alive", i); l->core.fault.guardSilent = false; off("passed over", *l); }
  // while it runs
  for (int i = 0; i < 6; i++) { auto l = std::make_unique<Lab>(); l->core.expect(file.data(), file.size()); radio(*l); t30wlan::Ability a; F &f = l->core.fault; f.takesBack = i == 0; bool started = l->wlan.start(file.data(), file.size(), a);
    if (i == 0) { ok(started && l->said("has the registers while it starts") && l->wlan.alive(a), "registers taken while it starts: %s", name(l->wlan.fault())); off("registers taken while it starts", *l); continue; }
    ok(started, "start"); if (i == 1) f.unready = true; if (i == 2) f.crash = true; if (i == 3) f.silentAt = 6; if (i == 4) l->core.crashNow(); if (i == 5) l->chip.dies(3);
    ok(!l->wlan.alive(a) && l->wlan.fault() == (i == 1 ? Fault::NotReady : i == 3 ? Fault::NoAnswer : i == 5 ? Fault::Reach : Fault::Crashed), "while it runs %d: %s", i, name(l->wlan.fault()));
    if (i == 2 || i == 4) { f = F(); l->wlan.forget(); ok(!l->wlan.alive(a) && l->wlan.fault() == Fault::Crashed, "a crash is forgotten"); }
    const uint32_t uses = l->chip.connUses; ok(l->wlan.stop(), "stop %d", i); if (i == 5) ok(l->chip.connUses == uses && l->conn.fault() == ConnFault::DomainOn, "a dead domain was touched"); ok(l->conn.off(), "off %d", i); clean("while it runs", *l); }
  // the firmware takes the registers while it starts and keeps them: nothing but ownership and ready bits may be touched, and after the way off a new start works
  { auto l = std::make_unique<Lab>(); l->core.expect(file.data(), file.size()); radio(*l); t30wlan::Ability a; F &f = l->core.fault; f.takesBack = f.keepsLater = true; ok(!l->wlan.start(file.data(), file.size(), a) && l->wlan.fault() == Fault::Own && l->said("they are not read"), "kept: %s", name(l->wlan.fault())); ok(!l->chip.broken, "kept: %s (%#x)", l->chip.firstBroken, l->chip.brokenNumber); }
  { auto l = std::make_unique<Lab>(); l->core.expect(file.data(), file.size()); radio(*l); t30wlan::Ability a; F &f = l->core.fault; f.takesBack = f.keepsLater = f.neverReady = true; ok(!l->wlan.start(file.data(), file.size(), a) && l->wlan.fault() == Fault::NotReady && !l->chip.broken, "kept, never ready: %s; %s", name(l->wlan.fault()), l->chip.firstBroken ? l->chip.firstBroken : ""); }
  // a slow answer to the start (2.8 s) leaves the ready bits their whole time
  { auto l = std::make_unique<Lab>(); l->core.expect(file.data(), file.size()); radio(*l); t30wlan::Ability a; F &f = l->core.fault; f.answerUs = 2800000; f.readyUs = 4500000; ok(l->wlan.start(file.data(), file.size(), a), "slow: %s", name(l->wlan.fault())); f = F(); off("slow", *l); }
  end("each fault ends in the way off and a good start after it; what is passed over; crash, silence and a dead domain while it runs");
}

static void images(const std::vector<uint8_t> &file)
{
  begin("IMAGE"); auto l = std::make_unique<Lab>(); radio(*l); const uint32_t uses = l->chip.connUses; t30wlan::Ability a;
  auto no = [&](const char *who, const std::vector<uint8_t> &f) { ok(!l->wlan.start(f.data(), f.size(), a) && l->wlan.fault() == Fault::Image, "%s: %s", who, name(l->wlan.fault())); };
  auto f = file; f[100] ^= 1; no("a wrong byte", f); f = file; f.pop_back(); no("cut", f); no("nothing", std::vector<uint8_t>(10));
  auto p = kLikeReal; p[0].feature = 7; no("no start", makeImage(p)); p = kLikeReal; p[1].feature = 0x27; no("two starts", makeImage(p)); p = kLikeReal; p[1].feature = 0x47; no("a part to skip", makeImage(p)); p = kLikeReal; p[3].at = 0xf0000000; no("over the processor's code", makeImage(p)); p = kLikeReal; p[4].at = 0xf04f0000; no("behind the 5 MB", makeImage(p)); p = kLikeReal; p[3].feature = 0xa0; no("starts in the 5 MB", makeImage(p));
  ok(l->chip.connUses == uses, "a wrong image touched the core"); clean("images", *l);
  // sizes around a block, one part only, many blocks round the ring
  for (uint32_t n : { 1u, 3u, 4u, 2047u, 2048u, 2049u, 4096u, 100001u }) for (uint8_t feature : { 0x20, 0x27, 0x35 }) { const auto g = makeImage({ { 0x1000, n, feature } }); auto m = std::make_unique<Lab>(); m->core.expect(g.data(), g.size()); radio(*m); ok(m->wlan.start(g.data(), g.size(), a) && m->core.received == n, "%u bytes: %s, %u came", n, name(m->wlan.fault()), m->core.received); off("sizes", *m); }
  // the lists of T30Conn.h
  uint32_t v; for (uint32_t pa : { 0x18007004u, 0x18004202u, 0x18008000u, 0x18020000u, 0x18002600u, 0x10007018u, 0x180c1144u, 0x18004420u, 0x1800605cu }) { l->conn.forget(); ok(!l->conn.core(pa, v) && l->conn.fault() == ConnFault::Memory, "%#x may be read", pa); }
  l->conn.forget(); ok(!l->conn.setCore(0x18007000, 1) && !l->conn.setCore(0x180c1140, 6) && !l->conn.setCore(0x18007000, 0x30000), "a write that must not be"); ok(l->chip.connUses == uses, "touched");
  const uint8_t b[8] = {}; for (uint32_t at : { 0u, 0x2dfffcu, 0x4ffffcu, 0x2e0002u, 0xfffffffcu }) { l->conn.forget(); ok(!l->conn.loadPart(at, b, 8), "a part at %#x", at); } l->conn.forget(); ok(l->conn.loadPart(0x4ffff8, b, 8), "the last 8 bytes");
  end("wrong images touch nothing; sizes around a block; lists of registers and memory");
}

// A stop at every single wait of a start, and of an alive().
static void stops(const std::vector<uint8_t> &file)
{
  begin("STOP"); uint32_t waits = 0; { auto l = std::make_unique<Lab>(); l->core.expect(file.data(), file.size()); radio(*l); l->onWait = [&] { waits++; }; t30wlan::Ability a; l->wlan.start(file.data(), file.size(), a); }
  ok(waits > 20, "%u waits", waits);
  for (uint32_t n = 1; n <= waits; n++) {
    auto l = std::make_unique<Lab>(); l->core.expect(file.data(), file.size()); radio(*l); uint32_t i = 0; l->onWait = [&] { if (++i == n) l->conn.stop(); }; t30wlan::Ability a;
    const bool good = l->wlan.start(file.data(), file.size(), a); ok(good ? n + 2 >= waits : l->wlan.fault() == Fault::Stopped, "stop at wait %u: %s", n, name(l->wlan.fault())); ok(i <= n + 12 || good, "stop at wait %u: %u waits more", n, i - n); off("stopped", *l);
  }
  // the domain dies at every wait: not one access more, and all goes off
  for (uint32_t n = 1; n <= waits; n++) for (uint8_t words : { 1, 3 }) {
    auto l = std::make_unique<Lab>(); l->core.expect(file.data(), file.size()); radio(*l); uint32_t i = 0, uses = 0; l->onWait = [&] { if (++i == n) { l->chip.dies(words); uses = l->chip.connUses; } }; t30wlan::Ability a;
    const bool good = l->wlan.start(file.data(), file.size(), a); ok(good || l->wlan.fault() == Fault::Reach, "dead at wait %u: %s", n, name(l->wlan.fault())); if (!good) ok(l->chip.connUses == uses, "dead at wait %u: %u accesses more", n, l->chip.connUses - uses);
    l->wlan.stop(); ok(!l->chip.broken, "dead at wait %u: %s", n, l->chip.firstBroken); }
  end("a stop and a dead domain at every wait of a start");
}

int main(int argc, char **argv)
{
  const auto made = makeImage(kLikeReal); ok(made.size() == 695828, "%zu bytes", made.size());
  good(made, "an image made up like the real one, three times on and off, 300 questions each"); faults(made); images(made); stops(makeImage({ { 0x77000, 5000, 0x27 }, { 0xf02f0000, 400, 0x80 } }));
  if (argc > 1) { std::vector<uint8_t> f; if (FILE *h = fopen(argv[1], "rb")) { uint8_t b[4096]; while (size_t n = fread(b, 1, sizeof b, h)) f.insert(f.end(), b, b + n); fclose(h); } good(f, "the tablet's own image"); }
  printf("%s: %u checks, %u failed\n", failures ? "FAILED" : "ALL GOOD", checks, failures); return failures ? 1 : 0;
}
