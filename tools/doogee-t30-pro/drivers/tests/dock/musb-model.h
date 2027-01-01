// SPDX-License-Identifier: BSD-2-Clause-Patent
// A MUSB controller as host, the tablet's five pins and a USB bus with made-up devices, for pogo-host.cpp. Time is simulated.
// Written from the register rules (Linux musb_regs.h, Android's order), so it finds mistakes in the logic, not wrong ideas about the real chip.
#pragma once
#include "../MusbHost.h"
#include "../PogoDock.h"
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>
using namespace t30usb; using V = std::vector<uint8_t>;
inline unsigned long long gRun; inline bool loud;
#define CHECK(x) do { if (!(x)) { printf("FAILED %s:%d run %llu: %s\n", __FILE__, __LINE__, gRun, #x); exit(1); } } while (0)

struct Fake {      // a device on the bus
  uint16_t vendor = 0x1234, product = 0x5678; Speed speed = Speed::Full; unsigned packet = 8; bool reset = false, configured = false; uint8_t address = 0, pending = 0;
  struct Face { uint8_t subclass = 1, protocol = 1, endpoint = 1; unsigned packet = 8; V descriptor; bool boot = false, halted = false, toggle = false; std::deque<V> out = {}; unsigned mode = 0; };
  std::vector<Face> faces; std::vector<std::unique_ptr<Fake>> children; std::vector<unsigned> portState, portChange;      // a hub if there are ports
  bool refuseIdle = false, refuseDescriptor = false, silent = false, slow = false, badConfiguration = false; int dieAfter = -1; unsigned requests = 0; V fuzz; bool alwaysHalted = false; int silentAfter = -1;
  static void add(V &v, std::initializer_list<unsigned> l) { for (unsigned x : l) v.push_back(uint8_t(x)); }
  bool hub() const { return !portState.empty(); }
  V configuration() const {
    if (!fuzz.empty()) return fuzz;
    V v; add(v, {9, 2, 0, 0, unsigned(faces.size()) + hub(), 1, 0, 0xa0, 50}); unsigned n = 0;
    if (hub()) add(v, {9, 4, n++, 0, 1, 9, 0, 0, 0, 7, 5, 0x81, 3, 1, 0, 255});
    for (const Face &f : faces) { add(v, {9, 4, n++, 0, 1, 3, f.subclass, f.protocol, 0}); add(v, {9, 0x21, 0x11, 1, 0, 1, 0x22, unsigned(f.descriptor.size()) & 255, unsigned(f.descriptor.size()) >> 8}); add(v, {7, 5, 0x80u | f.endpoint, 3, f.packet & 255, f.packet >> 8, 4}); }
    v[2] = uint8_t(v.size()); v[3] = uint8_t(v.size() >> 8); if (badConfiguration) v[9] = 0;
    return v; }
  void busReset() { reset = true; configured = false; address = pending = 0; for (Face &f : faces) { f.toggle = f.halted = f.boot = false; f.mode = 0; } }
  // a control request: false: STALL
  bool request(const V &s, V &data) {
    const unsigned kind = s[0], what = s[1], value = s[2] | s[3] << 8, index = s[4] | s[5] << 8, length = s[6] | s[7] << 8; requests++;
    auto answer = [&](V v) { if (v.size() > length) v.resize(length); data = v; return true; };
    const unsigned face = index - hub(); Face *f = face < faces.size() ? &faces[face] : nullptr;
    if (kind == 0x80 && what == 6) {
      if (value == 0x100) { V v; add(v, {18, 1, 0, 2, hub() ? 9u : 0u, 0, 0, packet, vendor & 255u, unsigned(vendor >> 8), product & 255u, unsigned(product >> 8), 0, 1, 0, 0, 0, 1}); return answer(v); }
      if (value == 0x200) return answer(configuration());
      return false; }
    if (kind == 0 && what == 5) { CHECK(value && value < 128 && !address); pending = uint8_t(value); return true; }
    CHECK(address);
    if (kind == 0 && what == 9) { CHECK(value == configuration()[5]); configured = true; for (Face &x : faces) x.toggle = false; return true; }
    CHECK(configured);
    if (hub() && kind == 0xa0 && what == 6) { V v; add(v, {9, 0x29, unsigned(portState.size()), 0, 0, 25, 50, 0, 255}); return answer(v); }
    if (hub() && kind == 0xa3 && what == 0) { CHECK(index && index <= portState.size()); const unsigned a = portState[index - 1], c = portChange[index - 1]; return answer({uint8_t(a), uint8_t(a >> 8), uint8_t(c), uint8_t(c >> 8)}); }
    if (hub() && kind == 0x23) {
      CHECK(index && index <= portState.size()); unsigned &a = portState[index - 1], &c = portChange[index - 1]; Fake *k = index - 1 < children.size() ? children[index - 1].get() : nullptr;
      if (what == 3 && value == 8) { a |= 0x100; if (k) { a |= 1 | (k->speed == Speed::Low ? 0x200 : 0); c |= 1; } return true; }
      if (what == 3 && value == 4) { CHECK(a & 0x100); if (k) { for (auto &o : children) CHECK(!o || o.get() == k || !o->reset || o->address); a |= 2; c |= 0x10; k->busReset(); } return true; }
      if (what == 1 && value == 1) { a &= ~2u; if (k) k->reset = false; return true; }
      if (what == 1) { c &= ~(1u << (value - 16)); return true; }
      return false; }
    if (kind == 2 && what == 1) { for (Face &x : faces) if ((0x80u | x.endpoint) == index) { if (!alwaysHalted) x.halted = false; x.toggle = false; return true; } return false; }
    if (!f) return false;
    if (kind == 0x21 && what == 10) return !refuseIdle;
    if (kind == 0x21 && what == 11) { if (f->subclass != 1) { CHECK(!fuzz.empty()); return false; } f->boot = !value; return true; }
    if (kind == 0x81 && what == 6 && value == 0x2200) return refuseDescriptor ? false : answer(f->descriptor);
    if (kind == 0xa1 && what == 1) return answer({uint8_t(value), uint8_t(f->mode)});
    if (kind == 0x21 && what == 9) { CHECK(data.size() == length); if (value >> 8 == 3 && data.size() >= 2) f->mode = data[1]; return true; }
    return false; }
  Fake *find(uint8_t a) { if (reset && address == a) return this; for (size_t i = 0; i < children.size(); i++) if (children[i] && portState[i] & 2) if (Fake *f = children[i]->find(a)) return f; return nullptr; }
};

