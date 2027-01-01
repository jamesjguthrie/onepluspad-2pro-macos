// SPDX-License-Identifier: BSD-2-Clause-Patent
// The case's reports on their way to macOS: one HID device for each interface, for the length of one trial. No kernel calls, no allocation: tests/keys.cpp.
// TWO THREADS. The dock thread puts reports into a queue and never waits. A second one, the courier, does all that macOS may be slow with: making the devices, handing reports on, letting go, ending the devices.
// So the time limit, the 5 V and the cable's way back never depend on macOS. If the courier is stuck, the next trial's devices come when it is free again; until then its reports are dropped.
// AT THE END of a trial (close(), from any thread) what still waits is dropped, everything that may be held is let go, then the devices are told to go.
// A LOOK AT THE CABLE (everyday use, pause()): the port is away for some seconds. Everything is let go, but the devices stay, so that macOS does not see a new keyboard at every charger. open() goes on with them if the same case answers.
// THE CASE'S KEYS FOR POWER, SLEEP, WAKE AND RESTART NEVER REACH macOS (real system sleep hangs this tablet): clean() takes them out of every report, right before it is handed on.
// A descriptor that is not wholly understood could hide such a key: that interface is not given to macOS.
// One of them goes another way: when such a key goes down, powerKey() says so, and T30Battery takes it for one short press of the tablet's own power button (T30PowerKey.h: display sleep and lock, or wake).
// What is typed is never logged. Only keys that write nothing are, by their code, at most kCodesMost in a trial (noted()): that is how the code of a key without a name on it is found. And the queue forgets a report once it is handed on or dropped (one that comes in the very moment of a cut may stay in it). Host's buffers keep the last one.
#pragma once
#include "MusbHost.h"

