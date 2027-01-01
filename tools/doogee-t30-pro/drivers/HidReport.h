// SPDX-License-Identifier: BSD-2-Clause-Patent
// A HID report descriptor read into a list of fields, and what is held down and moved according to the reports. No kernel calls, no allocation:
// tests/pogo-host.cpp. Written from the HID 1.11 specification. Everything a device sends is checked: a wrong descriptor is refused, a short report ignored.
// What is right but more than there is room for here is passed over and said in `limits`: macOS gets the descriptor all the same and may well understand it.
// macOS gets the device's own descriptor and reports (IOHIDDevice). This is for what the driver must know itself: how long each report is, what kind of
// device it is, whether a touchpad has a finger mode, and how to let go of every key when the case is taken off.
#pragma once
#include <stdint.h>

namespace t30usb {

constexpr unsigned kFields = 128, kReports = 32, kReportMost = 256 /* bytes of a report that is passed on */, kReportBits = 65535 /* of one that is understood */, kContacts = 5;
enum : uint32_t { kDesktop = 0x10000, kKeys = 0x70000, kButtons = 0x90000, kConsumer = 0xc0000, kDigitizer = 0xd0000,
                  kMouse = kDesktop | 2, kKeyboard = kDesktop | 6, kKeypad = kDesktop | 7, kX = kDesktop | 0x30, kY = kDesktop | 0x31, kWheel = kDesktop | 0x38,
                  kPan = kConsumer | 0x238, kConsumerControl = kConsumer | 1, kTouchpad = kDigitizer | 5, kFinger = kDigitizer | 0x22, kTip = kDigitizer | 0x42,
                  kConfidence = kDigitizer | 0x47, kContactId = kDigitizer | 0x51, kInputMode = kDigitizer | 0x52, kContactCount = kDigitizer | 0x54 };
enum Limit : unsigned { kManyFields, kManyReports, kWideField, kLongInput, kManyUsages, kUnclear, kLimits };
inline const char *limitText(unsigned i) { static const char *const t[] = {"more than 128 fields", "more than 32 report numbers", "a field of more than 32 bits", "an input report of more than 256 bytes (it is dropped)", "more than 32 usages for one item", "an input item whose usages this does not tell apart"}; return t[i]; }
constexpr int32_t kMoveMost = 1 << 24;      // movement since taken() stays within this
enum class Kind : uint8_t { Input, Output, Feature };

struct Field {
  Kind kind; uint8_t id, size, finger;             // finger: 0, or the number of the finger collection it lies in (1...)
  bool array, relative; uint16_t bit, count;       // bit: from the first bit after the report number
  uint32_t application, usage, last;               // usage + i for element i, at most `last`; an array holds usage + (value - low)
  int32_t low, high;
};

class Descriptor {
public:
  Field field[kFields]; unsigned fields = 0;
  bool numbered = false; uint32_t limits = 0;      // 1 << Limit: what was passed over