struct World {
  // --- time, pins, the case
  uint64_t us = 1000000; bool attached = false, sticky = false, foreign = false; uint32_t out1 = 0x1020e0; uint64_t poweredAt = 0, stopAt = ~0ull; Fake *device = nullptr; uint64_t highUs = 0, lastUs = 0; unsigned sets = 0;
  uint32_t heldHigh = 0, heldLow = 0, turned = 0;      // pins that something else holds, or has made an input
  // What the charger's side measures: the cable's voltage, ours if the rails are joined, slowly falling after the cable is out
  bool timerGone = false; bool guarded() const { return !timerGone; }
  bool conversionFails = false;      // as the Charger does it: failed = true, the values and the time of the last good reading, if there was one
  bool cableIn = true, joined = false, chargerDead = false, chargerFault = false; unsigned battery = 80, joinedMv = 5000, fallMs = 0; uint64_t outAt = 0; std::function<Supply()> real /* faults.cpp: what the real Charger says, instead of all this */; Supply seenSupply = {}; bool everSeen = false;
  void pull() { cableIn = false; outAt = us; }
  static Supply made(bool known, bool power, bool fault, unsigned mv, unsigned ma, unsigned percent, uint64_t at) { Supply s = {}; s.known = known; s.power = power; s.fault = fault; s.state = fault ? 8 : 0; s.mv = mv; s.ma = ma; s.battery = uint8_t(percent); s.at = at; return s; }
  Supply supply() {
    if (real) { tick(); return real(); }
    if (!chargerDead && !conversionFails && (!everSeen || us - seenSupply.at >= 100000)) { everSeen = true; unsigned mv = cableIn ? 5000 : us - outAt < fallMs * 1000ull ? unsigned(5000 - 5000 * (us - outAt) / (fallMs * 1000ull)) : 0; if (joined && powered() && mv < joinedMv) mv = joinedMv;
      seenSupply = made(true, mv > 3900, chargerFault, mv, cableIn ? 1000u : 0u, battery, us); }
    tick(); if (conversionFails) { Supply s = seenSupply; s.failed = true; s.fault = chargerFault; s.state = chargerFault ? 8 : 0; return s; }
    return seenSupply; }
  bool bc12 = true, bc12AtSwitch = false, bc12Refuses = false; unsigned bc12Takes = 0 /* ms until it is off */; bool detection(bool on) { tick(); if (!on) pass(bc12Takes * 1000ull); if (!on && bc12Refuses) return false; bc12 = on; return true; }
  std::vector<std::pair<uint64_t, uint32_t>> trace;
  bool powered() const { return (out1 & (kPowerBit | kEnableBit)) == (kPowerBit | kEnableBit); }
  bool plugged() const { return attached && device && powered() && out1 & kSwitchBit && us - poweredAt > 30000; }
  // Another thread cuts at the `cutIn`-th call of the driver to its board: any place between two of its steps. In set() that is after the driver's last look and before its write
  unsigned long calls = 0, cutIn = 0; bool isCut = false, inSet = false; unsigned raised = 0, mayRaise = 0;
  void tick() { if (++calls == cutIn) cutNow(); if (calls == stopIn) stopNow(); }
  void cutNow();
  unsigned long stopIn = 0; bool isStopped = false; void stopNow();      // the same with stop()
  void pass(uint64_t n) { if (isCut && n) CHECK(!(out1 & kAllBits)); us += n; if (us >= stopAt) { stopAt = ~0ull; event(); } }
  std::function<void()> event = [] {};
  uint64_t now() { tick(); return us; }
  PinWords pins() { tick(); PinWords w = {}; w.dir1 = 0x3ff7fc & ~turned; w.out1 = out1; w.in1 = (out1 | heldHigh) & ~heldLow; w.in0 = ~0u; if (attached) w.in0 &= ~(1u << kDetect); w.pullUpA = 5u << 20; w.pullDownB = 0x49; if (foreign) w.mode41 = 0x10; return w; }
  void set(uint32_t bits, bool on) { if (on) { inSet = true; tick(); inSet = false; if (isCut || isStopped) raised++; } sets++; CHECK(bits && !(bits & ~kAllBits)); const bool was = powered(); if (on) out1 |= bits; else out1 &= sticky ? ~(bits & ~kPowerBit) : ~bits; if (powered() && !was) { poweredAt = us; if (device) fresh(device); } trace.push_back({us, out1 & kAllBits});
    if (bits & kSwitchBit && on) { CHECK(!gadget); bc12AtSwitch |= bc12; } }      // never turned away while the Mac is still connected
  static void fresh(Fake *d) { d->reset = false; d->configured = false; d->address = 0; for (auto &a : d->portState) a = 0; for (auto &a : d->portChange) a = 0; for (auto &c : d->children) if (c) fresh(c.get()); }
  void wait(unsigned ms) { tick(); pass(ms * 1000); }
  bool gadget = true, isHost = false; unsigned cables = 0, cableFails = 0, hosts = 0; t30usb::Host<World> *host_ = nullptr; Dock<World> *dock = nullptr;
  bool cable(bool on) { tick(); if (!on) { gadget = false; return true; } CHECK(!isHost); cables++; if (cableFails) { cableFails--; return false; } gadget = true; return true; }
  int host(bool on) { tick(); CHECK(!gadget); if (!on) { host_->stop(); isHost = false; return 0; } isHost = true; hosts++; return host_->start(); }
  End hostPoll() { return host_->poll() ? End::None : End::Lost; }
  bool pause(unsigned n) { pass(n); return dock ? dock->mayGoOn() : true; }
  __attribute__((format(printf, 2, 3))) void note(const char *f, ...) { char l[200]; va_list a; va_start(a, f); vsnprintf(l, sizeof l, f, a); va_end(a); log.push_back(l); if (loud) printf("  %9.3f  %s\n", double(us) / 1e6, l); }
  std::vector<std::string> log; bool said(const char *t) const { for (auto &l : log) if (l.find(t) != std::string::npos) return true; return false; }

