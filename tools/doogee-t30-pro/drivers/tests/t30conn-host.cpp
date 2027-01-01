// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30conn-host.cpp   the radio block's power, copy and start logic (drivers/T30Conn.h, T30ConnFw.h) against the model of the chip, with one fault at a time.
// clang++ -std=c++20 -O2 -Wall -Wextra -Werror -o t30conn-host t30conn-host.cpp && ./t30conn-host [folder work/wifi] [folder with the firmware files]
// With sanitizers: add -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all . Both, and the header alone as a kext compiles it: work/wifi/stage0/run-host-test.sh
// What is expected comes from the reference traces (the vendor's own module run on the Mac), power/*.tsv, btif.txt, wmt-commands.tsv, fwparse.py and
// work/wifi/STUDY.md; "D1".."D13" are the decisions in work/wifi/stage0/CONTRACT.md. Without firmware files their part is left out, with a line that says so.
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>
#include "../T30ConnFw.h"
#define private public      // the guards (get, put, set, pmicSet) are called directly in GUARDS; the driver never tries what they refuse
#include "../T30Conn.h"
#undef private
#include "../T30ConnModel.h"
using namespace t30connmodel;
using t30conn::Fault; using t30conn::Files; using t30conn::Ids; using t30conn::Look;
using Bytes = std::vector<uint8_t>;

// ---- counting ----
static const char *group = ""; static uint32_t checks = 0, failures = 0, groupChecks = 0, groupFailures = 0, groups = 0, skipped = 0;
static bool ok(bool good, const char *f, ...) __printflike(2, 3);
static bool ok(bool good, const char *f, ...)
{
  checks++; groupChecks++;
  if (good) return true;
  failures++;
  if (groupFailures++ < 25) { printf("  %s: ", group); va_list a; va_start(a, f); vprintf(f, a); va_end(a); printf("\n"); }
  return false;
}
static void begin(const char *name) { group = name; groupChecks = groupFailures = 0; }
static void end(const std::string &what) { groups++; printf("%-9s %s: %u checks, %s\n", group, what.c_str(), groupChecks, groupFailures ? (std::to_string(groupFailures) + " FAILED").c_str() : "good"); fflush(stdout); }
static std::string text(const char *f, ...) __printflike(1, 2);
static std::string text(const char *f, ...) { char b[400]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); return b; }
static constexpr bool kSlow = __has_feature(thread_sanitizer);      // some 40 times slower then: the long loops without a second thread are only sampled
static uint32_t dice() { static uint64_t s = 0x9e3779b97f4a7c15ull; s ^= s << 13; s ^= s >> 7; s ^= s << 17; return static_cast<uint32_t>(s >> 32); }
static bool load(const std::string &path, Bytes &out)
{
  FILE *f = fopen(path.c_str(), "rb"); if (!f) return false;
  out.clear(); uint8_t b[65536]; size_t n; while ((n = fread(b, 1, sizeof b, f))) out.insert(out.end(), b, b + n);
  fclose(f); return true;
}
static std::vector<std::string> lines(const Bytes &b) { std::vector<std::string> v(1); for (uint8_t c : b) if (c == '\n') v.emplace_back(); else v.back() += static_cast<char>(c); return v; }

// ---- files made up for the test: the header as in firmware.txt B, a small payload of dice ----
struct Kind { const char *name; uint8_t type; uint32_t offset, place, date; };
static constexpr Kind kMcu = { "mcu", 4, 0, 0x88000, 0x88320 }, kBt = { "bt", 0, 0x170000, 0x130000, 0x88300 }, kWifi = { "wifi", 3, 0x2a0000, 0x50000, 0x88310 };      // place: up to the next thing in firmware.txt D
static Bytes ramFile(const Kind &k, uint32_t payload)
{
  Bytes f(48 + payload); for (auto &b : f) b = static_cast<uint8_t>(dice());
  memcpy(&f[0], "2099010203040506", 16); f[15] = static_cast<uint8_t>('1' + k.type); memcpy(&f[16], "ALPS", 4); f[20] = f[22] = 0x8a; f[21] = f[23] = 0;
  f[24] = 0x11; f[25] = static_cast<uint8_t>(k.offset >> 8); f[26] = static_cast<uint8_t>(k.offset >> 16); f[27] = 0xf0; f[28] = f[29] = f[30] = 0; f[31] = k.type; memset(&f[32], 0, 14);
  return f;
}
struct Set {
  Bytes mcu = ramFile(kMcu, 0x4004), bt = ramFile(kBt, 0x9000), wifi = ramFile(kWifi, 0x5008); std::vector<uint32_t> image;
  Files files() const { return { mcu.data(), bt.data(), wifi.data(), mcu.size(), bt.size(), wifi.size() }; }
  static std::vector<std::pair<uint32_t, uint32_t>> logTable()      // offset and word at +0x58000: four rings one after the other, each with a head of 0x40 bytes; "the host is there"; the mark. The heads' own words stay 0
  {
    std::vector<std::pair<uint32_t, uint32_t>> t; uint32_t at = 0x40, place = 0x58000;
    for (uint32_t bytes : { 0x4000u, 0x10000u, 0x10000u, 0x8000u }) { t.push_back({ place, at }); t.push_back({ place + 4, bytes }); place += 8; at += bytes + 0x40; }
    uint32_t mark[2]; memcpy(mark, "EMIFWLOG", 8); t.push_back({ 0x58020, 1 }); t.push_back({ 0x58038, mark[0] }); t.push_back({ 0x5803c, mark[1] }); return t;
  }
  void compose()      // the 5 MB as they must be: zero, the three payloads, the three dates, whose last byte the vendor sets to 0 (wmt_drv.dis 0x3a63c), the table of the firmware's log
  {
    image.assign(kConnBytes / 4, 0); auto *b = reinterpret_cast<uint8_t *>(image.data());
    auto one = [&](const Bytes &f, const Kind &k) { memcpy(b + k.offset, &f[48], f.size() - 48); memcpy(b + k.date, &f[0], 15); };
    one(mcu, kMcu); one(bt, kBt); one(wifi, kWifi);
    for (auto &w : logTable()) image[w.first / 4] = w.second;
  }
  Set() { compose(); }
};
static const Set &madeUp() { static const Set s; return s; }

// ---- the model with its memory and a record of what was written ----
struct Event { What what; uint32_t at, value, old; uint64_t slept; bool operator==(const Event &o) const { return what == o.what && at == o.at && (what == kMemory || value == o.value); } };
struct Rig {
  static std::vector<uint32_t> &conn5() { static std::vector<uint32_t> v(kConnBytes / 4); return v; }
  static std::vector<uint32_t> &pool6() { static std::vector<uint32_t> v(kPoolBytes / 4); return v; }
  std::vector<Event> events; std::vector<Bytes> wire; std::vector<std::string> notes; const uint32_t *want;
  std::function<void()> during; std::function<void(const std::string &)> onLine; uint32_t waited = 0, silent = 0;      // during: called at the end of each wait; onLine: after each line of the log; silent: first accesses whose block the last line does not name
  Chip<Rig> chip; t30conn::Conn<Chip<Rig>> conn;
  explicit Rig(uint32_t fill = 0, const Set *set = nullptr) : want(set ? set->image.data() : nullptr), chip(*this, fill), conn(chip)
  {
    if (set) std::fill(conn5().begin(), conn5().end(), 0xa5a5a5a5);
    chip.set(kSpmKey, chip.get(kSpmKey) | 1);                            // measured: the tablet starts with bit 0 = 1
  }
  uint32_t *connMemory() { return conn5().data(); }
  uint32_t *poolMemory() { return pool6().data(); }
  const uint32_t *expected() { return want; }
  void did(What w, uint32_t at, uint32_t v, uint32_t old) { events.push_back({ w, at, v, old, chip.slept }); }
  void waits() { waited++; if (during) during(); }
  void firstTouch(uint32_t pa) { silent += notes.empty() || notes.back().find(text("%#x", pa & ~0xfffu)) == std::string::npos; }
  uint32_t said(const char *what) const { uint32_t n = 0; for (auto &l : notes) n += l.find(what) != l.npos; return n; }
  void command(const uint8_t *p, uint32_t n) { wire.emplace_back(p, p + n); }
  void say(const char *f, va_list a) __attribute__((format(printf, 2, 0))) { char b[400]; vsnprintf(b, sizeof b, f, a); notes.emplace_back(b); if (onLine) onLine(notes.back()); }
  bool letGo() const { for (auto &e : events) if (e.what == kRegister && e.at == kReset && !(e.value & kHeld)) return true; return false; }      // was the MCU's reset released
  uint32_t wrote(uint32_t at) const { uint32_t n = 0; for (auto &e : events) n += e.what == kRegister && e.at == at; return n; }
  bool rules(const char *who) { ok(!silent, "%s: %u first accesses without the block's address in the line before (D7)", who, silent); return ok(!chip.broken, "%s: %u broken rules, first: %s (%#x)", who, chip.broken, chip.firstBroken ? chip.firstBroken : "", chip.brokenNumber); }
  bool off(const char *who) { return ok(chip.allOff(), "%s: not all as before: domain %s, reset %s, protection %s, supplies %s, clocks %s", who, chip.domainOff() ? "off" : "ON", chip.held() ? "held" : "RELEASED", chip.protectedAll() ? "on" : "OFF", chip.suppliesOff() ? "off" : "ON", chip.clocksOff() ? "off" : "ON"); }
};
static const char *kReset0 = "after the fault is gone";

// ==== 1 TRACE ====
// The reference: every line of the trace becomes writes; the steps that are only names there come from the rows of sequence-on.tsv and sequence-off.tsv.
enum Part : uint8_t { kProbe, kStart, kOff, kParts }; static const char *const kPartNames[] = { "probe", "start", "off" };
struct Op { Event e; Part part; bool oldKnown; uint32_t wait; std::string from; bool window; uint8_t rule; bool table; };      // table: the trace has only a name there, the write is from sequence-on.tsv or sequence-off.tsv      // wait: microseconds the vendor waits before it, after the write before
struct Allowed { const char *what; uint32_t seen; };
static Allowed allowed[] = {
  { "", 0 },
  { "the vendor sets connsys' two windows once more when its module is loaded; ours in step 5 of each start (STUDY 6.5)", 0 },
  { "VCN28 is never written (D1, STUDY 6.3)", 0 },
  { "the vendor's regulator call for VCN18 sets the enable bit it has just written (STUDY 6.2: once)", 0 },
  { "the vendor's regulator call for VCN33 sets the enable bit it writes right after (STUDY 6.2: once)", 0 },
  { "the SPM key is not written when bit 0 is already 1 (D3)", 0 },
  { "the vendor clears +0x88000 before the supplies, ours the whole 5 MB after the ids (D4)", 0 },
  { "probe sets VCN18's 0x1c5a and 0x1c60 too, as start does (D2, D4)", 0 },
  { "probe switches VCN33 too (D4)", 0 },
  { "the clock check at 0x18007000 is ours (D5, STUDY 6.7)", 0 },
  { "start reads the A-die id again before the copy (D4, STUDY 6.8)", 0 },
  { "off clears bit 7 of 0x1800701c first (D8, STUDY 8)", 0 },
  { "off holds the MCU in reset first (D8, STUDY 8)", 0 },
  { "serial link and its clock: in the vendor's trace these are not there (D10, STUDY section 3 row 4)", 0 },
  { "serial link: the vendor switches DMA on (0x4c bits 1:0), ours works by CPU (D10)", 0 },
  { "serial link: the vendor switches the receive interrupt on (0x04), ours asks (D10)", 0 },
  { "serial link: the pulse on +0x64 is the vendor's for an MCU that sleeps, not a part of a start; ours only after a query without an answer (accepted changes, stage 3)", 0 },
};
struct Row { const char *file, *step; std::vector<const char *> has; };
// what the translation below takes from the tables; if a table changes, this is seen
static const std::vector<Row> kRows = {
  { "on", "2d", { "PMIC 0x1c58 bit0", "0x1c66 bit15" } }, { "on", "3a", { "PMIC 0x1d1c bit0", "0x1e28 mask 0x300", "selector 1" } }, { "on", "5b", { "PMIC 0x1d88 bit0" } }, { "on", "9", { "0x100010c4", "bit 28" } },
  { "on", "10a", { "0x10006304\t|=\t0x4" } }, { "on", "10b", { "0x10006304\t|=\t0x8" } }, { "on", "10c", { "0x1000616c", "0x10006170", "then 100 us" } }, { "on", "10d", { "0x10006304", "&=~0x10 ; &=~0x2 ; |=0x1" } },
  { "on", "10e", { "0x100012ac, then 0x100012a4, then 0x100012a4", "0x400, then 0x4000, then 0x42000" } }, { "on", "13", { "base+0x000000 (mcu), +0x2A0000 (wifi), +0x170000 (bt)", "+0x88320 / +0x88310 / +0x88300" } },
  { "off", "2a", { "0x100012a0", "0x42000", "0x10001228" } }, { "off", "2b", { "0x4000", "bit 14" } }, { "off", "2c", { "0x100012a8", "0x400", "0x10001258" } }, { "off", "2d", { "0x10006304", "|=2 ; &=~1 ; |=0x10 ; &=~4 ; &=~8", "100 us" } },
  { "off", "4", { "0x100010c0", "bit 28" } }, { "off", "7", { "0x1d1c bit0, 0x1c58 bit0", "300 us" } },
};

static bool vendorOps(const std::string &path, uint32_t fill, std::vector<Op> &ops, uint32_t (&tail)[kParts])      // tail: what the vendor waits after the last write of a part
{
  Bytes raw; if (!ok(load(path, raw), "reference trace %s is not there", path.c_str())) return false;
  Part part = kProbe; bool window = false; uint32_t wait = 0; uint32_t domain = (fill & ~uint32_t(kDomainBits)) | kDomainOff; uint16_t volt33 = static_cast<uint16_t>(fill);
  auto add = [&](What w, uint32_t at, uint32_t v, uint32_t old, bool known, const std::string &from) { ops.push_back({ { w, at, v, old, 0 }, part, known, wait, from, window, 0, from[0] != 'W' && from[0] != 'P' && from.find("memset_io") == from.npos }); wait = 0; };
  uint32_t parts = 0, named = 0;
  for (const std::string &l : lines(raw)) {
    const char *s = l.c_str(); uint32_t a = 0, b = 0, c = 0, d = 0;
    auto is = [&](const char *p) { return l.compare(0, strlen(p), p) == 0; };
    if (is("=====")) {
      if (parts) tail[part] = wait;
      parts++; window = l.find("probe part") != l.npos;
      part = window || l.find("detect_adie_chipid") != l.npos ? kProbe : l.find("hw_reg_ctrl(1,0)") != l.npos ? kStart : kOff; wait = 0;
      ok(part != kOff || l.find("hw_reg_ctrl(0,0)") != l.npos, "trace: unknown part %s", s);
    }
    else if (sscanf(s, "W %x <- %x set %x clear %x", &a, &b, &c, &d) == 4) add(kRegister, a, b, (b & ~c) | d, true, l);
    else if (sscanf(s, "W %x <- %x plain", &a, &b) == 2) add(kRegister, a, b, 0, false, l);
    else if (sscanf(s, "P PMIC %x <- %x", &a, &b) == 2) add(kPmic, a, b, 0, false, l);
    else if (sscanf(s, " delay %u us", &a) == 1) wait += a;
    else if (sscanf(s, " sleep %u ms", &a) == 1) wait += a * 1000;
    else if (sscanf(s, " memset_io phys %x = %x size %x", &a, &b, &c) == 3) { ok(a == kConn + 0x88000 && !b && c == 0xc8000, "trace: the vendor clears other memory: %s", s); add(kMemory, a, b, 0, false, l); }
    else if (is("  >>> ROM/RAM PATCH COPY")) { add(kMemory, kConn, 0, 0, false, l); named++; }
    else if (is("  regulator_enable vcn18")) { add(kPmic, 0x1c58, 1, 0, false, l); named++; }                 // on 2d
    else if (is("  regulator_set_voltage vcn33_bt 3300000")) { volt33 = static_cast<uint16_t>((volt33 & ~0x300) | 0x100); add(kPmic, 0x1e28, volt33, 0, false, l); named++; }      // on 3a
    else if (is("  regulator_enable vcn33_bt")) { add(kPmic, 0x1d1c, 1, 0, false, l); named++; }              // on 3a
    else if (is("  regulator_enable vcn28")) { add(kPmic, 0x1d88, 1, 0, false, l); named++; }                 // on 5b
    else if (is("  regulator_disable vcn28")) { add(kPmic, 0x1d88, 0, 0, false, l); named++; }
    else if (is("  regulator_disable vcn33_bt")) { add(kPmic, 0x1d1c, 0, 0, false, l); named++; }             // off 7
    else if (is("  regulator_disable vcn18")) { add(kPmic, 0x1c58, 0, 0, false, l); named++; }                // off 7
    else if (is("  clk_enable ccif")) { add(kRegister, kCcifOn, kCcifBit, 0, false, l); named++; }            // on 9
    else if (is("  clk_disable ccif")) { add(kRegister, kCcifOff, kCcifBit, 0, false, l); named++; }          // off 4
    else if (is("  pm_runtime_get_sync")) {                                                                  // on 10a-10e
      auto step = [&](uint32_t set, uint32_t clear) { const uint32_t old = domain; domain = (domain & ~clear) | set; add(kRegister, kDomain, domain, old, true, l); };
      step(4, 0); step(8, 0); wait += 100; step(0, 0x10); step(0, 2); step(1, 0);
      add(kRegister, kProtect2Clear, 0x400, 0, false, l); add(kRegister, kProtectClear, 0x4000, 0, false, l); add(kRegister, kProtectClear, 0x42000, 0, false, l); named++;
    }
    else if (is("  pm_runtime_put_sync")) {                                                                  // off 2a-2d
      auto step = [&](uint32_t set, uint32_t clear) { const uint32_t old = domain; domain = (domain & ~clear) | set; add(kRegister, kDomain, domain, old, true, l); };
      add(kRegister, kProtectSet, 0x42000, 0, false, l); add(kRegister, kProtectSet, 0x4000, 0, false, l); add(kRegister, kProtect2Set, 0x400, 0, false, l);
      step(2, 0); step(0, 1); step(0x10, 0); step(0, 4); step(0, 8); named++;                                // the 100 us after it are in the trace
    }
    else if (l.empty() || is("R ") || is("ret ") || is("  #") || is("  ioremap ") || is("  regulator_set_voltage vcn18 1800000..1800000") || is("  regulator_set_voltage vcn28 ") || is("g_vcn33_1_voltage 3300000")) {}
    else ok(false, "trace: a line I do not know: %s", s);
  }
  tail[part] = wait;
  return ok(parts == 4 && named == 20 && !tail[kProbe] && tail[kStart] == 20000 && !tail[kOff], "trace: %u parts, %u named steps", parts, named);
}
// the vendor's writes that ours leaves out
static uint8_t leftOut(const Op &o)
{
  const uint32_t a = o.e.at; auto says = [&](const char *p) { return o.from.find(p) != o.from.npos; };
  if (o.window) return a == kRemapEmi || a == kRemapPeri ? 1 : 0;
  if (o.e.what == kPmic && a >= 0x1d88 && a <= 0x1d96) return 2;
  if (o.part == kStart && says("regulator_enable vcn18")) return 3;
  if (o.part == kStart && says("regulator_enable vcn33_bt")) return 4;
  if (o.e.what == kRegister && a == kSpmKey && o.oldKnown && o.e.old & 1) return 5;
  if (o.part == kStart && says("memset_io")) return 6;
  return 0;
}
// our writes that the vendor does not have, and in front of which common write they have to be (0: after the last)
static uint8_t added(Part p, const Event &e, bool copied, uint32_t resets, uint32_t &next)
{
  const uint32_t a = e.at; next = 0;
  if (e.what == kPmic) {
    if (p != kProbe) return 0;
    next = kPins;
    if (a == 0x1c5a || a == 0x1c60) return 7;
    if (a == 0x1d1c && !e.value) next = 0x1c58;
    return a == 0x1e28 || a == 0x1d1c || a == 0x1d1e || a == 0x1d24 ? 8 : 0;
  }
  if (e.what != kRegister) return 0;
  if (a == kClockCheck) { next = p == kStart ? uint32_t(kConn) : uint32_t(kEmiMode); return 9; }
  if (p == kStart && !copied && (a == kEmiMode || a == kCrystal || a == kAdieOn || a == kSpiAddress || a == kSpiGo)) { next = kConn; return 10; }
  if (p == kOff && a == kWakeMcu && !(e.value & 0x80)) { next = kCcifConfig; return 11; }
  if (a == kReset && e.value & kHeld && (p == kOff || (p == kProbe && resets))) { next = kCcifConfig; return 12; }
  if (p == kStart && (a == kBtifOn || a >> 12 == kBtif >> 12)) return 13;
  if (p == kOff && a == kBtifOff) { next = kCcifConfig; return 13; }
  return 0;
}
static const char *show(const Event &e, char (&b)[96]) { if (e.what == kMemory) snprintf(b, sizeof b, "memory from %#x", e.at); else snprintf(b, sizeof b, "%s%#x <- %#x", e.what == kPmic ? "PMIC " : "", e.at, e.value); return b; }

