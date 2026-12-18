// SPDX-License-Identifier: BSD-2-Clause-Patent
// MusbGadget.h against a model of the MUSB controller and a USB host that enumerates it as a Mac does. c++ -std=c++20 -Wall -Wextra -Werror -I.. usb-host.cpp
// The model is written from the register manual's rules, so it finds mistakes in the logic, not wrong ideas about the real chip.
#include "MusbGadget.h"
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
using namespace t30usb; using V = std::vector<uint8_t>;
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
static bool loud;

struct Chip {
  uint8_t address = 0, power = 0, index = 0, usb = 0; uint16_t tx = 0, rx = 0, csr0 = 0, txcsr[16] = {}, rxcsr[16] = {}, txmax[16] = {}, rxmax[16] = {}, txadd[16] = {}, rxadd[16] = {};
  uint8_t txsize[16] = {}, rxsize[16] = {}; V in0, out0, in[16], out[16]; bool late = false, wantHigh = true;
  std::string source[2], input[2]; bool isOpen[2] = {}, full[2] = {}; unsigned opens[2] = {};
  uint8_t pop(V &f) { CHECK(!f.empty()); uint8_t b = f[0]; f.erase(f.begin()); return b; }
  uint8_t rd8(uint32_t a) {
    if (a >= FIFO_ && a < FIFO_ + 64) return pop((a - FIFO_) / 4 ? out[(a - FIFO_) / 4] : out0);
    switch (a) { case FADDR: return address; case POWER: return power; case INTRUSB: return usb; case INDEX: return index; case COUNT: CHECK(index == 0); return uint8_t(out0.size()); default: return 0; } }
  uint16_t rd16(uint32_t a) {
    switch (a) { case INTRTX: return tx; case INTRRX: return rx; case TXCSR: { if (index) return txcsr[index]; uint16_t v = csr0 & ~(DATAEND | SENDSTALL | SERVEDRX); if (late) { late = false; tx |= 1; } return v; } case RXCSR: return rxcsr[index]; case COUNT: return uint16_t(out[index].size()); default: CHECK(!"read"); return 0; } }
  uint32_t rd32(uint32_t a) { uint32_t v = 0; for (int i = 0; i < 4; i++) v |= uint32_t(rd8(a)) << 8 * i; return v; }
  void wr8(uint32_t a, uint32_t v) {
    if (a >= FIFO_ && a < FIFO_ + 64) { unsigned e = (a - FIFO_) / 4; if (e) { CHECK(!(txcsr[e] & TX_READY)); in[e].push_back(uint8_t(v)); CHECK(in[e].size() <= txmax[e]); } else { CHECK(!(csr0 & TXREADY)); in0.push_back(uint8_t(v)); CHECK(in0.size() <= 64); } return; }
    switch (a) { case FADDR: address = uint8_t(v); break; case POWER: power = uint8_t(v | (power & HSMODE)); break; case INDEX: index = uint8_t(v); break; case INTRUSB: usb &= uint8_t(~v); break;
      case TXFIFOSZ: txsize[index] = uint8_t(v); break; case RXFIFOSZ: rxsize[index] = uint8_t(v); break; default: break; } }
  void wr16(uint32_t a, uint32_t x) { uint16_t v = uint16_t(x);
    switch (a) { case INTRTX: tx &= uint16_t(~v); break; case INTRRX: rx &= uint16_t(~v); break; case TXMAXP: txmax[index] = v; break; case RXMAXP: rxmax[index] = v; break;
      case TXFIFOADD: txadd[index] = v; break; case RXFIFOADD: rxadd[index] = v; break;
      case TXCSR: if (index) { if (v & TX_FLUSH) in[index].clear(); txcsr[index] = v & ~(TX_CLRTOG | TX_FLUSH); break; }
        if (v & SERVEDRX) { csr0 &= ~RXREADY; CHECK(out0.empty() || v & FLUSH0); out0.clear(); } if (v & SERVEDEND) csr0 &= ~SETUPEND; if (!(v & SENTSTALL)) csr0 &= ~SENTSTALL;
        csr0 |= v & (TXREADY | DATAEND | SENDSTALL); break;
      case RXCSR: if (v & RX_FLUSH) out[index].clear(); rxcsr[index] = v & ~(RX_CLRTOG | RX_FLUSH); if (!(v & RX_READY)) CHECK(out[index].empty()); break; default: break; } }
  void wr32(uint32_t a, uint32_t v) { for (int i = 0; i < 4; i++) wr8(a, v >> 8 * i & 0xff); }
  __attribute__((format(printf, 2, 3))) void note(const char *f, ...) { if (!loud) return; va_list l; va_start(l, f); printf("  "); vprintf(f, l); puts(""); va_end(l); }
  unsigned next(unsigned q, uint8_t *p, unsigned most) { std::string &s = source[q]; unsigned n = unsigned(s.size() < most ? s.size() : most); for (unsigned i = 0; i < n; i++) p[i] = uint8_t(s[i]); s.erase(0, n); return n; }
  bool room(unsigned q) { return !full[q]; }
  void received(unsigned q, const uint8_t *p, unsigned n) { input[q].append(reinterpret_cast<const char *>(p), n); }
  void opened(unsigned q, bool o) { isOpen[q] = o; opens[q] += o; }
};