  // nullptr: understood. Otherwise what is wrong with it
  const char *read(const uint8_t *p, unsigned n)
  {
    fields = 0; reports = 0; numbered = false; limits = 0;
    Global g = {}, saved[4]; unsigned depth = 0, collections = 0, fingers = 0, inFinger = 0; uint32_t application = 0;
    uint32_t usage[kUsages], low = 0, high = 0; unsigned usages = 0; bool haveLow = false, haveHigh = false, any = false;
    for (unsigned at = 0; at < n;) {
      const uint8_t head = p[at++];
      if (head == 0xfe) { if (at + 2 > n || p[at] > n - at - 2) return "a long item goes past the end"; at += 2 + p[at]; continue; }
      const unsigned bytes = (head & 3) == 3 ? 4 : head & 3;
      if (bytes > n - at) return "an item goes past the end";
      uint32_t v = 0; for (unsigned i = 0; i < bytes; i++) v |= static_cast<uint32_t>(p[at + i]) << 8 * i;
      at += bytes;
      const int32_t s = bytes == 1 ? static_cast<int8_t>(v) : bytes == 2 ? static_cast<int16_t>(v) : static_cast<int32_t>(v);
      const uint32_t full = bytes == 4 ? v : g.page << 16 | v;      // a usage of 4 bytes brings its page
      switch (head & 0xfc) {
      case 0x04: if (v > 0xffff) return "usage page"; g.page = v; break;
      case 0x14: g.low = s; break;
      case 0x24: g.high = s; g.highRaw = v; break;
      case 0x74: if (v > kReportBits) return "a field longer than any report"; g.size = v; break;
      case 0x94: if (v > kReportBits) return "too many elements"; g.count = v; break;
      case 0x84: if (!v || v > 255) return "report number"; if (any && !numbered) return "a report number after a report without one"; g.id = static_cast<uint8_t>(v); numbered = true; break;
      case 0xa4: if (depth == 4) return "push too deep"; saved[depth++] = g; break;
      case 0xb4: if (!depth) return "pop without push"; g = saved[--depth]; break;
      case 0x08: if (usages < kUsages) usage[usages++] = full; else limits |= 1u << kManyUsages; break;
      case 0x18: low = full; haveLow = true; break;
      case 0x28: high = full; haveHigh = true; break;
      case 0xa8: limits |= 1u << kUnclear; break;      // alternatives for one usage
      case 0xa0: {
        const uint32_t what = usages ? usage[0] : haveLow ? low : 0;
        collections++;
        if (v == 1 && collections == 1) application = what;
        if (what == kFinger && !inFinger) { inFinger = collections; if (fingers < 255) fingers++; }
        usages = 0; haveLow = haveHigh = false; break; }
      case 0xc0:
        if (!collections) return "a collection ends that never began";
        if (inFinger == collections) inFinger = 0;
        if (!--collections) application = 0;
        usages = 0; haveLow = haveHigh = false; break;
      case 0x80: case 0x90: case 0xb0: {
        const Kind kind = (head & 0xfc) == 0x80 ? Kind::Input : (head & 0xfc) == 0x90 ? Kind::Output : Kind::Feature;
        uint16_t *bits = length(g.id, kind); any = true;
        if (!bits) { limits |= 1u << kManyReports; usages = 0; haveLow = haveHigh = false; break; }      // its reports are strays then
        const uint64_t all = static_cast<uint64_t>(g.size) * g.count; if (*bits + all > kReportBits) return "a report is too long";
        if (kind == Kind::Input && *bits + all > kReportMost * 8) limits |= 1u << kLongInput;
        const uint32_t first = usages ? usage[0] : haveLow ? low : g.page << 16;
        if (kind == Kind::Input && g.size && g.count && first >> 16 < 0xff00 && (v & 1 ? usages || haveLow || haveHigh : haveLow != haveHigh || (usages && haveLow) || (!(v & 2) && usages > 1))) limits |= 1u << kUnclear;      // DockKeys.h must know every key
        const bool ours = !(v & 1) && g.size && g.count && first >> 16 < 0xff00;      // not a constant, not the maker's own (pages 0xff00 and up): nothing here looks at those
        if (ours && g.size > 32) limits |= 1u << kWideField;
        else if (ours) {
          Field f = {}; f.kind = kind; f.id = g.id; f.size = static_cast<uint8_t>(g.size); f.finger = static_cast<uint8_t>(inFinger ? fingers : 0); f.array = !(v & 2); f.relative = v & 4;
          f.application = application; f.low = g.low; f.high = g.low >= 0 && g.high < 0 ? static_cast<int32_t>(g.highRaw) : g.high;      // 0xff in one byte after a 0 means 255
          if (f.array || (haveLow && haveHigh && !usages)) {
            f.bit = *bits; f.count = static_cast<uint16_t>(g.count); f.usage = haveLow ? low : usages ? usage[0] : 0; f.last = haveHigh ? high : f.usage;
            if (f.last < f.usage) return "usages the wrong way round";
            if (fields == kFields) limits |= 1u << kManyFields; else field[fields++] = f;
          } else for (unsigned i = 0; i < g.count && usages; i++) {      // one field for each usage; the last one goes on for the rest
            f.bit = static_cast<uint16_t>(*bits + i * g.size); f.usage = f.last = usage[i < usages ? i : usages - 1]; f.count = 1;
            if (i + 1 >= usages) f.count = static_cast<uint16_t>(g.count - i);
            if (fields == kFields) { limits |= 1u << kManyFields; break; }
            field[fields++] = f;
            if (f.count > 1) break;
          }
        }
        *bits = static_cast<uint16_t>(*bits + all);
        usages = 0; haveLow = haveHigh = false; break; }
      default: break;      // units, strings, designators
      }
    }
    if (collections) return "a collection does not end";
    return any ? nullptr : "no report at all";
  }