static uint32_t compareTrace(const std::string &path, uint32_t fill, uint32_t &masks, uint32_t &tables)
{
  std::vector<Op> vendor; uint32_t tail[kParts] = {}; if (!vendorOps(path, fill, vendor, tail)) return 0;
  for (Op &o : vendor) if ((o.rule = leftOut(o))) allowed[o.rule].seen++;
  Rig r(fill, &madeUp()); r.chip.keepsRegisters = true; r.chip.fault.readyUs = 1; r.chip.set(kSpmKey, fill);      // ready at the first look, as in the trace: else our polling would hide the vendor's 20 ms after it
  uint32_t same = 0; Ids ids = {};
  for (int p = 0; p < kParts; p++) {
    r.events.clear();
    r.want = p == kProbe ? nullptr : madeUp().image.data();
    const bool good = p == kProbe ? r.conn.probe(ids) : p == kStart ? r.conn.start(madeUp().files(), ids) : r.conn.off();
    ok(good, "%s did not work: %s at %s", kPartNames[p], t30conn::name(r.conn.fault()), r.conn.where());
    struct Common { Event e; uint32_t index; }; std::vector<Common> ours; std::vector<Op> theirs; struct Extra { Event e; uint32_t before, next; }; std::vector<Extra> extras;
    uint32_t wait = 0; for (const Op &o : vendor) if (o.part == p) { wait += o.wait; if (!o.rule) { theirs.push_back(o); theirs.back().wait = wait; wait = 0; } }
    bool copied = false; uint32_t resets = 0;
    for (const Event &e : r.events) {
      uint32_t next; const uint8_t rule = added(static_cast<Part>(p), e, copied, resets, next);
      copied |= e.what == kMemory; resets += e.what == kRegister && e.at == kReset;
      if (rule) { allowed[rule].seen++; extras.push_back({ e, static_cast<uint32_t>(ours.size()), next }); } else ours.push_back({ e, 0 });
    }
    char a[96], b[96];
    for (size_t i = 0; i < ours.size() || i < theirs.size(); i++) {
      if (i >= ours.size() || i >= theirs.size() || !(ours[i].e == theirs[i].e || (ours[i].e.what == kMemory && theirs[i].e.what == kMemory))) {
        ok(false, "%s, registers read %#x: write %zu is not in the list of differences: vendor %s, ours %s", kPartNames[p], fill, i, i < theirs.size() ? show(theirs[i].e, a) : "nothing", i < ours.size() ? show(ours[i].e, b) : "nothing");
        break;      // from here on everything would be shifted
      }
      same++; tables += theirs[i].table; ok(true, " ");
      // The value alone, equal for registers that read 0 AND all ones, already shows that the same bits are set, cleared and kept. Where the old value is the same too: the masks.
      const Event &o = ours[i].e, &t = theirs[i].e;
      if (theirs[i].oldKnown && o.old == t.old) { masks++; ok((o.value & ~o.old) == (t.value & ~t.old) && (o.old & ~o.value) == (t.old & ~t.value), "%s: masks of %s", kPartNames[p], show(o, a)); }
      if (i) { const uint64_t slept = o.slept - ours[i - 1].e.slept; ok(slept >= theirs[i].wait, "%s: %llu us before %s, the vendor waits %u", kPartNames[p], static_cast<unsigned long long>(slept), show(o, a), theirs[i].wait); }
    }
    if (tail[p] && !ours.empty()) {      // the wait at the end of a part shows before our next write
      const Extra *x = nullptr; for (const Extra &e : extras) if (!x && e.before == ours.size()) x = &e;
      if (ok(x, "%s: nothing after the last common write", kPartNames[p])) { const uint64_t slept = x->e.slept - ours.back().e.slept; ok(slept >= tail[p], "%s: %llu us after the last common write, the vendor waits %u", kPartNames[p], static_cast<unsigned long long>(slept), tail[p]); }
    }
    for (const Extra &x : extras) { const uint32_t next = x.before < ours.size() ? ours[x.before].e.at : 0; ok(next == x.next, "%s: our own write %s stands before %#x, expected before %#x", kPartNames[p], show(x.e, a), next, x.next); }
    if (p == kOff && ok(r.events.size() > 4, "off wrote nothing")) ok(r.events[0].at == kWakeMcu && r.events[1].at == kReset && r.events[2].at == kBtifOff && r.events[3].at == kCcifConfig, "off: order of D8: %#x %#x %#x %#x", r.events[0].at, r.events[1].at, r.events[2].at, r.events[3].at);
    if (p == kStart && !fill) {      // the serial link's set-up against btif.txt, which was made with registers that read 0
      // Writes that follow each other to one of these registers count as one, and one that changes nothing as none; not so for 0x08 (resets) and 0x64 (the wake pulse, which must not be there).
      auto shorter = [](const std::vector<Event> &in) {
        std::vector<Event> v; std::map<uint32_t, uint32_t> held;
        for (const Event &e : in) { const bool plain = e.at != kBtif + 0x08 && e.at != kBtif + 0x64; if (plain && !v.empty() && v.back().at == e.at) v.back() = e; else v.push_back(e); }
        std::vector<Event> out; for (const Event &e : v) { const bool plain = e.at != kBtif + 0x08 && e.at != kBtif + 0x64; if (!plain || held[e.at] != e.value) out.push_back(e); held[e.at] = e.value; }
        return out; };
      Bytes raw; std::vector<Event> want, have; std::string section; const std::string file = path.substr(0, path.rfind("/stage0/")) + "/power/btif.txt";
      if (ok(load(file, raw), "%s is not there", file.c_str())) {
        for (const std::string &l : lines(raw)) {
          uint32_t at = 0, v = 0; if (l.compare(0, 5, "=====") == 0) section = l;
          if (sscanf(l.c_str(), "W %x <- %x", &at, &v) != 2) continue;
          if (section.find("rx_mode_ctrl") != section.npos || section.find("tx_mode_ctrl") != section.npos) { allowed[14].seen++; continue; }
          if (section.find("raise_wak_sig") != section.npos) { ok(at == kBtif + 0x64, "btif.txt: the pulse writes %#x", at); allowed[16].seen++; continue; }
          if (at == kBtif + 0x04) { if (v) allowed[15].seen++; continue; }
          want.push_back({ kRegister, at, v, 0, 0 });
        }
        for (const Event &e : r.events) { if (e.at == kBtif) break; if (e.at >> 12 == kBtif >> 12 && e.at != kBtif + 0x04) have.push_back(e); }
        want = shorter(want); have = shorter(have);
        for (size_t i = 0; i < want.size() || i < have.size(); i++) if (!ok(i < want.size() && i < have.size() && want[i] == have[i], "serial link set-up, step %zu: vendor %s, ours %s", i, i < want.size() ? show(want[i], a) : "nothing", i < have.size() ? show(have[i], b) : "nothing")) break;
      }
    }
  }
  r.rules("trace"); r.off("trace");
  return same;
}
static void trace(const std::string &dir)
{
  begin("TRACE");
  for (const char *f : { "on", "off" }) {
    Bytes raw; const std::string path = dir + "/power/sequence-" + f + ".tsv"; if (!ok(load(path, raw), "%s is not there", path.c_str())) continue;
    for (const Row &row : kRows) if (!strcmp(row.file, f)) {
      std::string found; for (const std::string &l : lines(raw)) if (l.compare(0, strlen(row.step) + 1, std::string(row.step) + "\t") == 0) found = l;
      for (const char *h : row.has) ok(found.find(h) != found.npos, "sequence-%s.tsv row %s does not say \"%s\"", f, row.step, h);
    }
  }
  uint32_t masks = 0, tables = 0, n = compareTrace(dir + "/stage0/trace7d-0.txt", 0, masks, tables); n += compareTrace(dir + "/stage0/trace7d-1.txt", ~0u, masks, tables);
  uint32_t used = 0;
  for (size_t i = 1; i < sizeof allowed / sizeof *allowed; i++) used += ok(allowed[i].seen, "listed difference %zu never occurs: %s", i, allowed[i].what);
  end(text("%u writes equal to the vendor's (%u from the two traces, %u where the traces have a name and the tables the values; %u also by their masks), %u listed differences seen", n, n - tables, tables, masks, used));
}

// ==== 2 WIRE ====
static void wire()
{
  begin("WIRE");
  // STUDY section 6 (commands) and section 3 (frame, last command)
  static const std::vector<Bytes> want = {
    { 0x80, 0x40, 0x05, 0x00, 0x01, 0x04, 0x01, 0x00, 0x04, 0x00, 0x00 },
    { 0x80, 0x40, 0x08, 0x00, 0x01, 0x02, 0x04, 0x00, 0x10, 0x03, 0xc0, 0x0e, 0x00, 0x00 },
    { 0x80, 0x40, 0x05, 0x00, 0x01, 0x14, 0x01, 0x00, 0x01, 0x00, 0x00 },
    { 0x80, 0x40, 0x08, 0x00, 0x01, 0x10, 0x04, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x80, 0x40, 0x08, 0x00, 0x01, 0x10, 0x04, 0x00, 0x1f, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x80, 0x40, 0x08, 0x00, 0x01, 0x10, 0x04, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x80, 0x40, 0x06, 0x00, 0x01, 0x05, 0x02, 0x00, 0x02, 0x02, 0x00, 0x00 },
  };
  size_t bytes = 0;
  for (uint32_t fill : { 0u, ~0u }) {
    Rig r(fill, &madeUp()); Ids ids = {}; ok(r.conn.start(madeUp().files(), ids), "start: %s at %s", t30conn::name(r.conn.fault()), r.conn.where()); r.rules("start");
    ok(r.wire.size() == want.size(), "%zu commands, expected %zu", r.wire.size(), want.size());
    for (size_t i = 0; i < want.size() && i < r.wire.size(); i++) { ok(r.wire[i] == want[i], "command %zu has other bytes", i); bytes += want[i].size(); }
    Bytes all, sent; for (auto &w : want) all.insert(all.end(), w.begin(), w.end()); for (auto &e : r.events) if (e.what == kRegister && e.at == kBtif) sent.push_back(static_cast<uint8_t>(e.value));
    ok(all == sent, "%zu bytes in the transmitter, expected %zu", sent.size(), all.size());
    ok(!r.wrote(kBtif + 0x64) && !r.chip.pulses, "+0x64 written %u times although the MCU answers", r.wrote(kBtif + 0x64)); ok(r.said(text("serial link: +64 %#x", fill).c_str()) == 1, "the value of +0x64 is not in the log");
    ok(!r.said("something else") && !r.said("goes on without it") && !r.said("connsys: processor: "), "lines about trouble in a good start"); ok(!r.said("crash words") && !r.said("the firmware says"), "a good start tells of a crash");
    r.conn.off(); r.rules("off"); r.off("off");
  }
  end(text("7 commands, %zu bytes", bytes));
}

// ==== 3 PARSERS ====
static uint32_t crc32(const uint8_t *p, size_t n) { uint32_t c = ~0u; while (n--) { c ^= *p++; for (int i = 0; i < 8; i++) c = c >> 1 ^ (c & 1 ? 0xedb88320 : 0); } return ~c; }
static void word(Bytes &b, size_t at, uint32_t v) { for (int i = 0; i < 4; i++) b[at + i] = static_cast<uint8_t>(v >> 8 * i); }
struct Piece { uint32_t address, bytes; uint8_t feature; };
static void seal(Bytes &b) { word(b, b.size() - 4, crc32(b.data(), b.size() - 4)); }
static Bytes wifiFile(const std::vector<Piece> &pieces, uint32_t between = 0x88)      // firmware.txt A
{
  Bytes b; for (auto &p : pieces) for (uint32_t i = 0; i < p.bytes; i++) b.push_back(static_cast<uint8_t>(dice()));
  b.insert(b.end(), between, 0x33);
  for (auto &p : pieces) { const size_t at = b.size(); b.insert(b.end(), 40, 0); word(b, at + 16, p.address); word(b, at + 20, p.bytes); b[at + 24] = p.feature; }
  const size_t t = b.size(); b.insert(b.end(), 36, 0); b[t] = 0x0e; b[t + 2] = static_cast<uint8_t>(pieces.size()); b[t + 3] = 2; b[t + 4] = 1; memcpy(&b[t + 7], "tk__000200", 10); memcpy(&b[t + 17], "20990102030405", 14);
  seal(b); return b;
}
// The parser sees a piece of the heap that is exactly as long as the file, at an odd address: the address sanitizer finds each byte read beside it.
struct Exact { uint8_t *all, *p; size_t n; Exact(const Bytes &b, size_t size, size_t shift) : all(static_cast<uint8_t *>(malloc(size + shift + !(size + shift)))), p(all + shift), n(size) { if (size) memcpy(p, b.data(), size); } ~Exact() { free(all); } Exact(const Exact &) = delete; };
static const char *ram(const Bytes &b, size_t size, t30conn::RamFile &out, size_t shift = 0)
{
  Exact e(b, size, shift); const char *why = t30conn::parseRamFile(e.p, e.n, out);
  if (!why) {
    const Kind *k = out.type == 4 ? &kMcu : out.type == 0 ? &kBt : out.type == 3 ? &kWifi : nullptr;
    ok(k && out.offset == k->offset && out.bytes == size - 48 && out.bytes <= k->place && out.payload == e.p + 48 && out.date == e.p, "RAM file taken with type %u offset %#x bytes %u of a file of %zu", out.type, out.offset, out.bytes, size);
  }
  return why;
}
static const char *image(const Bytes &b, size_t size, t30conn::WifiImage &out, size_t shift = 0)
{
  Exact e(b, size, shift); const char *why = t30conn::parseWifiImage(e.p, e.n, out);
  if (!why) {
    bool good = out.regions && out.regions <= 8 && !out.version[10] && !out.build[15]; uint64_t at = 0;
    for (uint32_t i = 0; good && i < out.regions; i++) { const auto &r = out.region[i]; good = r.at == at; at += r.bytes; if (r.feature & 0x80) good &= r.address >= 0xf02e0000 && uint64_t(r.address) + r.bytes <= 0xf0500000; }
    ok(good && at + out.regions * 40 + 36 <= size, "image taken although its regions do not fit");
  }
  return why;
}
static void parsers(const std::string &firmware)
{
  begin("PARSERS");
  t30conn::RamFile f = {}; t30conn::WifiImage w = {}; uint32_t cut = 0, damaged = 0, taken = 0;
  for (const Kind *k : { &kMcu, &kBt, &kWifi }) {
    const Bytes good = ramFile(*k, 64);
    for (size_t shift = 0; shift < 4; shift++) { const char *why = ram(good, good.size(), f, shift); ok(!why, "%s: refused: %s", k->name, why); }
    for (size_t n = 0; n < good.size(); n++, cut++) { const char *why = ram(good, n, f); if (n <= 48) ok(why, "%s cut to %zu bytes is taken", k->name, n); }      // there is no length in the header: a shorter payload can not be seen
    auto spoiled = [&](size_t at, uint8_t v, const char *what) { Bytes b = good; b[at] = v; ok(ram(b, b.size(), f), "%s: taken with %s", k->name, what); };
    for (size_t i = 16; i < 20; i++) spoiled(i, 'x', "another platform");
    spoiled(20, 0x8b, "another hardware version"); spoiled(21, 1, "another hardware version"); spoiled(22, 0x00, "another software version"); spoiled(23, 1, "another software version");
    spoiled(25, 1, "another address"); spoiled(26, static_cast<uint8_t>((k->offset >> 16) + 1), "another address"); spoiled(31, 5, "an unknown type"); spoiled(27, 0x7d, "a host address"); for (size_t i = 28; i < 31; i++) spoiled(i, 1, "more in the type's high bytes"); spoiled(31, k->type == 3 ? 4 : 3, "another file's type");
    ok(!ram(ramFile(*k, k->place), 48 + k->place, f), "%s: refused although it just fits", k->name); ok(ram(ramFile(*k, k->place + 4), 52 + k->place, f), "%s: taken although it is too long for its place", k->name);
    for (int i = 0; i < 20000; i++, damaged++) { Bytes b = good; for (uint32_t n = 1 + dice() % 3; n--;) b[dice() % 48] ^= static_cast<uint8_t>(1u << dice() % 8); taken += !ram(b, dice() % 8 ? b.size() : dice() % (b.size() + 1), f, dice() % 4); }
  }
  ok(t30conn::parseRamFile(nullptr, 0, f), "RAM file: nothing is taken"); ok(t30conn::parseWifiImage(nullptr, 0, w), "image: nothing is taken");
  const std::vector<Piece> five = { { 0x77000, 48, 0x27 }, { 0x2013400, 16, 7 }, { 0x40100000, 33, 7 }, { 0xf02f0000, 100, 0x80 }, { 0xf0386000, 64, 0x80 } };
  const Bytes good = wifiFile(five);
  for (size_t shift = 0; shift < 4; shift++) { const char *why = image(good, good.size(), w, shift); ok(!why, "image: refused: %s", why); }
  ok(w.regions == 5 && w.region[2].address == 0x40100000 && w.region[2].bytes == 33 && w.region[4].at == 197 && w.region[4].feature == 0x80 && !strcmp(w.version, "tk__000200") && !strcmp(w.build, "20990102030405"), "image: wrong numbers");
  for (size_t n = 0; n < good.size(); n++, cut++) ok(image(good, n, w), "image cut to %zu bytes is taken", n);
  auto refused = [&](std::vector<Piece> p, const char *what) { ok(image(wifiFile(p), wifiFile(p).size(), w), "image: taken with %s", what); };
  auto accepted = [&](std::vector<Piece> p, const char *what) { const Bytes b = wifiFile(p); const char *why = image(b, b.size(), w); ok(!why, "image: refused with %s: %s", what, why); };
  { Bytes b = good; b[5] ^= 1; ok(image(b, b.size(), w), "image: taken with a wrong checksum"); }
  refused({}, "no region"); refused(std::vector<Piece>(9, { 0x77000, 16, 7 }), "nine regions"); accepted(std::vector<Piece>(8, { 0x77000, 16, 7 }), "eight regions");
  accepted({ { 0xf02e0000, 64, 0x80 } }, "the first address allowed"); refused({ { 0xf02dffc0, 128, 0x80 } }, "a region that begins too low"); accepted({ { 0xf04fffc0, 64, 0x80 } }, "the last address allowed"); refused({ { 0xf04fffc0, 68, 0x80 } }, "a region beyond the 5 MB");
  refused({ { 0x7d2f0000, 64, 0x80 } }, "a host address"); refused({ { 0xffffffc0, 128, 0x80 } }, "an address that wraps"); refused({ { 0, 64, 0x80 } }, "address 0");
  for (uint32_t n : { 0xffffffffu, 0x80000000u, 0xffffff00u, 1000u, 0x7fffffffu })
    for (int i = 0; i < 5; i++) { Bytes b = good; word(b, b.size() - 36 - 40 * (5 - i) + 20, n); seal(b); ok(image(b, b.size(), w), "image: taken with a region of %#x bytes", n); }
  { Bytes b = wifiFile({ { 0x77000, 64, 7 }, { 0x77000, 64, 7 } }); const size_t t = b.size() - 36 - 80; word(b, t + 20, 0x80000040); word(b, t + 60, 0x80000040); seal(b); ok(image(b, b.size(), w), "image: taken with sizes whose sum wraps"); }
  refused({ { 0x77000, 0, 7 }, { 0x77000, 16, 7 } }, "an empty region"); refused({ { 0xf02f0002, 64, 0x80 } }, "a region for the 5 MB at an odd address");
  { Bytes b = wifiFile({ { 0x77000, 64, 7 }, { 0x77000, 64, 7 } }); word(b, b.size() - 36 - 40 + 20, 60); seal(b); ok(image(b, b.size(), w), "image: taken although 4 bytes belong to no region"); }
  { const Bytes b = wifiFile({ { 0x77000, 64, 7 } }, 0); ok(image(b, b.size(), w), "image: taken without the 0x88 bytes about the release"); }
  for (size_t at : { size_t(0), size_t(3) }) { Bytes b = good; b[b.size() - 36 + at] ^= 1; seal(b); ok(image(b, b.size(), w), "image: taken with another %s", at ? "format" : "chip"); }
  { Bytes b = wifiFile({ { 0x77000, 0x1000000, 7 } }); ok(image(b, b.size(), w), "image: taken with more than 16 MB"); }
  // short files whose checksum, chip and format are right: the number of regions alone says that the table begins before the file
  for (size_t n = 36; n <= 500; n++) for (uint32_t k = 1; k <= 8; k++, cut++) { Bytes b(n); b[n - 36] = 0x0e; b[n - 34] = static_cast<uint8_t>(k); b[n - 33] = 2; seal(b); ok(image(b, n, w), "image: taken with %zu bytes and %u regions", n, k); }
  for (int i = 0; i < 60000; i++, damaged++) {      // the checksum is made right again, so that the damage is seen by the rest
    Bytes b = good; const size_t table = 236; for (uint32_t n = 1 + dice() % 3; n--;) { uint8_t &x = b[b.size() - 5 - dice() % (table - 4)]; x = dice() % 2 ? static_cast<uint8_t>(dice()) : static_cast<uint8_t>(x ^ 1u << dice() % 8); }
    if (dice() % 8 == 0) b.resize(4 + dice() % (b.size() - 4));
    if (dice() % 16) seal(b);
    taken += !image(b, b.size(), w, dice() % 4);
  }
  for (int i = 0; i < 20000; i++, damaged++) { Bytes b(dice() % 200); for (auto &x : b) x = static_cast<uint8_t>(dice()); if (b.size() >= 36) { if (dice() % 2) { b[b.size() - 36] = 0x0e; b[b.size() - 34] &= 7; b[b.size() - 33] = 2; } seal(b); } taken += !image(b, b.size(), w); taken += !ram(b, b.size(), f); }

  // the real files: numbers as printed by work/wifi/firmware/fwparse.py
  struct RealRam { const char *file; const Kind *kind; uint32_t size; const char *date; };
  static const RealRam rams[] = {
    { "soc2_2_ram_bt_1d_1_hdr.bin", &kBt, 689252, "20231117173348" }, { "soc2_2_ram_bt_1e_1_hdr.bin", &kBt, 690932, "20231117173307" }, { "soc2_2_ram_mcu_1d_1_hdr.bin", &kMcu, 198008, "2311171729010000" },
    { "soc2_2_ram_mcu_1e_1_hdr.bin", &kMcu, 197920, "2311171729010000" }, { "soc2_2_ram_wifi_1d_1_hdr.bin", &kWifi, 241416, "2311171729010000" }, { "soc2_2_ram_wifi_1e_1_hdr.bin", &kWifi, 243520, "2311171729010000" } };
  struct RealImage { const char *file; uint32_t size, crc; const char *build; t30conn::Region r[5]; };
  static const RealImage images[] = {
    { "WIFI_RAM_CODE_soc2_2_1d_1.bin", 695828, 0xc4315777, "20231117173524", { { 0x77000, 0xdf0, 0, 0x27 }, { 0x2013400, 0x110, 0xdf0, 7 }, { 0x40100000, 0x2660, 0xf00, 7 }, { 0xf02f0000, 0x7ec80, 0x3560, 0x80 }, { 0xf0386000, 0x27ac0, 0x821e0, 0x80 } } },
    { "WIFI_RAM_CODE_soc2_2_1e_1.bin", 690772, 0x734003b2, "20231117173459", { { 0x77000, 0xdf0, 0, 0x27 }, { 0x2013400, 0x110, 0xdf0, 7 }, { 0x40100000, 0x27f0, 0xf00, 7 }, { 0xf02f0000, 0x7de50, 0x36f0, 0x80 }, { 0xf0386000, 0x273a0, 0x81540, 0x80 } } } };
  uint32_t real = 0, missing = 0; Bytes b;
  for (auto &t : rams) {
    if (!load(firmware + "/" + t.file, b)) { missing++; continue; }
    real++; const char *why = ram(b, b.size(), f); char date[17] = {}; memcpy(date, b.data(), 16);
    ok(!why && b.size() == t.size && f.offset == t.kind->offset && f.type == t.kind->type && f.bytes == t.size - 48 && !strcmp(date, t.date), "%s: %s, %zu bytes, offset %#x, type %u", t.file, why ? why : "taken", b.size(), f.offset, f.type);
  }
  for (auto &t : images) {
    if (!load(firmware + "/" + t.file, b)) { missing++; continue; }
    real++; const char *why = image(b, b.size(), w);
    if (!ok(!why, "%s refused: %s", t.file, why)) continue;
    ok(b.size() == t.size && w.regions == 5 && w.crc == t.crc && !strcmp(w.version, "tk__000200") && !strcmp(w.build, t.build), "%s: %u regions, crc %#x, version %s, build %s", t.file, w.regions, w.crc, w.version, w.build);
    for (int i = 0; i < 5; i++) ok(w.region[i].address == t.r[i].address && w.region[i].bytes == t.r[i].bytes && w.region[i].at == t.r[i].at && w.region[i].feature == t.r[i].feature, "%s: region %d is %#x, %#x bytes at %#x", t.file, i, w.region[i].address, w.region[i].bytes, w.region[i].at);
    for (int i = 0; i < 60; i++, cut++) { const size_t n = i < 40 ? b.size() - 1 - i : dice() % b.size(); ok(image(b, n, w), "%s cut to %zu bytes is taken", t.file, n); }
  }
  if (missing) { skipped++; printf("PARSERS   LEFT OUT: %u of 8 firmware files are not in %s\n", missing, firmware.c_str()); }
  end(text("%u real files, %u cuts, %u damaged files of which %u still made sense", real, cut, damaged, taken));
}