struct Host {
  unsigned ports; Chip c; Gadget<Chip> g{c, ports}; explicit Host(unsigned p) : ports(p) {} unsigned turn = 0; bool ended = false;      // ended: the last packet was not full, so the host passes the text on
  void run(int n = 4) { while (n--) g.poll(); }
  void reset() { c.address = 99; c.csr0 = 0; c.in0.clear(); c.out0.clear(); c.power = uint8_t((c.power & ~HSMODE) | (c.wantHigh && c.power & HSENAB ? HSMODE : 0)); c.usb |= kReset; run(); CHECK(c.address == 0); }
  // one control transfer; false: refused
  bool control(uint8_t address, V setup, V *answer = nullptr, V data = {}) {
    CHECK(c.address == address); CHECK(c.power & SOFTCONN); CHECK(!(c.csr0 & RXREADY));
    if (c.csr0 & (TXREADY | DATAEND)) { c.csr0 &= ~(TXREADY | DATAEND); c.csr0 |= SETUPEND; c.in0.clear(); }
    c.out0 = setup; c.csr0 |= RXREADY; if (++turn % 2) c.tx |= 1; else c.late = true;      // the interrupt bit may come just after the driver looked
    run();
    auto stalled = [&] { if (!(c.csr0 & SENDSTALL)) return false; c.csr0 = SENTSTALL; c.tx |= 1; run(); return true; };
    if (stalled()) return false;
    unsigned length = setup[6] | setup[7] << 8;
    if (setup[0] & 0x80) {
      V got; for (;;) { CHECK(c.csr0 & TXREADY); V p = c.in0; bool end = c.csr0 & DATAEND; c.in0.clear(); c.csr0 &= ~TXREADY; got.insert(got.end(), p.begin(), p.end()); c.tx |= 1;
        bool enough = p.size() < 64 || got.size() >= length; CHECK(enough == end); if (enough) break; run(); }
      CHECK(got.size() <= length); c.csr0 &= ~DATAEND; c.tx |= 1; run(); if (answer) *answer = got;
    } else {
      if (length) { CHECK(!(c.csr0 & DATAEND)); c.out0 = data; c.csr0 |= RXREADY; c.tx |= 1; run(); }
      CHECK(c.csr0 & DATAEND); CHECK(c.address == address); c.csr0 &= ~DATAEND; c.tx |= 1; run(); }
    return true; }
  static V s(int a, int b, int v, int i, int l) { return {uint8_t(a), uint8_t(b), uint8_t(v), uint8_t(v >> 8), uint8_t(i), uint8_t(i >> 8), uint8_t(l), uint8_t(l >> 8)}; }
  void enumerate() {
    V a; reset(); CHECK(control(0, s(0x80, 6, 0x100, 0, 8), &a)); CHECK(a.size() == 8 && a[7] == 64); reset();
    CHECK(control(0, s(0, 5, 7, 0, 0))); CHECK(c.address == 7);
    CHECK(control(7, s(0x80, 6, 0x100, 0, 18), &a)); CHECK(a.size() == 18);
    CHECK(control(7, s(0x80, 6, 0x200, 0, 9), &a)); CHECK(a.size() == 9 && a[2] == 9 + 66 * ports && a[4] == 2 * ports);
    CHECK(control(7, s(0x80, 6, 0x200, 0, a[2]), &a)); CHECK(a.size() == 9 + 66 * ports);
    unsigned at = 0, eps = 0; while (at < a.size()) { CHECK(a[at] >= 2); if (a[at + 1] == 5) { eps++; if (a[at + 3] == 2) CHECK((a[at + 4] | a[at + 5] << 8) == (c.wantHigh ? 512 : 64)); } at += a[at]; } CHECK(at == a.size() && eps == 3 * ports);
    CHECK(control(7, s(0x80, 6, 0x200, 0, 255), &a)); CHECK(a.size() == 9 + 66 * ports);
    CHECK(control(7, s(0x80, 6, 0x700, 0, 255), &a)); CHECK(control(7, s(0x80, 6, 0x600, 0, 10), &a));
    for (int i = 0; i < 6; i++) { CHECK(control(7, s(0x80, 6, 0x300 + i, 0x409, 255), &a)); CHECK(a.size() == a[0]); } CHECK(!control(7, s(0x80, 6, 0x306, 0x409, 255)));
    CHECK(!control(7, s(0x80, 6, 0xf00, 0, 5)));      // refused, and the next one works again
    CHECK(control(7, s(0, 9, 1, 0, 0))); CHECK(g.configured); CHECK(control(7, s(0x80, 8, 0, 0, 1), &a)); CHECK(a[0] == 1);
    // The FIFO_ areas must not overlap: endpoint 0 has the first 64 bytes
    struct A { unsigned from, to; }; std::vector<A> r = {{0, 64}};
    for (unsigned e = 1; e <= 2 * ports; e++) { r.push_back({c.txadd[e] * 8u, c.txadd[e] * 8u + (8u << c.txsize[e])}); if (e % 2 == 0) r.push_back({c.rxadd[e] * 8u, c.rxadd[e] * 8u + (8u << c.rxsize[e])}); CHECK(c.txmax[e] <= 8 << c.txsize[e]); }
    for (A &x : r) for (A &y : r) CHECK(&x == &y || x.to <= y.from || y.to <= x.from);
    CHECK(c.txmax[2] <= 8 << c.txsize[2] && c.rxmax[2] <= 8 << c.rxsize[2]); }
  void dtr(unsigned p, bool on) { CHECK(control(7, s(0x21, 0x22, on, int(2 * p), 0))); }
  std::string take(unsigned p, unsigned packets) { const unsigned e = 2 + 2 * p; std::string r; while (packets--) { run(1); if (!(c.txcsr[e] & TX_READY)) break; r.append(c.in[e].begin(), c.in[e].end()); bool full = c.in[e].size() == c.txmax[e]; c.in[e].clear(); c.txcsr[e] &= ~TX_READY; c.tx |= uint16_t(1 << e); ended = !full; if (!full) break; } return r; }
  void type(unsigned p, std::string t) { const unsigned e = 2 + 2 * p; CHECK(!(c.rxcsr[e] & RX_READY)); c.out[e].assign(t.begin(), t.end()); c.rxcsr[e] |= RX_READY; c.rx |= uint16_t(1 << e); run(); }
};

