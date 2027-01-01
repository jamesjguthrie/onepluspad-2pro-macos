// SPDX-License-Identifier: BSD-2-Clause-Patent
// A model of the MT6789's Wi-Fi core as T30Wlan.h uses it, behind the connsys model (T30ConnModel.h, CoreHook): registers, DMA rings that it really reads and
// writes in the 6 MB, the start-up commands, the image as it arrives, and a firmware that says what it can do. For tests on a computer only.
// Facts: work/wifi/chip/*.txt. No constant is taken from T30Wlan.h. Times are made up. That the real chip follows the same rules is for the tablet to show.
#ifndef T30_WLAN_MODEL_H
#define T30_WLAN_MODEL_H
#include <stdint.h>
#include <string.h>
#include "T30ConnFw.h"
#include "T30ConnModel.h"

namespace t30wlanmodel {
struct Faults {
  bool keepsOwn = false, takesBack = false, keepsLater = false;                            // the firmware never gives the registers; or takes them back while it starts; and then never gives them again
  bool busyStays = false, guardSilent = false;                         // the engine does not get idle; its bus does not answer
  bool blocksStuck = false, commandsStuck = false;                     // a ring is never read
  bool neverReady = false, unready = false;                            // ready bits never come; go away later
  uint32_t silentAt = 0, stateAt = 0, idAt = 0, numberAt = 0, shortAt = 0;      // the n-th command (from 1): no answer; state 5; answer id 9; wrong number; an answer cut to 20 bytes
  uint32_t head = 20;                                                  // of what comes in
  uint32_t events = 0, frames = 0, pieces = 0; bool crash = false;     // that come before each answer
  uint32_t abilities = 0;                                              // 1 none, 2 a part too long, 3 fewer than counted, 4 length 0xffffffff, 5 no address, 6 only 2 bytes
  uint32_t answerUs = 700, readyUs = 40000;
};

// The world outside, for T30WlanStation.h: what the firmware is told and what is to go on the air. Without one, all of that is a broken rule.
struct Outside {
  virtual ~Outside() = default;
  virtual void order(uint8_t id, const uint8_t *p, uint32_t n) = 0;    // a command that sets something
  virtual void manage(const uint32_t *txd, const uint8_t *f, uint32_t n) = 0;
  virtual void data(const uint32_t *txd, const uint8_t *f, uint32_t n, uint32_t token) = 0;
  virtual void time(uint64_t ns) = 0;
};
template <class Chip> class Core {
public:
  Outside *outside = nullptr; bool dataStuck = false;
  void tell(uint8_t id, const uint8_t *p, uint32_t n) { uint8_t b[128] = {}; memcpy(b + 4, p, n); event(id, 0, b, n + 4); }      // what runs has a head 4 bytes longer than the start-up's
  void arrive(uint32_t ringNumber, const uint8_t *p, uint32_t n) { static uint32_t w[512]; memset(w, 0, sizeof w); memcpy(w, p, n); put(ringNumber, w, n, true, true); }
  Faults fault;
  uint32_t commands = 0, blocks = 0, received = 0, answers = 0, starts = 0, stops = 0;
  bool ready = false;
  Core(Chip &c, uint32_t *poolMemory, uint32_t *connMemory) : chip(c), pool(poolMemory), conn(connMemory)
  {
    c.wifi.self = this;
    c.wifi.read = [](void *s, uint32_t pa, uint32_t &v) { return static_cast<Core *>(s)->read(pa, v); };
    c.wifi.write = [](void *s, uint32_t pa, uint32_t v) { return static_cast<Core *>(s)->write(pa, v); };
    c.wifi.tick = [](void *s, uint64_t ns, bool f) { static_cast<Core *>(s)->tick(ns, f); };
    c.wifi.busy = [](void *s) { return static_cast<Core *>(s)->on(); };
    c.wifi.reset = [](void *s) { static_cast<Core *>(s)->power(); };
  }
  void expect(const uint8_t *file, size_t size) { image = file; t30conn::parseWifiImage(file, size, parsed); }
  bool on() const { return dma & 5; }
  bool hasPlace(uint32_t n) const { const R &r = rx[n]; return r.count && r.engine != r.cpu; }
  void takeAway() { owned = asked = false; }
  void crashNow() { event(0xf0, 0, nullptr, 0); }

private:
  static constexpr uint32_t kPoolAt = 0xBF000000, kPoolBytes = 0x600000;
  struct R { uint32_t base = 0, count = 0, cpu = 0, engine = 0; };
  Chip &chip; uint32_t *pool, *conn;
  const uint8_t *image = nullptr; t30conn::WifiImage parsed = {};
  bool owned = false, guard = false, wasReset = false, indexReset = false, fenced = true; uint32_t dma = 0x400 /* made up: a bit that has to go */, resetWord = 0, share[64] = {}, awake = 0, modem = 1u << 23, errors = 0, line = 0, mask = ~0u, levels[2] = {}, pause = ~0u;
  R tx[16], rx[2]; uint64_t now = 0, startedAt = 0, ownAt = 0, dueAt = 0; bool asked = false, takenBack = false;
  uint32_t region = 0, at = 0; bool loading = false; uint8_t lastNumber = 0;
  struct Later { uint64_t due; uint8_t id, number; uint32_t n; uint8_t data[300]; } later[4]; uint32_t waiting = 0;

  void bad(const char *what, uint32_t v) { chip.breakRule(what, v); }
  void power()
  {
    owned = guard = wasReset = indexReset = ready = loading = asked = false; resetWord = awake = errors = line = pause = 0; dma = 0x400; mask = ~0u; modem = 1u << 23;
    for (R &r : tx) r = R(); for (R &r : rx) r = R();
    region = at = waiting = 0; lastNumber = 0;
  }
  bool inPool(uint32_t a, uint32_t n) const { return a >= kPoolAt && a - kPoolAt <= kPoolBytes && n <= kPoolBytes - (a - kPoolAt); }
  uint32_t &mem(uint32_t a) { return pool[(a - kPoolAt) / 4]; }
  uint8_t byte(uint32_t a) { return uint8_t(mem(a & ~3u) >> 8 * (a & 3)); }

  bool read(uint32_t pa, uint32_t &v)
  {
    if (pa == 0x18007000) { v = owned ? 0 : 1; return true; }
    if (!mine(pa)) return false;
    if (!owned && pa != 0x180c1140) { bad("a register of the Wi-Fi core read while the firmware has them", pa); v = ~0u; return true; }
    v = 0;
    if (pa == 0x180c1140) v = ready && !fault.unready ? 7 : 1;
    else if (pa == 0x180080d0) v = modem;
    else if (pa == 0x18004208) v = dma | (fault.busyStays && starts ? 2 : 0);
    else if (pa == 0x18004154) v = guard ? 1 | (fault.guardSilent ? 0 : 1u << 16) : 0;
    else if (pa == 0x18004160) v = awake;
    else if (pa == 0x18004200) v = 0;
    else if (pa == 0x1800601c) v = 0xa1b2c3d4;
    else if (const R *r = ring(pa)) v = (pa & 15) == 0 ? r->base : (pa & 15) == 4 ? r->count : (pa & 15) == 8 ? r->cpu : r->engine;
    else bad("a register of the Wi-Fi core that nobody reads", pa);
    return true;
  }
  static bool mine(uint32_t pa) { const uint32_t b = pa >> 12; return b == 0x18004 || b == 0x18006 || b == 0x18008 || pa == 0x18007008 || pa == 0x180c1140; }
  R *ring(uint32_t pa) { return pa >= 0x18004300 && pa < 0x18004400 ? &tx[(pa - 0x18004300) / 16] : pa >= 0x18004400 && pa < 0x18004420 ? &rx[(pa - 0x18004400) / 16] : nullptr; }

  bool write(uint32_t pa, uint32_t v)
  {
    if (pa == 0x18007000) { if (v == 0x30000) return false; if (v != 2) bad("ownership: another value than 2", v); else if (!fault.keepsOwn && !(fault.keepsLater && takenBack)) { asked = true; ownAt = now + 2000000; } return true; }
    if (!mine(pa)) return false;
    if (!owned) { bad("a register of the Wi-Fi core written while the firmware has them", pa); return true; }
    if (pa == 0x18004208) {
      if (v & 5 && !(dma & 5)) {
        starts++;
        if (!wasReset || !indexReset || guard) bad("engine switched on without its reset", resetWord);
        if ((v & 0x44001875) != 0x44001875 || v & 0x400) bad("engine switched on with other settings", v);
        for (uint32_t i : { 0u, 3u, 15u }) if (!inPool(tx[i].base, tx[i].count * 16) || !tx[i].count) bad("engine switched on without a sending ring", i);
        for (R &r : rx) if (!inPool(r.base, r.count * 16) || r.count < 2 || r.cpu != r.count - 1) bad("engine switched on without a receiving ring", r.cpu);
        if ((share[0x1c / 4] & 0x0fff0fff) != 0x00180001 || (share[0x1c / 4] & 0xf000f000) != 0xa000c000 || share[4] != 0xfffc0000 || share[8] != 0x0fff0003 || share[9] != 0x0fff0003 || share[10] || share[0x58 / 4] || share[0xd0 / 4] != 0x11110000) bad("engine switched on before its scheduler is right", share[7]);
        if (mask) bad("interrupts are not masked", mask);
        if (modem >> 23 & 1) bad("bit 23 of 0x180080d0 is still 1", modem);
      }
      if (!(v & 5) && dma & 5) stops++;
      dma = v & ~10u; return true;
    }
    if (pa == 0x18004154) { guard = v & 1; if (v & 1 && dma & 5) bad("the engine's bus shut while it is on", dma); return true; }
    if (pa == 0x18004100) { if (!guard) bad("engine reset without its bus shut", v); if (v == 0x30 && resetWord == 0x20) { wasReset = true; for (R &r : tx) r = R(); for (R &r : rx) r = R(); } else if (v != 0x20) bad("engine reset: value", v); resetWord = v; return true; }
    if (pa == 0x1800420c) { if (v != ~0u) bad("index reset: value", v); indexReset = true; for (R &r : tx) r.engine = r.cpu = 0; for (R &r : rx) r.engine = 0; return true; }
    if (pa >= 0x18004500 && pa < 0x18004588) { if (v) bad("a ring above 4 GB", v); return true; }
    if (pa >> 12 == 0x18006) { share[(pa & 0xff) / 4] = v; return true; }
    if (R *r = ring(pa)) {
      const uint32_t what = pa & 15;
      if (what == 12) { bad("the engine's own index written", pa); return true; }
      if (what != 8 && dma & 5) bad("a ring moved while the engine is on", pa);
      if (what == 0) { if (!inPool(v, 16) || v & 15) bad("a ring outside the 6 MB", v); r->base = v; } else if (what == 4) r->count = v;
      else {
        if (!fenced) bad("the engine is told before the memory is written", pa);
        if (r->count && v >= r->count) bad("index behind the end of a ring", v);
        const bool sends = pa < 0x18004400; if (sends && r->count && v != (r->cpu + 1) % r->count) bad("more than one place at a time", v);
        r->cpu = v; if (sends && r->count) dueAt = now + 50000;
      }
      return true;
    }
    switch (pa) {
      case 0x18004160: awake = v; break;  case 0x180041f4: errors = v; break;  case 0x18004200: break;  case 0x18004204: mask = v; if (v) bad("an interrupt is let through", v); break;  case 0x18004224: pause = v; break;
      case 0x18004260: case 0x18004264: if (v != 0x20002) bad("levels", v); break;  case 0x18007008: line = v; break;  case 0x180080d0: if ((v ^ modem) & ~(1u << 23)) bad("0x180080d0: another bit", v); modem = v; break;
      default: bad("a register of the Wi-Fi core that nobody writes", pa);
    }
    return true;
  }

  void tick(uint64_t ns, bool memoryFenced)
  {
    now = ns; fenced = memoryFenced;
    if (asked && now >= ownAt) { owned = true; asked = false; }
    if (startedAt && fault.takesBack && !takenBack && now - startedAt >= 10000000) { takenBack = true; owned = false; }
    if (startedAt && now - startedAt >= uint64_t(fault.readyUs) * 1000 && !fault.neverReady) { ready = true; startedAt = 0; }
    if (dma & 1 && now >= dueAt && fenced) for (uint32_t n : { 3u, 15u }) {
      R &r = tx[n];
      while (r.count && r.engine != r.cpu && !(n == 3 ? fault.blocksStuck : fault.commandsStuck)) { sent(n, r.base + r.engine * 16); r.engine = (r.engine + 1) % r.count; }
    }
    if (outside) outside->time(ns);
    if (!outside && tx[0].engine != tx[0].cpu) bad("something is sent on the data ring", tx[0].cpu);
    if (dma & 1 && fenced && !dataStuck) while (tx[0].count && tx[0].engine != tx[0].cpu) { frame(tx[0].base + tx[0].engine * 16); tx[0].engine = (tx[0].engine + 1) % tx[0].count; }
    while (waiting && later[0].due <= now && dma & 4) { const Later l = later[0]; waiting--; for (uint32_t i = 0; i < waiting; i++) later[i] = later[i + 1]; before(); event(l.id, l.number, l.data, l.n); answers++; }
  }
  void frame(uint32_t d)
  {
    const uint32_t b = mem(d);
    if (mem(d + 4) != (64u << 16 | 1u << 30) || mem(d + 8) || mem(d + 12) || !inPool(b, 2048) || b < kPoolAt + 0x100000) { bad("data descriptor", mem(d + 4)); return; }
    uint32_t t[8]; for (uint32_t i = 0; i < 8; i++) t[i] = mem(b + 4 * i);
    const uint32_t id = mem(b + 32), at = mem(b + 40), n = mem(b + 44);
    if (!(id & 0x8000) || id >> 16 || mem(b + 36) || !(n & 0x8000) || n >> 16 || (n & 0x7fff) > 1600 || !inPool(at, n & 0x7fff)) { bad("data pieces", n); return; }
    if ((t[0] & 0xffff) != (n & 0x7fff) + 32) bad("data length", t[0]);
    uint8_t f[1600]; for (uint32_t i = 0; i < (n & 0x7fff); i++) f[i] = byte(at + i);
    outside->data(t, f, n & 0x7fff, id & 0x7fff);
  }
  void sent(uint32_t number, uint32_t d)
  {
    const uint32_t b = mem(d), c = mem(d + 4), n = c >> 16 & 0x3fff;
    if (c >> 31 || !(c >> 30 & 1) || c & 0xffff || mem(d + 8) || mem(d + 12)) bad("sending descriptor", c);
    if (!inPool(b, n) || b & 3 || n < (outside ? 56 : 64) || n > 2112) { bad("sending buffer", b); return; }
    uint32_t h[16]; for (uint32_t i = 0; i < 16; i++) h[i] = mem(b + 4 * i);
    if (number == 15 && outside && (h[0] >> 16 != 0x8000 || h[9] >> 16 & 0xff)) {
      static uint8_t p[2112]; for (uint32_t i = 0; i < n; i++) p[i] = byte(b + i);
      if (h[0] >> 16 != 0x8000) { if ((h[0] & 0xffff) != n) bad("management frame: length", h[0]); outside->manage(h, p + 32, n - 32); return; }
      const uint8_t num = uint8_t(h[9] >> 24);
      if ((h[0] & 0xffff) != n || h[8] != n - 0x20 || h[1] != 0x0200a000 || (h[9] >> 8 & 0xff) != 0xa0 || (h[9] >> 16 & 0xff) != 1 || h[10] != 3u << 16) bad("header of a setting", h[9]);
      if (!num || num == lastNumber) bad("number of a command", num);
      lastNumber = num; outside->order(uint8_t(h[9]), p + 64, n - 64); return;
    }
    if ((h[0] & 0xffff) != n || (h[8] & 0xffff) != n - 0x20 || h[8] >> 16) bad("header: length", h[0]);
    for (uint32_t i : { 2u, 3u, 4u, 5u, 6u, 7u, 11u, 12u, 13u, 14u, 15u }) if (h[i]) bad("header: a word that must be 0", i);
    if (number == 3) {
      blocks++;
      if (h[0] >> 16 != 0xf800 || h[1] != 0x0300a000 || h[9] || h[10]) bad("header of a block", h[1]);
      if (!(dma >> 9 & 1)) bad("a block without the way past the scheduler", dma);
      if (!loading) { bad("a block nobody asked for", n); return; }
      const t30conn::Region &g = parsed.region[region];
      if (n - 64 > g.bytes - at) { bad("more blocks than the region has", at); return; }
      for (uint32_t i = 0; i < n - 64; i++) if (byte(b + 64 + i) != image[g.at + at + i]) { bad("the image arrives changed, at", at + i); break; }
      if (n != 2112 && at + n - 64 != g.bytes) bad("a short block in the middle", n);
      at += n - 64; received += n - 64;
      if (at == g.bytes) { loading = false; region++; }
      return;
    }
    commands++;
    const uint8_t id = uint8_t(h[9]), num = uint8_t(h[9] >> 24); const uint32_t p[3] = { n >= 68 ? mem(b + 64) : 0, n >= 72 ? mem(b + 68) : 0, n >= 76 ? mem(b + 72) : 0 };
    if (h[0] >> 16 != 0x8000 || h[1] != 0x0200a000 || (h[9] >> 8 & 0xff) != 0xa0 || h[9] >> 16 & 0xff) bad("header of a command", h[9]);
    if (h[10] != (id > 2 ? 3u << 16 : 0u)) bad("header: target", h[10]);
    if (!num || num == lastNumber) bad("number of a command", num);
    lastNumber = num;
    uint8_t a[300] = {}; uint32_t size = 4;
    if (id == 1) {
      while (region < parsed.regions && parsed.region[region].feature & 0x80) { memory(region); region++; }
      const t30conn::Region &g = parsed.region[region < parsed.regions ? region : 0];
      if (n != 76 || loading || region >= parsed.regions || p[0] != g.address || p[1] != g.bytes || p[2] != (g.feature & 1 ? 0x80000009u : 0x80000000u) + (g.feature & 6) + (g.feature & 16 ? 0x40 : 0)) bad("download asked for wrongly", p[0]);
      loading = true; at = 0;
    } else if (id == 2) {
      while (region < parsed.regions && parsed.region[region].feature & 0x80) { memory(region); region++; }
      uint32_t entry = 0; for (uint32_t i = 0; i < parsed.regions; i++) if (parsed.region[i].feature & 0x20) entry = parsed.region[i].address;
      if (n != 72 || loading || region != parsed.regions || p[0] != 1 || p[1] != entry) bad("start asked for wrongly", p[1]);
      startedAt = now; takenBack = false;
    } else if (id == 0x8a) {
      if (!ready || n != 64) bad("abilities asked for wrongly", n);
      if (dma >> 9 & 1) bad("the way past the scheduler is still open", dma);
      size = abilities(a);
    } else { bad("a command that must not be sent in this stage", id); return; }
    if (fault.silentAt == commands) return;
    if (fault.stateAt == commands) a[0] = 5;
    if (waiting < 4) { Later &l = later[waiting++]; l.due = now + uint64_t(fault.answerUs) * 1000; l.id = fault.idAt == commands ? 9 : 1; l.number = fault.numberAt == commands ? uint8_t(num + 1) : num; l.n = fault.shortAt == commands ? ~0u : size; memcpy(l.data, a, sizeof a); if (id > 2) { memmove(l.data + 4, l.data, sizeof a - 4); memset(l.data, 0, 4); if (l.n != ~0u) l.n += 4; } }
  }
  void memory(uint32_t i)      // a region that the host copies by itself
  {
    const t30conn::Region &g = parsed.region[i];
    for (uint32_t k = 0; k < g.bytes; k++) if (uint8_t(conn[(g.address - 0xf0000000 + k) / 4] >> 8 * ((g.address + k) & 3)) != image[g.at + k]) { bad("a region is not in the 5 MB", g.address + k); return; }
  }
  uint32_t abilities(uint8_t *a)
  {
    uint32_t n = 4; auto part = [&](uint32_t tag, uint32_t bytes, uint8_t first) { memcpy(a + n, &tag, 4); memcpy(a + n + 4, &bytes, 4); n += 8; for (uint32_t i = 0; i < bytes && i < 64; i++) a[n + i] = uint8_t(first + i); n += bytes < 64 ? bytes : 0; };
    if (fault.abilities == 1) return 4;
    if (fault.abilities == 6) return 2;
    part(0, 20, 1); part(5, 4, 0x10); part(6, 4, 0x20); if (fault.abilities != 5) part(7, 8, 0xd1); part(8, 12, 1); part(0x14, 4, 0x31);
    if (fault.abilities == 2) part(9, 100, 0);
    if (fault.abilities == 4) part(9, 0xffffffff, 0);
    a[0] = fault.abilities == 5 ? 5 : fault.abilities == 3 || fault.abilities == 2 || fault.abilities == 4 ? 7 : 6;
    return n;
  }
  void before()
  {
    for (uint32_t i = 0; i < fault.events; i++) event(uint8_t(0x20 + i), 0, nullptr, 0);
    for (uint32_t i = 0; i < fault.frames; i++) { uint32_t f[8] = { 2u << 29 | 32 }; put(0, f, 32, true); }
    for (uint32_t i = 0; i < fault.pieces; i++) { uint32_t f[100] = { 7u << 29 | 4000 }; put(1, f, 2048, false); put(1, f, 100, true); }
    if (fault.crash) crashNow();
  }
  void event(uint8_t id, uint8_t number, const uint8_t *p, uint32_t n)
  {
    static uint8_t b[400]; memset(b, 0, sizeof b);
    const bool cut = n == ~0u; if (cut) n = 0;
    const uint32_t all = cut ? 20 : fault.head + 8 + n, w = 7u << 29 | all;
    memcpy(b, &w, 4); const uint16_t len = uint16_t(8 + n); memcpy(b + fault.head, &len, 2); b[fault.head + 4] = id; b[fault.head + 5] = number; if (n) memcpy(b + fault.head + 8, p, n);
    uint32_t words[100]; memcpy(words, b, sizeof words); put(1, words, all, true);
  }
  void put(uint32_t number, const uint32_t *p, uint32_t n, bool last, bool whole = false)
  {
    R &r = rx[number];
    if (!(dma & 4) || !r.count) return;
    if (r.engine == r.cpu) { bad("no free buffer in receiving ring", number); return; }
    const uint32_t d = r.base + r.engine * 16, b = mem(d);
    if (mem(d + 4) != 2048u << 16 || mem(d + 8) || mem(d + 12) || !inPool(b, 2048) || b & 3) { bad("receiving descriptor", mem(d + 4)); return; }
    for (uint32_t i = 0; i < (n + 3) / 4 && i < (whole ? 512u : 100u); i++) mem(b + 4 * i) = p && i < (whole ? 512u : n < 400 ? 100u : 8u) ? p[i] : 0;
    mem(d + 4) = 1u << 31 | (last ? 1u << 30 : 0) | n << 16;
    r.engine = (r.engine + 1) % r.count;
  }
  friend Chip;
};
}
#endif