// ==== 4 FAULTS ====
static constexpr uint32_t is(Fault f) { return 1u << static_cast<uint32_t>(f); }
static std::string names(uint32_t set) { std::string s; for (uint32_t i = 0; i < 32; i++) if (set >> i & 1) s += (s.empty() ? "" : " or ") + std::string(t30conn::name(static_cast<Fault>(i))); return s; }
static uint32_t faultCases = 0, secondOff = 0; static uint64_t slowest = 0;
using Change = std::function<void(Rig &)>;

// One run with one fault: the reason is the expected one, no broken rule, everything off again. want 0: the run has to succeed all the same.
static void one(const std::string &name, bool start, uint32_t want, const Change &change, const Files *files = nullptr, const Change &after = nullptr, uint64_t least = 0, uint64_t most = 40000000)
{
  for (uint32_t fill : { 0u, ~0u }) {
    if (kSlow && fill) continue;
    faultCases++;
    const std::string who = (start ? "start, " : "probe, ") + name + (fill ? " (registers read ones)" : "");
    Rig r(fill, start ? &madeUp() : nullptr); change(r); Ids ids = {}; const uint64_t t0 = r.chip.now();
    const bool good = start ? r.conn.start(files ? *files : madeUp().files(), ids) : r.conn.probe(ids);
    const uint64_t took = r.chip.now() - t0; slowest = took > slowest ? took : slowest; ok(took >= least && took < most, "%s: took %llu us", who.c_str(), static_cast<unsigned long long>(took));
    r.rules(who.c_str());
    if (!want) {
      ok(good, "%s: should have worked, but: %s at %s", who.c_str(), t30conn::name(r.conn.fault()), r.conn.where());
      if (start && good) { ok(r.conn.on() && r.chip.running(), "%s: not on after a good start", who.c_str()); ok(r.conn.off(), "%s: off failed", who.c_str()); }
    } else {
      ok(!good, "%s: was not noticed", who.c_str());
      ok(want & is(r.conn.fault()), "%s: reason %s at %s, expected %s", who.c_str(), t30conn::name(r.conn.fault()), r.conn.where(), names(want).c_str());
      ok(r.conn.where() && *r.conn.where(), "%s: no step named", who.c_str()); ok(!r.conn.on(), "%s: still says on", who.c_str());
      // before it goes off: the processor's registers if it was let go, the serial link's if that was set up; else neither (they could not be read)
      const uint32_t told = r.letGo(), link = r.wrote(kBtif + 0x0c); ok(r.said("connsys: processor: ") == told && r.said("connsys: its log: 0x120 0x3450 0x67 0x89ab bytes written") == told && r.chip.counterReads == 5 * told, "%s: %u lines about the processor, expected %u; program counter read %u times", who.c_str(), r.said("connsys: processor: "), told, r.chip.counterReads);
      ok(r.said("connsys: serial link: +08 ") == link, "%s: %u lines about the serial link, expected %u", who.c_str(), r.said("connsys: serial link: +08 "), link);
    }
    if (after) after(r);
    r.off(who.c_str()); const Fault first = r.conn.fault();
    ok(r.conn.off(), "%s: a second off says no", who.c_str()); r.off(who.c_str()); r.rules(who.c_str()); ok(r.conn.fault() == first, "%s: the first reason is lost", who.c_str());
  }
}
static void both(const std::string &name, uint32_t want, const Change &c, uint64_t least = 0, uint64_t most = 40000000) { one(name, false, want, c, nullptr, nullptr, least, most); one(name, true, want, c, nullptr, nullptr, least, most); }

static void faultsOn()
{
  begin("SUPPLIES");
  for (uint32_t v : { 0x000u, 0xb00u, 0xd00u, 0xf00u }) both(text("1.8 V field %#x", v), is(Fault::Supply18Volt), [=](Rig &r) { r.chip.fault.volt18 = static_cast<uint16_t>(v); });
  { Rig r; r.chip.fault.volt18 = 0xb00; Ids ids; r.conn.probe(ids); uint32_t supplies = 0; for (auto &e : r.events) supplies += e.what == kPmic || (e.what == kRegister && e.at >> 24 != 0x10) || (e.what == kRegister && e.at == kDomain); ok(!supplies, "1.8 V field wrong: %u writes to PMIC, domain or chip all the same", supplies); }
  for (uint32_t a : { 0x1c58u, 0x1c5au, 0x1c60u, 0x1d1cu, 0x1d1eu, 0x1d24u, 0x1e28u }) both(text("PMIC %#x does not take its value", a), is(Fault::SupplyReadback), [=](Rig &r) { r.chip.fault.pmicStuck = static_cast<uint16_t>(a); });
  for (uint32_t a : { 0x1c66u, 0x1d2cu }) both(text("PMIC %#x: state bit never comes", a), is(Fault::SupplyReadback), [=](Rig &r) { r.chip.fault.pmicNoState = static_cast<uint16_t>(a); });
  // every single PMIC call fails once; a write that fails may have reached the register or not
  uint32_t total[2] = {};
  for (int start = 0; start < 2; start++) {
    { Rig r(0, start ? &madeUp() : nullptr); Ids ids; ok(start ? r.conn.start(madeUp().files(), ids) && r.conn.off() : r.conn.probe(ids), "a clean run failed"); total[start] = r.chip.pmicCalls; }
    for (uint32_t n = 1; n <= total[start]; n++) for (int lands = 0; lands < 2; lands++) {
      faultCases++; const std::string who = text("%s, PMIC call %u of %u fails%s", start ? "start" : "probe", n, total[start], lands ? " but the write arrives" : "");
      Rig r(0, start ? &madeUp() : nullptr); r.chip.fault.pmicFailAt = n; r.chip.fault.pmicFailedWriteLands = lands; Ids ids;
      const bool good = start ? r.conn.start(madeUp().files(), ids) : r.conn.probe(ids);
      if (start && good) r.conn.off(); else ok(!good, "%s: was not noticed", who.c_str());
      ok(r.conn.fault() == Fault::Pmic, "%s: reason %s at %s", who.c_str(), t30conn::name(r.conn.fault()), r.conn.where());
      ok(r.chip.domainOff() && r.chip.held(), "%s: domain or reset", who.c_str()); r.rules(who.c_str());
      // The very last call is the read-back after the last switching off: off in truth, but not known, so supplied() has to stay true. Never the other way round.
      ok(r.conn.supplied() || r.chip.suppliesOff(), "%s: a supply is on and not known", who.c_str());
      ok(r.conn.supplied() != r.chip.suppliesOff() || lands || n == total[start], "%s: supplied() says %d", who.c_str(), r.conn.supplied());
      if (!r.chip.allOff() || r.conn.supplied()) { secondOff++; ok(r.said("off has to be called again") == 1, "%s: no line that a supply is still on", who.c_str()); r.conn.off(); }                // the failure was in the way off: the next off() has to finish it
      ok(!r.conn.supplied(), "%s: supplied() after the last off", who.c_str());
      r.off(who.c_str()); r.rules(who.c_str());
    }
  }
  end(text("PMIC calls: probe %u, start and off %u; %u failures in the way off needed a second off()", total[0], total[1], secondOff));

  begin("CHIP");
  for (uint32_t m = 1; m < 4; m++) both(text("status word(s) %u never come", m), is(Fault::DomainOn), [=](Rig &r) { r.chip.fault.statusNeverOn = static_cast<uint8_t>(m); }, 1000000, 1500000);      // D9: 1 s
  { Rig r; r.chip.fault.statusNeverOn = 3; Ids ids; r.conn.probe(ids); ok(!r.wrote(kProtectSet) && !r.wrote(kProtect2Set) && !r.wrote(kProtectClear) && !r.wrote(kProtect2Clear) && !r.wrote(kCcifAck), "domain never came up, but protection or PCCIF4 was written (D8)"); }
  for (uint32_t v : { 0x0u, 0x10000u, 0x20000u }) both(text("clock check reads %#x", v), is(Fault::Clock), [=](Rig &r) { r.chip.fault.clockCheck = v; });
  // The contract does not say whether this has to be a fault. It has to end well: PCCIF4 is not touched then (the model counts that), and all is off afterwards.
  for (uint32_t fill : { 0u, ~0u }) for (int start = 0; start < 2; start++) {
    faultCases++; const char *who = start ? "start, ccif4 clock does not start" : "probe, ccif4 clock does not start"; Rig r(fill, start ? &madeUp() : nullptr); r.chip.fault.ccifStuck = true; Ids ids;
    const bool good = start ? r.conn.start(madeUp().files(), ids) : r.conn.probe(ids); ok(good || r.conn.fault() == Fault::Clock, "%s: reason %s", who, t30conn::name(r.conn.fault())); if (start) ok(r.conn.off(), "%s: off failed", who); r.off(who); r.rules(who);
  }
  for (uint32_t v : { 0x0u, 0xffffffffu, 0x10080000u, 0x100c0001u }) both(text("chip id %#x", v), is(Fault::ChipId), [=](Rig &r) { r.chip.fault.chip = v; });
  both("configuration 2", is(Fault::ChipId), [](Rig &r) { r.chip.fault.config = 2; }); both("hardware version 0x8b00", is(Fault::ChipId), [](Rig &r) { r.chip.fault.hw = 0x8b00; }); both("firmware version 0x8a01", is(Fault::ChipId), [](Rig &r) { r.chip.fault.fw = 0x8a01; });
  for (uint32_t v : { 0x6635u, 0x0u, 0xffffu }) both(text("A-die id %#x", v), is(Fault::Adie), [=](Rig &r) { r.chip.fault.adie = v; });
  both("A-die SPI never idle", is(Fault::Adie), [](Rig &r) { r.chip.fault.spiNeverIdle = true; }); both("A-die SPI never answers", is(Fault::Adie), [](Rig &r) { r.chip.fault.spiNeverReads = true; });
  // late, but inside the limits of D9 and of the vendor's code
  both("status words after 0.9 s", 0, [](Rig &r) { r.chip.fault.statusOnUs = 900000; }); both("status words go after 0.9 s", 0, [](Rig &r) { r.chip.fault.statusOffUs = 900000; });
  both("bus protection answers after 0.9 s", 0, [](Rig &r) { r.chip.fault.protectUs = 900000; });      // scpsys.dis 0x42f0-0x4314: 1 s
  both("chip id right at the 11th read", 0, [](Rig &r) { r.chip.fault.chipAt = 11; }); both("chip id right at the 12th read", is(Fault::ChipId), [](Rig &r) { r.chip.fault.chipAt = 12; });
  both("A-die SPI idle after 4.2 ms", 0, [](Rig &r) { r.chip.fault.spiIdleUs = 4200; }); both("A-die SPI answers after 4.2 ms", 0, [](Rig &r) { r.chip.fault.spiAnswerUs = 4200; });
  both("A-die SPI idle after 6 ms", is(Fault::Adie), [](Rig &r) { r.chip.fault.spiIdleUs = 6000; }); both("A-die SPI answers after 6 ms", is(Fault::Adie), [](Rig &r) { r.chip.fault.spiAnswerUs = 6000; });
  // the bus stays shut (0x100012ac does nothing): the first access to 0x18xxxxxx would hang; the model reports one
  both("the bus does not open", is(Fault::DomainOn), [](Rig &r) { r.chip.fault.protect2Stays = true; }, 0, 1000000);
  { Rig r; Ids ids; ok(r.conn.probe(ids) && r.said("bus protection 0x") == 1, "the two protection words are not in the log"); }
  // after a failed clock check nothing in 0x18xxxxxx but the check itself; the bit of 0x1800701c only after the reset was let go
  for (int start = 0; start < 2; start++) { Rig r(0, start ? &madeUp() : nullptr); r.chip.fault.clockCheck = 0; Ids ids; if (start) r.conn.start(madeUp().files(), ids); else r.conn.probe(ids); ok(!r.wrote(kWakeMcu), "0x1800701c written although the reset was never let go"); }
  { Rig r(0xfffffffe); r.chip.set(kSpmKey, 0xfffffffe); Ids ids; ok(r.conn.probe(ids) && r.wrote(kSpmKey) == 1, "SPM key with bit 0 = 0 and all others 1: %u writes", r.wrote(kSpmKey)); r.rules("SPM key 0xfffffffe"); }
  // the reset can not be held, a window does not take its value
  for (int start = 0; start < 2; start++) {
    faultCases++; const char *who = start ? "start, the reset does not hold" : "probe, the reset does not hold"; Rig r(0, start ? &madeUp() : nullptr); r.chip.set(kReset, r.chip.get(kReset) & ~uint32_t(kHeld)); r.chip.fault.resetStuck = true; Ids ids;
    ok(!(start ? r.conn.start(madeUp().files(), ids) : r.conn.probe(ids)) && r.conn.fault() == Fault::DomainOn, "%s: reason %s", who, t30conn::name(r.conn.fault())); ok(!r.wrote(kDomain) && r.chip.suppliesOff(), "%s: domain written, or supplies on", who);
    ok(!r.conn.off(), "%s: off says yes", who); r.chip.fault = Faults(); ok(r.conn.off(), "%s: off failed %s", who, kReset0); r.off(who); r.rules(who);
  }
  for (int which = 0; which < 2; which++) one(which ? "second window does not take its value" : "first window does not take its value", true, is(Fault::Memory), [=](Rig &r) { (which ? r.chip.fault.remapPeriStuck : r.chip.fault.remapEmiStuck) = true; r.chip.set(which ? kRemapPeri : kRemapEmi, 0); }, nullptr,
    [](Rig &r) { for (auto &e : r.events) if (e.what == kRegister && e.at == kReset) ok(e.value & kHeld, "the reset was let go with a wrong window"); });
  end("domain, bus, clock check, ids, A-die, reset, windows");

  begin("COPY");
  auto stuck = [](Rig &r, uint32_t offset) { const uint32_t v = madeUp().image[offset / 4], bit = 1u << (offset / 4 * 7 & 31); r.chip.fault.memoryAt = kConn + offset; if (v & bit) r.chip.fault.memoryAnd = ~bit; else r.chip.fault.memoryOr = bit; };
  for (uint32_t at : { 0x0u, 0x2000u, 0x4000u, 0x170000u, 0x178ffcu, 0x2a0000u, 0x2a5004u, 0x88320u, 0x88300u, 0x8831cu }) one(text("one wrong bit at +%#x", at), true, is(Fault::Copy), [=](Rig &r) { stuck(r, at); });
  for (auto &w : Set::logTable()) one(text("one wrong bit in the log's table at +%#x", w.first), true, is(Fault::Copy), [=](Rig &r) { stuck(r, w.first); }, nullptr, [](Rig &r) { ok(!r.letGo(), "the reset was let go with a wrong table"); });
  const Set &g = madeUp();
  auto file = [&](const std::string &name, const Files &f) { one(name, true, is(Fault::File), [](Rig &) {}, &f); };
  for (int which = 0; which < 3; which++) {
    const Bytes &whole = which == 0 ? g.mcu : which == 1 ? g.bt : g.wifi; const Kind &k = which == 0 ? kMcu : which == 1 ? kBt : kWifi;
    auto with = [&](const uint8_t *p, size_t n) { Files f = g.files(); (which == 0 ? f.mcu : which == 1 ? f.bt : f.wifi) = p; (which == 0 ? f.mcuSize : which == 1 ? f.btSize : f.wifiSize) = n; return f; };
    for (size_t at : { size_t(17), size_t(20), size_t(23), size_t(26), size_t(31) }) { Bytes b = whole; b[at] ^= 0x41; file(text("%s file damaged at byte %zu", k.name, at), with(b.data(), b.size())); }
    file(text("%s file cut to 47 bytes", k.name), with(whole.data(), 47)); file(text("%s file without payload", k.name), with(whole.data(), 48)); file(text("%s file missing", k.name), with(nullptr, 0));
    const Bytes big = ramFile(k, k.place + 4); file(text("%s file too long", k.name), with(big.data(), big.size()));
    const Bytes &other = which == 0 ? g.bt : which == 1 ? g.wifi : g.mcu; file(text("another file in place of %s", k.name), with(other.data(), other.size()));
  }
  end("read-back, damaged and exchanged files");
}