namespace t30usb {

constexpr uint64_t kPowerUs = 300000;
constexpr unsigned kCodesMost = 60, kQueue = 64 /* reports, a power of 2 */, kDevicesMost = 64 /* alive at once, with those macOS has not let go of yet: its on-screen keyboard keeps one of every trial until the next start. Only the running trial's get reports */;

// System control: power down, sleep, wake, cold and warm restart, dock ... hibernate. Consumer: power, reset, sleep, sleep after, sleep mode, eject (with Command and Option it is macOS's sleep shortcut), log off. Keyboard: power
inline bool forbidden(uint32_t usage)
{
  const uint32_t u = usage & 0xffff;
  switch (usage & 0xffff0000) {
  case kDesktop: return (u >= 0x81 && u <= 0x83) || u == 0x8e || u == 0x8f || (u >= 0xa0 && u <= 0xaf);
  case kConsumer: return (u >= 0x30 && u <= 0x34) || u == 0xb8 || u == 0x19c;
  case kKeys: return u == 0x66;
  default: return false;
  }
}

// Keys whose code may be in the log: media and system keys, and of the keyboard's own only Escape, F1-F12, the menu key and Command. Nothing that writes a character, moves the cursor or deletes
inline bool noted(uint32_t usage)
{
  const uint32_t u = usage & 0xffff;
  switch (usage & 0xffff0000) {
  case kDesktop: return u >= 0x81 && u <= 0xaf;
  case kConsumer: return u != 0;
  case kKeys: return u == 0x29 || (u >= 0x3a && u <= 0x45) || u == 0x65 || u == 0xe3 || u == 0xe7;
  default: return false;
  }
}
// The first such key that is down in a whole report; 0: none. Wheels and the like are no keys
inline uint32_t notedKey(const Descriptor &d, const uint8_t *p, unsigned n)
{
  const uint8_t id = d.numbered && n ? p[0] : 0; const unsigned want = d.bytes(id, Kind::Input); if (!want || n < want) return 0;
  for (unsigned i = 0; i < d.fields; i++) {
    const Field &f = d.field[i]; if (f.kind != Kind::Input || f.id != id || f.relative) continue;
    for (unsigned e = 0; e < f.count; e++) {
      uint32_t usage = f.usage + e < f.last ? f.usage + e : f.last;
      if (f.array ? !chosen(f, Descriptor::value(p + d.numbered, f, e), usage) : !Descriptor::raw(p + d.numbered, f, e)) continue;
      if (noted(usage)) return usage;
    }
  }
  return 0;
}

// The value with which an array's element says "nothing"; false: it has none
inline bool nothing(const Field &f, uint32_t &raw)
{
  const uint32_t mask = f.size < 32 ? (1u << f.size) - 1 : ~0u, tries[] = {0, static_cast<uint32_t>(f.high) + 1, static_cast<uint32_t>(f.low) - 1};
  for (uint32_t t : tries) {
    raw = t & mask; uint32_t v = raw, usage = 0; if (f.low < 0 && f.size < 32 && v >> (f.size - 1)) v |= ~mask;
    if (!chosen(f, static_cast<int32_t>(v), usage) || !(usage & 0xffff)) return true;
  }
  return false;
}

// Takes the forbidden keys, or `all`, out of a whole report. false: it can not be made harmless
inline bool clean(const Descriptor &d, uint8_t *p, unsigned n, bool all, bool &changed)
{
  const uint8_t id = d.numbered && n ? p[0] : 0; const unsigned want = d.bytes(id, Kind::Input); changed = false;
  if (!want || n < want) return false;
  uint8_t *data = p + d.numbered;
  for (unsigned i = 0; i < d.fields; i++) {
    const Field &f = d.field[i]; if (f.kind != Kind::Input || f.id != id) continue;
    for (unsigned e = 0; e < f.count; e++) {
      uint32_t usage = f.usage + e < f.last ? f.usage + e : f.last, to = 0;
      if (f.array) {      // also a value above the last usage, but within the range: who reads it more loosely must not find a sleep key there
        const int32_t v = Descriptor::value(data, f, e); if (v < f.low || v > f.high) continue;
        usage = f.usage + (static_cast<uint32_t>(v) - static_cast<uint32_t>(f.low));
      } else if (!Descriptor::raw(data, f, e)) continue;
      if (!all && !forbidden(usage)) continue;
      if (f.array && !nothing(f, to)) return false;
      const unsigned from = f.bit + e * f.size;
      for (unsigned k = 0; k < f.size; k++) { uint8_t &x = data[(from + k) / 8]; const uint8_t one = static_cast<uint8_t>(1u << (from + k) % 8); x = static_cast<uint8_t>(to >> k & 1 ? x | one : x & ~one); }
      changed = true;
    }
  }
  return true;
}

// The output report with the keyboard's lights and nothing else in it, at most 2 bytes with its number; false: there is none
inline bool lightReport(const Descriptor &d, uint8_t &id, unsigned &bytes)
{
  for (unsigned r = 0; r < d.reportCount(); r++) {
    id = d.reportNumber(r); bytes = d.bytes(id, Kind::Output); bool some = false, other = false;
    for (unsigned i = 0; i < d.fields; i++) if (d.field[i].kind == Kind::Output && d.field[i].id == id) (d.field[i].usage >> 16 == 8 ? some : other) = true;
    if (some && !other && bytes && bytes <= 2) return true;
  }
  return false;
}

// Mac, all but note() from the courier alone: publish(session, i, interface) -> bool; hand(i, bytes, n) -> bool; take(i): the device is to go, without waiting until it has; living() -> devices that still exist; powerKey(): a power or sleep key went down, never waits; now() -> us; note(format, ...)
template <class Mac> class Keys {
public:
  explicit Keys(Mac &mac) : m(mac) {}
  struct Count { uint32_t given, held, brief, unknown, refused, lost; };      // of the last trial; held: reports in which a forbidden key was taken out, or which were kept back whole because of one; brief: came short and were filled up; unknown: not in the descriptor, or too long for the queue: not handed on

  // --- the dock thread; never waits
  template <class Host> bool open(const Host &host)      // false: the courier is not free yet
  {
    if (__atomic_load_n(&state, __ATOMIC_ACQUIRE)) {
      const uint32_t r = __atomic_load_n(&rest, __ATOMIC_ACQUIRE); if (!r || over()) return false;
      if (!same(host)) { close(); return false; }      // another case: new devices, when these have ended
      if (r != 2) return false;      // not before all is let go: the first new report must come after that
      uint32_t none = 0; __atomic_compare_exchange_n(&lamp, &none, lit, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);      // the case was without 5 V: its lights are out, and macOS does not know
      __atomic_store_n(&rest, 0, __ATOMIC_RELEASE); return true;
    }
    lit = 0; __atomic_store_n(&rest, 0, __ATOMIC_RELAXED); faces = host.pipes() < kPipes ? host.pipes() : kPipes; for (unsigned i = 0; i < faces; i++) { face[i] = host.interface(i); shown[i] = false; sent[i] = 0; }
    __atomic_store_n(&head, 0, __ATOMIC_RELAXED); __atomic_store_n(&tail, 0, __ATOMIC_RELAXED); __atomic_store_n(&gap, false, __ATOMIC_RELAXED); __atomic_store_n(&lamp, 0, __ATOMIC_RELAXED);
    uint32_t *const all[] = {&count.given, &count.held, &count.brief, &count.unknown, &count.refused, &count.lost}; for (uint32_t *c : all) __atomic_store_n(c, 0, __ATOMIC_RELAXED);
    session++; __atomic_store_n(&lack, kAll, __ATOMIC_RELAXED); __atomic_store_n(&ended, false, __ATOMIC_SEQ_CST); __atomic_store_n(&state, 1, __ATOMIC_RELEASE); return true;
  }
  enum : uint32_t { kAll, kNone, kTooMany };
  uint32_t lacks() const { return __atomic_load_n(&lack, __ATOMIC_ACQUIRE); }      // after open(): what macOS did not get of this trial's interfaces. kNone: not one; kTooMany: one at least, because of kDevicesMost. kAll also as long as the courier has not come to it
  void pause() { __atomic_store_n(&rest, 1, __ATOMIC_RELEASE); }      // after the last put(); then only open() or close()
  void put(unsigned i, const uint8_t *p, unsigned n)
  {
    if (!__atomic_load_n(&state, __ATOMIC_ACQUIRE) || __atomic_load_n(&ended, __ATOMIC_ACQUIRE) || i >= faces || !n || n > sizeof(queue[0].bytes)) return;
    const uint32_t h = __atomic_load_n(&head, __ATOMIC_RELAXED);
    if (__atomic_load_n(&gap, __ATOMIC_ACQUIRE) || h - __atomic_load_n(&tail, __ATOMIC_ACQUIRE) == kQueue) {      // full: a lost "let go" would hold a key for ever, so nothing more goes in until the courier has emptied it and let go of all
      add(count.lost); __atomic_store_n(&gap, true, __ATOMIC_RELEASE); return;
    }
    Slot &s = queue[h % kQueue]; s.face = static_cast<uint8_t>(i); s.n = static_cast<uint16_t>(n); __builtin_memcpy(s.bytes, p, n); __atomic_store_n(&head, h + 1, __ATOMIC_RELEASE);
  }
  unsigned takeLight(unsigned &i, uint8_t *to)      // what macOS wants the lights to be, for Host::setReport(); 0: nothing new
  {
    const uint32_t l = __atomic_exchange_n(&lamp, 0, __ATOMIC_ACQ_REL); if (!l || !__atomic_load_n(&state, __ATOMIC_ACQUIRE) || (l >> 24 & 0x7f) != (session & 0x7f)) return 0;      // of an earlier trial's device
    lit = l; i = l >> 20 & 15; to[0] = static_cast<uint8_t>(l); to[1] = static_cast<uint8_t>(l >> 8); return l >> 16 & 15;
  }

  // --- any thread; never waits
  void close() { __atomic_store_n(&ended, true, __ATOMIC_SEQ_CST); }
  void light(uint32_t of, unsigned i, const uint8_t *p, unsigned n)      // macOS may hold a lock of its own here that hand() needs: only one word is left for the dock thread. The newest counts
  {
    if (n && n <= 2 && i < kPipes) __atomic_store_n(&lamp, 1u << 31 | (of & 0x7f) << 24 | i << 20 | n << 16 | (n > 1 ? static_cast<uint32_t>(p[1]) << 8 : 0) | p[0], __ATOMIC_RELEASE);
  }
  Count counts() const { return {__atomic_load_n(&count.given, __ATOMIC_RELAXED), __atomic_load_n(&count.held, __ATOMIC_RELAXED), __atomic_load_n(&count.brief, __ATOMIC_RELAXED), __atomic_load_n(&count.unknown, __ATOMIC_RELAXED), __atomic_load_n(&count.refused, __ATOMIC_RELAXED), __atomic_load_n(&count.lost, __ATOMIC_RELAXED)}; }

  // --- the courier: once a millisecond while this says true, else more seldom
  bool step()
  {
    if (!__atomic_load_n(&state, __ATOMIC_ACQUIRE)) return false;
    if (!asked) { asked = true; codes = 0; __builtin_memset(code, 0, sizeof(code)); __builtin_memset(power, 0, sizeof(power)); show(); }
    const bool pausing = __atomic_load_n(&rest, __ATOMIC_ACQUIRE) == 1;      // looked at first: then all that was put before it is in the queue
    for (uint32_t t = __atomic_load_n(&tail, __ATOMIC_RELAXED); !over() && t != __atomic_load_n(&head, __ATOMIC_ACQUIRE); __atomic_store_n(&tail, ++t, __ATOMIC_RELEASE)) { Slot &s = queue[t % kQueue]; give(s.face, s.bytes, s.n); forget(s); }
    if (over()) { end(); return false; }
    if (__atomic_load_n(&gap, __ATOMIC_ACQUIRE) && __atomic_load_n(&tail, __ATOMIC_RELAXED) == __atomic_load_n(&head, __ATOMIC_ACQUIRE)) { letGo(); __atomic_store_n(&gap, false, __ATOMIC_RELEASE); }
    if (pausing) { letGo(); __atomic_store_n(&rest, 2, __ATOMIC_RELEASE); }
    return true;
  }

private:
  Mac &m; Interface face[kPipes]; unsigned faces = 0; bool shown[kPipes] = {}, asked = false; uint32_t sent[kPipes] = {};      // sent: which report numbers macOS has had, by their place in the descriptor
  struct Slot { uint8_t face; uint16_t n; uint8_t bytes[kReportMost + 1]; } queue[kQueue];
  uint32_t code[kPipes][kReports] = {} /* the key that was down in the last report of each number, for the log */, power[kPipes] = {} /* report numbers with a power or sleep key down */; uint64_t powerAt = 0 /* the last report with one */, toldAt = 0 /* the last powerKey() */; unsigned codes = 0;
  uint32_t state = 0 /* 1: the courier's, from open() until it has ended the devices */, head = 0, tail = 0, session = 0, lamp = 0, rest = 0 /* 1: let go of all, please; 2: done, the devices wait */, lit = 0 /* the last light taken, the dock thread's alone */, lack = kAll; bool ended = true, gap = false; Count count = {};
  static void forget(Slot &s) { __builtin_memset(s.bytes, 0, sizeof(s.bytes)); }
  static void add(uint32_t &c) { __atomic_add_fetch(&c, 1, __ATOMIC_RELAXED); }
  bool over() const { return __atomic_load_n(&ended, __ATOMIC_ACQUIRE); }

  template <class Host> bool same(const Host &host) const
  {
    if ((host.pipes() < kPipes ? host.pipes() : kPipes) != faces) return false;
    for (unsigned i = 0; i < faces; i++) { const Interface &a = face[i], &o = host.interface(i); if (a.number != o.number || a.device.vendor != o.device.vendor || a.device.product != o.device.product || a.descriptorBytes != o.descriptorBytes || __builtin_memcmp(a.descriptor, o.descriptor, a.descriptorBytes)) return false; }
    return true;
  }
  void show()
  {
    bool some = false, many = false;
    for (unsigned i = 0; i < faces && !over(); i++) {
      const Interface &f = face[i];
      if (f.report.limits & ~(1u << kLongInput) || !f.report.fields) { m.note("hid: interface %u is NOT given to macOS: its descriptor is not wholly understood, it could hide a sleep key", f.number); continue; }
      if (m.living() >= kDevicesMost) { many = true; m.note("hid: interface %u is NOT given to macOS: %u devices of earlier trials still exist", f.number, m.living()); continue; }
      shown[i] = m.publish(session, i, f); some |= shown[i];
      m.note("hid: interface %u, %s: %s", f.number, f.report.has(kKeyboard) ? "keyboard" : f.report.has(kMouse) ? "mouse" : "other", shown[i] ? "macOS has the device" : "macOS DID NOT TAKE the device");
    }
    if (!over()) __atomic_store_n(&lack, many ? kTooMany : some ? kAll : kNone, __ATOMIC_RELEASE);      // ended meanwhile: nobody asks any more
  }
  void give(unsigned i, uint8_t *p, unsigned n)
  {
    if (!shown[i]) return;
    const Descriptor &d = face[i].report; const uint8_t id = d.numbered ? p[0] : 0; const unsigned want = d.bytes(id, Kind::Input);
    if (!want || want > sizeof(Slot::bytes)) { add(count.unknown); return; }
    if (n < want) { __builtin_memset(p + n, 0, want - n); n = want; add(count.brief); }      // what a device leaves out is 0: a "let go" that comes short must not be lost
    unsigned r = 0; while (r < d.reportCount() && d.reportNumber(r) != id) r++;
    if (r < kReports) {
      const uint32_t key = notedKey(d, p, n);
      if (key && key != code[i][r] && codes < kCodesMost) m.note("hid: key %#x on interface %u%s", key, i, ++codes == kCodesMost ? "; no more of them in this trial" : "");
      code[i][r] = key;
    }
    bool changed = false; const bool good = clean(d, p, n, false, changed), down = changed || !good;
    if (down) {      // once for each time it goes down. A case that never says "let go" may be believed again after a second without such a report. At most one each kPowerUs: a made-up press takes about 130 ms, and the tablet's own button must be read in between, whatever the case sends
      const uint64_t now = m.now(); add(count.held);
      if ((!(power[i] >> (r & 31) & 1) || now - powerAt > 1000000) && now - toldAt >= kPowerUs) { toldAt = now; m.powerKey(); }
      powerAt = now; power[i] |= 1u << (r & 31);
    } else power[i] &= ~(1u << (r & 31));
    if (!good) return;
    if (r < d.reportCount()) sent[i] |= 1u << r;
    add(m.hand(i, p, want) ? count.given : count.refused);
  }
  void letGo()
  {
    for (unsigned i = 0; i < faces; i++) for (unsigned r = 0; shown[i] && r < face[i].report.reportCount(); r++) if (sent[i] >> r & 1) {
      uint8_t p[kReportMost + 1]; bool changed; const unsigned n = releaseReport(face[i].report, face[i].report.reportNumber(r), p, sizeof(p));
      if (n && clean(face[i].report, p, n, true, changed)) m.hand(i, p, n);
    }
  }
  void end()
  {
    for (uint32_t t = __atomic_load_n(&tail, __ATOMIC_RELAXED); t != __atomic_load_n(&head, __ATOMIC_ACQUIRE); t++) forget(queue[t % kQueue]);
    letGo(); unsigned some = 0; for (unsigned i = 0; i < faces; i++) if (shown[i]) { m.take(i); shown[i] = false; some++; }
    const Count c = counts(); m.note("hid: end: all let go, %u devices told to go; %u reports given, %u with a power or sleep key taken out, %u short and filled up, %u unknown, %u refused by macOS, %u lost", some, c.given, c.held, c.brief, c.unknown, c.refused, c.lost);
    asked = false; __atomic_store_n(&rest, 0, __ATOMIC_RELAXED); __atomic_store_n(&state, 0, __ATOMIC_RELEASE);
  }
};

}  // namespace t30usb