  // --- the controller
  uint8_t power = 0, devctl = 0, index = 0, intrusb = 0, naklimit = 0; uint16_t intrtx = 0, intrrx = 0, csr0 = 0, rxcsr[8] = {}, rxmax[8] = {}, rxadd[8] = {}, count0 = 0; uint8_t type0 = 0, rxtype[8] = {}, rxsize[8] = {}, rxint[8] = {}, bus[0x80] = {}; V fifo0, fifo[8]; bool rxtoggle[8] = {};
  bool phyHost = false, staysDevice = false, wasPlugged = false; uint64_t doneAt = 0; uint16_t doing = 0; V setup, data; size_t dataAt = 0; bool stalled = false; uint64_t resetFrom = 0; std::mt19937 rng{1};
  void phy(bool on) { phyHost = on; if (on) CHECK(devctl & SESSION); }
  uint32_t phyWord() { return phyHost ? 0x3f2d : 0x3f11; }
  void restart() { CHECK(phyHost); power = 0; csr0 = 0; for (auto &c : rxcsr) c = 0; fifo0.clear(); for (auto &f : fifo) f.clear(); index = 0; }
  bool session() const { return devctl & SESSION && phyHost; }
  Fake *target(uint8_t a, uint8_t type) { if (!plugged() || !session()) return nullptr; Fake *f = device->find(a); if (!f || f->silent) return nullptr; if ((type & 0xc0) != uint8_t(f == device && power & HSMODE ? Speed::High : f->speed)) return nullptr; return f; }
  void step() {      // whatever the hardware would have done by now
    const bool p = plugged() && session();
    if (p != wasPlugged) { wasPlugged = p; if (p) { intrusb |= kConnect; } else { intrusb |= kDisconnect; if (device) fresh(device); } }
    if (doing && us >= doneAt) finish();
    for (unsigned e = 1; e < 8; e++) if (rxcsr[e] & HR_REQUEST && !(rxcsr[e] & (RX_READY | HR_STALL | HR_ERROR))) {
      Fake *f = target(bus[8 * e + 4], rxtype[e]); if (!f) { if (rng() % 50 == 0) { rxcsr[e] = uint16_t((rxcsr[e] & ~HR_REQUEST) | HR_ERROR); intrrx |= uint16_t(1 << e); } continue; }
      CHECK(f->configured); CHECK((rxtype[e] & 0x30) == 0x30); Fake::Face *x = nullptr; for (auto &y : f->faces) if (y.endpoint == (rxtype[e] & 15)) x = &y;
      CHECK(rxint[e]); CHECK((8u << rxsize[e]) >= rxmax[e]); if (!f->fuzz.empty()) continue;      // what it says of itself is wrong: nothing comes
      CHECK(x); CHECK(rxmax[e] == x->packet);
      if (x->halted) { rxcsr[e] = uint16_t((rxcsr[e] & ~HR_REQUEST) | HR_STALL); intrrx |= uint16_t(1 << e); continue; }
      if (x->out.empty()) continue;      // NAK: the hardware asks again by itself
      V &r = x->out.front(); const size_t n = r.size() < x->packet ? r.size() : x->packet; const bool whole = n < x->packet || n == r.size(); V part(r.begin(), r.begin() + long(n)); r.erase(r.begin(), r.begin() + long(n));
      if (whole && r.empty()) x->out.pop_front();
      const bool good = x->toggle == rxtoggle[e]; x->toggle = !x->toggle; if (!good) continue;      // wrong toggle: taken for a repeat and dropped
      rxtoggle[e] = !rxtoggle[e]; fifo[e] = part; rxcsr[e] = uint16_t((rxcsr[e] & ~HR_REQUEST) | RX_READY); intrrx |= uint16_t(1 << e); } }
  void finish() {
    const uint16_t what = doing; doing = 0; csr0 &= uint16_t(~(H_SETUP | TXREADY | H_REQUEST | H_STATUS)); intrtx |= 1;
    Fake *f = target(bus[0], type0);
    if (f && f->dieAfter >= 0 && int(f->requests) >= f->dieAfter) { attached = false; f = nullptr; }
    if (f && f->silentAfter >= 0 && int(f->requests) >= f->silentAfter) f = nullptr;
    if (!f) { csr0 |= H_ERROR; fifo0.clear(); return; }      // given up after three tries: the packet is gone (as Linux takes it: it flushes only while TXREADY stands)
    auto stall = [&] { csr0 |= H_STALL; };
    if (what & H_SETUP) { CHECK(fifo0.size() == 8); setup = fifo0; fifo0.clear(); data.clear(); dataAt = 0; stalled = false;
      const unsigned length = setup[6] | setup[7] << 8; if (setup[0] & 0x80 || !length) stalled = !f->request(setup, data); return; }
    if (stalled) { stall(); return; }
    const unsigned length = setup[6] | setup[7] << 8;
    if (what & H_STATUS) { const bool in = what & H_REQUEST; CHECK(in == (!(setup[0] & 0x80) || !length)); if (in) { csr0 |= RXREADY; count0 = 0; } if (f->pending) { f->address = f->pending; f->pending = 0; } return; }
    if (what & H_REQUEST) { CHECK(setup[0] & 0x80); const size_t n = std::min<size_t>(f->packet, data.size() - dataAt); fifo0.assign(data.begin() + long(dataAt), data.begin() + long(dataAt + n)); dataAt += n; count0 = uint16_t(n); csr0 |= RXREADY; return; }
    CHECK(fifo0.size() <= f->packet); CHECK(fifo0.size() == f->packet || data.size() + fifo0.size() == length); data.insert(data.end(), fifo0.begin(), fifo0.end()); fifo0.clear(); if (data.size() >= length) stalled = !f->request(setup, data); }