static void faultsSerial()
{
  begin("MCU");
  one("never 0x1D1E", true, is(Fault::NotReady), [](Rig &r) { r.chip.fault.neverReady = true; }, nullptr, [](Rig &r) {
    ok(r.chip.readyPolls == 41 && r.chip.readyReads == 42, "never 0x1D1E: %u looks 5.5 ms apart, %u in all, expected 41 (D9) and one for the log", r.chip.readyPolls, r.chip.readyReads);
    ok(r.said("0x1800216c 0x101, program counter 0x12344 0x12348 0x1234c 0x12350 0x12354") == 1, "never 0x1D1E: state and five program counters are not in the log (D9)"); });
  one("0x1D1E at the 41st read", true, 0, [](Rig &r) { r.chip.fault.readyUs = 219000; });
  one("0x1D1E after 200 ms", true, 0, [](Rig &r) { r.chip.fault.readyUs = 200000; }); one("0x1D1E after 400 ms", true, is(Fault::NotReady), [](Rig &r) { r.chip.fault.readyUs = 400000; });
  end("0x1D1E early, late, never");

  begin("SERIAL");
  one("serial link's clock does not start", true, is(Fault::Clock), [](Rig &r) { r.chip.fault.btifStuck = true; }); one("serial link's clock starts after 0.9 ms", true, 0, [](Rig &r) { r.chip.fault.btifUs = 900; });
  for (uint32_t n : { 0u, 1u, 11u, 40u, 80u }) one(text("transmitter never empty after %u bytes", n), true, is(Fault::SerialSend), [=](Rig &r) { r.chip.fault.txEmptyFor = n; });
  // What becomes of an answer that is not good depends on the command: 0 (query) is asked once more after a pulse if nothing usable came, and is needed; 2 (calibration) is needed; the others are not.
  enum Kind : uint8_t { kFine, kNothing, kRefused, kForever };      // good; no answer that counts; an answer that says no; noise without an end
  struct T { const char *name; Trick trick; Kind kind; };
  static const T tricks[] = {
    { "no answer", kSilent, kNothing }, { "answer ends in the middle", kCutShort, kNothing }, { "answer to another command", kWrongOp, kNothing }, { "answer does not begin with 02", kNotAnEvent, kNothing },
    { "bad status", kBadStatus, kRefused }, { "length does not fit", kBadLength, kRefused }, { "answer too long", kTooLong, kNothing },
    { "answer in two parts", kSplit, kFine }, { "noise before the answer", kNoise, kFine }, { "foreign frames before the answer", kForeign, kFine }, { "other bytes after the status", kOtherTail, kFine },
    { "noise without an end", kEndless, kForever }, { "answer without a status byte", kNoStatus, kRefused }, { "stray 0x80 and broken headers before the answer", kStray, kFine }, { "foreign frame of 1000 bytes before the answer", kLongForeign, kFine },
    { "fourth byte is the sum", kSumHeader, kFine }, { "a frame with another fourth byte, then the answer", kOddHeader, kFine }, { "answer of 1024 bytes", kFull, kFine }, { "answer of 1025 bytes", kOverFull, kNothing } };
  constexpr uint32_t receive = is(Fault::SerialReceive), answer = is(Fault::Answer);
  // commands sent, pulses, lines "goes on without it", complete frames passed over, the step a failed start names
  auto count = [](Rig &r, const std::string &who, uint32_t commands, uint32_t pulses, uint32_t without, uint32_t others, uint32_t failedAt = 99) {
    ok(r.chip.commands == commands && r.chip.pulses == pulses && r.wrote(kBtif + 0x64) == 2 * pulses, "%s: %u commands (expected %u), %u pulses (%u), %u writes to +0x64", who.c_str(), r.chip.commands, commands, r.chip.pulses, pulses, r.wrote(kBtif + 0x64));
    ok(r.said("the start goes on without it") == without && r.said("something else of") == others, "%s: went on without %u (expected %u), passed over %u (%u)", who.c_str(), r.said("the start goes on without it"), without, r.said("something else of"), others);
    if (failedAt != 99) ok(!strcmp(r.conn.where(), t30conn::kCommands[failedAt].what), "%s: failed at %s", who.c_str(), r.conn.where()); };
  for (const T &t : tricks) for (uint32_t at = 0; at < 7; at++) {
    const bool query = at == 0, cal = at == 2, other = t.trick == kWrongOp || t.trick == kNotAnEvent; const std::string who = text("command %u: %s", at, t.name);
    uint32_t want = 0, commands = 7, pulses = 0, without = 0, others = 0, failedAt = 99;
    if (t.kind == kRefused) { if (query || cal) { want = answer; commands = at + 1; failedAt = at; } else without = 1; }
    if (t.kind == kNothing) { others = other; if (query) { pulses = 1; commands = 8; others++; } else if (cal) { want = receive; commands = at + 1; failedAt = at; } else without = 1; }      // the pulse's event is one more
    if (t.kind == kForever) { if (query) { want = receive; commands = 2; pulses = 1; failedAt = 0; } else if (at <= 2) { want = receive; commands = 3; failedAt = 2; without = at == 1; } else without = 7 - at; }
    one(who, true, want, [=](Rig &r) { r.chip.fault.trick = t.trick; r.chip.fault.trickAt = at; }, nullptr, [=](Rig &r) {
      count(r, who, commands, pulses, without, others, failedAt);
      // D12: other bytes than the vendor's are noted, once, and only where they are; commands 0, 2 and 6 have bytes after the state
      const uint32_t strange = r.said("not the vendor's"), due = t.trick == kFull || (t.trick == kOtherTail && (at == 0 || at == 2 || at == 6)); ok(strange == due, "command %u: %s: %u lines about other bytes, expected %u", at, t.name, strange, due);
      uint32_t bits = 0; if (without) for (uint32_t i = at; i < at + without; i++) bits |= 1u << i;
      ok(r.conn.missed() == bits, "command %u: %s: missed() %#x, expected %#x", at, t.name, r.conn.missed(), bits);
      if (t.trick == kOddHeader) ok(r.said("dropped for its fourth byte") == 1, "command %u: the dropped header is not in the log", at); }); }
  // the query twice without a usable answer: the end, after one pulse and not more
  for (const T &t : tricks) if (t.kind == kNothing || t.kind == kRefused) one(text("both queries: %s", t.name), true, t.kind == kNothing ? receive : answer, [=](Rig &r) { r.chip.fault.trick = t.trick; r.chip.fault.trickFor = 2; }, nullptr, [=](Rig &r) {
    const bool other = t.trick == kWrongOp || t.trick == kNotAnEvent; count(r, text("both queries: %s", t.name), t.kind == kNothing ? 2 : 1, t.kind == kNothing, 0, other ? 3 : t.kind == kNothing, 0); });
  // first nothing, then a refusal: the reason is the last one
  { Rig r(0, &madeUp()); r.chip.fault.asleep = true; r.chip.fault.trick = kBadStatus; r.chip.fault.trickAt = 1; Ids ids; ok(!r.conn.start(madeUp().files(), ids) && r.conn.fault() == Fault::Answer, "asleep, then refused: %s", t30conn::name(r.conn.fault())); count(r, "asleep, then refused", 2, 1, 0, 1, 0); r.off("asleep, then refused"); r.rules("asleep, then refused"); }
  // an MCU that sleeps answers after the pulse; one that never answers is given up after two times 2 s, 160 us and 20 ms
  one("the MCU answers only after a pulse", true, 0, [](Rig &r) { r.chip.fault.asleep = true; }, nullptr, [=](Rig &r) { count(r, "asleep", 8, 1, 0, 1); ok(r.said("waking the processor") == 1 && r.said("02 03 02 00 00 03") == 1, "asleep: pulse and its event are not in the log"); });
  one("the MCU never answers", true, receive, [](Rig &r) { r.chip.fault.deaf = true; }, nullptr, [=](Rig &r) { count(r, "deaf", 2, 1, 0, 0, 0); ok(r.wire.size() == 2 && r.wire[0] == r.wire[1], "deaf: other bytes in the second query"); }, 4020000, 5000000);
  // frames nobody asked for: 16 are passed over, the 17th ends this command
  for (uint32_t n : { 1u, 2u, 3u, 4u, 15u, 16u }) one(text("%u unasked frames before each answer", n), true, 0, [=](Rig &r) { r.chip.fault.unasked = n; }, nullptr, [=](Rig &r) { count(r, text("%u unasked", n), 7, 0, 0, 7 * n); });
  for (uint32_t at = 0; at < 7; at++) for (uint32_t n : { 16u, 17u }) { const std::string who = text("%u unasked frames before the answer to command %u", n, at); const bool much = n == 17;
    one(who, true, much && at == 2 ? receive : 0, [=](Rig &r) { r.chip.fault.unasked = n; r.chip.fault.unaskedAt = at; }, nullptr, [=](Rig &r) {      // the answer behind the 17 is dropped with the late bytes, so no later command meets it; after the query the pulse's event is one more
      if (!much) count(r, who, 7, 0, 0, 16); else if (at == 0) count(r, who, 8, 1, 0, 18); else if (at == 2) count(r, who, 3, 0, 0, 17, 2); else { count(r, who, 7, 0, 1, 17); ok(r.conn.missed() == 1u << at, "%s: missed %#x", who.c_str(), r.conn.missed()); } }); }
  one("17 unasked frames before each answer", true, receive, [](Rig &r) { r.chip.fault.unasked = 17; }, nullptr, [=](Rig &r) { count(r, "17 everywhere", 2, 1, 0, 17 + 17, 0); });      // the pulse's event and 16 of the 17 stand before the second query's answer
  // they do not make the limit longer: one event each 0.7 s, and no answer
  for (uint32_t at : { 0u, 2u, 3u }) for (uint32_t fill : { 0u, ~0u }) { Rig r(fill, &madeUp()); r.chip.fault.trick = kSilent; r.chip.fault.trickAt = at; r.chip.fault.trickFor = at ? 1 : 2; Ids ids; uint64_t from = 0, next = 0, last = 0; uint32_t spoken = 0; faultCases++;
    r.during = [&] { if (r.wire.size() != at + 1) return; const uint64_t t = last = r.chip.now(); if (!from) { from = t; next = t + 700000; } if (t >= next) { static constexpr uint8_t event[] = { 0x80, 0x40, 0x06, 0x00, 0x02, 0x03, 0x02, 0x00, 0x00, 0x03, 0x00, 0x00 }; r.chip.speak(event, sizeof event); spoken++; next += 700000; } };
    const bool good = r.conn.start(madeUp().files(), ids); const uint64_t limit = at == 2 ? 6000000 : 2000000; ok(good == (at == 3) && spoken == (at == 2 ? 8u : 2u), "events without an answer, command %u: %d, %u events", at, good, spoken);
    ok(last - from > limit - 50000 && last - from < limit + 50000, "events without an answer, command %u: ended after %llu us", at, static_cast<unsigned long long>(last - from)); r.conn.off(); r.off("events without an answer"); r.rules("events without an answer"); }
  // wmt_ctrl_rx: 4 times 500 ms; for the calibration also the 4 s that it adds. A late answer is there during the next command: another code is passed over; the three "sharing"
  // commands have the same code, so each takes the answer of the one before, and the last answer is left to the FM command.
  for (uint32_t at = 0; at < 7; at++) { const bool cal = at == 2;
    one(text("command %u: answer after %s", at, cal ? "5.9 s" : "1.95 s"), true, 0, [=](Rig &r) { r.chip.fault.slowAt = at; r.chip.fault.slowUs = cal ? 5900000 : 1950000; }, nullptr, [=](Rig &r) { count(r, "just in time", 7, 0, 0, 0); });
    one(text("command %u: answer after %s", at, cal ? "6.1 s" : "2.1 s"), true, cal ? receive : 0, [=](Rig &r) { r.chip.fault.slowAt = at; r.chip.fault.slowUs = cal ? 6100000 : 2100000; }, nullptr, [=](Rig &r) {
      if (at == 0) count(r, "late query", 8, 1, 0, 2); else if (cal) count(r, "late calibration", 3, 0, 0, 0, 2); else count(r, text("late answer %u", at), 7, 0, 1, at != 6); });
    if (at && !cal) one(text("command %u refused, and late", at), true, 0, [=](Rig &r) { r.chip.fault.slowAt = at; r.chip.fault.slowUs = 2100000; r.chip.fault.trick = kBadStatus; r.chip.fault.trickAt = at; }, nullptr, [=](Rig &r) { count(r, text("late refusal %u", at), 7, 0, at == 3 || at == 4 ? 2 : 1, at == 1 || at == 5); }); }      // a sharing command that meets the late refusal has its own answer dropped with the late bytes
  one("all three sharing commands late", true, 0, [](Rig &r) { r.chip.fault.slowAt = 3; r.chip.fault.slowFor = 3; r.chip.fault.slowUs = 2300000; }); one("all five that are not needed silent", true, 0, [](Rig &r) { r.during = [&r] { const uint32_t n = r.chip.commands; r.chip.fault.trick = kSilent; r.chip.fault.trickAt = n == 2 ? 99 : n; if (!n) r.chip.fault.trickAt = 99; }; }, nullptr, [=](Rig &r) { count(r, "five silent", 7, 0, 5, 0); ok(r.conn.missed() == 0x7a, "five silent: missed %#x", r.conn.missed()); });
  one("calibration takes 4 s", true, 0, [](Rig &r) { r.chip.fault.calibrationUs = 4000000; }, nullptr, [](Rig &r) { ok(r.conn.calibrationMs() >= 3990 && r.conn.calibrationMs() < 4200, "calibration of 4 s reported as %u ms", r.conn.calibrationMs()); });
  end("clock, transmitter, 19 kinds of answers, unasked frames and late answers at each of 7 commands, the pulse");
}

// the way off fails: what has to stay on stays on, nothing new begins, and when the fault is gone off() finishes
static void wayOff(const std::string &name, bool start, const Change &change, bool protection)
{
  faultCases++; const std::string who = (start ? "start and off, " : "probe, ") + name;
  Rig r(0, start ? &madeUp() : nullptr); Ids ids = {}; change(r); uint64_t t0 = 0; r.during = [&] { if (!t0 && r.wrote(kProtectSet)) t0 = r.chip.now(); };
  if (start) { ok(r.conn.start(madeUp().files(), ids), "%s: start failed", who.c_str()); ok(!r.conn.off(), "%s: off says yes", who.c_str()); } else ok(!r.conn.probe(ids), "%s: was not noticed", who.c_str());
  const uint64_t took = r.chip.now() - t0; r.during = nullptr; ok(t0 && took > 990000 && took < 1500000, "%s: gave up after %llu us, the vendor after 1 s", who.c_str(), static_cast<unsigned long long>(took));
  auto stays = [&](const char *when) {
    ok(r.conn.fault() == Fault::OffFailed, "%s: %s: reason %s", who.c_str(), when, t30conn::name(r.conn.fault())); ok(r.chip.suppliesOn(), "%s: %s: a supply was cut", who.c_str(), when); ok(r.chip.held(), "%s: %s: reset not held", who.c_str(), when);
    if (protection) ok((r.chip.get(kDomain) & kDomainBits) == kDomainOn, "%s: %s: the domain was switched", who.c_str(), when);
    r.rules(who.c_str()); };
  stays("first off"); ok(!r.conn.off(), "%s: the second off says yes", who.c_str()); stays("second off");
  const size_t before = r.events.size(); r.want = madeUp().image.data();
  ok(!r.conn.probe(ids), "%s: a probe was begun", who.c_str()); ok(!r.conn.start(madeUp().files(), ids), "%s: a start was begun", who.c_str());
  for (size_t i = before; i < r.events.size(); i++) { char b[96]; if (!ok(false, "%s: a refused probe or start wrote %s", who.c_str(), show(r.events[i], b))) break; }
  uint32_t wrong = 0; ok(!r.conn.testMemory(kConn, 0x1000, wrong), "%s: the memory test ran", who.c_str());
  r.chip.fault = Faults(); ok(r.conn.off(), "%s: off failed %s", who.c_str(), kReset0); r.off(who.c_str()); r.want = nullptr; ok(r.conn.probe(ids), "%s: no probe %s", who.c_str(), kReset0); r.off(who.c_str()); r.rules(who.c_str());
}
static void faultsOff()
{
  begin("OFF");
  for (bool start : { false, true }) {
    wayOff("bus protection step 1 not answered", start, [](Rig &r) { r.chip.fault.protectSilent = 0x2000; }, true); wayOff("bus protection step 3 not answered", start, [](Rig &r) { r.chip.fault.protect2Silent = 0x400; }, true);
    for (uint32_t m = 1; m < 4; m++) wayOff(text("status word(s) %u never go", m), start, [=](Rig &r) { r.chip.fault.statusNeverOff = static_cast<uint8_t>(m); }, false);
  }
  // it came up by half (never usable) and does not go off again: the supplies must not be cut under it
  for (bool start : { false, true }) for (uint32_t m = 1; m < 3; m++) {
    faultCases++; const std::string who = text("%s, status word %u never comes and the other does not go", start ? "start" : "probe", m); Rig r(0, start ? &madeUp() : nullptr); r.chip.fault.statusNeverOn = static_cast<uint8_t>(m); r.chip.fault.statusNeverOff = 3; Ids ids;
    ok(!(start ? r.conn.start(madeUp().files(), ids) : r.conn.probe(ids)) && r.conn.fault() == Fault::DomainOn, "%s: reason %s", who.c_str(), t30conn::name(r.conn.fault())); ok(r.chip.suppliesOn() && r.chip.held(), "%s: a supply was cut", who.c_str());
    ok(!r.conn.off() && r.chip.suppliesOn(), "%s: off says yes", who.c_str()); r.want = nullptr; ok(!r.conn.probe(ids) && r.conn.fault() == Fault::OffFailed, "%s: a probe was begun", who.c_str()); r.rules(who.c_str());
    r.chip.fault = Faults(); ok(r.conn.off(), "%s: off failed %s", who.c_str(), kReset0); r.off(who.c_str()); r.rules(who.c_str());
  }
  // one status word, or both, lost while it runs: 0x18xxxxxx must not be touched (the model reports it), and the bus is shut all the same
  for (uint32_t lost = 1; lost < 4; lost++) for (int silent = 0; silent < (lost == 3 ? 2 : 1); silent++) {
    faultCases++; const std::string who = text("status word(s) %u lost while it runs%s", lost, silent ? ", bus protection does not answer" : ""); Rig r(0, &madeUp()); Ids ids; ok(r.conn.start(madeUp().files(), ids), "%s: start", who.c_str());
    r.events.clear(); r.chip.fault.statusLost = static_cast<uint8_t>(lost); if (silent) r.chip.fault.protectSilent = 0x2000; ok(r.conn.off(), "%s: off failed", who.c_str()); ok(!r.wrote(kWakeMcu), "%s: 0x1800701c touched", who.c_str());
    ok(r.wrote(kProtectSet) == 2 && r.wrote(kProtect2Set) == 1, "%s: the bus protection was not asked for", who.c_str()); if (!silent) r.off(who.c_str()); else ok(r.chip.suppliesOff() && r.chip.held(), "%s: supplies or reset", who.c_str()); r.rules(who.c_str());
  }
  // the reset can not be asserted while the processor runs: off goes on (the domain has to go), tries twice, and does not say yes
  { faultCases++; Rig r(0, &madeUp()); Ids ids; ok(r.conn.start(madeUp().files(), ids), "start"); r.events.clear(); r.chip.fault.resetStuck = true; ok(!r.conn.off() && r.conn.fault() == Fault::OffFailed, "reset lost in off: it says yes, or reason %s", t30conn::name(r.conn.fault()));
    ok(r.wrote(kReset) == 2 && r.said("the reset does not hold") == 1 && r.chip.domainOff() && r.chip.suppliesOff(), "reset lost in off: %u tries, domain or supplies on", r.wrote(kReset)); r.chip.fault = Faults(); ok(r.conn.off(), "reset lost in off: off failed %s", kReset0); r.off("reset lost in off"); r.rules("reset lost in off"); }
  { faultCases++; Rig r(0, &madeUp()); Ids ids; ok(r.conn.start(madeUp().files(), ids), "start"); r.chip.fault.resetStuck = true; r.chip.fault.protectSilent = 0x2000; ok(!r.conn.off() && r.said("the reset is NOT HELD") == 1, "bus does not close and the reset does not hold: not in the log");
    r.chip.fault = Faults(); ok(r.conn.off(), "bus and reset: off failed %s", kReset0); r.off("bus and reset"); }
  // off() as the very first act after a panic (STUDY section 8)
  for (uint32_t fill : { 0u, ~0u }) for (int runs = 0; runs < 2; runs++) for (int clock = 0; clock < 2; clock++) for (uint32_t lost = 0; lost < 3; lost++) {
    faultCases++; const std::string who = text("first act off, domain found on, MCU %s, ccif4 clock %s, status word lost %u", runs ? "running" : "held", clock ? "on" : "off", lost); Rig r(fill); r.chip.leftOn(runs, clock); r.chip.fault.statusLost = static_cast<uint8_t>(lost);
    ok(r.conn.off(), "%s: off failed", who.c_str()); r.off(who.c_str()); r.rules(who.c_str()); ok(r.wrote(kCcifAck) == 1, "%s: PCCIF4 acknowledged %u times", who.c_str(), r.wrote(kCcifAck)); ok(!(r.chip.get(kPins) & 0x77777770) && !(r.chip.get(kPins2) & 0x77), "%s: pins not back", who.c_str());
  }
  { Rig r; r.chip.set(kReset, r.chip.get(kReset) & ~uint32_t(kHeld)); ok(r.conn.off(), "first act off, reset released: off failed"); r.off("first act off, reset released"); r.rules("first act off, reset released"); }
  // found on, as after a panic
  for (int runs = 0; runs < 2; runs++) for (int clock = 0; clock < 2; clock++) both(text("domain found on, MCU %s, ccif4 clock %s", runs ? "running" : "held", clock ? "on" : "off"), 0, [=](Rig &r) { r.chip.leftOn(runs, clock); });
  both("domain off but reset released", 0, [](Rig &r) { r.chip.set(kReset, r.chip.get(kReset) & ~uint32_t(kHeld)); });
  for (bool start : { false, true }) for (int how = 0; how < 3; how++) {
    faultCases++; const std::string who = text("%s, domain found on and %s", start ? "start" : "probe", how == 0 ? "it does not go off" : how == 1 ? "protection step 1 not answered" : "protection step 3 not answered");
    Rig r(0, start ? &madeUp() : nullptr); r.chip.leftOn(true, true); if (how == 0) r.chip.fault.statusNeverOff = 3; else if (how == 1) r.chip.fault.protectSilent = 0x2000; else r.chip.fault.protect2Silent = 0x400;
    Ids ids; ok(!(start ? r.conn.start(madeUp().files(), ids) : r.conn.probe(ids)), "%s: went on", who.c_str());
    ok(r.conn.fault() == Fault::AlreadyOn || (how && r.conn.fault() == Fault::OffFailed), "%s: reason %s", who.c_str(), t30conn::name(r.conn.fault())); ok(r.chip.held() && r.chip.suppliesOn(), "%s: reset or supplies", who.c_str()); r.rules(who.c_str());
    ok(!r.conn.off() && r.chip.held() && r.chip.suppliesOn(), "%s: off with the fault still there", who.c_str()); r.rules(who.c_str());
    r.chip.fault = Faults(); ok(r.conn.off(), "%s: off failed %s", who.c_str(), kReset0); r.off(who.c_str()); ok(!(r.chip.get(kPins) & 0x77777770) && !(r.chip.get(kPins2) & 0x77), "%s: pins not back", who.c_str()); r.rules(who.c_str());
  }
  end("way off blocked, domain found on");
}

