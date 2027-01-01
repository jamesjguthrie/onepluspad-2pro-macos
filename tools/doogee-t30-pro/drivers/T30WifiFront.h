// SPDX-License-Identifier: BSD-2-Clause-Patent
// The sixteen functions that upstream's Wi-Fi front end (wifi80211/) asks of a radio driver, answered from T30WifiMenu.h and T30WifiGlue.h. Included once, by T30WifiGlue.h.
// None of them waits for the driver's lock: the front end calls them with its own locks held, and the driver calls the front end's link() with its lock held.
#ifndef T30_WIFI_FRONT_H
#define T30_WIFI_FRONT_H

namespace t30glue {
struct Front { sm8750_wifi_net_client client; bool there; int users; };          // client: written while nobody uses it
static Front front;
// Whoever calls into the interface holds one of these: when its start fails half way it takes itself away (and macOS starts T30WifiNet instead), and must not be called then.
struct FrontUse {
  bool good;
  FrontUse() { __atomic_fetch_add(&front.users, 1, __ATOMIC_SEQ_CST); good = __atomic_load_n(&front.there, __ATOMIC_SEQ_CST); }
  ~FrontUse() { __atomic_fetch_sub(&front.users, 1, __ATOMIC_SEQ_CST); }
  FrontUse(const FrontUse &) = delete;
};
static uint8_t frontOwn[6];                                                      // the address of the interface, for the link call; written before the interface exists
}

extern "C" {
// Only one client. Once its start is over it stays as long as macOS runs.
int sm8750_wifi_net_attach_queue(const struct sm8750_wifi_net_client *c, sm8750_wifi_queue_handler)
{
  using namespace t30glue;
  if (!c || c->version != SM8750_WIFI_NET_VERSION || !c->input || !c->flush || !c->link) return EINVAL;
  if (__atomic_load_n(&front.there, __ATOMIC_SEQ_CST)) return EBUSY;
  front.client = *c;
  __atomic_store_n(&front.there, true, __ATOMIC_SEQ_CST);
  return 0;
}
void sm8750_wifi_net_detach(void *ctx)
{
  using namespace t30glue;
  if (!__atomic_load_n(&front.there, __ATOMIC_SEQ_CST) || front.client.ctx != ctx) return;
  __atomic_store_n(&front.there, false, __ATOMIC_SEQ_CST);
  while (__atomic_load_n(&front.users, __ATOMIC_SEQ_CST)) IOSleep(1);
}
int sm8750_wifi_net_send_mbuf(void *, struct __mbuf *m, uint32_t, int, uint32_t) { return int(t30glue::queueFrame(m)); }

int sm8750_wifi_assoc_snapshot(struct sm8750_wifi_assoc_snapshot *o) { if (!o) return EINVAL; t30glue::menu.snapshot(*o); return 0; }
int sm8750_wifi_assoc_radio_usable(void) { return t30glue::menu.radioUsable(); }
int sm8750_wifi_user_control(uint32_t what) { return t30glue::menu.control(what); }
int sm8750_wifi_net_menu_join_profile(const struct sm8750_wifi_profile *p) { return p ? t30glue::menu.join(*p) : EINVAL; }
void t30_wifi_scan_list(sm8750wifi::a80211::ScanSnapshot *to) { t30glue::menu.copyList(*to); }
void t30_wifi_adopted(void) { t30glue::menu.isAdopted(); }

// The firmware has the limits for the United Kingdom, always (T30WlanStation.h): no other country is taken.
int sm8750_wifi_country(char *alpha2, uint32_t *generation) { if (alpha2) { alpha2[0] = 'G'; alpha2[1] = 'B'; alpha2[2] = 0; } if (generation) *generation = 1; return 0; }
int sm8750_wifi_set_country(const char *c) { return c && c[0] == 'G' && c[1] == 'B' ? 0 : EINVAL; }
int sm8750_wifi_reg_channels(struct sm8750_wifi_reg_channels *o)
{
  if (!o) return EINVAL;
  memset(o, 0, sizeof(*o)); o->version = SM8750_WIFI_REG_CHANNELS_VERSION; o->generation = 1;
  for (uint16_t f : sm8750wifi::a80211::kChannelFreqs) { auto &x = o->channels[o->count++]; x.frequency = f; x.max_bw_mhz = 20; }      // the 22 of Station::mayUse(); the test compares them
  return 0;
}
int t30_wifi_scan(uint32_t channels, uint32_t names, uint32_t *serial) { return !serial ? EINVAL : t30glue::menu.scan(*serial, channels, names != 0); }      // channels: bits, 0 all
// The names asked for are not used: this driver listens and sends no question with a name in it, so a network that hides its name is not found.
int sm8750_wifi_scan(const uint8_t (*)[32], const uint8_t *, uint32_t count, uint32_t *serial) { return !serial || count > sm8750wifi::kScanNamesMax ? EINVAL : t30glue::menu.scan(*serial); }
uint32_t sm8750_wifi_scan_done(int *how, uint32_t *published) { return t30glue::menu.scansDone(how, published); }

// Enterprise networks and AirDrop's second interface: not there.
void sm8750_wifi_enterprise_observe(uint32_t, uint64_t) {}
int sm8750_wifi_enterprise_set_pmk(uint32_t, uint64_t, const uint8_t *, uint32_t) { return ENOTSUP; }
int sm8750_wifi_airlink_available(void) { return 0; }
int sm8750_wifi_airlink_request_create(const uint8_t[6], uint32_t) { return ENOTSUP; }
}

namespace t30glue {
// A network as the station heard it, in the form of Apple's list.
static void bssOf(const t30wlan::Network &w, sm8750wifi::a80211::Bss &b)
{
  b = {};
  memcpy(b.bssid, w.bssid, 6); b.ssidLength = w.ssidLength <= 32 ? w.ssidLength : 32; memcpy(b.ssid, w.ssid, b.ssidLength); b.hidden = !w.ssidLength;
  b.channel = w.channel; b.freq = w.channel <= 14 ? 2407u + 5u * w.channel : 5000u + 5u * w.channel; b.rssi = w.signal; b.capability = w.capability; b.beaconInterval = w.interval;
  b.rateCount = w.rateCount <= sizeof(b.rates) ? w.rateCount : uint8_t(sizeof(b.rates)); memcpy(b.rates, w.rates, b.rateCount);
  if (w.rsnLength >= 2 && w.rsnLength <= sizeof(b.rsn)) { b.rsnLength = w.rsnLength; memcpy(b.rsn, w.rsn, b.rsnLength); }
}
}
#endif
