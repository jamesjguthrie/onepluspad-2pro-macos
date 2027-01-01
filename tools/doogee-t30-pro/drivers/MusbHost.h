// SPDX-License-Identifier: BSD-2-Clause-Patent
// A MUSB controller as USB host for the keyboard case: finds the device at the port, at most one hub with what is plugged into it, and every HID interface.
// Polled, no DMA, no interrupts to the CPUs, one thread, no allocation (the object has about 48 KB: `new`, never on a stack). Portable: tests/pogo-host.cpp has a model.
// NOTHING HERE TOUCHES THE 5 V OR THE USB SWITCH: that is PogoDock.h's.
// Registers: Mentor's MUSB as in Linux 6.12 (musb_regs.h, musb_host.c: read for the facts, no code taken); the order of the start is Android's do_host_work and
// musb_start (musb_hdrc.ko of this tablet); MediaTek has the device addresses at 0x480 + 8 * endpoint, and interrupt bits are cleared by writing 1.
// FULL SPEED ONLY by default (HSENAB off): a hub then never needs split transactions, and a keyboard has no use for more. The third try allows high speed.
// Left out on purpose: suspend, isochronous and bulk pipes, hubs behind hubs, plugging at the hub while it runs (the case is one piece; it is noted and ignored).
#pragma once
#include "MusbGadget.h"
#include "HidReport.h"
#include "DockFake.h"

