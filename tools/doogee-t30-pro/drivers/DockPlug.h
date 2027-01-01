// SPDX-License-Identifier: BSD-2-Clause-Patent
// Is a cable in the USB-C port, how often was one put in, and how many of the gadget's requests belong to this one? From DockSupply.h's Line. No kernel calls: tests-kernel/everyday.cpp.
// In: CC shows an offer and the power-ready bit is set, at once. Out: no offer for kOutUs, or, when CC does not answer, no voltage for so long. Everything else (an offer without power, no answer from CC while the voltage still falls) changes nothing.
#pragma once
#include "DockSupply.h"

namespace t30usb {

constexpr uint64_t kOutUs = 1000000, kOldUs = 5000000;      // kOldUs: no reading for so long: nobody knows

struct Plug {
  bool in = false, known = false; uint32_t count = 0, setups = 0, resets = 0;      // setups, resets: the gadget's numbers when this cable was put in, or when a look began. At first 0: for a cable that was in at the first look, all since the start count. So T30Usb looks from its own start on: a cable changed before the service begins must not leave its requests to the next one
  bool unsure() const { return in && goneFrom; }      // it may just have been pulled: look sooner
  void from(uint32_t s, uint32_t r) { setups = s; resets = r; }
  bool see(const Line &l, uint32_t s, uint32_t r)      // true: the cable has just been found to be out
  {
    const bool there = l.cc != kNoCc && l.cc && l.power, gone = l.cc == kNoCc ? l.low : !l.cc;
    if (there) { goneFrom = 0; if (!in) { in = known = true; count++; from(lastS, lastR); } return false; }
    if (!gone) { if (l.cc != kNoCc) goneFrom = 0; return false; }
    lastS = s; lastR = r;      // a computer asks within 0.3 s, sooner than the next reading: so its requests count from the last reading WITHOUT the cable
    if (!goneFrom) { goneFrom = l.at; return false; }
    if (l.at - goneFrom < kOutUs) return false;
    const bool was = in; in = false; known = true; return was;
  }
private:
  uint32_t lastS = 0, lastR = 0; uint64_t goneFrom = 0;
};

}  // namespace t30usb
