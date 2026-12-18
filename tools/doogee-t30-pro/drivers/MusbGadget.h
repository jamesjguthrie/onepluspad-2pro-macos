// SPDX-License-Identifier: BSD-2-Clause-Patent
// One or two USB serial ports (CDC-ACM) on a MUSB controller in device mode: the Mac's own driver makes /dev/cu.usbmodem* of them. Polled, no DMA.
// Portable: T30Usb.cpp gives it the tablet's registers, tests/usb-host.cpp a model of the controller. Single-threaded.
// The shape (a portable core with a Hal, the CDC-ACM requests) follows the OnePlus project's Dwc3Gadget.h; the registers are Mentor's standard MUSB.
#pragma once
#include <stdint.h>

namespace t30usb {

enum : uint32_t { FADDR = 0, POWER = 1, INTRTX = 2, INTRRX = 4, INTRTXE = 6, INTRRXE = 8, INTRUSB = 0xa, INTRUSBE = 0xb, INDEX = 0xe, TESTMODE = 0xf,
                  TXMAXP = 0x10, TXCSR = 0x12 /* endpoint 0: CSR0 */, RXMAXP = 0x14, RXCSR = 0x16, COUNT = 0x18, FIFO_ = 0x20, DEVCTL = 0x60,
                  TXFIFOSZ = 0x62, RXFIFOSZ = 0x63, TXFIFOADD = 0x64, RXFIFOADD = 0x66, HWVERS = 0x6c };
enum : uint8_t { HSMODE = 0x10, HSENAB = 0x20, SOFTCONN = 0x40, kReset = 4, kSuspend = 1, kResume = 2 };
enum : uint16_t { RXREADY = 1, TXREADY = 2, SENTSTALL = 4, DATAEND = 8, SETUPEND = 0x10, SENDSTALL = 0x20, SERVEDRX = 0x40, SERVEDEND = 0x80, FLUSH0 = 0x100 };
enum : uint16_t { TX_READY = 1, TX_NOTEMPTY = 2, TX_UNDERRUN = 4, TX_FLUSH = 8, TX_SENDSTALL = 0x10, TX_SENTSTALL = 0x20, TX_CLRTOG = 0x40, TX_MODE = 0x2000 };
enum : uint16_t { RX_READY = 1, RX_FLUSH = 0x10, RX_SENDSTALL = 0x20, RX_SENTSTALL = 0x40, RX_CLRTOG = 0x80 };

constexpr unsigned kPorts = 2;      // most
constexpr unsigned notify(unsigned port) { return 1 + 2 * port; }      // endpoint numbers: notifications IN 1 and 3 (never sent), data IN and OUT 2 and 4
constexpr unsigned bulk(unsigned port) { return 2 + 2 * port; }

struct Bytes {
  uint8_t *at; unsigned n = 0;
  void b(unsigned v) { at[n++] = static_cast<uint8_t>(v); }
  void w(unsigned v) { b(v); b(v >> 8); }
  template <class... V> void all(V... v) { (b(static_cast<unsigned>(v)), ...); }
};

inline unsigned descriptor(uint8_t *out, unsigned kind, unsigned which, bool high, unsigned ports)
{
  Bytes d{out};
  static constexpr const char *text[] = {nullptr, "T30 macOS port", "T30 Pro macOS log", "T30LOG", "T30 kernel log", "T30 command line"};      // no serial number of the tablet
  if (kind == 1 && !which) d.all(18, 1, 0, 2, 0xef, 2, 1, 64, 0x09, 0x12, 0x01, 0x00, 0x30, 0x01, 1, 2, 3, 1);      // pid.codes' number for private tests
  else if (kind == 6 && !which) d.all(10, 6, 0, 2, 0xef, 2, 1, 64, 1, 0);
  else if ((kind == 2 || kind == 7) && !which) {
    const unsigned size = (high == (kind == 2)) ? 512 : 64;
    d.all(9, kind, 9 + 66 * ports, 0, 2 * ports, 1, 0, 0xc0, 50);      // self-powered
    for (unsigned p = 0; p < ports; p++) {
    d.all(8, 11, 2 * p, 2, 2, 2, 1, 4 + p);                           // these two interfaces belong together
    d.all(9, 4, 2 * p, 0, 1, 2, 2, 1, 4 + p);                               // communications interface, ACM
    d.all(5, 0x24, 0, 0x10, 1, 5, 0x24, 1, 0, 2 * p + 1, 4, 0x24, 2, 2, 5, 0x24, 6, 2 * p, 2 * p + 1);
    d.all(7, 5, 0x80 | notify(p), 3, 16, 0, high == (kind == 2) ? 9 : 32);
    d.all(9, 4, 2 * p + 1, 0, 2, 10, 0, 0, 4 + p);                                // data interface
    d.all(7, 5, bulk(p)); d.b(2); d.w(size); d.b(0);
    d.all(7, 5, 0x80 | bulk(p)); d.b(2); d.w(size); d.b(0);
    }
  } else if (kind == 3 && !which) d.all(4, 3, 9, 4);
  else if (kind == 3 && which < sizeof(text) / sizeof(text[0])) { d.w(0x300); for (const char *s = text[which]; *s; s++) d.w(static_cast<uint8_t>(*s)); out[0] = static_cast<uint8_t>(d.n); }
  return d.n;
}

// Hal: rd8 rd16 rd32 wr8 wr16 wr32 (address, value), note(format, ...), next(port, buffer, most) -> bytes to send, room(port) -> may 512 bytes come, received(port, buffer, bytes), opened(port, bool)
template <class Hal> class Gadget {
public:
  struct { uint32_t resets, setups, stalls, sent, got, suspends; } count = {};
  bool configured = false, high = false;
  bool open(unsigned port) const { return ports[port].open; }

  Gadget(Hal &hal, unsigned portCount) : h(hal), n(portCount < kPorts ? portCount : kPorts) {}

  void begin()      // controller reset and clocked; nothing connected yet
  {
    h.wr8(POWER, 0); h.wr8(DEVCTL, 0); h.wr8(TESTMODE, 0);
    clearInterrupts();
    h.wr16(INTRTXE, 1 | 1 << bulk(0) | 1 << bulk(1)); h.wr16(INTRRXE, 1 << bulk(0) | 1 << bulk(1)); h.wr8(INTRUSBE, kReset | kSuspend | kResume);
    forget();
    h.wr8(POWER, HSENAB | SOFTCONN);
  }
  void end() { h.wr8(POWER, 0); forget(); }

  bool poll()       // true: something happened, so come back at once
  {
    const uint8_t usb = h.rd8(INTRUSB); if (usb) h.wr8(INTRUSB, usb);
    const uint16_t tx = h.rd16(INTRTX); if (tx) h.wr16(INTRTX, tx);
    const uint16_t rx = h.rd16(INTRRX); if (rx) h.wr16(INTRRX, rx);
    if (usb & kReset) {
      count.resets++; forget(); high = h.rd8(POWER) & HSMODE;
      if (count.resets < 6) h.note("bus reset, %s speed", high ? "high" : "full");
    }
    if (usb & kSuspend) { count.suspends++; for (unsigned p = 0; p < n; p++) setOpen(p, false); }      // also the cable pulled
    bool busy = usb || tx || rx;
    busy |= control(tx & 1);
    if (configured) for (unsigned p = 0; p < n; p++) { busy |= receive(p); if (ports[p].open) busy |= send(p); }
    return busy;
  }

private:
  Hal &h; const unsigned n;
  struct Port { bool open = false, haltIn = false, haltOut = false, lastFull = false; uint8_t line[7] = {0, 0xc2, 1, 0, 0, 0, 8}; } ports[kPorts];
  enum { kIdle, kIn, kOut, kStatus } stage = kIdle;
  uint8_t reply[256], newAddress = 0, outRequest = 0, outPort = 0;
  unsigned replyBytes = 0, replyAt = 0;
  bool endWithEmpty = false, addressWaits = false;
  uint8_t packet[512];

  void clearInterrupts() { h.wr16(INTRTX, 0xffff); h.wr16(INTRRX, 0xffff); h.wr8(INTRUSB, 0xef); }
  void setOpen(unsigned p, bool now) { if (ports[p].open != now) { ports[p].open = now; h.opened(p, now); } if (!now) ports[p].lastFull = false; }
  void forget() { stage = kIdle; addressWaits = false; for (unsigned p = 0; p < n; p++) { setOpen(p, false); ports[p].haltIn = ports[p].haltOut = false; } configured = false; h.wr8(FADDR, 0); }
  void fifoOut(unsigned ep, const uint8_t *p, unsigned n)
  {
    const uint32_t at = FIFO_ + 4 * ep;
    for (; n >= 4; p += 4, n -= 4) h.wr32(at, p[0] | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 | static_cast<uint32_t>(p[3]) << 24);
    while (n--) h.wr8(at, *p++);
  }
  void fifoIn(unsigned ep, uint8_t *p, unsigned n)
  {
    const uint32_t at = FIFO_ + 4 * ep;
    for (; n >= 4; p += 4, n -= 4) { const uint32_t v = h.rd32(at); for (unsigned i = 0; i < 4; i++) p[i] = static_cast<uint8_t>(v >> 8 * i); }
    while (n--) *p++ = h.rd8(at);
  }

  void configure(bool on)
  {
    for (unsigned p = 0; p < n; p++) { setOpen(p, false); ports[p].haltIn = ports[p].haltOut = false; }
    configured = on;
    if (!on) return;
    // FIFO_ memory in units of 8 bytes: endpoint 0 has the first 64 bytes; sizes are 8 << code
    for (unsigned p = 0; p < n; p++) {
    const unsigned at = 8 + 130 * p;
    h.wr8(INDEX, notify(p)); h.wr8(TXFIFOSZ, 1); h.wr16(TXFIFOADD, at); h.wr16(TXMAXP, 16); h.wr16(TXCSR, TX_MODE | TX_CLRTOG);
    h.wr8(INDEX, bulk(p));
    h.wr8(TXFIFOSZ, 6); h.wr16(TXFIFOADD, at + 2); h.wr8(RXFIFOSZ, 6); h.wr16(RXFIFOADD, at + 66);
    h.wr16(TXMAXP, high ? 512 : 64); h.wr16(RXMAXP, high ? 512 : 64);
    h.wr16(TXCSR, TX_MODE | TX_CLRTOG | TX_FLUSH); h.wr16(TXCSR, TX_MODE); h.wr16(RXCSR, RX_CLRTOG | RX_FLUSH); h.wr16(RXCSR, 0);
    }
  }

  bool control(bool interrupt)
  {
    h.wr8(INDEX, 0);
    uint16_t csr = h.rd16(TXCSR); bool busy = false;
    if (csr & SENTSTALL) { h.wr16(TXCSR, csr & ~SENTSTALL); stage = kIdle; busy = true; csr = h.rd16(TXCSR); }
    if (csr & SETUPEND) { h.wr16(TXCSR, SERVEDEND); stage = kIdle; busy = true; csr = h.rd16(TXCSR); }
    if (addressWaits && interrupt) { h.wr8(FADDR, newAddress); addressWaits = false; }      // the status stage is over
    if (stage == kIn && !(csr & TXREADY)) { sendReply(); return true; }
    if (!(csr & RXREADY)) return busy;
    const unsigned bytes = h.rd8(COUNT);
    if (stage == kOut) {
      uint8_t data[64]; const unsigned take = bytes < 64 ? bytes : 64;
      fifoIn(0, data, take);
      if (outRequest == 0x20 && take >= 7) for (unsigned i = 0; i < 7; i++) ports[outPort].line[i] = data[i];
      h.wr16(TXCSR, SERVEDRX | DATAEND); stage = kIdle;
      return true;
    }
    if (bytes != 8) { h.wr16(TXCSR, SERVEDRX | (bytes ? FLUSH0 : 0)); return true; }
    uint8_t u[8]; fifoIn(0, u, 8); count.setups++;
    const int r = request(u); const unsigned length = u[6] | u[7] << 8;
    if (count.setups <= 40) h.note("request %02x %02x %04x %04x %u -> %d", u[0], u[1], u[2] | u[3] << 8, u[4] | u[5] << 8, length, r);
    if (r < 0) { count.stalls++; h.wr16(TXCSR, SERVEDRX | SENDSTALL); }
    else if (u[0] & 0x80) {
      h.wr16(TXCSR, SERVEDRX); replyBytes = static_cast<unsigned>(r) < length ? static_cast<unsigned>(r) : length; replyAt = 0;
      endWithEmpty = replyBytes < length && replyBytes % 64 == 0; stage = kIn; sendReply();
    } else if (length) { h.wr16(TXCSR, SERVEDRX); stage = kOut; }
    else { h.wr16(INTRTX, 1); h.wr16(TXCSR, SERVEDRX | DATAEND); }      // forget the request's own interrupt: the next one is the end of the status stage
    return true;
  }

  void sendReply()
  {
    const unsigned left = replyBytes - replyAt, bytes = left < 64 ? left : 64;
    fifoOut(0, reply + replyAt, bytes); replyAt += bytes;
    const bool last = replyAt == replyBytes && !(endWithEmpty && bytes == 64);
    h.wr16(TXCSR, TXREADY | (last ? DATAEND : 0));
    if (last) stage = kIdle;
  }

  // -1: refuse. Otherwise the bytes of the reply (0 for requests without one)
  int request(const uint8_t *u)
  {
    const unsigned kind = u[0], value = u[2] | u[3] << 8, index = u[4] | u[5] << 8, length = u[6] | u[7] << 8;
    if ((kind & 0x60) == 0x20) {      // the serial port's
      if (index >= 2 * n) return -1;
      const unsigned p = index / 2;
      if (u[1] == 0x20 && kind == 0x21 && length >= 7 && length <= 64) { outRequest = 0x20; outPort = static_cast<uint8_t>(p); return 0; }
      if (u[1] == 0x21 && kind == 0xa1) { for (unsigned i = 0; i < 7; i++) reply[i] = ports[p].line[i]; return 7; }
      if (u[1] == 0x22 && kind == 0x21 && !length) { if (configured) setOpen(p, value & 1); return 0; }
      return u[1] == 0x23 && kind == 0x21 && !length ? 0 : -1;
    }
    if (kind & 0x60) return -1;
    const unsigned ep = index & 0x7f, port = ep ? (ep - 1) / 2 : 0; const bool in = index & 0x80;
    if ((kind & 0x1f) == 2 && ep > 2 * n) return -1;
    bool *halt = (kind & 0x1f) == 2 && configured && ep && ep == bulk(port) ? in ? &ports[port].haltIn : &ports[port].haltOut : nullptr;
    switch (u[1]) {
    case 0: if (!(kind & 0x80)) return -1; reply[0] = (kind & 0x1f) == 0 ? 1 : halt && *halt; reply[1] = 0; return 2;
    case 1: case 3:
      if (kind & 0x80 || length) return -1;
      if ((kind & 0x1f) == 0) return value == 1 ? 0 : -1;
      if ((kind & 0x1f) != 2 || value) return -1;
      if (halt) {
        *halt = u[1] == 3; h.wr8(INDEX, ep);
        if (in) h.wr16(TXCSR, *halt ? TX_MODE | TX_SENDSTALL : TX_MODE | TX_CLRTOG); else h.wr16(RXCSR, *halt ? RX_SENDSTALL : RX_CLRTOG);
        h.wr8(INDEX, 0);
      }
      return 0;
    case 5: if (kind || length || value > 127) return -1; newAddress = static_cast<uint8_t>(value); addressWaits = true; return 0;
    case 6: { if (kind != 0x80) return -1; const unsigned size = descriptor(reply, value >> 8, value & 0xff, high, n); return size ? static_cast<int>(size) : -1; }
    case 8: if (kind != 0x80) return -1; reply[0] = configured; return 1;
    case 9: if (kind || length || value > 1) return -1; configure(value); h.wr8(INDEX, 0); h.note("%s by the Mac", value ? "configured" : "released"); return 0;
    case 10: if (kind != 0x81 || index >= 2 * n || !configured) return -1; reply[0] = 0; return 1;
    case 11: return kind == 1 && index < 2 * n && !value && configured ? 0 : -1;
    default: return -1;
    }
  }

  bool receive(unsigned p)
  {
    h.wr8(INDEX, bulk(p));
    const uint16_t csr = h.rd16(RXCSR);
    if (ports[p].haltOut || !(csr & RX_READY) || !h.room(p)) return false;      // no room: the packet stays in the chip and the Mac waits
    unsigned bytes = h.rd16(COUNT); if (bytes > 512) bytes = 512;
    fifoIn(bulk(p), packet, bytes); h.wr16(RXCSR, 0);
    count.got += bytes; h.received(p, packet, bytes);
    return true;
  }

  bool send(unsigned p)
  {
    h.wr8(INDEX, bulk(p));
    const uint16_t csr = h.rd16(TXCSR);
    if (ports[p].haltIn || csr & TX_READY) return false;
    const unsigned most = high ? 512 : 64, bytes = h.next(p, packet, most);
    if (!bytes && !ports[p].lastFull) return false;      // after a full packet an empty one, so that the Mac passes the text on
    fifoOut(bulk(p), packet, bytes); h.wr16(TXCSR, TX_MODE | TX_READY);
    count.sent += bytes; ports[p].lastFull = bytes == most;
    return true;
  }
};

}  // namespace t30usb