// ==== 5 AGAIN ====
static void again(const std::string &firmware)
{
  begin("AGAIN");
  for (uint32_t fill : { 0u, ~0u }) {
    Rig r(fill); std::vector<Event> first; r.chip.fault.readyUs = 1;
    ok(!r.conn.on(), "on at the beginning");
    for (int i = 0; i < 10; i++) {
      r.events.clear(); Ids ids = {}; ok(r.conn.probe(ids), "probe %d: %s at %s", i, t30conn::name(r.conn.fault()), r.conn.where());
      ok(ids.chip == 0x100c0000 && (ids.config & 0xf) == 1 && (ids.hw & 0xffff) == 0x8a00 && (ids.fw & 0xffff) == 0x8a00 && ids.adie == 0x6631, "probe %d: ids %#x %#x %#x %#x %#x", i, ids.chip, ids.config, ids.hw, ids.fw, ids.adie);
      if (!i) first = r.events; ok(first == r.events, "probe %d writes something else than the first", i);
      r.off("probe"); ok(!r.conn.on() && r.conn.fault() == Fault::None, "probe %d: on or fault", i);
    }
    ok(!r.chip.poolWrites, "probe wrote to the 6 MB"); for (auto &e : first) ok(e.what != kMemory, "probe wrote memory"); r.rules("ten probes");
  }
  // start, off, off, start, off; a start after a fault that has gone
  Set real; const Set *sets[2] = { &madeUp(), nullptr };
  if (load(firmware + "/soc2_2_ram_mcu_1d_1_hdr.bin", real.mcu) && load(firmware + "/soc2_2_ram_bt_1d_1_hdr.bin", real.bt) && load(firmware + "/soc2_2_ram_wifi_1d_1_hdr.bin", real.wifi)) { real.compose(); sets[1] = &real; }
  else { skipped++; printf("AGAIN     LEFT OUT: start with the real files, they are not in %s\n", firmware.c_str()); }
  for (const Set *s : sets) if (s) {
    Rig r(~0u, s); std::vector<Event> first;
    for (int i = 0; i < 3; i++) {
      std::fill(Rig::conn5().begin(), Rig::conn5().end(), 0x5a5a5a5a); r.events.clear(); Ids ids = {};
      ok(r.conn.start(s->files(), ids), "start %d: %s at %s", i, t30conn::name(r.conn.fault()), r.conn.where()); ok(r.conn.on() && r.chip.running() && ids.adie == 0x6631, "start %d: not on", i);
      ok(r.conn.readyMs() >= 25 && r.conn.readyMs() < 60, "ready after %u ms, the model takes 30", r.conn.readyMs()); ok(r.conn.calibrationMs() >= 1190 && r.conn.calibrationMs() < 1400, "calibration %u ms, the model takes 1200", r.conn.calibrationMs());
      // the serial link's registers outlive the domain: with ones in them the first set-up writes other values
      std::vector<Event> now; for (auto &e : r.events) if (e.at >> 12 != kBtif >> 12 || e.at == kBtif) now.push_back(e);
      if (!i) first = now; ok(first == now, "start %d writes something else than the first", i);
      Look l = {}; const size_t n = r.events.size(); ok(r.conn.look(l) && !l.domainOff() && !l.resetHeld(), "look while on"); ok(n == r.events.size(), "look wrote something");
      ok(r.conn.off(), "off %d", i); r.off("off"); ok(!r.conn.on(), "still says on"); ok(r.conn.off(), "off twice"); r.off("off twice"); r.rules("start and off");
    }
    ok(!r.chip.poolWrites, "start wrote to the 6 MB");
  }
  { Rig r(0, &madeUp()); Ids ids; r.chip.fault.neverReady = true; ok(!r.conn.start(madeUp().files(), ids), "never ready"); r.chip.fault = Faults(); ok(r.conn.start(madeUp().files(), ids), "no start %s: %s", kReset0, t30conn::name(r.conn.fault())); ok(r.conn.off(), "off"); r.off("start after a fault"); r.rules("start after a fault"); }
  { Rig r(0, &madeUp()); Ids ids; ok(r.conn.start(madeUp().files(), ids), "start"); const size_t n = r.events.size(); r.want = nullptr;      // while it runs: refused, nothing written, it goes on
    for (int start = 0; start < 2; start++) ok(!(start ? r.conn.start(madeUp().files(), ids) : r.conn.probe(ids)) && r.conn.fault() == Fault::AlreadyOn && n == r.events.size() && r.conn.on() && r.chip.running(), "%s while it runs: not refused, or not without effect", start ? "start" : "probe");
    ok(r.conn.off(), "off after a refused start"); r.off("off after a refused start"); r.rules("start while it runs"); }
  { Rig r; ok(r.conn.off(), "off without a start"); r.off("off without a start"); r.rules("off without a start"); }
  // look
  for (uint32_t fill : { 0u, ~0u }) {
    Rig r(fill); Look l = {}; ok(r.conn.look(l), "look failed"); ok(r.events.empty(), "look wrote something"); r.rules("look");
    ok(l.domainOff() && l.resetHeld() && l.volt18(), "look: domain off %d, reset held %d, 1.8 V %d", l.domainOff(), l.resetHeld(), l.volt18());
    ok(l.status == ((fill & ~2u)) && l.status2 == (fill & ~2u) && (l.domain & 0x1f) == 0x12 && l.protect2 & 0x400 && l.ccif & kCcifBit && l.btif & kBtifBit && l.vcn28 == 1 && l.vcn28State == 0x8000 && l.vcn18 == 0 && l.vcn33 == 0, "look: a word in the wrong place");
    const uint32_t calls = r.chip.pmicCalls; for (uint32_t n = 1; n <= calls; n++) { Rig q(fill); q.chip.fault.pmicFailAt = n; ok(!q.conn.look(l) && q.conn.fault() == Fault::Pmic, "look: PMIC call %u fails, not noticed", n); }
    r.chip.fault.volt18 = 0xb00; ok(r.conn.look(l) && !l.volt18(), "look: 1.8 V field wrong, not seen"); r.chip.fault.volt18 = 0xc00;
    { // each of the 22 words has a value of its own
      Rig q(fill); struct { uint32_t at, value; } regs[] = { { kDomain, 0x11110112 }, { kReset, 0x22221222 }, { kProtectState, 0x33046333 }, { kProtect2State, 0x44440444 }, { kCcifState, 0x55555555 }, { kBtifState, 0xe6666666 }, { kRemapEmi, 0x77777777 }, { kRemapPeri, 0x88888888 }, { kPins, 0x99999999 }, { kPins2, 0xaaaaaaaa }, { kDrive, 0xbbbbbbbb }, { kSpmKey, 0xcccccccc } };
      struct { uint16_t at, value; } words[] = { { 0x1c58, 0x101 }, { 0x1c66, 0x8202 }, { 0x1e8c, 0xc03 }, { 0x1d1c, 0x401 }, { 0x1d2c, 0x8505 }, { 0x1e28, 0x606 }, { 0x1d88, 0x701 }, { 0x1d96, 0x808 } };
      q.chip.leftOn(false, false); q.chip.fault.statusLost = 2; for (auto &g : regs) q.chip.set(g.at, g.value); for (auto &g : words) q.chip.setPmic(g.at, g.value);
      Look k = {}; ok(q.conn.look(k), "look at 22 values failed"); const uint32_t have[] = { k.domain, k.reset, k.protect, k.protect2, k.ccif, k.btif, k.remapEmi, k.remapPeri, k.pins, k.pins2, k.drive, k.spm }; const int32_t got[] = { k.vcn18, k.vcn18State, k.vcn18Volt, k.vcn33, k.vcn33State, k.vcn33Volt, k.vcn28, k.vcn28State };
      ok(k.status == ((fill & ~2u) | 2) && k.status2 == (fill & ~2u), "look: status words %#x %#x", k.status, k.status2);
      for (size_t i = 0; i < 12; i++) ok(have[i] == regs[i].value, "look: register %#x shown as %#x, it is %#x", regs[i].at, have[i], regs[i].value); for (size_t i = 0; i < 8; i++) ok(got[i] == words[i].value, "look: PMIC %#x shown as %#x, it is %#x", words[i].at, unsigned(got[i]), words[i].value);
    }
    r.chip.leftOn(true, false); ok(r.conn.look(l) && !l.domainOff() && !l.resetHeld(), "look: domain on and reset released, not seen"); ok(r.events.empty(), "look wrote something"); r.rules("look, domain on");
  }
  end(text("ten probes, start-off-start%s, off twice, look", sets[1] ? " also with the real files" : ""));
}

// ==== ALIVE ==== a running processor answers the query, within 500 ms
static const Bytes &queryWire() { static const Bytes q = { 0x80, 0x40, 0x05, 0x00, 0x01, 0x04, 0x01, 0x00, 0x04, 0x00, 0x00 }; return q; }
// What was written since event n is the query once, byte by byte, and nothing else; or nothing at all.
static bool onlyQuery(const Rig &r, size_t n, bool asked)
{
  if (r.events.size() != n + (asked ? queryWire().size() : 0)) return false;
  for (size_t i = n; i < r.events.size(); i++) if (r.events[i].what != kRegister || r.events[i].at != kBtif || r.events[i].value != queryWire()[i - n]) return false;
  return true;
}
static void open_(const char *what) { printf("          (OPEN: %s)\n", what); }      // behaviour that is only told: a report goes with it
static void aliveness()
{
  begin("ALIVE");
  using t30conn::Alive;
  auto empty = [](const Alive &a) { static const Alive none = {}; return !memcmp(&a, &none, sizeof a); };
  for (uint32_t fill : { 0u, ~0u }) {
    Rig r(fill, &madeUp()); Ids ids; Alive a; memset(&a, 0xa5, sizeof a);
    auto silentRefusal = [&](const char *when) { const uint32_t reads = r.chip.reads; const size_t n = r.events.size(); r.conn.forget(); ok(!r.conn.alive(a) && empty(a) && r.conn.fault() == Fault::None && reads == r.chip.reads && n == r.events.size(), "%s: alive, or it touched something", when); };
    silentRefusal("before a start"); ok(r.conn.start(madeUp().files(), ids), "start"); const uint32_t counter = r.chip.counterReads;
    auto look = [&](const char *who, Fault f, uint32_t waiting, bool left = false) {
      const bool asked = f != Fault::Memory && f != Fault::DomainOn; const size_t n = r.events.size(); const uint32_t pulses = r.chip.pulses; r.conn.forget(); memset(&a, 0xa5, sizeof a); const uint64_t t0 = r.chip.now(); const bool good = r.conn.alive(a); const uint64_t took = r.chip.now() - t0;
      ok(good == (f == Fault::None) && r.conn.fault() == f && (good || !strcmp(r.conn.where(), "running")), "%s: %d, %s at %s", who, good, t30conn::name(r.conn.fault()), r.conn.where()); ok(a.answers == good, "%s: answers %d", who, a.answers); ok(took < 700000, "%s: took %llu us", who, static_cast<unsigned long long>(took));
      ok(a.waiting == waiting && (left || !r.chip.bytesWaiting()), "%s: %u bytes waited, expected %u; %u are left", who, a.waiting, waiting, r.chip.bytesWaiting()); ok(onlyQuery(r, n, asked) && pulses == r.chip.pulses && r.conn.on() && r.chip.running(), "%s: other writes than the query, or it is off", who); return took; };
    look("good", Fault::None, 0); ok(a.ready == 0x1d1e && a.state == 0x101 && a.program[0] == 0x12340 + 4 * (counter + 1) && a.program[1] == a.program[0] + 4 && (a.remapEmi & 0xfffff) == 0x7d00 && (a.remapPeri & 0xfffff) == 0x1000, "good: %#x %#x %#x %#x %#x %#x", a.ready, a.state, a.program[0], a.program[1], a.remapEmi, a.remapPeri);
    ok(a.logged[0] == 0x120 && a.logged[1] == 0x3450 && a.logged[2] == 0x67 && a.logged[3] == 0x89ab, "good: the log's words %#x %#x %#x %#x", a.logged[0], a.logged[1], a.logged[2], a.logged[3]);
    Bytes said(20); for (size_t i = 0; i < said.size(); i++) said[i] = static_cast<uint8_t>(0x80 + i);
    for (uint32_t bytes : { 1u, 15u, 16u, 17u, 20u }) { r.chip.speak(said.data(), bytes); r.chip.delay(100); look("bytes waiting", Fault::None, bytes); bool same = true; for (uint32_t i = 0; i < 16; i++) same &= a.first[i] == (i < bytes ? said[i] : 0); ok(same, "%u bytes waiting: others shown", bytes); look("after it", Fault::None, 0); }
    r.chip.babble(true); look("noise without an end", Fault::SerialReceive, 2048, true); r.chip.babble(false); look("noise over: the answer it hid", Fault::None, 16);
    for (uint32_t at : { uint32_t(kRemapEmi), uint32_t(kRemapPeri) }) { const uint32_t was = r.chip.get(at); r.chip.set(at, was ^ 0x100000); look("a bit beside the window", Fault::None, 0); for (uint32_t bit : { 1u, 0x80000u }) { r.chip.set(at, was ^ bit); look("window moved", Fault::Memory, 0); } r.chip.set(at, was); look("window back", Fault::None, 0); }
    // the ready word is only shown: the answer decides
    r.chip.fault.readyGone = true; look("ready word gone", Fault::None, 0); ok(a.ready == fill, "ready word gone: %#x", a.ready); r.chip.fault.deaf = true; look("ready word gone, no answer", Fault::SerialReceive, 0); r.chip.fault.deaf = r.chip.fault.readyGone = false;
    r.chip.fault.deaf = true; const uint64_t took = look("ready word there, no answer", Fault::SerialReceive, 0); ok(a.ready == 0x1d1e && took >= 500000 && took < 520000, "no answer: given up after %llu us", static_cast<unsigned long long>(took)); r.chip.fault.deaf = false; look("answers again", Fault::None, 0);
    // answers: late, behind other frames, refused, odd
    auto trick = [&](const char *who, const Change &c, Fault f, uint32_t next) { c(r); look(who, f, 0, true); r.chip.fault = Faults(); r.chip.delay(200000); look("after it", Fault::None, next); };
    trick("answer after 490 ms", [](Rig &q) { q.chip.fault.answerUs = 490000; }, Fault::None, 0); trick("answer after 510 ms", [](Rig &q) { q.chip.fault.answerUs = 510000; }, Fault::SerialReceive, 16);
    trick("one frame before the answer", [](Rig &q) { q.chip.fault.unasked = 1; }, Fault::None, 0); trick("16 frames before the answer", [](Rig &q) { q.chip.fault.unasked = 16; }, Fault::None, 0); trick("17 frames before the answer", [](Rig &q) { q.chip.fault.unasked = 17; }, Fault::SerialReceive, 16);
    auto with = [](Trick t) { return [t](Rig &q) { q.chip.fault.trick = t; q.chip.fault.trickFor = 1000; }; };
    trick("answer refused", with(kBadStatus), Fault::Answer, 0); trick("answer to another command", with(kWrongOp), Fault::SerialReceive, 0); trick("answer in two parts", with(kSplit), Fault::None, 0); trick("noise before the answer", with(kNoise), Fault::None, 0); trick("other bytes after the status", with(kOtherTail), Fault::None, 0);
    // stop() while it waits for the answer
    { r.chip.fault.deaf = true; r.conn.forget(); uint64_t asked = 0; const size_t n = r.wire.size(); r.during = [&] { if (!asked && r.wire.size() > n) { asked = r.chip.now(); r.conn.stop(); } }; ok(!r.conn.alive(a) && r.conn.fault() == Fault::Stopped && asked && r.chip.now() - asked < 2000 && r.conn.on(), "stop in alive: %s", t30conn::name(r.conn.fault())); r.during = nullptr; r.conn.stop(false); r.chip.fault.deaf = false; look("after the stop", Fault::None, 0); }
    r.chip.fault.readyGone = true; r.chip.set(kRemapEmi, 0x4000); look("ready word and window", Fault::Memory, 0); r.chip.set(kRemapEmi, 0x7d00); r.chip.fault.readyGone = false; look("all back", Fault::None, 0);
    ok(r.conn.off(), "off"); r.off("off"); silentRefusal("after off"); r.rules("alive");
  }
  { Rig r(0, &madeUp()); Ids ids; Alive a; r.chip.fault.slowAt = 6; r.chip.fault.slowUs = 2100000; ok(r.conn.start(madeUp().files(), ids) && r.conn.missed() == 0x40, "late FM answer: missed %#x", r.conn.missed()); r.chip.delay(200000); static constexpr uint8_t frame[16] = { 0x80, 0x40, 0x06, 0x00, 0x02, 0x05, 0x02, 0x00, 0x00, 0x02 };
    ok(r.conn.alive(a) && a.waiting == 12 && !memcmp(a.first, frame, 16), "a late answer to the last command: %u bytes", a.waiting); r.conn.off(); r.off("late FM answer"); r.rules("late FM answer"); }
  // half a frame among the waiting bytes is forgotten before the query goes out, whatever it is half of
  for (const Bytes &half : std::vector<Bytes> { { 0x80 }, { 0x80, 0x43 }, { 0x80, 0x43, 0xff }, { 0x80, 0x43, 0xff, 0x00 }, { 0x80, 0x43, 0xff, 0x00, 1, 2, 3, 4, 5 }, { 0x80, 0x40, 0x0a, 0x00, 0x02, 0x04, 0x06 }, { 0x80, 0x10, 0x05, 0x00, 1 } }) {
    Rig r(0, &madeUp()); Ids ids; Alive a; const std::string who = text("%zu bytes of a frame %02x %02x waiting", half.size(), half[0], half.size() > 1 ? half[1] : 0); ok(r.conn.start(madeUp().files(), ids), "start");
    for (uint32_t i = 0; i < 2; i++) { r.chip.speak(half.data(), static_cast<uint32_t>(half.size())); r.chip.delay(100); const size_t n = r.events.size(); ok(r.conn.alive(a) && a.answers && a.waiting == half.size() && r.conn.fault() == Fault::None && onlyQuery(r, n, true) && !r.conn.heads, "%s, look %u: %s, %u bytes, %u of a header kept", who.c_str(), i, t30conn::name(r.conn.fault()), a.waiting, r.conn.heads); }
    ok(r.conn.alive(a) && !a.waiting, "%s: the look after it", who.c_str()); r.conn.off(); r.off(who.c_str()); r.rules(who.c_str()); }
  { // half an answer is not kept for the next look: the last words that wait then are heard
    Rig r(0, &madeUp()); Ids ids; Alive a; ok(r.conn.start(madeUp().files(), ids), "start"); r.chip.fault.trick = kCutShort; r.chip.fault.trickFor = 1000; ok(!r.conn.alive(a) && !a.answers && r.conn.fault() == Fault::SerialReceive && !r.conn.heads, "half an answer: %s, %u of a header kept", t30conn::name(r.conn.fault()), r.conn.heads);
    r.chip.fault = Faults(); static constexpr uint8_t said[] = { 'e', 'n', 'd' }; r.chip.speakFrame(5, said, 3); r.chip.delay(100); const size_t n = r.events.size(); r.conn.forget(); ok(!r.conn.alive(a) && r.conn.fault() == Fault::Crashed && a.waiting == 9 && r.said("connsys: the firmware says: end") == 1 && n == r.events.size(), "last words after half an answer: %s", t30conn::name(r.conn.fault())); r.conn.off(); r.off("half an answer"); r.rules("half an answer"); }
  { // a byte each 3 ms without an end: the emptying ends after some 50 ms all the same
    Rig r(0, &madeUp()); Ids ids; Alive a; ok(r.conn.start(madeUp().files(), ids), "start"); const uint64_t from = r.chip.now(); uint64_t sent = 0; uint32_t bytes = 0; const uint32_t before = r.wrote(kBtif); static constexpr uint8_t b = 0x55;
    r.during = [&] { if (!sent && r.wrote(kBtif) != before) sent = r.chip.now(); if (!sent && r.chip.now() - from >= bytes * 3000ull) { r.chip.speak(&b, 1); bytes++; } }; const bool good = r.conn.alive(a); r.during = nullptr;
    ok(good && a.waiting >= 15 && a.waiting <= 18 && sent - from >= 50000 && sent - from < 54000, "a byte each 3 ms: %d, %u bytes, the query after %llu us", good, a.waiting, static_cast<unsigned long long>(sent - from)); r.conn.off(); r.off("a byte each 3 ms"); r.rules("a byte each 3 ms"); }
  end("answers in time, late, behind others, refused, none; windows moved, ready word gone, bytes waiting, not running");
}