  // bytes of a report with its number, if it has one; 0: there is none
  unsigned bytes(uint8_t id, Kind kind) const
  {
    for (unsigned i = 0; i < reports; i++) if (report[i].id == id) { const unsigned b = report[i].bits[static_cast<unsigned>(kind)]; return b ? (b + 7) / 8 + numbered : 0; }
    return 0;
  }
  unsigned reportCount() const { return reports; }
  uint8_t reportNumber(unsigned i) const { return report[i].id; }
  bool has(uint32_t application) const { for (unsigned i = 0; i < fields; i++) if (field[i].application == application) return true; return false; }
  const Field *find(Kind kind, uint32_t usage) const { for (unsigned i = 0; i < fields; i++) if (field[i].kind == kind && field[i].usage == usage) return &field[i]; return nullptr; }

  static uint32_t raw(const uint8_t *data, const Field &f, unsigned element)
  {
    uint32_t v = 0; const unsigned from = f.bit + element * f.size;
    for (unsigned i = 0; i < f.size; i++) v |= static_cast<uint32_t>(data[(from + i) / 8] >> (from + i) % 8 & 1) << i;
    return v;
  }
  static int32_t value(const uint8_t *data, const Field &f, unsigned element)
  {
    uint32_t v = raw(data, f, element);
    if (f.low < 0 && f.size < 32 && v >> (f.size - 1)) v |= ~0u << f.size;
    return static_cast<int32_t>(v);
  }

private:
  static constexpr unsigned kUsages = 32;
  struct Global { uint32_t page, size, count, highRaw; int32_t low, high; uint8_t id; };
  struct Length { uint8_t id; uint16_t bits[3]; } report[kReports]; unsigned reports = 0;
  uint16_t *length(uint8_t id, Kind kind)
  {
    unsigned i = 0; while (i < reports && report[i].id != id) i++;
    if (i == reports) { if (reports == kReports) return nullptr; report[reports++] = {id, {0, 0, 0}}; }
    return &report[i].bits[static_cast<unsigned>(kind)];
  }
};

// The element of an array: how far `v` is above its range's begin; false: outside the range, nothing is held (HID 1.11, 6.2.2.5). Without signed subtraction: a device chooses both numbers
inline bool chosen(const Field &f, int32_t v, uint32_t &usage)
{
  if (v < f.low || v > f.high) return false;
  const uint32_t n = static_cast<uint32_t>(v) - static_cast<uint32_t>(f.low); if (n > f.last - f.usage) return false;
  usage = f.usage + n; return true;
}

// What the case's keys, buttons and fingers do now
struct Input {
  uint32_t keys[8] = {};                  // keyboard page, one bit a usage (0xe0-0xe7 the modifiers)
  uint16_t consumer[4] = {};              // volume, brightness and so on, 0: none
  uint32_t buttons = 0; int32_t dx = 0, dy = 0, wheel = 0, pan = 0;      // movement since taken()
  struct Contact { bool tip, sure; uint8_t id; int32_t x, y; } contact[kContacts] = {}; unsigned contacts = 0;
  uint32_t ignored = 0, overflows = 0;    // reports that do not fit the descriptor; "too many keys at once"

  bool key(uint8_t usage) const { return keys[usage / 32] >> usage % 32 & 1; }
  bool anything() const { uint32_t a = buttons; for (uint32_t k : keys) a |= k; for (uint16_t c : consumer) a |= c; for (unsigned i = 0; i < contacts; i++) a |= contact[i].tip; return a; }
  static void add(int32_t &sum, int32_t v) { const int64_t s = static_cast<int64_t>(sum) + v; sum = s > kMoveMost ? kMoveMost : s < -kMoveMost ? -kMoveMost : static_cast<int32_t>(s); }
  void taken() { dx = dy = wheel = pan = 0; }
  void letGo() { const uint32_t i = ignored, o = overflows; *this = Input(); ignored = i; overflows = o; }

