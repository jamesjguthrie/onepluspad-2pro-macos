// SPDX-License-Identifier: BSD-2-Clause-Patent
// Descriptors, made-up devices and the bench that pogo-host.cpp and findings.cpp share.
#pragma once
#include "musb-model.h"
inline V bytes(const uint8_t *p, size_t n) { return V(p, p + n); }
#define BYTES(a) bytes(a, sizeof(a))
// A mouse with 5 buttons, 12-bit movement, wheel and AC Pan, report 1, and media keys as report 2
inline const V kMouseMedia = {0x05, 1, 0x09, 2, 0xa1, 1, 0x85, 1, 0x09, 1, 0xa1, 0, 0x05, 9, 0x19, 1, 0x29, 5, 0x15, 0, 0x25, 1, 0x95, 5, 0x75, 1, 0x81, 2, 0x95, 1, 0x75, 3, 0x81, 1, 0x05, 1, 0x09, 0x30, 0x09, 0x31, 0x16, 1, 0xf8, 0x26, 0xff, 7, 0x75, 12, 0x95, 2, 0x81, 6,
  0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x75, 8, 0x95, 1, 0x81, 6, 0x05, 0x0c, 0x0a, 0x38, 2, 0x81, 6, 0xc0, 0xc0, 0x05, 0x0c, 0x09, 1, 0xa1, 1, 0x85, 2, 0x19, 0, 0x2a, 0xff, 3, 0x15, 0, 0x26, 0xff, 3, 0x75, 16, 0x95, 2, 0x81, 0, 0xc0};
// A Windows precision touchpad: 5 fingers in report 4 (40 bytes), its mouse in report 1, input mode in feature report 3
inline V touchpad() {
  V v = {0x05, 1, 0x09, 2, 0xa1, 1, 0x85, 1, 0x05, 9, 0x19, 1, 0x29, 2, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 2, 0x81, 2, 0x95, 6, 0x81, 3, 0x05, 1, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7f, 0x75, 8, 0x95, 2, 0x81, 6, 0xc0, 0x05, 0x0d, 0x09, 5, 0xa1, 1, 0x85, 4};
  const V f = {0x05, 0x0d, 0x09, 0x22, 0xa1, 2, 0x15, 0, 0x25, 1, 0x09, 0x47, 0x09, 0x42, 0x95, 2, 0x75, 1, 0x81, 2, 0x95, 6, 0x81, 3, 0x09, 0x51, 0x25, 15, 0x75, 8, 0x95, 1, 0x81, 2, 0x05, 1, 0x26, 0xff, 0x0f, 0x75, 16, 0x09, 0x30, 0x81, 2, 0x09, 0x31, 0x81, 2, 0xc0};
  for (int i = 0; i < 5; i++) v.insert(v.end(), f.begin(), f.end());
  const V e = {0x05, 0x0d, 0x55, 0x0c, 0x66, 1, 0x10, 0x27, 0xff, 0xff, 0, 0, 0x75, 16, 0x95, 1, 0x09, 0x56, 0x81, 2, 0x09, 0x54, 0x25, 5, 0x75, 8, 0x81, 2, 0x05, 9, 0x09, 1, 0x25, 1, 0x75, 1, 0x81, 2, 0x95, 7, 0x81, 3, 0xc0,
               0x05, 0x0d, 0x09, 0x0e, 0xa1, 1, 0x85, 3, 0x09, 0x22, 0xa1, 2, 0x09, 0x52, 0x15, 0, 0x25, 10, 0x75, 8, 0x95, 1, 0xb1, 2, 0xc0, 0xc0};
  v.insert(v.end(), e.begin(), e.end()); return v; }

inline std::unique_ptr<Fake> keyboard() { auto k = std::make_unique<Fake>(); k->faces.push_back({1, 1, 1, 8, BYTES(kBootKeyboard)}); return k; }
inline std::unique_ptr<Fake> composite() { auto k = keyboard(); k->packet = 64; k->product = 0x9999; k->faces.push_back({0, 0, 2, 16, kMouseMedia}); k->faces.push_back({0, 0, 3, 64, touchpad()}); return k; }
inline std::unique_ptr<Fake> hubWith(std::vector<std::unique_ptr<Fake>> c) { auto h = std::make_unique<Fake>(); h->packet = 64; h->product = 1; h->portState.assign(c.size() + 1, 0); h->portChange.assign(c.size() + 1, 0); h->children = std::move(c); return h; }

template <class D> bool owed(const D &d) { if constexpr (requires { d.cableOwed(); }) return d.cableOwed(); else return true; }      // the headers before the review could not say it
template <class D> bool told(D &d) { if constexpr (requires { d.passedBefore(); }) return d.passedBefore() == Answer::Ok; else return true; }
// What the second timer does; before the third review it looked at the time alone
template <class D> bool late(const D &d, World &w) { if constexpr (requires { d.overdue(w.us, Supply(), PinWords()); }) return d.overdue(w.us, w.supply(), w.pins()); else return d.overdue(w.us); }
struct Bench {
  World w; std::unique_ptr<t30usb::Host<World>> host; Dock<World> dock; std::unique_ptr<Fake> device; uint32_t longest = 0; uint64_t highFrom = 0; bool timer = true; unsigned cuts = 0;
  // proved: as after a passed trial of the 5 V alone; without it only that trial may start. The headers before the second review had no such rule
  explicit Bench(std::unique_ptr<Fake> d, bool proved = true) : host(new t30usb::Host<World>(w)), dock(w), device(std::move(d)) { w.host_ = host.get(); w.dock = &dock; w.device = device.get(); if (proved) told(dock); }
  void ms(unsigned n) { while (n--) { dock.poll(); w.pass(1000); if (timer && late(dock, w)) { cuts++; dock.cut(); } const bool resting = dock.state == State::Cable || dock.state == State::Waiting; if (resting) { CHECK(!(w.out1 & kAllBits)); CHECK((w.gadget || owed(dock)) && !w.isHost); CHECK(w.open.empty()); } if (dock.state == State::On && !withKeys(dock.trial)) CHECK(w.gadget && !(w.out1 & kSwitchBit)); } }
  void attach() { w.attached = true; ms(400); CHECK(dock.caseThere()); }
  void on(unsigned s) { CHECK(dock.start(Trial::Keyboard, s) == Answer::Ok); ms(1); }
};