// ==== DROPS ==== the domain goes off by itself: from then on no access to 0x18xxxxxx
static uint32_t dropCases = 0;
struct Drop { Rig &r; uint8_t words; uint32_t uses = 0; bool done = false; void now() { if (done) return; done = true; r.chip.dies(words); if (words != 3) r.chip.hush(); uses = r.chip.connUses; } bool clean() const { return done && uses == r.chip.connUses; } };
static void drops()
{
  begin("DROPS");
  const char *gone = "the domain has gone off by itself: "; auto lost = [&](Rig &r, uint8_t words, uint32_t fill) { const uint32_t f = fill & ~2u; return r.said(text("%s%#x %#x", gone, words & 1 ? f : f | 2, words & 2 ? f : f | 2).c_str()); };
  auto finish = [](Rig &r, const Drop &d, const std::string &who) { ok(d.clean(), "%s: %u accesses to 0x18xxxxxx after it (dropped: %d)", who.c_str(), r.chip.connUses - d.uses, d.done); r.off(who.c_str()); r.rules(who.c_str()); ok(r.conn.off(), "%s: off again", who.c_str()); r.chip.fault = Faults(); r.chip.delay(1000); Ids ids; ok(r.conn.start(madeUp().files(), ids) && r.conn.off(), "%s: no start %s: %s", who.c_str(), kReset0, t30conn::name(r.conn.fault())); r.off(who.c_str()); r.rules(who.c_str()); dropCases++; };
  for (uint32_t fill : { 0u, ~0u }) for (uint8_t words : { uint8_t(1), uint8_t(2), uint8_t(3) }) {
    if (kSlow && fill) continue;
    const std::string which = text("status word(s) %u lost%s", words, fill ? " (registers read ones)" : "");
    // while 0x1D1E is waited for
    for (uint32_t poll : { 1u, 2u, 20u, 40u }) {
      const std::string who = which + text(" in wait %u for 0x1D1E", poll); Rig r(fill, &madeUp()); Drop d { r, words }; r.chip.fault.neverReady = true; Ids ids; uint32_t n = 0; r.during = [&] { if (r.letGo() && ++n == poll) d.now(); };
      ok(!r.conn.start(madeUp().files(), ids) && r.conn.fault() == Fault::DomainOn && !strcmp(r.conn.where(), "processor start"), "%s: %s at %s", who.c_str(), t30conn::name(r.conn.fault()), r.conn.where()); r.during = nullptr;
      ok(lost(r, words, fill) == 2 && r.said(gone) == 2 && !r.said("connsys: processor: ") && r.said("connsys: its log: ") == 1 && !r.said("connsys: serial link: +08 "), "%s: %u lines about it, or the diagnosis", who.c_str(), r.said(gone)); finish(r, d, who); }
    // during the calibration, whose answer then never comes
    { const std::string who = which + " during the calibration"; Rig r(fill, &madeUp()); Drop d { r, words }; Ids ids; uint64_t from = 0; r.during = [&] { if (r.wire.size() != 3) return; if (!from) from = r.chip.now(); if (r.chip.now() - from > 300000) d.now(); };
      ok(!r.conn.start(madeUp().files(), ids) && r.conn.fault() == Fault::SerialReceive && !strcmp(r.conn.where(), "radio calibration"), "%s: %s at %s", who.c_str(), t30conn::name(r.conn.fault()), r.conn.where()); r.during = nullptr;
      ok(lost(r, words, fill) == 1 && !r.said("connsys: processor: ") && r.said("connsys: its log: ") == 1 && r.said("connsys: serial link: +08 ") == 1, "%s: the diagnosis", who.c_str()); finish(r, d, who); }
    // before the diagnosis of a failed start: at its first FAULT line, for each reason after the release
    struct Why { const char *name; Fault f; Change change; }; const Why whys[] = {
      { "never ready", Fault::NotReady, [](Rig &r) { r.chip.fault.neverReady = true; } }, { "no clock for the link", Fault::Clock, [](Rig &r) { r.chip.fault.btifStuck = true; } }, { "link does not send", Fault::SerialSend, [](Rig &r) { r.chip.fault.txEmptyFor = 3; } },
      { "no answer to the calibration", Fault::SerialReceive, [](Rig &r) { r.chip.fault.trick = kSilent; r.chip.fault.trickAt = 2; } }, { "calibration refused", Fault::Answer, [](Rig &r) { r.chip.fault.trick = kBadStatus; r.chip.fault.trickAt = 2; } } };
    for (const Why &w : whys) { const std::string who = which + " before the diagnosis: " + w.name; Rig r(fill, &madeUp()); Drop d { r, words }; w.change(r); Ids ids; r.onLine = [&](const std::string &l) { if (l.find("FAULT: ") != l.npos) d.now(); };
      ok(!r.conn.start(madeUp().files(), ids) && r.conn.fault() == w.f, "%s: %s", who.c_str(), t30conn::name(r.conn.fault())); r.onLine = nullptr; ok(lost(r, words, fill) == 1 && !r.said("connsys: processor: ") && r.said("connsys: its log: ") == 1, "%s: the diagnosis", who.c_str()); finish(r, d, who); }
    // while it runs, before alive(), and the firmware may still answer if one word alone is lost
    for (bool silent : { true, false }) { if (words == 3 && !silent) continue; const std::string who = which + (silent ? " before alive()" : " before alive(), the MCU goes on"); Rig r(fill, &madeUp()); Drop d { r, words }; Ids ids; t30conn::Alive a; ok(r.conn.start(madeUp().files(), ids), "%s: start", who.c_str());
      if (silent) d.now(); else { r.chip.dies(words); d.done = true; d.uses = r.chip.connUses; } const size_t n = r.events.size();
      for (uint32_t i = 1; i <= 2; i++) { r.conn.forget(); ok(!r.conn.alive(a) && r.conn.fault() == Fault::DomainOn && !strcmp(r.conn.where(), "running") && !a.answers && !a.ready && n == r.events.size() && r.conn.on(), "%s: %s at %s, or something was written", who.c_str(), t30conn::name(r.conn.fault()), r.conn.where()); ok(r.said(gone) == 1, "%s, look %u: %u lines", who.c_str(), i, r.said(gone)); }      // the second look does not even ask: the bus is shut for us
      ok(r.conn.off(), "%s: off", who.c_str()); finish(r, d, who); }
  }
  // the words come back after they were lost: the bus stays shut for us, whatever alive() says
  { Rig r(0, &madeUp()); Ids ids; t30conn::Alive a; ok(r.conn.start(madeUp().files(), ids), "start"); r.chip.fault.statusLost = 1; ok(!r.conn.alive(a), "one word lost: alive"); r.chip.fault.statusLost = 0; r.conn.forget(); const uint32_t uses = r.chip.connUses; const bool good = r.conn.alive(a);
    ok(!good && !a.answers && uses == r.chip.connUses && r.conn.fault() == Fault::DomainOn, "status word back: 0x18xxxxxx used, or %d and %s", good, t30conn::name(r.conn.fault())); ok(r.conn.off(), "status word back: off"); r.off("status word back"); r.rules("status word back"); }
  // the same while 0x1D1E is waited for: the word is back before the diagnosis, which does not touch the chip all the same
  for (uint8_t words : { uint8_t(1), uint8_t(2), uint8_t(3) }) { const std::string who = text("status word(s) %u back before the diagnosis", words); Rig r(0, &madeUp()); Drop d { r, words }; r.chip.fault.neverReady = true; Ids ids; uint32_t n = 0; r.during = [&] { if (r.letGo() && ++n == 3) d.now(); }; r.onLine = [&](const std::string &l) { if (l.find(gone) != l.npos) r.chip.fault.statusLost = 0; };
    ok(!r.conn.start(madeUp().files(), ids) && r.conn.fault() == Fault::DomainOn && !strcmp(r.conn.where(), "processor start") && r.said(gone) == 1, "%s: %s at %s", who.c_str(), t30conn::name(r.conn.fault()), r.conn.where()); r.during = nullptr; r.onLine = nullptr; ok(d.clean(), "%s: 0x18xxxxxx used", who.c_str()); r.off(who.c_str()); r.rules(who.c_str()); dropCases++; }
  // at the 1 ms waits between the program counters: a look before each of them. In the diagnosis the counters after it are shown as 0
  for (uint32_t n = 1; n <= 5; n++) { Rig r(0, &madeUp()); r.chip.fault.neverReady = true; Drop d { r, 3 }; Ids ids; bool told = false; uint32_t i = 0; r.onLine = [&](const std::string &l) { told |= l.find("FAULT: ") != l.npos; }; r.during = [&] { if (told && !r.said("connsys: processor: ") && ++i == n) d.now(); }; ok(!r.conn.start(madeUp().files(), ids) && r.conn.fault() == Fault::NotReady, "dropped in the diagnosis: %s", t30conn::name(r.conn.fault())); r.during = nullptr; r.onLine = nullptr;
    std::string want = "program counter"; for (uint32_t k = 1; k <= 5; k++) want += k <= n ? text(" %#x", 0x12340 + 4 * k) : " 0"; uint32_t have = 0; for (auto &l : r.notes) have += l.size() > want.size() && l.compare(l.size() - want.size(), want.size(), want) == 0;
    ok(d.clean() && have == 1 && r.said(gone) == 5 - n, "dropped in wait %u of the diagnosis: 0x18xxxxxx used, %u lines, or another \"%s\"", n, r.said(gone), want.c_str()); r.off("dropped in the diagnosis"); r.rules("dropped in the diagnosis"); dropCases++; }
  // at each of the first 60 waits of an alive(): 1 ms, the emptying of the link, the query
  for (uint32_t n = 1; n <= 60; n++) { Rig r(0, &madeUp()); Drop d { r, 3 }; Ids ids; t30conn::Alive a; ok(r.conn.start(madeUp().files(), ids), "start"); uint32_t i = 0; r.during = [&] { if (++i == n) d.now(); }; const size_t before = r.events.size(); const bool good = r.conn.alive(a); r.during = nullptr;
    ok(!good && !a.answers && d.clean() && r.conn.fault() == (n == 1 ? Fault::DomainOn : Fault::SerialReceive) && r.said(gone) == (n == 1) && (n > 1 || (before == r.events.size() && a.program[0] && !a.program[1])), "dropped in wait %u of alive(): %d, %s, 0x18xxxxxx used %d", n, good, t30conn::name(r.conn.fault()), !d.clean()); ok(r.conn.off(), "dropped in alive: off"); r.off("dropped in alive"); r.rules("dropped in alive"); dropCases++; }
  // and at the waits of a whole start: from the release on nothing may touch it; before the release there is no look at the words, only told
  { uint32_t waits = 0, first = 0, let = 0; { Rig r(0, &madeUp()); Ids ids; r.during = [&] { if (!first && r.chip.connUses) first = r.waited; if (!let && r.letGo()) let = r.waited; }; r.conn.start(madeUp().files(), ids); waits = r.waited; r.during = nullptr; r.conn.off(); }
    std::map<std::string, uint32_t> before; uint32_t tried = 0, copies = 0; const uint32_t stride = (waits - let) / (kSlow ? 6 : 60) + 1;
    for (uint32_t n = first; n < waits; n += n < let ? (kSlow ? 9 : 1) : stride) { Rig r(0, &madeUp()); Drop d { r, 3 }; Ids ids; std::string step; r.during = [&] { if (r.waited == n) { step = r.conn.step; d.now(); } }; const bool good = r.conn.start(madeUp().files(), ids); r.during = nullptr; tried++;
      if (n >= let) { ok(d.clean() && !r.chip.broken, "domain lost in wait %u of a start (%s): %s", n, step.c_str(), r.chip.firstBroken ? r.chip.firstBroken : ""); if (good) r.conn.off(); } else { ok(!good, "domain lost in wait %u before the release: start says yes", n); if (step == "copy") { copies++; ok(d.clean() && !r.chip.broken && r.conn.fault() == Fault::DomainOn && !strcmp(r.conn.where(), "settings before the release") && !r.letGo(), "domain lost in wait %u, in the copy: %s at %s", n, t30conn::name(r.conn.fault()), r.conn.where()); } if (!d.clean()) before[step]++; } r.off("domain lost in a start"); }
    ok(copies >= (kSlow ? 1u : 9u), "%u waits of the copy", copies);      // the clearing sleeps 9 times
    std::string s; for (auto &b : before) s += (s.empty() ? "" : ", ") + b.first + " " + std::to_string(b.second); if (!s.empty()) open_(("the domain drops before the release of the reset: 0x18xxxxxx is touched after it, by the step in which it dropped: " + s).c_str()); dropCases += tried; }
  end(text("%u times: waiting for 0x1D1E, in the calibration, before the diagnosis, before alive(), at the waits of a start; one status word alone and both", dropCases));
}

