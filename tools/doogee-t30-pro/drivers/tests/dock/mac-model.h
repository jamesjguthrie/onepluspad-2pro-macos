// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS's side of DockKeys.h for the tests: what it believes is held, and that no forbidden key ever arrives. It can be slow, stuck, or keep devices for ever.
#pragma once
#include "../DockKeys.h"
#include "../DockFake.h"
#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct MacModel {
  struct Device { t30usb::Descriptor d; t30usb::Input now; uint32_t session; unsigned reports = 0, face; std::vector<std::vector<uint8_t>> got; bool held = false; };
  std::mutex lock; std::map<unsigned, std::unique_ptr<Device>> open; unsigned shows = 0, ended = 0, endedHolding = 0, heldBefore = 0, sleepKeys = 0; uint32_t lastSession = 0; std::vector<std::vector<uint8_t>> all;
  std::atomic<unsigned> slowPublish{0}, slowHand{0}, slowTake{0}, alive{0}; std::atomic<bool> stuck{false}, keeps{false}, keepsKeyboard{false} /* as on the tablet: the on-screen keyboard's program keeps interface 0 of every trial */, refuses{false}, deaf{false}; std::atomic<unsigned> powers{0}; void powerKey() { powers++; } std::function<void()> during;      // called in hand()
  void slow(unsigned ms) { if (ms) std::this_thread::sleep_for(std::chrono::milliseconds(ms)); while (stuck) std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
  bool publish(uint32_t session, unsigned i, const t30usb::Interface &f) {
    slow(slowPublish); if (refuses) return false;
    std::lock_guard<std::mutex> g(lock); auto d = std::make_unique<Device>(); d->d = f.report; d->session = session; d->face = i; if (open.count(i)) { sleepKeys += 1000; return false; } open[i] = std::move(d); shows++; alive++; lastSession = session; return true; }
  bool hand(unsigned i, const uint8_t *p, unsigned n) {
    slow(slowHand); if (during) during(); if (deaf) return false;
    std::lock_guard<std::mutex> g(lock); Device &d = *open.at(i); d.reports++; d.got.push_back({p, p + n}); all.push_back({p, p + n}); if (!d.now.take(d.d, p, n)) sleepKeys += 1000;
    d.held |= d.now.anything();
    if (d.d.has(t30usb::kMouse) && p[0] == 2 && p[1] & 7) sleepKeys++;      // the case's report 2, looked at without DockKeys.h
    if (d.d.has(t30usb::kMouse) && p[0] == 3) { const unsigned v = p[1] | unsigned(p[2]) << 8; if ((v >= 0x30 && v <= 0x34) || v == 0xb8 || v == 0x19c) sleepKeys++; }
    if (d.d.has(t30usb::kKeyboard)) for (unsigned k = 2; k < n; k++) sleepKeys += p[k] == 0x66;
    return true; }
  void take(unsigned i) { slow(slowTake); std::lock_guard<std::mutex> g(lock); Device &d = *open.at(i); ended++; endedHolding += d.now.anything(); heldBefore += d.held; open.erase(i); if (!keeps && !(keepsKeyboard && !i)) alive--; }
  unsigned living() { return alive; }
  unsigned present() { std::lock_guard<std::mutex> g(lock); return unsigned(open.size()); }
  unsigned shown() { std::lock_guard<std::mutex> g(lock); return shows; }
  unsigned gone() { std::lock_guard<std::mutex> g(lock); return ended; }
  unsigned taken() { std::lock_guard<std::mutex> g(lock); return unsigned(all.size()); }
  bool good(unsigned devices) { std::lock_guard<std::mutex> g(lock); return open.empty() && shows == devices && ended == devices && !endedHolding && !sleepKeys; }
};