  uint8_t rd8(uint32_t a) { pass(1); step();
    if (a >= FIFO_ && a < FIFO_ + 32) { V &f = a < FIFO_ + 4 ? fifo0 : fifo[(a - FIFO_) / 4]; CHECK(!f.empty()); const uint8_t b = f[0]; f.erase(f.begin()); return b; }
    switch (a) { case POWER: return power; case INTRUSB: return intrusb; case COUNT: CHECK(!index); return uint8_t(count0);
      case DEVCTL: { uint8_t v = devctl & SESSION; if (session() && !staysDevice) v |= HOSTMODE; if (plugged() && session()) v |= device->speed == Speed::Low ? LSDEV : FSDEV; return v; } default: CHECK(!"rd8"); return 0; } }
  uint16_t rd16(uint32_t a) { pass(1); step(); switch (a) { case INTRTX: return intrtx; case INTRRX: return intrrx; case TXCSR: return index ? 0 : csr0; case RXCSR: return rxcsr[index]; case COUNT: CHECK(index); return uint16_t(fifo[index].size()); default: CHECK(!"rd16"); return 0; } }
  uint32_t rd32(uint32_t a) { uint32_t v = 0; for (unsigned i = 0; i < 4; i++) v |= uint32_t(rd8(a)) << 8 * i; return v; }
  void wr8(uint32_t a, uint32_t x) { pass(1); step(); const uint8_t v = uint8_t(x);
    if (a >= FIFO_ && a < FIFO_ + 32) { CHECK(a < FIFO_ + 4); CHECK(!(csr0 & (TXREADY | RXREADY))); fifo0.push_back(v); CHECK(fifo0.size() <= 64); return; }
    if (a >= ADDRESSES && a < ADDRESSES + 64) { bus[a - ADDRESSES] = v; return; }
    switch (a) { case INTRUSB: intrusb &= uint8_t(~v); break; case INDEX: CHECK(v < 8); index = v; break; case DEVCTL: devctl = v & SESSION; break; case INTRUSBE: case TESTMODE: case FADDR: break;
      case POWER: if (v & kBusReset && !(power & kBusReset)) resetFrom = us; if (!(v & kBusReset) && power & kBusReset) { CHECK(us - resetFrom >= 10000); if (plugged() && session() && us - resetFrom >= 50000) { device->busReset(); if (v & HSENAB && device->speed == Speed::High) { power = v | HSMODE; break; } } } power = v; break;
      case TXTYPE: CHECK(!index); type0 = v; break; case TXINTERVAL: naklimit = v; break; case RXTYPE: rxtype[index] = v; break; case RXINTERVAL: rxint[index] = v; break; case RXFIFOSZ: rxsize[index] = v; break; default: CHECK(!"wr8"); } }
  void wr16(uint32_t a, uint32_t x) { pass(1); step(); const uint16_t v = uint16_t(x);
    switch (a) { case INTRTX: intrtx &= uint16_t(~v); break; case INTRRX: intrrx &= uint16_t(~v); break; case INTRTXE: case INTRRXE: break; case RXMAXP: rxmax[index] = v; break; case RXFIFOADD: rxadd[index] = v; CHECK(v >= 8); break;
      case TXCSR: if (index) break; if (v & FLUSH0) { fifo0.clear(); csr0 = 0; doing = 0; break; } CHECK(!(v & RXREADY)); csr0 = v & (H_SETUP | TXREADY | H_REQUEST | H_STATUS | H_ERROR | H_STALL);
        if (csr0 & (TXREADY | H_REQUEST)) { if (v & H_STATUS) CHECK(v & H_NOPING); doing = csr0; Fake *f = target(bus[0], type0); doneAt = us + (f && f->slow ? 100000 : 50 + rng() % 1000); } else { doing = 0; } break;
      case RXCSR: if (v & RX_FLUSH) fifo[index].clear(); if (v & RX_CLRTOG) rxtoggle[index] = false; if (!(v & RX_READY)) CHECK(fifo[index].empty()); rxcsr[index] = uint16_t((v & (HR_REQUEST | HR_STALL | HR_ERROR)) | (v & RX_READY && !(v & RX_FLUSH) ? rxcsr[index] & RX_READY : 0)); break; default: CHECK(!"wr16"); } }
  void wr32(uint32_t a, uint32_t v) { for (unsigned i = 0; i < 4; i++) wr8(a, v >> 8 * i & 255); }

  // --- what the HID side would get
  std::map<unsigned, std::pair<const Interface *, Input>> open; std::vector<std::pair<unsigned, V>> got; unsigned attaches = 0;
  void attach(unsigned i, const Interface &f) { CHECK(!open.count(i)); open[i] = {&f, {}}; attaches++; }
  void report(unsigned i, const uint8_t *p, unsigned n) { CHECK(open.count(i)); got.push_back({i, V(p, p + n)}); open[i].second.take(open[i].first->report, p, n); }
  void detach(unsigned i) { CHECK(open.count(i)); open.erase(i); }
};
inline void World::cutNow() { isCut = true; mayRaise = inSet; dock->cut(); }
inline void World::stopNow() { isStopped = true; mayRaise = inSet; dock->stop(); }