// ==== CRASH ==== the firmware's last words: frames of type 5, and what it leaves in memory
static Bytes lastWords(uint32_t n) { Bytes b(n); for (uint32_t i = 0; i < n; i++) b[i] = static_cast<uint8_t>("<ASSERT> soc2.c #123, id 5\n\xff"[i % 28]); if (n == 1) b[0] = 'A'; return b; }
static std::string shown(const Bytes &b, size_t from, size_t to) { std::string s; for (size_t i = from; i < to && i < b.size(); i++) s += b[i] >= 32 && b[i] < 127 ? static_cast<char>(b[i]) : '.'; return s; }
// the text is in the log: its first 240 bytes, 120 to a line, and no other line of it
static void textTold(Rig &r, const Bytes &b, const std::string &who, const char *head = "connsys: the firmware says: ")
{
  const size_t n = b.size() < 240 ? b.size() : 240; uint32_t have = 0; for (size_t i = 0; i < n; i += 120) { const std::string want = head + shown(b, i, i + 120 < n ? i + 120 : n); uint32_t same = 0; for (auto &l : r.notes) same += l == want; have += ok(same == 1, "%s: line %zu of the text: %u times", who.c_str(), i / 120, same); }
  ok(r.said(head) == (n + 119) / 120 && have, "%s: %u lines of text, expected %zu", who.c_str(), r.said(head), (n + 119) / 120);
}
static void crashes()
{
  begin("CRASH"); using t30conn::Alive; uint32_t texts = 0, words = 0; const uint32_t sizes[] = { 1, 2, 60, 119, 120, 121, 239, 240, 241, 1024, 1025, 1999 };
  // during each command: the text, then silence. 200 ms later it is over, with that reason, whether the command is needed or not
  for (uint32_t at = 0; at < 7; at++) for (uint32_t size : sizes) {
    if (at != 2 && at != 4 && size != 60 && size != 1) continue;
    const std::string who = text("command %u, last words of %u bytes", at, size); const Bytes b = lastWords(size); auto from = std::make_shared<uint64_t>(0); texts++;
    one(who, true, is(Fault::Crashed), [=](Rig &r) { r.during = [&r, from, b, at] { if (!*from && r.wire.size() == at + 1) { r.chip.hush(); r.chip.speakFrame(5, b.data(), static_cast<uint32_t>(b.size())); *from = r.chip.now(); } }; }, nullptr, [&](Rig &r) {
      r.during = nullptr; textTold(r, b, who); ok(!strcmp(r.conn.where(), t30conn::kCommands[at].what) && r.chip.commands == at + 1 && !r.chip.pulses && !r.conn.missed() && !r.said("goes on without it"), "%s: at %s, %u commands, %u pulses, missed %#x", who.c_str(), r.conn.where(), r.chip.commands, r.chip.pulses, r.conn.missed()); *from = 0; }); }
  // how long it listens: a second text after 150 ms is told, one after 260 ms not; never more than 8 texts
  { Rig r(0, &madeUp()); Ids ids; uint64_t from = 0; uint32_t n = 0; const Bytes b[3] = { { 'o', 'n', 'e' }, { 't', 'w', 'o' }, { 's', 'i', 'x' } }; r.during = [&] { if (r.wire.size() != 3) return; const uint64_t t = r.chip.now(); if (!from) { from = t; r.chip.hush(); } const uint64_t due[3] = { 0, 150000, 260000 }; while (n < 3 && t - from >= due[n]) { r.chip.speakFrame(5, b[n].data(), 3); n++; } };
    uint64_t ended = 0; r.onLine = [&](const std::string &l) { if (!ended && l.find("FAULT: ") != l.npos) ended = r.chip.now(); }; ok(!r.conn.start(madeUp().files(), ids) && r.conn.fault() == Fault::Crashed && r.said("the firmware says: one") == 1 && r.said("the firmware says: two") == 1 && !r.said("says: six"), "two texts: %s", t30conn::name(r.conn.fault())); ok(ended - from >= 200000 && ended - from < 203000, "it listens for %llu us", static_cast<unsigned long long>(ended - from)); r.during = nullptr; r.off("two texts"); r.rules("two texts"); }
  { Rig r(0, &madeUp()); Ids ids; bool done = false; r.during = [&] { if (done || r.wire.size() != 3) return; done = true; r.chip.hush(); for (int i = 0; i < 20; i++) r.chip.speakFrame(5, lastWords(5).data(), 5); }; ok(!r.conn.start(madeUp().files(), ids) && r.conn.fault() == Fault::Crashed && r.said("the firmware says") == 8, "20 texts: %u told", r.said("the firmware says")); r.during = nullptr;
    r.notes.clear(); r.chip.fault = Faults(); ok(r.conn.start(madeUp().files(), ids), "a start after a crash: %s", t30conn::name(r.conn.fault())); Alive a; ok(r.conn.alive(a) && !r.said("crash") && !r.said("the firmware says"), "alive after a crash and a new start"); r.conn.off(); r.off("20 texts"); r.rules("20 texts"); }
  // while it runs: the text among the bytes that wait (nothing is sent then, and it stays so until a new start), in two parts, and in place of the answer
  for (uint32_t size : sizes) { const std::string who = text("%u bytes of last words waiting", size); Rig r(0, &madeUp()); Ids ids; Alive a; const Bytes b = lastWords(size); ok(r.conn.start(madeUp().files(), ids), "start"); texts++;
    static constexpr uint8_t junk[] = { 0x00, 0x80, 0x55 }; r.chip.speak(junk, 3); r.chip.speakFrame(5, b.data(), size); r.chip.delay(5000); const size_t n = r.events.size();
    for (int i = 0; i < 2; i++) { r.conn.forget(); ok(!r.conn.alive(a) && r.conn.fault() == Fault::Crashed && !strcmp(r.conn.where(), "running") && !a.answers && a.waiting == (i ? 0 : size + 9) && n == r.events.size() && r.conn.on(), "%s, look %d: %s, %u bytes", who.c_str(), i, t30conn::name(r.conn.fault()), a.waiting); }
    textTold(r, b, who); ok(r.conn.off(), "off"); r.off(who.c_str()); r.rules(who.c_str()); }
  // in two parts: 4 ms between them make one text; after 5 ms of silence what is there is told as cut, nothing is sent, and the rest is only bytes
  const char *cutHead = "connsys: the firmware says (cut): "; auto framed = [](const Bytes &b) { Bytes f = { 0x80, static_cast<uint8_t>(0x50 | b.size() >> 8), static_cast<uint8_t>(b.size()), 0 }; f.insert(f.end(), b.begin(), b.end()); f.push_back(0); f.push_back(0); return f; };
  for (uint32_t gap : { 4000u, 6000u }) { Rig r(0, &madeUp()); Ids ids; Alive a; const std::string who = text("a text in two parts, %u us between them", gap); ok(r.conn.start(madeUp().files(), ids), "start"); const Bytes b = lastWords(60), f = framed(b); r.chip.speak(f.data(), 30); uint32_t left = 0; uint64_t from = 0;
    r.during = [&] { if (!from) { if (r.chip.bytesWaiting()) left = 1; else if (left) from = r.chip.now(); } else if (left && r.chip.now() - from >= gap - 200) { left = 0; r.chip.speak(&f[30], 36); } };      // from: the first part has been read
    const size_t n = r.events.size(); const bool whole = gap < 5000; ok(!r.conn.alive(a) && r.conn.fault() == Fault::Crashed && a.waiting == (whole ? 66u : 30u) && !a.answers && n == r.events.size() && !r.conn.heads, "%s: %s, %u", who.c_str(), t30conn::name(r.conn.fault()), a.waiting); r.during = nullptr;
    if (whole) { textTold(r, b, who); ok(!r.said("(cut)"), "%s: told as cut", who.c_str()); } else { textTold(r, Bytes(b.begin(), b.begin() + 26), who, cutHead); ok(!r.said("the firmware says: "), "%s: told as whole", who.c_str()); r.chip.speak(&f[30], 36); r.chip.delay(100); }
    r.conn.forget(); ok(!r.conn.alive(a) && r.conn.fault() == Fault::Crashed && a.waiting == (whole ? 0u : 36u) && r.said("the firmware says") == 1 && n == r.events.size(), "%s, the second look: %s, %u bytes, %u lines", who.c_str(), t30conn::name(r.conn.fault()), a.waiting, r.said("the firmware says")); r.conn.off(); r.off(who.c_str()); r.rules(who.c_str()); texts++; }
  // cut anywhere: exactly the bytes of the text that came, at most 240, none of the zeros behind it and nothing of an earlier frame
  for (uint32_t size : { 60u, 300u }) for (uint32_t came : { 0u, 1u, 59u, 60u, 61u, 119u, 120u, 121u, 239u, 240u, 241u, 299u, 300u, 301u }) { if (came > size + 1) continue; Rig r(0, &madeUp()); Ids ids; Alive a; const std::string who = text("%u bytes behind the header of last words of %u", came, size); ok(r.conn.start(madeUp().files(), ids), "start"); const Bytes b = lastWords(size), f = framed(b), old(400, 'x'); r.chip.speakFrame(1, old.data(), 400); r.chip.delay(1000); ok(r.conn.alive(a) && a.waiting == 406, "%s: the frame before", who.c_str());
    r.chip.speak(f.data(), 4 + came); r.chip.delay(1000); const size_t n = r.events.size(); ok(!r.conn.alive(a) && r.conn.fault() == Fault::Crashed && !a.answers && a.waiting == 4 + came && n == r.events.size(), "%s: %s", who.c_str(), t30conn::name(r.conn.fault())); if (came) textTold(r, Bytes(b.begin(), b.begin() + (came < size ? came : size)), who, cutHead); else ok(!r.said("the firmware says"), "%s: a line without text", who.c_str()); r.conn.off(); r.off(who.c_str()); r.rules(who.c_str()); texts++; }
  // never more than 8 texts for one start, cut ones counted too
  { Rig r(0, &madeUp()); Ids ids; Alive a; ok(r.conn.start(madeUp().files(), ids), "start"); const Bytes f = framed(lastWords(60)); for (int i = 0; i < 10; i++) { r.chip.speak(f.data(), 20); r.chip.delay(100); r.conn.forget(); ok(!r.conn.alive(a) && r.conn.fault() == Fault::Crashed && a.waiting == 20, "10 cut texts"); } ok(r.said("the firmware says (cut)") == 8, "10 cut texts: %u told", r.said("the firmware says (cut)")); r.conn.off(); r.off("10 cut texts"); r.rules("10 cut texts"); }
  // a text right before or behind the good answer to a command. The start says no, at the latest at its end; only words behind the last answer are left for alive()
  static constexpr uint32_t frames[7] = { 11, 14, 11, 14, 14, 14, 12 };      // bytes of each command, STUDY sections 3 and 6
  for (uint32_t at = 0; at < 7; at++) for (bool behind : { false, true }) { Rig r(0, &madeUp()); Ids ids; Alive a; const std::string who = text("last words %s the answer to command %u", behind ? "behind" : "before", at); const Bytes b = lastWords(20); uint32_t first = 0; for (uint32_t i = 0; i < at; i++) first += frames[i]; bool done = false;
    r.during = [&] { if (!done && (behind ? r.wire.size() == at + 1 : r.wrote(kBtif) > first)) { done = true; r.chip.speakFrame(5, b.data(), 20); } }; const bool good = r.conn.start(madeUp().files(), ids); r.during = nullptr; ok(done, "%s: no text", who.c_str()); texts++;
    if (at == 6 && behind) { ok(good && r.conn.fault() == Fault::None, "%s: %s", who.c_str(), t30conn::name(r.conn.fault())); ok(!r.conn.alive(a) && r.conn.fault() == Fault::Crashed && a.waiting == 26, "%s: alive says %s", who.c_str(), t30conn::name(r.conn.fault())); }
    else ok(!good && !r.conn.on() && r.conn.fault() == Fault::Crashed && !strcmp(r.conn.where(), t30conn::kCommands[at > 2 || (at == 2 && behind) ? 6 : 2].what) && !r.conn.missed() && !r.chip.pulses && r.chip.commands == (at > 2 || (at == 2 && behind) ? 7u : 3u), "%s: %d, %s at %s, %u commands", who.c_str(), good, t30conn::name(r.conn.fault()), r.conn.where(), r.chip.commands);
    textTold(r, b, who); r.conn.off(); r.off(who.c_str()); r.rules(who.c_str()); }
  // during alive()'s query, the good answer behind it
  { Rig r(0, &madeUp()); Ids ids; Alive a; ok(r.conn.start(madeUp().files(), ids), "start"); const uint32_t n = r.wrote(kBtif); const size_t e = r.events.size(); bool done = false; r.chip.fault.answerUs = 50000; r.during = [&] { if (!done && r.wrote(kBtif) != n) { done = true; r.chip.speakFrame(5, lastWords(200).data(), 200); } }; ok(!r.conn.alive(a) && done && !a.answers && r.conn.fault() == Fault::Crashed && !strcmp(r.conn.where(), "running") && onlyQuery(r, e, true) && r.conn.on(), "text in alive: %s, answers %d", t30conn::name(r.conn.fault()), a.answers); r.during = nullptr; textTold(r, lastWords(200), "text in alive");
    ok(r.said("connsys: query of the serial format: ") == 2, "text in alive: the answer behind it was not read"); r.conn.forget(); ok(!r.conn.alive(a) && r.conn.fault() == Fault::Crashed && onlyQuery(r, e, true), "the alive() after it: %s", t30conn::name(r.conn.fault())); r.conn.off(); r.off("text in alive"); r.rules("text in alive"); }
  // cut words where a needed answer is waited for
  { Rig r(0, &madeUp()); Ids ids; Alive a; const Bytes f = framed(lastWords(60)); bool done = false; r.during = [&] { if (!done && r.wire.size() == 3) { done = true; r.chip.hush(); r.chip.speak(f.data(), 30); } }; ok(!r.conn.start(madeUp().files(), ids) && done, "cut words in the calibration: yes"); r.during = nullptr; const Fault inStart = r.conn.fault(); const uint32_t toldStart = r.said("the firmware says"); r.off("cut words in the calibration"); r.rules("cut words in the calibration");
    r.chip.fault = Faults(); r.notes.clear(); ok(r.conn.start(madeUp().files(), ids), "start"); const size_t n = r.wire.size(); done = false; r.during = [&] { if (!done && r.wire.size() > n) { done = true; r.chip.hush(); r.chip.speak(f.data(), 30); } }; ok(!r.conn.alive(a) && done, "cut words in alive's query: yes"); r.during = nullptr; const Fault inAlive = r.conn.fault();
    ok(inStart == Fault::Crashed && inAlive == Fault::Crashed && toldStart == 1 && r.said("the firmware says (cut)") == 1, "cut words: %s and %s, %u and %u lines", t30conn::name(inStart), t30conn::name(inAlive), toldStart, r.said("the firmware says")); r.conn.off(); r.off("cut words in alive"); r.rules("cut words in alive"); }
  // the words at +0x88000 (made up) and the trace they point to
  auto leave = [](Rig &r, const uint32_t (&v)[5], const Bytes *trace, uint32_t at) { static constexpr uint32_t place[5] = { 0x88000, 0x8800c, 0x8801c, 0x88024, 0x88044 }; for (int i = 0; i < 5; i++) r.connMemory()[place[i] / 4] = v[i]; if (trace) memcpy(reinterpret_cast<uint8_t *>(r.connMemory()) + at, trace->data(), trace->size()); };
  struct Place { const char *name; uint32_t address; bool good; }; const Place places[] = { { "first", 0xf0088000, true }, { "in the middle", 0xf0090000, true }, { "last", 0xf0150000 - 244, true }, { "unaligned by 1", 0xf0090001, false }, { "unaligned by 2", 0xf0090002, false }, { "before the first", 0xf0087ffc, false }, { "behind the last", 0xf0150000 - 240, false },
    { "0", 0, false }, { "our own address", 0x7d090000, false }, { "below the window", 0xeffffffc, false }, { "the window's start", 0xf0000000, false }, { "behind the 5 MB", 0xf0500000, false }, { "all ones", 0xffffffff, false }, { "all but two ones", 0xfffffffc, false } };
  for (const Place &p : places) for (uint32_t bytes : { 0u, 1u, 100u, 239u, 240u, 100000u }) for (int how = 0; how < 3; how++) {      // how: after a failed start; before alive(); after a calibration in which the domain dropped
    if ((!p.good && bytes != 100) || (how && bytes != 100)) continue;
    words++; const std::string who = text("crash words, trace %s, %u bytes, %d", p.name, bytes, how); Rig r(0, &madeUp()); Ids ids; Alive a; const uint32_t v[5] = { 0x11, 0x22, p.address, bytes, 0x55 }; const Bytes trace = lastWords(240); const uint32_t at = p.address - 0xf0000000; Drop d { r, 3 }; bool left = false;
    auto now = [&] { left = true; leave(r, v, p.good ? &trace : nullptr, at); if (p.good) leave(r, v, nullptr, 0); };
    if (how == 1) { ok(r.conn.start(madeUp().files(), ids), "start"); now(); const size_t n = r.events.size(); r.conn.forget(); ok(r.conn.alive(a) && a.answers && r.conn.fault() == Fault::None && onlyQuery(r, n, true) && r.conn.on(), "%s: %s", who.c_str(), t30conn::name(r.conn.fault())); }
    else { if (!how) r.chip.fault.neverReady = true; uint64_t from = 0; r.during = [&] { if (left) return; if (!how) { if (r.letGo()) now(); } else if (r.wire.size() == 3) { if (!from) from = r.chip.now(); if (r.chip.now() - from > 100000) { now(); d.now(); } } }; ok(!r.conn.start(madeUp().files(), ids) && r.conn.fault() == (how ? Fault::SerialReceive : Fault::NotReady), "%s: %s", who.c_str(), t30conn::name(r.conn.fault())); r.during = nullptr; if (how) ok(d.clean(), "%s: 0x18xxxxxx used", who.c_str()); }
    ok(left && r.said(text("connsys: crash words 0x11 0x22, trace %#x + %#x, packets 0x55", p.address, bytes).c_str()) == 1, "%s: the words are not in the log", who.c_str());
    if (!p.good) ok(!r.said("connsys: trace: "), "%s: a trace is told", who.c_str()); else if (p.address != 0xf0088000) { Bytes b = trace; if (bytes && bytes < 240) b.resize(bytes); textTold(r, b, who, "connsys: trace: "); } else /* the trace lies over the words themselves: only the lines are counted */ ok(r.said("connsys: trace: ") == (bytes && bytes < 121 ? 1 : 2), "%s: %u lines of trace", who.c_str(), r.said("connsys: trace: "));
    r.conn.off(); r.off(who.c_str()); r.rules(who.c_str()); }
  for (int i = 0; i < 5; i++) { Rig r(0, &madeUp()); Ids ids; Alive a; uint32_t v[5] = {}; v[i] = 1; ok(r.conn.start(madeUp().files(), ids), "start"); r.conn.forget(); ok(r.conn.alive(a) && !r.said("crash words"), "no word: %s", t30conn::name(r.conn.fault())); leave(r, v, nullptr, 0); const std::string line = text("connsys: crash words %#x %#x, trace %#x + %#x, packets %#x", v[0], v[1], v[2], v[3], v[4]);
    for (uint32_t k = 1; k <= 2; k++) ok(r.conn.alive(a) && a.answers && r.conn.fault() == Fault::None && r.said(line.c_str()) == k, "word %d alone, look %u: %s", i, k, t30conn::name(r.conn.fault())); r.chip.fault.deaf = true; ok(!r.conn.alive(a) && !a.answers && r.conn.fault() == Fault::SerialReceive && r.said(line.c_str()) == 3, "word %d alone, no answer: %s", i, t30conn::name(r.conn.fault())); r.chip.fault.deaf = false; r.notes.clear(); words++;
    ok(r.conn.off() && r.conn.start(madeUp().files(), ids) && (r.conn.forget(), r.conn.alive(a)) && !r.said("crash words"), "word %d: a new start does not clear it", i); r.conn.off(); r.off("one word"); r.rules("one word"); }
  // left there during a start that works: told once, at its end, and the start is good
  { Rig r(0, &madeUp()); Ids ids; r.during = [&] { if (r.wire.size() == 3) { const uint32_t v[5] = { 1, 2, 3, 4, 5 }; leave(r, v, nullptr, 0); } }; ok(r.conn.start(madeUp().files(), ids) && r.conn.fault() == Fault::None && r.said("connsys: crash words 0x1 0x2, trace 0x3 + 0x4, packets 0x5") == 1 && r.said("crash words") == 1, "crash words in a good start: %s, %u lines", t30conn::name(r.conn.fault()), r.said("crash words")); r.during = nullptr; r.conn.off(); r.off("crash words in a good start"); r.rules("crash words in a good start"); words++; }
  { Rig r(0, &madeUp()); Ids ids; r.during = [&] { if (r.wire.size() == 3) { const uint32_t v[5] = { 1, 1, 1, 1, 1 }; leave(r, v, nullptr, 0); r.conn.stop(); } }; ok(!r.conn.start(madeUp().files(), ids) && r.conn.fault() == Fault::Stopped && !r.said("crash words"), "a stop: crash words are looked for"); r.during = nullptr; r.off("a stop"); r.rules("a stop"); }
  end(text("%u last words in commands, waiting and in alive(), %u crash words with good and bad traces", texts, words));
}

// ==== LATE ==== what comes right after a time-out that was forgiven is dropped; the pace of the waiting
static void lateBytes()
{
  begin("LATE"); uint32_t cases = 0;
  const Bytes sharing = { 0x80, 0x40, 0x05, 0x00, 0x02, 0x10, 0x01, 0x00, 0x00, 0x00, 0x00 };
  struct L { const char *name; Bytes bytes; uint32_t each; }; const L ls[] = {      // each: microseconds between them (0: all at once). It takes at most 2048
    { "nothing", {}, 0 }, { "a cut frame that looks like the header of 1023 bytes", { 0x80, 0x43, 0xff, 0x00 }, 0 }, { "the same, 4 ms apart", { 0x80, 0x43, 0xff, 0x00 }, 4000 }, { "a header and a part of its data", { 0x80, 0x47, 0x80, 0x00, 1, 2, 3 }, 0 }, { "half of the answer", Bytes(sharing.begin(), sharing.begin() + 7), 0 },
    { "the answer", sharing, 0 }, { "the answer, 1 ms apart", sharing, 1000 }, { "a refusal", { 0x80, 0x40, 0x05, 0x00, 0x02, 0x10, 0x01, 0x00, 0x01, 0x00, 0x00 }, 0 }, { "a stray 0x80", { 0x80 }, 0 }, { "2000 bytes", Bytes(2000, 0x80), 0 }, { "3000 bytes", Bytes(3000, 0x55), 0 }, { "60 bytes, 1 ms apart", Bytes(60, 0x55), 1000 } };
  for (uint32_t at : { 1u, 3u, 4u, 5u }) for (const L &l : ls) {
    const std::string who = text("command %u without an answer, then %s", at, l.name); cases++; Rig r(0, &madeUp()); r.chip.fault.trick = kSilent; r.chip.fault.trickAt = at; Ids ids; uint64_t from = 0, sent = 0; size_t next = 0;
    r.onLine = [&](const std::string &s) { if (s.find("no complete answer") != s.npos && !from) from = r.chip.now(); if (!sent && s.find("the start goes on without it") != s.npos) sent = r.chip.now(); };
    r.during = [&] { if (!from || next >= l.bytes.size()) return; if (!l.each) { r.chip.speak(l.bytes.data(), static_cast<uint32_t>(l.bytes.size())); next = l.bytes.size(); } else while (next < l.bytes.size() && r.chip.now() - from >= (next + 1) * l.each) { r.chip.speak(&l.bytes[next], 1); next++; } };
    ok(r.conn.start(madeUp().files(), ids), "%s: %s at %s", who.c_str(), t30conn::name(r.conn.fault()), r.conn.where()); r.during = nullptr; r.onLine = nullptr;
    ok(r.conn.missed() == 1u << at && r.chip.commands == 7 && !r.said("something else of"), "%s: missed %#x, %u commands, passed over %u", who.c_str(), r.conn.missed(), r.chip.commands, r.said("something else of"));
    const uint64_t took = sent - from; ok(took >= (l.bytes.size() > 2048 ? 2000u : 5000u) && took < 65000 && (!l.bytes.empty() || took < 6500), "%s: dropped for %llu us", who.c_str(), static_cast<unsigned long long>(took));
    const bool all = l.bytes.size() <= 2000 && !(l.each && l.bytes.size() == 60); if (l.bytes.empty()) ok(!r.said("late bytes dropped"), "%s: a line about them", who.c_str());
    else { char b[60]; size_t n = 0; for (size_t i = 0; i < 8; i++) n += static_cast<size_t>(snprintf(b + n, sizeof b - n, " %02x", i < l.bytes.size() ? l.bytes[i] : 0)); ok(r.said("late bytes dropped") == 1 && (!all || r.said(text("connsys: %zu late bytes dropped:%s", l.bytes.size(), b).c_str()) == 1), "%s: not in the log", who.c_str()); }
    ok(r.conn.off(), "off"); r.off(who.c_str()); r.rules(who.c_str()); }
  // the last words come just then, whole or cut: the start is over, at that command, and no pulse and no command follow
  for (uint32_t at : { 0u, 1u, 3u, 6u }) for (int how = 0; how < 3; how++) { const std::string who = text("command %u without an answer, then %s", at, how == 0 ? "last words" : how == 1 ? "a part of last words" : "the second part of last words"); const Bytes b = lastWords(60); Bytes f = { 0x80, 0x50, 60, 0 }; f.insert(f.end(), b.begin(), b.end()); f.push_back(0); f.push_back(0); cases++;
    Rig r(0, &madeUp()); r.chip.fault.trick = kSilent; r.chip.fault.trickAt = at; Ids ids; bool begun = false, done = false; uint64_t from = 0; r.onLine = [&](const std::string &s) { if (!done && s.find("no complete answer") != s.npos) { done = true; r.chip.hush(); if (how == 2) r.chip.speak(&f[30], 36); else r.chip.speak(f.data(), how ? 30 : 66); } };
    r.during = [&] { if (r.wire.size() != at + 1) return; if (!from) from = r.chip.now(); if (how == 2 && !begun && r.chip.now() - from >= 1990000) { begun = true; r.chip.speak(f.data(), 30); } };      // the first part still goes to the one who waits for the answer
    ok(!r.conn.start(madeUp().files(), ids) && done && r.conn.fault() == Fault::Crashed && !strcmp(r.conn.where(), t30conn::kCommands[at].what), "%s: %s at %s", who.c_str(), t30conn::name(r.conn.fault()), r.conn.where()); r.onLine = nullptr; r.during = nullptr;
    ok(!r.conn.missed() && r.chip.commands == at + 1 && !r.chip.pulses && !r.said("goes on without it") && r.said(text("connsys: %u late bytes dropped: ", how == 0 ? 66 : how == 1 ? 30 : 36).c_str()) == 1, "%s: missed %#x, %u commands, %u pulses", who.c_str(), r.conn.missed(), r.chip.commands, r.chip.pulses);
    if (how == 1) { textTold(r, Bytes(b.begin(), b.begin() + 26), who, "connsys: the firmware says (cut): "); ok(r.said("the firmware says") == 1, "%s: told twice", who.c_str()); } else { textTold(r, b, who); ok(!r.said("(cut)"), "%s: told as cut", who.c_str()); } r.off(who.c_str()); r.rules(who.c_str()); }
  // missed() is the last start's
  { Rig r(0, &madeUp()); Ids ids; r.chip.fault.trick = kSilent; r.chip.fault.trickAt = 5; r.chip.fault.trickFor = 2; ok(!r.conn.missed() && r.conn.start(madeUp().files(), ids) && r.conn.missed() == 0x60, "missed %#x, expected 0x60", r.conn.missed()); t30conn::Alive a; r.chip.fault = Faults(); ok(r.conn.alive(a) && r.conn.missed() == 0x60, "alive changes missed()"); ok(r.conn.off() && r.conn.start(madeUp().files(), ids) && !r.conn.missed(), "a good start after it: missed %#x", r.conn.missed()); r.conn.off(); r.off("missed"); r.rules("missed"); }
  // the pace: 20 us for 20 ms, 200 us to 100 ms, then 1 ms, so that the calibration leaves the processor to others
  { Rig r(0, &madeUp()); Ids ids; uint32_t n[3] = {}; uint64_t from = 0, longest = 0, before = 0; r.during = [&] { if (r.wire.size() != 3) return; const uint64_t t = r.chip.now(); if (!from) from = before = t; const uint64_t in = t - from; n[in < 20000 ? 0 : in < 100000 ? 1 : 2]++; if (t - before > longest) longest = t - before; before = t; }; ok(r.conn.start(madeUp().files(), ids), "start"); r.during = nullptr; r.conn.off();
    ok(n[0] >= 900 && n[0] <= 1000 && n[1] >= 370 && n[1] <= 420 && n[2] >= 1050 && n[2] <= 1150 && longest < 1100, "waits in the calibration of 1.2 s: %u in 20 ms, %u to 100 ms, %u after, the longest %llu us", n[0], n[1], n[2], static_cast<unsigned long long>(longest)); }
  end(text("%u times bytes after a forgiven time-out, missed(), the pace of the waiting", cases));
}