  // one whole report, with its number if the descriptor has numbers. false: ignored
  bool take(const Descriptor &d, const uint8_t *p, unsigned n)
  {
    const uint8_t id = d.numbered && n ? p[0] : 0; const unsigned want = d.bytes(id, Kind::Input);
    if (!n || !want || n < want) { ignored++; return false; }
    const uint8_t *data = p + d.numbered;
    // Every key at once ("rollover", usages 1-3 in all places) says nothing about the keys: what was held stays held
    for (unsigned i = 0; i < d.fields; i++) { const Field &f = d.field[i]; if (f.kind == Kind::Input && f.id == id && f.array && f.usage >> 16 == 7) {
      uint32_t u = 0; if (chosen(f, Descriptor::value(data, f, 0), u) && (u & 0xffff) >= 1 && (u & 0xffff) <= 3) { overflows++; return true; } } }
    bool keysSeen = false, consumerSeen = false; unsigned held = 0; uint32_t newButtons = 0; bool buttonsSeen = false;
    uint32_t fresh[8] = {}; uint16_t media[4] = {}; Contact now[kContacts] = {}; unsigned fingers = 0; int count = -1;
    for (unsigned i = 0; i < d.fields; i++) {
      const Field &f = d.field[i];
      if (f.kind != Kind::Input || f.id != id) continue;
      const uint32_t page = f.usage & 0xffff0000;
      for (unsigned e = 0; e < f.count; e++) {
        const int32_t v = Descriptor::value(data, f, e);
        if (f.array) {
          uint32_t u = 0; if (!chosen(f, v, u)) continue;
          if (page == kKeys) { keysSeen = true; const uint32_t k = u & 0xffff; if (k > 3 && k < 256) fresh[k / 32] |= 1u << k % 32; }
          if (page == kConsumer) { consumerSeen = true; if ((u & 0xffff) && held < 4) media[held++] = static_cast<uint16_t>(u); }
          continue;
        }
        const uint32_t u = f.usage + e < f.last ? f.usage + e : f.last;
        if (page == kKeys) { keysSeen = true; const uint32_t k = u & 0xffff; if (v && k > 3 && k < 256) fresh[k / 32] |= 1u << k % 32; }
        else if (page == kButtons) { buttonsSeen = true; const uint32_t b = (u & 0xffff) - 1; if (v && b < 32) newButtons |= 1u << b; }
        else if (f.finger) {
          if (f.finger > kContacts) continue;
          Contact &c = now[f.finger - 1]; if (fingers < f.finger) fingers = f.finger;
          if (u == kTip) c.tip = v; else if (u == kConfidence) c.sure = v; else if (u == kContactId) c.id = static_cast<uint8_t>(v); else if (u == kX) c.x = v; else if (u == kY) c.y = v;
        }
        else if (u == kContactCount) count = v;
        else if (u == kPan && f.relative) add(pan, v);
        else if (page == kConsumer) { consumerSeen = true; if (v && held < 4) media[held++] = static_cast<uint16_t>(u); }
        else if (f.relative) { if (u == kX) add(dx, v); else if (u == kY) add(dy, v); else if (u == kWheel) add(wheel, v); }
      }
    }
    // Only what this report speaks of changes: a mouse report does not let go of keys
    if (keysSeen) for (unsigned i = 0; i < 8; i++) keys[i] = fresh[i];
    if (consumerSeen) for (unsigned i = 0; i < 4; i++) consumer[i] = media[i];
    if (buttonsSeen) buttons = newButtons;
    if (fingers) { contacts = count >= 0 && static_cast<unsigned>(count) < fingers ? static_cast<unsigned>(count) : fingers; for (unsigned i = 0; i < kContacts; i++) contact[i] = i < contacts ? now[i] : Contact{}; }
    return true;
  }
};

// The report that lets go of everything of one report number: all zero. An array whose range begins above 0 also reads 0 as "nothing". Bytes, 0: there is none
inline unsigned releaseReport(const Descriptor &d, uint8_t id, uint8_t *out, unsigned room)
{
  const unsigned n = d.bytes(id, Kind::Input);
  if (!n || n > room) return 0;
  for (unsigned i = 0; i < n; i++) out[i] = 0;
  if (d.numbered) out[0] = id;
  return n;
}

}  // namespace t30usb