int main(int argc, char **)
{
  loud = argc > 1; std::string text; for (int i = 0; i < 4000; i++) text += "line " + std::to_string(i) + "\n";
  for (unsigned ports : {1u, 2u}) for (bool high : {true, false}) {
    Host h(ports); h.c.wantHigh = high; h.g.begin(); h.run(); h.enumerate(); CHECK(h.g.high == high); V a;
    for (unsigned p = 0; p < ports; p++) {
      const int i = int(2 * p), in = int(0x82 + 2 * p); const unsigned e = 2 + 2 * p;
      CHECK(h.control(7, Host::s(0x21, 0x20, 0, i, 7), nullptr, {uint8_t(p), 0x10, 14, 0, 0, 0, 8})); CHECK(h.control(7, Host::s(0xa1, 0x21, 0, i, 7), &a)); CHECK((a == V{uint8_t(p), 0x10, 14, 0, 0, 0, 8}));
      h.c.source[p] = text; h.run(20); CHECK(h.c.source[p] == text);      // nothing is sent before the port is open
      h.dtr(p, true); CHECK(h.c.isOpen[p]); CHECK(h.take(p, 100000) == text);
      h.c.source[p] = std::string(high ? 1024 : 128, 'x'); CHECK(h.take(p, 100).size() == (high ? 1024 : 128)); CHECK(h.ended); h.run(); CHECK(!(h.c.txcsr[e] & TX_READY));      // ended by exactly one empty packet
      for (std::string t : {"a", "help\n", "0123456789abcdef"}) { h.type(p, t); CHECK(h.c.input[p] == t); h.c.input[p].clear(); }
      h.c.full[p] = true; h.type(p, "later"); CHECK(h.c.input[p].empty() && h.c.rxcsr[e] & RX_READY); h.c.full[p] = false; h.run(); CHECK(h.c.input[p] == "later"); h.c.input[p].clear();      // no room: waits, loses nothing
      CHECK(h.control(7, Host::s(2, 3, 0, in, 0))); CHECK(h.control(7, Host::s(0x82, 0, 0, in, 2), &a)); CHECK(a[0] == 1); CHECK(h.control(7, Host::s(2, 1, 0, in, 0))); CHECK(h.control(7, Host::s(0x82, 0, 0, in, 2), &a)); CHECK(a[0] == 0);
      h.c.source[p] = "after the halt\n"; CHECK(h.take(p, 5) == "after the halt\n");
    }
    if (ports == 2) {      // both at once, one of them not read by the host: the other goes on
      h.c.source[0] = text; h.c.source[1] = "prompt$ "; h.run(5); CHECK(h.take(1, 5) == "prompt$ "); h.type(1, "ls\n"); CHECK(h.c.input[1] == "ls\n" && h.c.input[0].empty()); CHECK(h.take(0, 100000) == text); h.c.input[1].clear();
      h.dtr(0, false); CHECK(!h.c.isOpen[0] && h.c.isOpen[1]); h.c.source[1] = "still\n"; CHECK(h.take(1, 5) == "still\n"); h.dtr(0, true);
    }
    // the host breaks off a long answer, then asks again
    h.c.out0 = Host::s(0x80, 6, 0x200, 0, 200); h.c.csr0 |= RXREADY; h.c.tx |= 1; h.run(); CHECK(h.control(7, Host::s(0x80, 6, 0x100, 0, 18), &a)); CHECK(a.size() == 18);
    for (unsigned p = 0; p < ports; p++) h.dtr(p, false);
    CHECK(!h.c.isOpen[0]); h.c.usb |= kSuspend; h.run();      // cable out and in again
    h.enumerate(); for (unsigned p = 0; p < ports; p++) { h.dtr(p, true); h.c.source[p] = "again\n"; CHECK(h.take(p, 5) == "again\n"); }
    srand(1); for (int i = 0; i < 200000; i++) { V q(8); for (auto &b : q) b = uint8_t(rand() % 4 ? rand() % 12 : rand()); if (q[0] == 0 && q[1] == 5) continue; if (!(q[0] & 0x80) && (q[6] | q[7])) continue; h.control(7, q); }      // any request: answered or refused, never stuck
    h.enumerate(); for (unsigned p = 0; p < ports; p++) { h.dtr(p, true); h.c.source[p] = "still there\n"; CHECK(h.take(p, 5) == "still there\n"); }
    printf("%u port%s, %s speed: passed (%u requests, %u refused)\n", ports, ports > 1 ? "s" : "", high ? "high" : "full", h.g.count.setups, h.g.count.stalls);
  }
  puts("USBTEST: PASSED");
}