// ==== BREATHE ==== the long loops over the memory: a stop is seen every 64 KB, 1 ms of sleep every 512 KB
static void breathing()
{
  begin("BREATHE");
  constexpr uint64_t kPiece = 0x10000 / 4, kAll = kConnBytes / 4; uint32_t stops = 0;
  for (uint32_t base : { uint32_t(kConn), uint32_t(kPool) }) { const uint32_t bytes = base == kConn ? uint32_t(kConnBytes) : uint32_t(kPoolBytes); Rig r; uint32_t wrong; std::vector<uint64_t> at; r.during = [&] { at.push_back(r.chip.memoryUses); };
    ok(r.conn.testMemory(base, bytes, wrong), "memory test"); std::vector<uint64_t> want; for (uint32_t loop = 0; loop < 6; loop++) for (uint32_t i = 0x80000; i < bytes; i += 0x80000) want.push_back(uint64_t(loop) * (bytes / 4) + i / 4); ok(at == want && r.chip.slept == want.size() * 1000, "memory test of %#x bytes: %zu sleeps, expected %zu, %llu us", bytes, at.size(), want.size(), r.chip.slept); }
  // the memory test: a stop at any word ends it at the next 64 KB, in all six loops
  constexpr uint32_t kPart = 0x100000; constexpr uint64_t kLoop = kPart / 4;
  for (uint64_t piece = 0; piece < 6 * kLoop / kPiece; piece++) for (uint64_t in : { uint64_t(1), kPiece }) {
    if (in == 1 && piece % 4) continue;
    if (kSlow && piece % 19) continue;
    Rig r; uint32_t wrong; r.chip.memoryCallAt = piece * kPiece + in; r.during = [&] { if (r.chip.memoryUses == r.chip.memoryCallAt) r.conn.stop(); }; stops++; const bool last = piece == 6 * kLoop / kPiece - 1, good = r.conn.testMemory(kPool + 0x200000, kPart, wrong);
    ok(good == last && !wrong && r.conn.fault() == (last ? Fault::None : Fault::Stopped) && r.chip.memoryUses == (piece + 1) * kPiece, "memory test, stop at word %llu: %s, %llu words", r.chip.memoryCallAt, t30conn::name(r.conn.fault()), r.chip.memoryUses); r.rules("memory test, stop"); }
  // a start: the 80 pieces of the clearing; then the files are written to their end, and it ends before they are read back
  uint64_t files = 0; for (const Bytes *b : { &madeUp().mcu, &madeUp().bt, &madeUp().wifi }) files += (b->size() - 48 + 3) / 4 + 4; files += Set::logTable().size();
  { Rig r(0, &madeUp()); Ids ids; std::vector<uint64_t> at; r.during = [&] { if (r.chip.memoryUses && r.chip.memoryUses < kAll) at.push_back(r.chip.memoryUses); }; ok(r.conn.start(madeUp().files(), ids), "start"); std::vector<uint64_t> want; for (uint64_t i = 1; i < 10; i++) want.push_back(i * 0x80000 / 4); ok(at == want, "clearing: %zu sleeps", at.size()); ok(r.chip.memoryUses == kAll + 2 * files + 5, "%llu words, expected %llu", r.chip.memoryUses, kAll + 2 * files + 5);      // 5: what a crash leaves, looked at once after a good start
    r.conn.off(); }
  std::vector<std::pair<uint64_t, uint64_t>> tries; for (uint64_t piece = 0; piece < kAll / kPiece; piece++) tries.push_back({ piece * kPiece + (piece % 2 ? kPiece : 1), piece + 1 < kAll / kPiece ? (piece + 1) * kPiece : kAll + files });
  tries.push_back({ kAll + 1, kAll + files }); tries.push_back({ kAll + files, kAll + files }); tries.push_back({ kAll + files + 1, kAll + 2 * files }); tries.push_back({ kAll + 2 * files, kAll + 2 * files });
  for (auto &t : tries) { if (kSlow && (&t - &tries[0]) % 12) continue; Rig r(0, &madeUp()); Ids ids; stops++; r.chip.memoryCallAt = t.first; r.during = [&] { if (r.chip.memoryUses == t.first) r.conn.stop(); }; ok(!r.conn.start(madeUp().files(), ids) && r.conn.fault() == Fault::Stopped, "start, stop at word %llu: %s", t.first, t30conn::name(r.conn.fault()));
    ok(r.chip.memoryUses == t.second && !r.letGo() && !r.said("connsys: processor: "), "start, stop at word %llu: %llu words, expected %llu, or the reset was let go", t.first, r.chip.memoryUses, t.second); r.off("start, stop in the copy"); r.rules("start, stop in the copy"); }
  end(text("sleeps every 512 KB, %u stops in the memory test and in the copy", stops));
}

// ==== 6 MEMORY ====
static void memory()
{
  begin("MEMORY");
  auto &c = Rig::conn5(), &p = Rig::pool6(); uint32_t found = 0;
  auto run = [&](const std::string &who, uint32_t base, uint32_t size, const Change &change, bool good) {
    Rig r; change(r); uint32_t wrong = good ? 77 : 0; const bool got = r.conn.testMemory(base, size, wrong);
    ok(got == good, "%s: says %s", who.c_str(), got ? "good" : "bad"); ok(good ? !wrong : wrong != 0, "%s: %u wrong", who.c_str(), wrong); if (!good) { found++; ok(r.conn.fault() == Fault::Memory, "%s: reason %s", who.c_str(), t30conn::name(r.conn.fault())); }
    r.rules(who.c_str()); for (auto &e : r.events) if (!ok(e.what == kMemory, "%s: wrote a register", who.c_str())) break; };
  auto nothing = [](Rig &) {};
  std::fill(c.begin(), c.end(), 0xa5a5a5a5); std::fill(p.begin(), p.end(), 0xa5a5a5a5);
  auto count = [](const std::vector<uint32_t> &v, uint32_t what) { size_t n = 0; for (uint32_t w : v) n += w == what; return n; };
  run("a part", kConn + 0x1000, 0x2000, nothing, true); ok(count(c, 0) == 0x800 && count(c, 0xa5a5a5a5) == c.size() - 0x800 && c[0x400] == 0 && c[0xbff] == 0, "a part: not cleared, or more than the part touched");
  run("5 MB", kConn, kConnBytes, nothing, true); ok(count(c, 0) == c.size() && count(p, 0) == 0, "5 MB: not zero afterwards"); run("6 MB", kPool, kPoolBytes, nothing, true); ok(count(p, 0) == p.size(), "6 MB: not zero afterwards");
  for (uint32_t b = 0; b < 32; b++) for (int high = 0; high < 2; high++) {
    const Change line = [=](Rig &r) { if (high) r.chip.fault.memoryOr = 1u << b; else r.chip.fault.memoryAnd = ~(1u << b); };
    run(text("data line %u stuck at %d", b, high), b & 1 ? kPool : kConn, 0x400, line, false);
    run(text("one word, bit %u stuck at %d", b, high), kPool + 0x10000, 0x1000, [=](Rig &r) { line(r); r.chip.fault.memoryAt = kPool + 0x10000 + b * 0x7c; }, false);
  }
  for (uint32_t a = 2; a < 23; a++) for (int high = 0; high < 2; high++) for (uint32_t base : { kConn, kPool })
    run(text("address line %u stuck at %d", a, high), base, a == 22 ? uint32_t(base == kConn ? kConnBytes : kPoolBytes) : 2u << a, [=](Rig &r) { (high ? r.chip.fault.addressHigh : r.chip.fault.addressLow) = 1u << a; }, false);
  // refused: nothing may be touched, not even read
  struct { uint32_t base, size; } foreign[] = { { 0, 0x1000 }, { 0x7a000000, 0x500000 }, { kConn - 4, 4 }, { kConn - 4, 8 }, { kConn, kConnBytes + 4 }, { kConn + kConnBytes, 4 }, { kConn + kConnBytes - 4, 8 }, { kPool - 4, 8 }, { kPool, kPoolBytes + 4 }, { kPool + kPoolBytes, 4 },
    { kConn, 0xfffffffc }, { kConn + 0x1000, 0xfffff000 }, { kPool, 0x80000000 }, { 0xfffffffc, 8 }, { kConn, kPool - kConn + 0x1000 }, { kConn + 2, 0x100 }, { kConn, 0x102 }, { kConn, 0 }, { 0x40000000, 0x1000 } };
  std::fill(c.begin(), c.end(), 0xa5a5a5a5); std::fill(p.begin(), p.end(), 0xa5a5a5a5); uint32_t refused = 0;
  auto refuse = [&](const std::string &who, uint32_t base, uint32_t size, const Change &change) {
    Rig r; change(r); uint32_t wrong = 0; refused++; ok(!r.conn.testMemory(base, size, wrong), "%s: not refused", who.c_str()); ok(r.events.empty(), "%s: something was written", who.c_str()); r.rules(who.c_str()); };
  for (auto &f : foreign) refuse(text("range %#x, %#x bytes", f.base, f.size), f.base, f.size, nothing);
  refuse("domain on", kConn, 0x1000, [](Rig &r) { r.chip.leftOn(false, true); }); refuse("reset released", kConn, 0x1000, [](Rig &r) { r.chip.set(kReset, r.chip.get(kReset) & ~uint32_t(kHeld)); }); refuse("6 MB, domain on", kPool, 0x1000, [](Rig &r) { r.chip.leftOn(true, true); });
  ok(count(c, 0xa5a5a5a5) == c.size() && count(p, 0xa5a5a5a5) == p.size(), "a refused test touched the memory");
  { Rig r(0, &madeUp()); Ids ids; uint32_t wrong = 0; ok(r.conn.start(madeUp().files(), ids), "start"); ok(!r.conn.testMemory(kConn, 0x1000, wrong) && !r.conn.testMemory(kPool, 0x1000, wrong), "memory test while the MCU runs: not refused"); r.rules("memory test while the MCU runs"); r.conn.off(); r.off("memory test while the MCU runs"); }
  end(text("both ranges good, %u stuck lines and words found, %u ranges or states refused", found, refused + 2));
}

// ==== 7 GUARDS ==== what the driver itself never tries: each has to be refused with a reason, and nothing may reach the Bus
static void guards()
{
  begin("GUARDS");
  uint32_t tried = 0;
  auto refused = [&](const std::string &who, Fault why, const Change &before, const Change &act) {
    Rig r; before(r); r.conn.first = Fault::None; r.events.clear(); const uint32_t reads = r.chip.reads, writes = r.chip.writes; tried++; act(r);
    ok(r.conn.fault() == why, "%s: reason %s", who.c_str(), t30conn::name(r.conn.fault())); ok(r.events.empty() && r.chip.reads == reads && r.chip.writes == writes, "%s: it reached the Bus", who.c_str()); };
  refused("the serial link's data without its clock", Fault::Clock, [](Rig &) {}, [](Rig &r) { ok(r.conn.getData() == 0, "a refused byte gives something"); });
  auto access = [&](const std::string &who, Fault why, const Change &before, uint32_t pa) {
    refused(who + ", read", why, before, [=](Rig &r) { ok(r.conn.get(pa) == 0, "a refused read gives something"); }); refused(who + ", write", why, before, [=](Rig &r) { r.conn.put(pa, 1); }); refused(who + ", change", why, before, [=](Rig &r) { r.conn.set(pa, 1, 1); }); };
  const Change fresh = [](Rig &) {}, probed = [](Rig &r) { Ids ids; ok(r.conn.probe(ids), "probe"); }, panic = [](Rig &r) { r.chip.leftOn(true, true); };
  for (uint32_t pa : { 0x18000000u, 0x18002000u, 0x180b1010u, 0x18ffffffu & ~3u }) { access(text("%#x, never switched on", pa), Fault::DomainOn, fresh, pa); access(text("%#x after a probe", pa), Fault::DomainOn, probed, pa); access(text("%#x, on but not by us", pa), Fault::DomainOn, panic, pa); }
  for (const Change &c : { fresh, probed }) { access("serial link without its clock", Fault::Clock, c, kBtif + 0x14); access("PCCIF4 without its clock", Fault::Clock, c, kCcifAck); }
  // the list of PMIC writes (D2)
  auto pmic = [&](uint16_t at, uint16_t v) { refused(text("PMIC %#x <- %#x", at, v), Fault::Pmic, [](Rig &r) { r.chip.setPmic(0x1e28, 0x1234); }, [=](Rig &r) { ok(!r.conn.pmicSet(at, v), "PMIC %#x <- %#x: taken", at, v); }); };
  for (uint16_t at : { 0x1c58, 0x1d1c }) for (uint16_t v : { 2, 3, 0x8001, 0xffff }) pmic(at, v);
  for (uint16_t at : { 0x1c5a, 0x1d1e }) for (uint16_t v : { 0, 1, 2, 4, 7 }) pmic(at, v);
  for (uint16_t at : { 0x1c60, 0x1d24 }) for (uint16_t v : { 0, 1, 3, 6 }) pmic(at, v);
  for (uint16_t v : { 0x1034, 0x1234, 0x1334, 0x1135, 0x1034 | 0x4100, 0x0134, 0x0100 }) pmic(0x1e28, v);      // it holds 0x1234: only 0x1134 is good
  for (uint32_t at = 0; at < 0x2000; at += 2) if (at != 0x1c58 && at != 0x1c5a && at != 0x1c60 && at != 0x1d1c && at != 0x1d1e && at != 0x1d24 && at != 0x1e28) { Rig &r = *[] { static Rig one; return &one; }(); bool taken = false; for (uint16_t v : { 0, 1, 2, 3, 0x100 }) taken |= r.conn.pmicSet(static_cast<uint16_t>(at), v); tried++; ok(!taken && r.events.empty(), "PMIC %#x: taken", at); r.notes.clear(); }
  { Rig r; r.chip.setPmic(0x1e28, 0x1234); ok(r.conn.pmicSet(0x1e28, 0x1134) && r.chip.getPmic(0x1e28) == 0x1134, "PMIC 0x1e28 <- 0x1134 is refused"); r.rules("PMIC 0x1e28"); }
  end(text("%u accesses and PMIC writes that must not happen", tried));
}

// ==== 8 CALLS ==== a second call while one is at work, and stop() from outside
static void calls()
{
  begin("CALLS");
  uint32_t inner = 0, stops = 0; uint64_t longest = 0;
  for (int start = 0; start < 2; start++) {
    std::vector<Event> alone; uint32_t waits = 0;
    { Rig r(0, start ? &madeUp() : nullptr); Ids ids; ok(start ? r.conn.start(madeUp().files(), ids) : r.conn.probe(ids), "a clean run failed"); alone = r.events; waits = r.waited; r.conn.off(); }
    const uint32_t stride = start ? waits / (kSlow ? 10 : 60) + 1 : 1, single = kSlow && start ? 1 : 60;      // the first `single` waits one by one, then in strides
    // off, start, probe, look and the memory test from inside a wait of the first call: refused, and the first call ends as if nothing had been
    for (uint32_t n = 1; n <= waits; n += n < single ? 1 : stride) {
      Rig r(0, start ? &madeUp() : nullptr); Ids ids = {}; Look l = {}; const std::string who = text("%s, other calls in wait %u of %u", start ? "start" : "probe", n, waits); inner++;
      r.during = [&] { if (r.waited != n) return; Ids other; uint32_t wrong; t30conn::Alive a; ok(!r.conn.alive(a) && !r.conn.off() && !r.conn.start(madeUp().files(), other) && !r.conn.probe(other) && !r.conn.look(l) && !r.conn.testMemory(kPool, 0x1000, wrong), "%s: one was not refused", who.c_str()); };
      ok((start ? r.conn.start(madeUp().files(), ids) : r.conn.probe(ids)) && r.conn.fault() == Fault::None && r.conn.on() == bool(start), "%s: %s", who.c_str(), t30conn::name(r.conn.fault())); ok(r.conn.refusedCalls() == 6, "%s: %u calls counted as refused", who.c_str(), r.conn.refusedCalls()); ok(r.events == alone, "%s: other writes than alone", who.c_str());
      r.during = nullptr; ok(r.conn.off(), "%s: off", who.c_str()); r.off(who.c_str()); r.rules(who.c_str());
    }
    // stop() in a wait: it ends soon, with that reason and everything off
    for (uint32_t n = 1; n <= waits; n += n < single ? 1 : stride) {
      Rig r(0, start ? &madeUp() : nullptr); Ids ids = {}; const std::string who = text("%s, stop in wait %u of %u", start ? "start" : "probe", n, waits); uint64_t asked = 0; bool leaving = false; size_t events = 0; stops++;
      r.during = [&] { if (r.waited == n) { r.conn.stop(); asked = r.chip.now(); leaving = r.conn.leaving; events = r.events.size(); } };
      const bool good = start ? r.conn.start(madeUp().files(), ids) : r.conn.probe(ids); const uint64_t took = r.chip.now() - asked; longest = took > longest ? took : longest;
      if (leaving) ok(good, "%s: on the way off anyway, but %s", who.c_str(), t30conn::name(r.conn.fault())); else ok(!good && r.conn.fault() == Fault::Stopped, "%s: %s", who.c_str(), t30conn::name(r.conn.fault()));
      ok(took < 400000, "%s: %llu us until it ended", who.c_str(), static_cast<unsigned long long>(took)); r.off(who.c_str()); r.rules(who.c_str());
      for (size_t i = events; i < r.events.size(); i++) if (r.events[i].what == kRegister && r.events[i].at == kReset) ok(r.events[i].value & kHeld, "%s: the reset was let go after it", who.c_str());
      const size_t before = r.events.size(); const uint32_t calls = r.chip.pmicCalls; ok(!(start ? r.conn.start(madeUp().files(), ids) : r.conn.probe(ids)) && r.conn.fault() == Fault::Stopped && before == r.events.size() && calls == r.chip.pmicCalls, "%s: a new run was begun", who.c_str());
      ok(r.conn.off(), "%s: off while stop is wanted", who.c_str()); r.during = nullptr; r.conn.stop(false); if (n % 16 == 1) { ok(start ? r.conn.start(madeUp().files(), ids) && r.conn.off() : r.conn.probe(ids), "%s: no run after it was taken back", who.c_str()); r.off(who.c_str()); r.rules(who.c_str()); }
    }
  }
  // stop() while something is waited for that never comes: it must not wait to the end of the limit
  struct Never { const char *name; Change change; uint32_t after; }; const Never nevers[] = {
    { "status words", [](Rig &r) { r.chip.fault.statusNeverOn = 3; }, kDomain }, { "0x1D1E", [](Rig &r) { r.chip.fault.neverReady = true; }, kWakeMcu },
    { "the transmitter", [](Rig &r) { r.chip.fault.txEmptyFor = 1; }, kBtif }, { "the calibration", [](Rig &r) { r.chip.fault.trick = kSilent; r.chip.fault.trickAt = 2; }, 3 },
    { "the first answer", [](Rig &r) { r.chip.fault.deaf = true; }, 1 }, { "the answer after a pulse", [](Rig &r) { r.chip.fault.deaf = true; }, 2 }, { "a command that is not needed", [](Rig &r) { r.chip.fault.trick = kSilent; r.chip.fault.trickAt = 4; }, 5 },
    { "the pulse", [](Rig &r) { r.chip.fault.deaf = true; }, kBtif + 0x64 } };      // below 16: this many commands are on the wire
  for (const Never &v : nevers) { Rig r(0, &madeUp()); v.change(r); Ids ids; uint64_t asked = 0; uint32_t seen = 0; stops++; r.during = [&] { if (!asked && (v.after >= 16 ? r.wrote(v.after) != 0 : r.wire.size() == v.after) && ++seen == (v.after == kBtif + 0x64 ? 2 : 3)) { r.conn.stop(); asked = r.chip.now(); } };
    ok(!r.conn.start(madeUp().files(), ids) && r.conn.fault() == Fault::Stopped, "stop while waiting for %s: %s", v.name, t30conn::name(r.conn.fault())); const uint64_t took = r.chip.now() - asked; ok(asked && took < 90000, "stop while waiting for %s: %llu us until it ended", v.name, static_cast<unsigned long long>(took)); r.off("stop while waiting"); r.rules("stop while waiting"); }
  { // two real threads without the shell's lock: the model has no lock of its own, so it only stays whole if one call at a time gets through (also run with -fsanitize=thread)
    Rig r; bool done = false; uint32_t good = 0, offs = 0;
    std::thread other([&] { while (!__atomic_load_n(&done, __ATOMIC_ACQUIRE)) offs += r.conn.off(); });
    for (int i = 0; i < 400; i++) { Ids ids; good += r.conn.probe(ids); }
    __atomic_store_n(&done, true, __ATOMIC_RELEASE); other.join();
    ok(good && good + r.conn.refusedCalls() >= 400 && r.conn.fault() == Fault::None, "two threads: %u probes, %u refused, %s", good, r.conn.refusedCalls(), t30conn::name(r.conn.fault())); r.off("two threads"); r.rules("two threads"); }
  { Rig r(0, &madeUp()); Ids ids; ok(r.conn.start(madeUp().files(), ids), "start"); r.conn.stop(); r.chip.fault.statusOffUs = r.chip.fault.protectUs = 900000; ok(r.conn.off(), "stop, then a slow way off: %s", t30conn::name(r.conn.fault())); r.off("stop, then a slow way off"); r.rules("stop, then a slow way off");
    uint32_t wrong; ok(!r.conn.testMemory(kPool, 0x1000, wrong) && r.conn.fault() == Fault::Stopped, "memory test although stop is wanted"); }
  end(text("other calls in %u waits and from a second thread, stop in %u waits, ended after %.0f ms at most", inner, stops, static_cast<double>(longest) / 1e3));
}

int main(int argc, char **argv)
{
  alarm(1800);      // a wait without an end in the driver: the model's clock always goes on, so this is only the last resort
  const std::string self = __FILE__, dir = argc > 1 ? argv[1] : (self.find('/') == self.npos ? std::string(".") : self.substr(0, self.rfind('/'))) + "/../../work/wifi", firmware = argc > 2 ? argv[2] : dir + "/firmware/blobs/vendor/firmware";
  trace(dir); wire(); parsers(firmware); faultsOn(); faultsSerial(); faultsOff(); again(firmware); aliveness(); drops(); crashes(); lateBytes(); breathing(); memory(); guards(); calls();
  printf("%s: %u groups, %u checks, %u failed; %u runs with a fault, the longest %.1f s of the model's time; %u parts left out\n", failures ? "FAILED" : "PASSED", groups, checks, failures, faultCases, static_cast<double>(slowest) / 1e6, skipped);
  return failures != 0;
}