namespace t30usb {

enum : uint32_t { TXTYPE = 0x1a, TXINTERVAL = 0x1b, RXTYPE = 0x1c, RXINTERVAL = 0x1d, ADDRESSES = 0x480 /* + 8 * endpoint; +0 to send, +4 to receive */ };
constexpr uint8_t SESSION = 1, HOSTMODE = 4, LSDEV = 0x20, FSDEV = 0x40, kBusReset = 8 /* POWER */, kConnect = 0x10, kDisconnect = 0x20, kVbusError = 0x80, kBabble = 4 /* INTRUSB */;
constexpr uint16_t H_STALL = 4, H_SETUP = 8, H_ERROR = 0x10, H_REQUEST = 0x20, H_STATUS = 0x40, H_NOPING = 0x800;      // CSR0 as host
constexpr uint16_t HR_ERROR = 4, HR_NAK = 8, HR_REQUEST = 0x20, HR_STALL = 0x40;                                                    // RXCSR as host
enum class Speed : uint8_t { High = 0x40, Full = 0x80, Low = 0xc0 };

constexpr unsigned kPipes = 7, kDescriptorMost = 2048, kConfigurationMost = 1024;
constexpr int kStalled = -1, kSilent = -2, kFailed = -3, kLeave = -4;      // kLeave: the Hal said so (time is up, the case is off)

struct Device { uint8_t address = 0, packet = 8; Speed speed = Speed::Full; uint16_t vendor = 0, product = 0, release = 0; };
struct Interface {
  Device device; uint8_t number = 0, subclass = 0, protocol = 0, endpoint = 0, interval = 0, country = 0 /* the keyboard's layout, as the device says; 0: it does not */; uint16_t packet = 0, descriptorBytes = 0;
  bool boot = false;                    // its own descriptor could not be used: the standard keyboard or mouse one stands here
  uint8_t descriptor[kDescriptorMost]; Descriptor report;
};

// The formats every boot keyboard and boot mouse has (HID 1.11, appendix B)
inline constexpr uint8_t kBootKeyboard[] = {0x05, 1, 0x09, 6, 0xa1, 1, 0x05, 7, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 8, 0x81, 2, 0x95, 1, 0x75, 8, 0x81, 1, 0x95, 5, 0x75, 1, 0x05, 8, 0x19, 1, 0x29, 5, 0x91, 2,
  0x95, 1, 0x75, 3, 0x91, 1, 0x95, 6, 0x75, 8, 0x15, 0, 0x26, 0xff, 0, 0x05, 7, 0x19, 0, 0x2a, 0xff, 0, 0x81, 0, 0xc0};
inline constexpr uint8_t kBootMouse[] = {0x05, 1, 0x09, 2, 0xa1, 1, 0x09, 1, 0xa1, 0, 0x05, 9, 0x19, 1, 0x29, 3, 0x15, 0, 0x25, 1, 0x95, 3, 0x75, 1, 0x81, 2, 0x95, 1, 0x75, 5, 0x81, 1,
  0x05, 1, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7f, 0x75, 8, 0x95, 2, 0x81, 6, 0xc0, 0xc0};

// Hal: rd8 rd16 rd32 wr8 wr16 wr32, note(format, ...) as for Gadget; now() -> us; pause(us) -> false: leave at once; phy(bool host): the PHY's register 0x36c, false: idle; phyWord(): reads it;
// restart(): the controller's reset (T30Usb::ready() without the PHY); attach(pipe, interface), report(pipe, bytes, n) with whole reports, detach(pipe)
template <class Hal> class Host {
public:
  struct { uint32_t reports, stalls, errors, strays; } count = {};
  const char *why = "";      // what the last failure was
  unsigned pipes() const { return used; }
  const Interface &interface(unsigned i) const { return pipe[i].face; }
  explicit Host(Hal &hal) : h(hal) {}

  // Everything from the controller's switch to host up to the reports: the number of HID interfaces, or below 0. At most about 8 s if the Hal lets it
  int start()
  {
    int r = kFailed;
    for (unsigned attempt = 0; attempt < 3 && r <= 0 && r != kLeave; attempt++) {
      if (attempt) { h.note("host: try %u failed: %s", attempt, why); stop(); if (!h.pause(100000)) return give("told to leave", kLeave); }
      wakeUp(attempt == 2);
      r = connect(); if (r < 0) continue;
      r = enumerate(root, 0);
      if (r > 0 || r == kLeave) break;
      if (!r) give("no HID interface", 0);
    }
    if (r > 0) listen();
    return r;
  }

  // Without a device, for the emulator and the tests: the made-up case's interfaces stand there as if start() had found them
  int pretend()
  {
    used = 0;
    for (const FakeFace &c : kFakeCase) {
      Pipe &q = pipe[used]; Interface &f = q.face; f.boot = false; f.country = 0; f.device.address = 1; f.device.speed = Speed::Low; f.device.vendor = 0x258a; f.device.product = 0x1e; f.device.release = 1;
      f.number = static_cast<uint8_t>(used); f.subclass = 1; f.protocol = c.protocol; f.endpoint = static_cast<uint8_t>(used + 1); f.interval = 10; f.packet = 8; f.descriptorBytes = c.bytes;
      for (unsigned i = 0; i < c.bytes; i++) f.descriptor[i] = c.descriptor[i];
      if (f.report.read(f.descriptor, c.bytes)) return kFailed;
      q.told = true; h.attach(used++, f);
    }
    return static_cast<int>(used);
  }

  // Once a millisecond. false: the device is gone or does not answer any more: stop()
  bool poll()
  {
    const uint8_t usb = h.rd8(INTRUSB); if (usb) h.wr8(INTRUSB, usb);
    const uint16_t rx = h.rd16(INTRRX); if (rx) h.wr16(INTRRX, rx);
    if (usb & kDisconnect) return give("disconnected", false);
    if (usb & kVbusError) return give("the controller reports a VBUS error", false);
    if (usb & kBabble) return give("babble", false);
    for (unsigned i = 0; i < used; i++) if (!receive(i)) return false;
    return true;
  }

  // Lets go of everything and ends the session. The switch and the 5 V are the caller's
  void stop()
  {
    for (unsigned i = 0; i < used; i++) if (pipe[i].told) { pipe[i].told = false; h.detach(i); }
    for (unsigned e = 1; e <= kPipes; e++) { h.wr8(INDEX, e); h.wr16(RXCSR, RX_READY); if (h.rd16(RXCSR) & RX_READY) h.wr16(RXCSR, RX_READY | RX_FLUSH); h.wr16(RXCSR, 0); }      // first no more requests (writing 1 leaves RX_READY as it is), then what still came
    h.wr8(INDEX, 0); used = 0; addresses = 0;
    h.wr8(POWER, 0); h.wr8(DEVCTL, h.rd8(DEVCTL) & ~SESSION); h.phy(false);
  }

  // SET_REPORT and GET_REPORT, `p` with the report's number if it has one. From the thread of poll() only
  int setReport(unsigned i, Kind kind, const uint8_t *p, unsigned n)
  {
    if (i >= used || !n || n > sizeof(small)) return kFailed;
    for (unsigned k = 0; k < n; k++) small[k] = p[k];
    const Interface &f = pipe[i].face; return control(f.device, 0x21, 9, reportCode(kind) << 8 | (f.report.numbered ? p[0] : 0), f.number, small, n);
  }
  int getReport(unsigned i, Kind kind, uint8_t id, uint8_t *p, unsigned most)
  {
    if (i >= used) return kFailed;
    const Interface &f = pipe[i].face; const unsigned n = f.report.bytes(id, kind); if (!n || n > most) return kFailed;
    return control(f.device, 0xa1, 1, reportCode(kind) << 8 | id, f.number, p, n);
  }
  // A Windows precision touchpad speaks as a mouse until its input mode is 3 ("touchpad"); 0 is the mouse again. Only on command
  int fingers(unsigned i, bool on)
  {
    if (i >= used) return kFailed;
    const Descriptor &d = pipe[i].face.report; const Field *m = d.find(Kind::Feature, kInputMode); if (!m) return kFailed;
    uint8_t b[64] = {}; const unsigned n = d.bytes(m->id, Kind::Feature); if (!n || n > sizeof(b)) return kFailed;
    const int got = getReport(i, Kind::Feature, m->id, b, sizeof(b)); if (got == kLeave) return got; if (got != static_cast<int>(n)) for (uint8_t &x : b) x = 0;
    if (d.numbered) b[0] = m->id;
    for (unsigned k = 0; k < m->size; k++) { uint8_t &x = b[d.numbered + (m->bit + k) / 8]; const uint8_t one = static_cast<uint8_t>(1u << (m->bit + k) % 8); x = static_cast<uint8_t>(on && k < 2 ? x | one : x & ~one); }
    return setReport(i, Kind::Feature, b, n);
  }

private:
  Hal &h;
  struct Pipe { Interface face; uint8_t part[kReportMost + 1]; uint32_t got = 0; uint8_t stalls = 0, errors = 0; bool told = false; } pipe[kPipes];
  unsigned used = 0; uint8_t addresses = 0; Device root;
  uint8_t configuration[kConfigurationMost], small[64], packet[512];

  template <class T> T give(const char *reason, T r) { why = reason; return r; }
  static unsigned reportCode(Kind k) { return 1 + static_cast<unsigned>(k); }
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

  void wakeUp(bool high)
  {
    h.wr8(DEVCTL, h.rd8(DEVCTL) & ~SESSION); h.phy(false); h.pause(5000);
    h.wr8(DEVCTL, h.rd8(DEVCTL) | SESSION); h.phy(true); h.restart();
    h.wr8(TESTMODE, 0); h.wr8(FADDR, 0);
    h.wr16(INTRTX, 0xffff); h.wr16(INTRRX, 0xffff); h.wr8(INTRUSB, 0xff);
    h.wr16(INTRTXE, 1); h.wr16(INTRRXE, 0xfe); h.wr8(INTRUSBE, 0xf7);
    h.wr8(POWER, high ? HSENAB : 0);
    if (!(h.rd8(DEVCTL) & SESSION)) h.wr8(DEVCTL, h.rd8(DEVCTL) | SESSION);      // in case the reset ended it
  }

  int connect()
  {
    unsigned there = 0; uint8_t control = 0;
    for (const uint64_t until = h.now() + 2000000; there < 100;) {      // 100 ms without a break
      if (!h.pause(1000)) return give("told to leave", kLeave);
      const uint8_t usb = h.rd8(INTRUSB); if (usb) h.wr8(INTRUSB, usb);
      if (usb & kVbusError) return give("the controller reports a VBUS error", kFailed);
      control = h.rd8(DEVCTL);      // the two speed bits mean a device only while the controller is host
      there = !(usb & kDisconnect) && control & HOSTMODE && control & (FSDEV | LSDEV) ? there + 1 : 0;
      if (!there && h.now() > until) {
        h.note("host: nothing connected: device control %#x, power %#x, PHY 0x36c %#x", control, h.rd8(POWER), h.phyWord());
        return give(control & HOSTMODE ? "nothing connected" : "the controller is not in host mode", kSilent);
      }
    }
    const uint8_t power = h.rd8(POWER) & 0xf0;
    h.wr8(POWER, power | kBusReset); const bool stay = h.pause(50000); h.wr8(POWER, power);      // always ended, also when told to leave
    if (!stay || !h.pause(20000)) return give("told to leave", kLeave);
    root = Device(); root.speed = h.rd8(POWER) & HSMODE ? Speed::High : h.rd8(DEVCTL) & LSDEV ? Speed::Low : Speed::Full;
    h.wr8(INTRUSB, 0xff & ~kDisconnect);
    h.note("host: a %s speed device is there (device control %#x)", root.speed == Speed::High ? "high" : root.speed == Speed::Low ? "low" : "full", h.rd8(DEVCTL));
    return 1;
  }

  // One request on endpoint 0: the bytes that came or went, or below 0
  int control(const Device &d, unsigned kind, unsigned what, unsigned value, unsigned index, uint8_t *data, unsigned length)
  {
    const uint8_t setup[8] = {static_cast<uint8_t>(kind), static_cast<uint8_t>(what), static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(index), static_cast<uint8_t>(index >> 8), static_cast<uint8_t>(length), static_cast<uint8_t>(length >> 8)};
    unsigned at = 0; int r;
    h.wr8(INDEX, 0); if (h.rd16(TXCSR) & (RXREADY | TXREADY)) h.wr16(TXCSR, FLUSH0);
    h.wr16(TXCSR, 0); h.wr8(TXTYPE, static_cast<uint8_t>(d.speed)); h.wr8(TXINTERVAL, 0); h.wr8(ADDRESSES, d.address); h.wr8(ADDRESSES + 2, 0); h.wr8(ADDRESSES + 3, 0);
    fifoOut(0, setup, 8);
    if ((r = stage(H_SETUP | TXREADY, false)) < 0) return r;
    if (kind & 0x80) while (at < length) {
      if ((r = stage(H_REQUEST, true)) < 0) return r;
      unsigned n = h.rd8(COUNT) & 0x7f, take = n < length - at ? n : length - at;
      fifoIn(0, data + at, take); at += take;
      const bool more = n > take; h.wr16(TXCSR, more ? FLUSH0 : 0);
      if (more) return give("more data than asked for", kFailed);
      if (n < d.packet) break;
    } else while (at < length) {
      const unsigned n = length - at < d.packet ? length - at : d.packet;
      fifoOut(0, data + at, n); if ((r = stage(TXREADY, false)) < 0) return r;
      at += n;
    }
    const bool in = !(kind & 0x80) || !length;      // the status goes the other way round
    if ((r = stage(in ? H_STATUS | H_REQUEST | H_NOPING : H_STATUS | TXREADY | H_NOPING, in)) < 0) return r;
    h.wr16(TXCSR, 0);
    return static_cast<int>(at);
  }

  int stage(unsigned start, bool in)      // one packet; the whole search has the Hal's time limit
  {
    const uint64_t until = h.now() + 1000000;
    h.wr16(INTRTX, 1); h.wr16(TXCSR, start);
    for (;;) {
      const uint16_t csr = h.rd16(TXCSR); int r = 0;
      if (csr & H_STALL) r = give("a request was refused", kStalled);
      else if (csr & H_ERROR) r = give("no answer to a request", kFailed);
      else if (in ? csr & RXREADY : !(csr & TXREADY)) return 0;
      else if (h.now() > until) r = give("a packet took more than a second", kSilent);
      else if (!h.pause(100)) r = give("told to leave", kLeave);
      if (!r) continue;
      if (csr & (RXREADY | TXREADY)) h.wr16(TXCSR, FLUSH0);      // never write `csr` back: a set TXREADY would send again
      h.wr16(TXCSR, 0);
      return r;
    }
  }

  static unsigned word(const uint8_t *p) { return p[0] | static_cast<unsigned>(p[1]) << 8; }

  // The device just reset, still at address 0: the HID interfaces found with it, or below 0
  int enumerate(Device &d, unsigned depth)
  {
    int r = control(d, 0x80, 6, 0x100, 0, small, 8);
    if (r < 0) return r;
    if (r < 8 || small[1] != 1 || (small[7] != 8 && small[7] != 16 && small[7] != 32 && small[7] != 64)) return give("a wrong device descriptor", kFailed);
    const uint8_t size = small[7];
    if ((r = control(d, 0, 5, static_cast<unsigned>(addresses + 1), 0, nullptr, 0)) < 0) return r;
    d.address = ++addresses; d.packet = size;
    if (!h.pause(10000)) return give("told to leave", kLeave);
    if ((r = control(d, 0x80, 6, 0x100, 0, small, 18)) < 0) return r;
    if (r < 18 || small[1] != 1) return give("a wrong device descriptor", kFailed);
    d.vendor = static_cast<uint16_t>(word(small + 8)); d.product = static_cast<uint16_t>(word(small + 10)); d.release = static_cast<uint16_t>(word(small + 12));
    const uint8_t kind = small[4];
    if ((r = control(d, 0x80, 6, 0x200, 0, small, 9)) < 0) return r;
    const unsigned total = word(small + 2);
    if (r < 9 || small[1] != 2 || total < 9 || total > kConfigurationMost) return give("a wrong configuration descriptor", kFailed);
    if ((r = control(d, 0x80, 6, 0x200, 0, configuration, total)) < 0) return r;
    if (static_cast<unsigned>(r) < total) return give("the configuration descriptor is cut off", kFailed);
    h.note("host: device %u is %04x:%04x release %04x, class %u, %u interfaces, %u mA", d.address, d.vendor, d.product, d.release, kind, configuration[4], configuration[8] * 2u);
    dump("configuration", configuration, total);
    const unsigned first = used; bool hub = false;
    for (unsigned at = 0, alternate = 0, inside = 0; at < total;) {
      const uint8_t *p = configuration + at; const unsigned n = p[0];
      if (n < 2 || n > total - at) return giveUp(first, "a wrong length in the configuration");
      if (p[1] == 4) {
        inside = 0; if (n < 9) return giveUp(first, "a short interface descriptor");
        alternate = p[3]; if (!alternate && p[5] == 9) hub = true;
        if (!alternate && p[5] == 3) {
          if (used == kPipes) h.note("host: more than %u HID interfaces: interface %u left out", kPipes, p[2]);
          else { Pipe &q = pipe[used]; q.got = 0; q.stalls = q.errors = 0; q.told = false; Interface &f = q.face; f.device = d; f.number = p[2]; f.subclass = p[6]; f.protocol = p[7]; f.endpoint = f.country = 0; f.packet = f.descriptorBytes = 0; f.boot = false; used++; inside = 1; }
        }
      } else if (inside && p[1] == 0x21 && n >= 9 && p[6] == 0x22) { pipe[used - 1].face.descriptorBytes = static_cast<uint16_t>(word(p + 7)); pipe[used - 1].face.country = p[4]; }
      else if (inside && p[1] == 5 && n >= 7 && p[2] & 0x80 && (p[3] & 3) == 3 && !pipe[used - 1].face.endpoint) {
        Interface &f = pipe[used - 1].face; f.endpoint = p[2] & 15; f.packet = static_cast<uint16_t>(word(p + 4) & 0x7ff); f.interval = p[6];
      }
      at += n;
    }
    if ((r = control(d, 0, 9, configuration[5], 0, nullptr, 0)) < 0) { used = first; return r; }
    for (unsigned i = first; i < used;) {
      r = prepare(pipe[i].face); if (r == kLeave) { used = first; return r; }
      if (r < 0) { h.note("host: interface %u left out: %s", pipe[i].face.number, why); used--; for (unsigned k = i; k < used; k++) pipe[k].face = pipe[k + 1].face; } else i++;
    }
    if (hub) { if (depth) h.note("host: a hub behind a hub: left out"); else if ((r = ports(d)) < 0) { used = first; return r; } }
    return static_cast<int>(used - first);
  }
  int giveUp(unsigned first, const char *reason) { used = first; return give(reason, kFailed); }

  int prepare(Interface &f)
  {
    if (!f.endpoint || !f.packet || f.packet > (f.device.speed == Speed::High ? 512 : 64)) return give("no usable interrupt endpoint", kFailed);
    int r = control(f.device, 0x21, 10, 0, f.number, nullptr, 0); if (r == kLeave) return r;      // SET_IDLE: only changes; may be refused
    const char *wrong = f.descriptorBytes ? "it is longer than 2048 bytes" : "it has no length";
    if (f.descriptorBytes && f.descriptorBytes <= kDescriptorMost) {
      if (f.subclass == 1 && (r = control(f.device, 0x21, 11, 1, f.number, nullptr, 0)) == kLeave) return r;      // the report protocol, not the boot one
      r = control(f.device, 0x81, 6, 0x2200, f.number, f.descriptor, f.descriptorBytes); if (r == kLeave) return r;
      wrong = r == f.descriptorBytes ? f.report.read(f.descriptor, f.descriptorBytes) : "it can not be read";
      if (r > 0) dump("report descriptor", f.descriptor, static_cast<unsigned>(r));
    }
    if (wrong) {
      h.note("host: interface %u, report descriptor of %u bytes: %s", f.number, f.descriptorBytes, wrong);
      if (f.subclass != 1 || (f.protocol != 1 && f.protocol != 2)) return give("no usable report descriptor", kFailed);
      if ((r = control(f.device, 0x21, 11, 0, f.number, nullptr, 0)) < 0) return r;
      const uint8_t *b = f.protocol == 1 ? kBootKeyboard : kBootMouse; f.descriptorBytes = f.protocol == 1 ? sizeof(kBootKeyboard) : sizeof(kBootMouse); f.boot = true;
      for (unsigned i = 0; i < f.descriptorBytes; i++) f.descriptor[i] = b[i];
      f.report.read(f.descriptor, f.descriptorBytes);
    }
    const Descriptor &d = f.report;
    for (unsigned i = 0; i < kLimits; i++) if (d.limits >> i & 1) h.note("host: interface %u, a limit of ours: %s", f.number, limitText(i));
    h.note("host: interface %u, endpoint %u, %u bytes every %u:%s%s%s%s%s", f.number, f.endpoint, f.packet, f.interval, d.has(kKeyboard) || d.has(kKeypad) ? " keyboard" : "", d.has(kMouse) ? " mouse" : "",
           d.has(kTouchpad) ? d.find(Kind::Feature, kInputMode) ? " touchpad with a finger mode" : " touchpad" : "", d.has(kConsumerControl) ? " media keys" : "", f.boot ? " (boot protocol)" : "");
    return 1;
  }

  // What hangs on the hub. A port that fails is left out
  int ports(const Device &hub)
  {
    int r = control(hub, 0xa0, 6, 0x2900, 0, small, 9); if (r < 0) return r;
    if (r < 7 || small[1] != 0x29) return give("a wrong hub descriptor", kFailed);
    if (hub.speed == Speed::High) return give("a high speed hub would need split transactions", kFailed);
    const unsigned most = small[2] < 7 ? small[2] : 7, powerMs = small[5] * 2u;
    h.note("host: a hub with %u ports", small[2]);
    for (unsigned p = 1; p <= most; p++) if ((r = control(hub, 0x23, 3, 8, p, nullptr, 0)) == kLeave) return r;      // port power
    if (!h.pause((powerMs + 100) * 1000)) return give("told to leave", kLeave);
    for (unsigned p = 1; p <= most; p++) {
      r = port(hub, p);
      if (r == kLeave) return r;
      if (r < 0) h.note("host: hub port %u left out: %s", p, why);
    }
    return 0;
  }
  int port(const Device &hub, unsigned p)
  {
    int r = control(hub, 0xa3, 0, 0, p, small, 4); if (r < 0) return r;
    if (r < 4 || !(small[0] & 1)) return 0;      // nothing there
    if ((r = control(hub, 0x23, 3, 4, p, nullptr, 0)) < 0) return r;      // reset
    for (unsigned i = 0;; i++) {
      if (i == 50) return give("its reset does not end", kFailed);
      if (!h.pause(10000)) return give("told to leave", kLeave);
      if ((r = control(hub, 0xa3, 0, 0, p, small, 4)) < 0) return r;
      if (r == 4 && small[2] & 0x10) break;
    }
    if (!(small[0] & 2)) return give("not enabled after its reset", kFailed);
    Device d; d.speed = small[1] & 4 ? Speed::High : small[1] & 2 ? Speed::Low : Speed::Full;
    for (unsigned change = 16; change <= 20; change += 4) if ((r = control(hub, 0x23, 1, change, p, nullptr, 0)) == kLeave) return r;
    if (!h.pause(20000)) return give("told to leave", kLeave);
    r = enumerate(d, 1);
    if (r < 0 && r != kLeave) { const char *reason = why; control(hub, 0x23, 1, 1, p, nullptr, 0); why = reason; }      // off again: two devices must not both listen at address 0
    return r;
  }

  void listen()
  {
    unsigned at = 8;      // FIFO memory in units of 8 bytes, the first 64 bytes are endpoint 0's
    for (unsigned i = 0; i < used; i++) {
      const Interface &f = pipe[i].face; const unsigned e = i + 1; unsigned code = 3; while (8u << code < f.packet) code++;
      h.wr8(INDEX, e); h.wr8(RXFIFOSZ, code); h.wr16(RXFIFOADD, at); at += 1u << code;
      h.wr16(TXCSR, 0);
      h.wr8(ADDRESSES + 8 * e + 4, f.device.address); h.wr8(ADDRESSES + 8 * e + 6, 0); h.wr8(ADDRESSES + 8 * e + 7, 0);
      h.wr8(RXTYPE, static_cast<uint8_t>(f.device.speed) | 0x30 | f.endpoint); h.wr8(RXINTERVAL, f.interval ? f.interval : 1); h.wr16(RXMAXP, f.packet);
      if (h.rd16(RXCSR) & RX_READY) h.wr16(RXCSR, RX_READY | RX_FLUSH);
      h.wr16(RXCSR, RX_CLRTOG); h.wr16(RXCSR, HR_REQUEST);
      pipe[i].told = true; h.attach(i, f);
    }
    h.wr8(INDEX, 0);
  }

  bool receive(unsigned i)
  {
    Pipe &q = pipe[i]; const unsigned e = i + 1;
    h.wr8(INDEX, e);
    const uint16_t csr = h.rd16(RXCSR);
    if (csr & HR_STALL) {
      count.stalls++; q.got = 0; if (++q.stalls > 3) return give("an endpoint refuses again and again", false);
      h.wr16(RXCSR, 0);
      if (control(q.face.device, 2, 1, 0, 0x80u | q.face.endpoint, nullptr, 0) < 0) return false;
      h.wr8(INDEX, e); h.wr16(RXCSR, RX_CLRTOG); h.wr16(RXCSR, HR_REQUEST);
      return true;
    }
    if (csr & HR_ERROR) {      // the controller has tried three times
      count.errors++; q.got = 0; if (++q.errors > 3) return give("an endpoint does not answer any more", false);
      h.wr16(RXCSR, 0); h.wr16(RXCSR, HR_REQUEST);
      return true;
    }
    if (!(csr & RX_READY)) return true;
    unsigned n = h.rd16(COUNT) & 0x7ff; const bool tooLong = n > q.face.packet || n > sizeof(packet);
    if (tooLong) h.wr16(RXCSR, RX_READY | RX_FLUSH); else fifoIn(e, packet, n);
    h.wr16(RXCSR, 0); h.wr16(RXCSR, HR_REQUEST);
    if (tooLong) { count.strays++; q.got = 0; return true; }
    q.stalls = q.errors = 0;
    // A report longer than a packet comes in several; a short packet, or its full length, ends it. One that is longer than `part` is counted to its end and then dropped
    for (unsigned k = 0; k < n; k++, q.got++) if (q.got < sizeof(q.part)) q.part[q.got] = packet[k];
    const Descriptor &d = q.face.report; const unsigned want = q.got ? d.bytes(d.numbered ? q.part[0] : 0, Kind::Input) : 0;
    if (n == q.face.packet && q.got < want) return true;
    if (q.got && want && q.got <= sizeof(q.part)) { count.reports++; h.report(i, q.part, q.got); } else if (q.got) count.strays++;
    q.got = 0;
    return true;
  }

  // For the log: this is what the first trial is for
  void dump(const char *what, const uint8_t *p, unsigned n)
  {
    char line[3 * 24 + 1];
    for (unsigned at = 0; at < n; at += 24) {
      unsigned k = 0; for (unsigned i = at; i < n && i < at + 24; i++) { line[k++] = "0123456789abcdef"[p[i] >> 4]; line[k++] = "0123456789abcdef"[p[i] & 15]; line[k++] = ' '; }
      line[k] = 0; h.note("host: %s +%u: %s", what, at, line);
    }
  }
};

}  // namespace t30usb
