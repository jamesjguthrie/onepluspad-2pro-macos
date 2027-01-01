// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30wifid.h   every decision of the Wi-Fi service, without one system call: the test runs it on a Mac against an invented driver and an invented clock.
// The rules are those of work/wifi/stage6/CONTRACT.md. t30w_tick() looks at the world through struct t30w_sys, does at most one thing, and says when it wants to be
// called again. It is driven by what the kernel SAYS the radio's state is, not by what we believe we did: a service that was killed in the middle just goes on.
// All times are milliseconds since the start of macOS (they go on in sleep, and setting the clock does not move them).
#ifndef T30WIFID_H
#define T30WIFID_H
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { T30W_SECOND = 1000, T30W_MINUTE = 60 * T30W_SECOND };
enum {
  T30W_START_AFTER = 120 * T30W_SECOND,      // no radio command earlier after the start of macOS (but 0 and 8)
  T30W_STAY = 5 * T30W_MINUTE,               // command 8 this often
  T30W_MINUTES = 20,                         // kern.t30_wifi_minutes: how long the radio outlives us
  T30W_GOOD = 60 * T30W_SECOND,              // connected this long: the pauses begin again at the shortest, and the start-up has not frozen the tablet
  T30W_NO_KEYS = 20 * T30W_SECOND,           // associated but not connected: give up this try
  T30W_NO_ADDRESS = 15 * T30W_SECOND,        // then macOS is asked once for DHCP
  T30W_SILENT = 60 * T30W_SECOND,            // nothing came in for so long: ask the router
  T30W_CUT_AGAIN = 5 * T30W_MINUTE,          // between two cuts because of silence
  T30W_SPAN = 30 * T30W_MINUTE,              // at most T30W_STARTS start-ups in it, then one per span
  T30W_STARTS = 3,
  T30W_AGAIN = 2 * T30W_SECOND,              // after a fault, and after EBUSY
  T30W_LAST_CALL = 20,                       // s: the kernel's timer is about to switch the radio off while we wait to join: join now
  T30W_LOOK = 10 * T30W_SECOND,              // the temperature
  T30W_BLIND = 10 * T30W_MINUTE,             // it was too hot and can no longer be read: only then treated as fine
  T30W_HOT = 4500, T30W_COOL = 4000,         // hundredths of a degree C
  T30W_WRONG = 3,                            // reason 15 this often in a row: the password
  T30W_FRESH = 30 * T30W_SECOND,             // the status file is written at least this often
  // macOS's Wi-Fi menu (work/wifi/menu/REPORT.md)
  T30W_LISTEN = 250,                         // how often we ask what the menu wants, when it decides
  T30W_KICK = 20 * T30W_SECOND,              // airportd did not look at the interface: start it anew, once
  T30W_MENU_STAY = 2 * T30W_MINUTE,          // command 8 while nothing is joined
  T30W_NOBODY = 3 * T30W_MINUTE,             // macOS joined itself in earlier starts, but airportd does not know the interface in this one: then we join
};
static const uint16_t t30w_pause[] = { 2, 5, 10, 20, 40, 60, 120, 300 };      // s

enum t30w_radio { T30W_R_OFF, T30W_R_RADIO, T30W_R_FIRMWARE, T30W_R_READY, T30W_R_ASSOCIATED, T30W_R_CONNECTED, T30W_R_NONE };
struct t30w_link { enum t30w_radio radio; bool busy; uint64_t gen, lost, reason, in, left; };

enum t30w_state { T30W_OFF, T30W_WAITING, T30W_STARTING, T30W_JOINING, T30W_CONNECTED, T30W_LOST, T30W_TOO_HOT, T30W_PASSWORD, T30W_FROZEN, T30W_TROUBLE, T30W_IDLE };
static const char *const t30w_name[] = { "off", "waiting", "starting", "joining", "connected", "lost", "hot", "password", "frozen-guard", "trouble", "idle" };      // idle: ready, and macOS is the one who joins

struct t30w_status {
  bool want, address, temperatureKnown; int temperature; enum t30w_state state; const char *why;      // why: one fixed word, "-" if there is nothing to say
  uint64_t since, next; uint32_t tries; char line[256];                                             // next: 0 none
  uint32_t menu; bool adopted;
};
// What the kernel says about macOS's menu. mode: 0 en1 is an Ethernet interface, 1 Wi-Fi to look at, 2 macOS decides; want: what the service has to do now.
enum t30w_ask { T30W_A_NONE, T30W_A_OFF, T30W_A_LEAVE, T30W_A_JOIN, T30W_A_SCAN, T30W_A_STAY };
struct t30w_menu { uint32_t mode; bool published, power, adopted; uint64_t powers, asks, joins; enum t30w_ask want; };
enum { T30W_F_OFF = 1, T30W_F_OWNER = 2 };      // files that outlive a start of macOS: Wi-Fi was switched off in the menu; macOS has joined a network itself, so it knows one
// What must outlive the service, but not this start of macOS (sys.load gives zeros after a new start).
struct t30w_memory { bool known, tested, slow, password, good, hot; uint32_t n; uint64_t start[T30W_STARTS], stamp, network, cut; };
// start: the last ones, oldest first; cut: the last cut because of silence; network: the stamp of the stored network we work with; good: it was connected once, so its password is right

struct t30w_sys {
  void *me;
  uint64_t (*now)(void *);
  bool (*link)(void *, char *, size_t);                    // kern.t30_wifi_link. False: this kernel has none
  int (*command)(void *, int);                             // kern.t30_wifi = N; 0 or the errno
  void (*minutes)(void *, int);                            // kern.t30_wifi_minutes
  bool (*wanted)(void *, uint64_t *stamp, uint64_t *network);      // the file "on"; stamp changes whenever root writes "on" or the network anew, network only with the network; 0: none is stored
  int (*guard)(void *);                                    // the file "trying": 0 not there, 1 of this start of macOS, 2 of an earlier one, 3 a service ended in order while a command was at work (guardEnded)
  bool (*guardSet)(void *);                                // returns when it is safe on the disk
  void (*guardClear)(void *);
  void (*guardEnded)(void *);
  void (*load)(void *, struct t30w_memory *);
  void (*save)(void *, const struct t30w_memory *);
  int (*child)(void *);                                    // the supplicant: 0 none, 1 ours, 2 somebody else's
  bool (*childStart)(void *);                              // ends every other one first
  void (*childStop)(void *);                               // ends every one, ours or not
  bool (*address)(void *);
  void (*dhcp)(void *);
  int (*ping)(void *);                                     // one question to the router: 1 answer, 0 none, -1 no router known. At most about a second
  bool (*temperature)(void *, int *);
  void (*publish)(void *, const struct t30w_status *);
  void (*log)(void *, const char *);
  // the menu. All NULL: a service without it
  bool (*menu)(void *, char *, size_t);                    // kern.t30_wifi_menu_state. False: this kernel has none
  int (*menuWish)(void *);                                 // the file "menu": 0, 1, 2
  int (*menuSet)(void *, int);                             // kern.t30_wifi_menu = N
  int (*menuGuard)(void *);                                // the file "menu-trying", as guard()
  bool (*menuGuardSet)(void *);
  void (*menuGuardClear)(void *);
  bool (*menuSame)(void *);                                // "trying" and "menu-trying" are both of one and the same EARLIER start
  uint32_t (*menuFlags)(void *);                           // T30W_F_*
  void (*menuFlag)(void *, uint32_t, bool);
  void (*menuKick)(void *);
};

struct t30w {
  struct t30w_sys sys; uint64_t startAfter;
  struct t30w_memory memory; struct t30w_status status, told; uint64_t toldAt; bool begun, everTold;
  bool frozen;                               // the guard of an earlier start is there: no command at all
  uint64_t lookAt, sawAt;
  bool byUser;                               // somebody ran "on" or stored a network since the last start-up: that one start-up is not counted against the limit
  bool starting, probed, retested, powered, proven, swept;  // a start-up is under way (until connected or off); 2 has passed in it; 11 has run in it; the radio was seen on; it was connected for a minute since then; the guard was looked after since
  bool rested;                               // the supplicant was ended since
  bool owed; uint64_t offAt; uint32_t offBad;      // the radio must be switched off, whatever the kernel says its state is
  uint64_t notBefore, faultAt, joinAt; uint32_t step, wrong; bool called;      // step: place in t30w_pause; called: the last call before the kernel's timer was used
  bool up; bool open; uint64_t gen, upAt; uint64_t lost; bool lostKnown;   // up: associated or connected; open: connected, seen by us
  uint64_t stayAt; uint32_t stayBad; uint64_t childAt; uint32_t childBad; bool asked; uint64_t addressAt;
  uint64_t in, inAt, pingAt; uint32_t pings;
  struct t30w_menu m; bool full, ours;       // full: macOS decides; ours: the last join was by command 6, not for macOS
  bool menuDone, menuBlocked, menuOurs, menuKicked, menuKnown; uint64_t menuAt, menuTry, powers, menuStay, idleAt, childReady; uint32_t menuFlagsAre; bool idle;
};

static inline uint64_t t30w_number(const char *line, const char *key)      // key with its blank and "=": " gen="
{
  const char *p = strstr(line, key); uint64_t v = 0;
  if (!p) return 0;
  for (p += strlen(key); *p >= '0' && *p <= '9'; p++) v = v * 10 + (uint64_t)(*p - '0');
  return v;
}
static inline bool t30w_parse(const char *line, struct t30w_link *l)
{
  static const char *const name[] = { "off", "radio", "firmware", "ready", "associated", "connected" };
  memset(l, 0, sizeof(*l)); l->radio = T30W_R_NONE;
  if (strncmp(line, "v1 ", 3)) return false;
  const size_t n = strcspn(line + 3, " ");
  for (int i = 0; i < 6; i++) if (strlen(name[i]) == n && !memcmp(line + 3, name[i], n)) l->radio = (enum t30w_radio)i;
  if (l->radio == T30W_R_NONE) return false;
  l->gen = t30w_number(line, " gen="); l->lost = t30w_number(line, " lost="); l->reason = t30w_number(line, " reason="); l->in = t30w_number(line, " in=");
  l->left = t30w_number(line, " left="); l->busy = t30w_number(line, " busy=") != 0;
  return true;
}

static inline bool t30w_parseMenu(const char *line, struct t30w_menu *m)
{
  static const char *const name[] = { "-", "off", "leave", "join", "scan", "stay" };
  memset(m, 0, sizeof(*m)); const char *w = strstr(line, " want=");
  if (strncmp(line, "v1 ", 3) || !w) return false;
  m->mode = (uint32_t)t30w_number(line, " mode="); m->published = t30w_number(line, " net=") != 0; m->power = t30w_number(line, " power=") != 0; m->adopted = t30w_number(line, " air=") != 0;
  m->powers = t30w_number(line, " powers="); m->asks = t30w_number(line, " asks="); m->joins = t30w_number(line, " joins=");
  for (int i = 0; i < 6; i++) if (!strcmp(w + 6, name[i])) { m->want = (enum t30w_ask)i; return m->mode <= 2; }
  return false;
}
static inline void t30w_init(struct t30w *w, const struct t30w_sys *sys, uint64_t startAfter)
{
  memset(w, 0, sizeof(*w)); w->sys = *sys; w->startAfter = startAfter; w->status.why = "-";
}
static inline uint64_t t30w_now(struct t30w *w) { return w->sys.now(w->sys.me); }
static inline void t30w_save(struct t30w *w) { w->sys.save(w->sys.me, &w->memory); }

// The status file and the log: when something changed, the file also every half minute (its link line grows old).
static inline void t30w_tell(struct t30w *w, enum t30w_state state, const char *why, uint64_t next)
{
  struct t30w_status *s = &w->status, *t = &w->told; const uint64_t now = t30w_now(w);
  if (!w->everTold || s->state != state) s->since = now;
  s->state = state; s->why = why; s->next = next > now ? next : 0;
  const bool changed = !w->everTold || s->want != t->want || s->state != t->state || strcmp(s->why, t->why);
  if (!changed && s->next == t->next && s->address == t->address && s->tries == t->tries && s->menu == t->menu && s->adopted == t->adopted && s->temperatureKnown == t->temperatureKnown && now - w->toldAt < T30W_FRESH) return;
  w->sys.publish(w->sys.me, s);
  if (changed) {
    char line[160];
    snprintf(line, sizeof(line), "%s%s%s%s, tries %u, temperature %s", s->want ? "" : "not wanted, ", t30w_name[state], strcmp(why, "-") ? ": " : "", strcmp(why, "-") ? why : "", s->tries,
             !s->temperatureKnown ? "NOT READABLE" : s->temperature >= T30W_HOT ? "too high" : "fine");
    w->sys.log(w->sys.me, line);
  }
  *t = *s; w->toldAt = now; w->everTold = true;
}
// Seconds, doubled each time, at most `most`.
static inline uint64_t t30w_longer(uint32_t bad, uint32_t first, uint32_t most) { uint64_t s = first; while (bad-- && s < most) s *= 2; return (s < most ? s : most) * T30W_SECOND; }
static inline void t30w_later(struct t30w *w)      // the pause before the next 6
{
  const uint32_t last = sizeof(t30w_pause) / sizeof(*t30w_pause) - 1;
  w->joinAt = t30w_now(w) + (uint64_t)t30w_pause[w->step] * T30W_SECOND;
  if (w->step < last) w->step++;
}
// The radio stands in "ready", nothing is at work: that try did not freeze. If macOS goes down hard while we only wait for a network (an empty battery), Wi-Fi must not stay blocked.
static inline void t30w_calm(struct t30w *w) { if (w->sys.guard(w->sys.me) == 1) w->sys.guardClear(w->sys.me); }
static inline void t30w_fault(struct t30w *w)      // the radio is not well, or not in the state we need: off, then a whole start-up
{
  w->owed = true; w->starting = w->probed = w->powered = w->proven = w->up = w->open = false; w->faultAt = t30w_now(w) + T30W_AGAIN;
}
static inline void t30w_isOff(struct t30w *w)      // nothing is on any more, so nothing can freeze
{
  if (w->swept) return;
  w->swept = true;
  w->starting = w->probed = w->powered = w->proven = w->up = w->open = false;
  t30w_calm(w);
}
static inline void t30w_rest(struct t30w *w) { if (!w->rested) { w->rested = true; w->sys.childStop(w->sys.me); } }      // and nobody needs the supplicant for a while
// 0 is taken in every state. EIO: something stayed on (perhaps only a supply), so ask again even if the state says off.
static inline uint32_t t30w_switchOff(struct t30w *w)
{
  if (t30w_now(w) < w->offAt) return 500;
  const int e = w->sys.command(w->sys.me, 0);
  if (!e) { w->owed = w->swept = false; w->offBad = 0; t30w_isOff(w); return 0; }
  w->owed = true;
  w->offAt = t30w_now(w) + (e == EBUSY ? T30W_SECOND : t30w_longer(w->offBad++, 5, 60));
  return 500;
}

// The supplicant. mine: it must be our own (before a join); otherwise a foreign one that keeps a connection alive is left in peace.
static inline bool t30w_supplicant(struct t30w *w, bool mine)
{
  const int have = w->sys.child(w->sys.me); const uint64_t now = t30w_now(w);
  if (have == 1 || (have && !mine)) { if (now >= w->childAt) w->childBad = 0; return true; }      // childBad: it lived longer than its pause
  if (now < w->childAt) return false;
  w->rested = false;
  if (!w->sys.childStart(w->sys.me)) w->sys.log(w->sys.me, "the supplicant can not be started");
  w->childAt = t30w_now(w) + t30w_longer(w->childBad, 2, 60);
  if (w->childBad < 10) w->childBad++;
  w->childReady = t30w_now(w) + T30W_SECOND;
  if (w->joinAt < w->childReady) w->joinAt = w->childReady;      // it needs a moment to reach the driver
  return false;
}

// When the next start-up may begin that nobody asked for by hand.
static inline uint64_t t30w_mayStart(const struct t30w *w)
{
  const struct t30w_memory *m = &w->memory; uint64_t at = 0;
  if (m->n == T30W_STARTS) at = m->start[0] + T30W_SPAN;
  if (m->slow && m->n && m->start[m->n - 1] + T30W_SPAN > at) at = m->start[m->n - 1] + T30W_SPAN;
  return at;
}
// One command of a start-up. The guard is on the disk before it.
static inline uint32_t t30w_step(struct t30w *w, int what)
{
  if (!w->starting || w->sys.guard(w->sys.me) != 1) {
    if (!w->sys.guardSet(w->sys.me)) { w->notBefore = t30w_now(w) + T30W_MINUTE; t30w_tell(w, T30W_TROUBLE, "no-guard-file", w->notBefore); return T30W_SECOND; }      // without it a freeze would come again at every start
    w->starting = true; w->swept = false;
  }
  t30w_tell(w, T30W_STARTING, "-", 0);
  const int e = w->sys.command(w->sys.me, what);
  if (e == EBUSY || e == ECANCELED) { w->notBefore = t30w_now(w) + T30W_AGAIN; return 500; }
  if (what == 11) { w->retested = true; w->memory.tested = !e; t30w_save(w); }
  if (what == 2) w->probed = !e;
  if (what == 3) { w->probed = false; w->powered = !e; }
  if (what == 2 && e == EPERM && !w->retested) { w->memory.tested = false; t30w_save(w); return 0; }      // the kernel does not know of a memory test: 11 is next
  if (!e) return 0;
  char line[80]; snprintf(line, sizeof(line), "command %d failed, error %d", what, e); w->sys.log(w->sys.me, line);
  w->status.why = e == ENOENT ? "file-missing" : e == ENXIO ? "not-ready" : "fault";
  t30w_fault(w);
  return 0;
}
static inline uint32_t t30w_begin(struct t30w *w)      // the radio is off and should not be
{
  struct t30w_memory *m = &w->memory; const uint64_t now = t30w_now(w), at = t30w_mayStart(w);
  if (!w->starting) {
    if (now < at && !w->byUser) {
      if (!m->slow) { m->slow = true; t30w_save(w); }
      t30w_isOff(w); t30w_rest(w);
      t30w_tell(w, T30W_TROUBLE, strcmp(w->status.why, "-") ? w->status.why : "fault", t30w_mayStart(w));
      return T30W_SECOND;
    }
    if (now < w->faultAt) { t30w_tell(w, T30W_STARTING, w->status.why, w->faultAt); return 500; }
    if (!w->sys.guardSet(w->sys.me)) { w->notBefore = now + T30W_MINUTE; t30w_tell(w, T30W_TROUBLE, "no-guard-file", w->notBefore); return T30W_SECOND; }
    if (m->n == T30W_STARTS) memmove(m->start, m->start + 1, sizeof(*m->start) * --m->n);
    m->start[m->n++] = now; t30w_save(w);      // before the command: a service that is killed now must not forget it
    w->byUser = w->retested = w->probed = false; w->starting = true; w->swept = false; w->joinAt = 0; w->status.tries = 0;
  }
  return t30w_step(w, !m->tested ? 11 : !w->probed ? 2 : 3);
}

static inline uint32_t t30w_join(struct t30w *w, const struct t30w_link *l)      // ready, no network
{
  const uint64_t now = t30w_now(w);
  if (w->full) w->called = false;
  const bool ending = !w->full && l->left && l->left <= T30W_LAST_CALL, lastCall = ending && !w->called;      // after a failed 6 the radio stays on for 5 minutes only, as long as our longest pause
  if (!ending) w->called = false;
  if (!t30w_supplicant(w, true)) { t30w_tell(w, w->status.tries ? T30W_LOST : T30W_JOINING, w->childBad > 3 ? "no-supplicant" : w->status.why, w->joinAt); return 500; }
  if (now < w->joinAt && !(lastCall && now + T30W_SECOND < w->joinAt)) { t30w_tell(w, w->status.tries ? T30W_LOST : T30W_JOINING, w->status.why, w->joinAt); return 500; }
  if (!w->proven && w->sys.guard(w->sys.me) != 1 && !w->sys.guardSet(w->sys.me)) { w->notBefore = now + T30W_MINUTE; t30w_tell(w, T30W_TROUBLE, "no-guard-file", w->notBefore); return T30W_SECOND; }      // each try, until a connection has held for a minute
  if (ending) w->called = true;
  w->sys.minutes(w->sys.me, T30W_MINUTES);
  w->status.tries++;
  t30w_tell(w, T30W_JOINING, w->status.why, 0);
  const int e = w->sys.command(w->sys.me, 6);
  w->ours = true;
  if (e == EBUSY || e == ECANCELED) { w->status.tries--; w->notBefore = t30w_now(w) + T30W_AGAIN; return 500; }
  if (!e) { w->up = true; w->open = false; w->gen = 0; w->upAt = t30w_now(w); return 0; }
  w->status.why = e == ENETUNREACH ? "not-heard" : e == EPROTONOSUPPORT ? "not-supported" : e == ECONNREFUSED ? "refused" : e == ENOENT ? "file-missing" : e == EPERM ? "refused-by-driver" : "fault";
  if (e == ENETUNREACH || e == EPROTONOSUPPORT || e == ECONNREFUSED) w->wrong = 0;      // three 15s with this between them are the edge of the range, not a wrong password
  if (e == ENETUNREACH || e == EPROTONOSUPPORT || e == ECONNREFUSED || e == ENOENT) { t30w_calm(w); t30w_later(w); }
  else t30w_fault(w);      // also EPERM: the driver is not in the state it told us
  return 0;
}
static inline uint32_t t30w_leave(struct t30w *w, const char *why, bool again)      // 7; again: join at once, otherwise after the next pause
{
  const int e = w->sys.command(w->sys.me, 7);
  if (e == EBUSY || e == ECANCELED) { w->notBefore = t30w_now(w) + T30W_AGAIN; return 500; }
  w->status.why = why; w->up = w->open = false;
  if (e && e != EPERM) { t30w_fault(w); return 0; }      // EPERM: it was gone already
  t30w_calm(w);
  if (again) w->joinAt = 0; else t30w_later(w);
  return 0;
}
// ---- macOS's menu ----
// Which kind of interface en1 becomes is decided once in each start of macOS, before the radio is used for the first time. If macOS went down hard while the Wi-Fi interface was new,
// the file "menu-trying" is there from an earlier start: then en1 is an Ethernet interface as always, until root says `t30wifi menu N` again.
static inline void t30w_menuLook(struct t30w *w)
{
  struct t30w_sys *s = &w->sys; char line[256]; const uint64_t now = t30w_now(w);
  w->full = false; w->status.menu = 0; w->status.adopted = false;
  if (!s->menu || !s->menu(s->me, line, sizeof(line)) || !t30w_parseMenu(line, &w->m)) { memset(&w->m, 0, sizeof(w->m)); return; }
  struct t30w_menu *m = &w->m;
  if (!m->published) return;
  w->status.menu = m->mode; w->status.adopted = m->adopted;
  if (!m->mode) return;
  const int wish = s->menuWish(s->me);
  if (wish > 0 && wish <= 2 && (uint32_t)wish != m->mode && !s->menuSet(s->me, wish)) { s->log(s->me, wish == 2 ? "menu: macOS decides now" : "menu: only to look at now"); m->mode = (uint32_t)wish; m->want = T30W_A_NONE; m->power = true; }
  w->full = m->mode == 2; w->status.menu = m->mode;
  if (!w->menuAt) { w->menuAt = now; w->powers = m->powers; }      // also a service that came again
  if (m->adopted && !w->menuKnown) { w->menuKnown = true; s->log(s->me, "menu: airportd uses the interface"); }
  if (w->menuOurs && !m->adopted && !w->menuKicked && now - w->menuAt >= T30W_KICK) { w->menuKicked = true; s->log(s->me, "menu: airportd does not use the interface: it is started anew, once"); s->menuKick(s->me); }
  // The guard stands as long as macOS runs with the interface; only an orderly end takes it away (t30w_end). A crash after ten minutes would otherwise come again in every start.
  // Set again here for a service that came anew in the same start.
  if (!w->menuDone && s->menuGuard(s->me) == 0) w->menuDone = s->menuGuardSet(s->me);
  if (!w->full) return;
  const uint32_t flags = (m->power ? 0 : T30W_F_OFF) | (m->joins ? T30W_F_OWNER : w->menuFlagsAre & T30W_F_OWNER);
  for (uint32_t f = 1; f <= 2; f <<= 1) if ((flags ^ w->menuFlagsAre) & f) s->menuFlag(s->me, f, flags & f);
  w->menuFlagsAre = flags;
  if (m->powers != w->powers) { w->powers = m->powers; if (m->power) { w->byUser = true; w->step = 0; w->joinAt = 0; w->memory.password = false; w->wrong = 0; t30w_save(w); } }      // switched on in the menu: a person wants it now
}
// Makes the interface. True: done, or not wanted.
static inline bool t30w_menuMake(struct t30w *w)
{
  struct t30w_sys *s = &w->sys; const uint64_t now = t30w_now(w);
  if (!s->menu || w->m.published || w->menuBlocked) return true;
  char line[256]; struct t30w_menu m;
  if (!s->menu(s->me, line, sizeof(line)) || !t30w_parseMenu(line, &m)) return true;
  const int wish = s->menuWish(s->me);
  if (wish < 1 || wish > 2) return true;
  if (now < w->menuTry) return false;
  if (s->menuGuard(s->me) == 2) { w->menuBlocked = true; s->log(s->me, "menu: macOS went down hard the last time the Wi-Fi interface was new: en1 is an Ethernet interface now. Again: t30wifi menu N"); return true; }
  int e = s->menuGuardSet(s->me) ? 0 : EIO;
  if (!e) e = s->menuSet(s->me, wish | (wish == 2 && w->menuFlagsAre & T30W_F_OFF ? 16 : 0));
  if (!e) e = s->command(s->me, 9);
  if (e == EBUSY || e == ECANCELED) { w->menuTry = now + T30W_AGAIN; return false; }
  if (!e) { w->menuOurs = true; w->menuAt = t30w_now(w); s->log(s->me, "menu: en1 is a Wi-Fi interface"); return true; }
  snprintf(line, sizeof(line), "menu: no Wi-Fi interface, error %d: en1 is an Ethernet interface", e); s->log(s->me, line);
  s->menuSet(s->me, 0); s->menuGuardClear(s->me); w->menuBlocked = true;
  return true;
}
// Do we join the stored network? Always, unless macOS decides. Then only until it has done something itself: from the first join or leave in the menu on, two would pull at one radio.
static inline bool t30w_weJoin(struct t30w *w, uint64_t network)
{
  if (!w->full) return true;
  if (!network || w->memory.password || w->m.asks) return false;
  return !(w->menuFlagsAre & T30W_F_OWNER) || (!w->m.adopted && w->idle && t30w_now(w) - w->idleAt >= T30W_NOBODY);
}
static inline uint32_t t30w_idle(struct t30w *w)      // ready; macOS is the one who joins
{
  const uint64_t now = t30w_now(w);
  if (!w->idle) { w->idle = true; w->idleAt = now; w->menuStay = 0; t30w_calm(w); }
  if (now >= w->menuStay) { w->sys.minutes(w->sys.me, T30W_MINUTES); w->menuStay = now + (w->sys.command(w->sys.me, 8) ? 10 * T30W_SECOND : T30W_MENU_STAY); }
  w->status.tries = 0; w->status.why = "-";
  t30w_tell(w, T30W_IDLE, "-", 0);
  return T30W_SECOND;
}
static inline uint32_t t30w_forMenu(struct t30w *w)      // command 10: join what macOS asks for. How it went, the kernel tells macOS itself
{
  if (!t30w_supplicant(w, true) || t30w_now(w) < w->childReady) return 200;
  if (!w->proven && w->sys.guard(w->sys.me) != 1 && !w->sys.guardSet(w->sys.me)) { w->notBefore = t30w_now(w) + T30W_MINUTE; t30w_tell(w, T30W_TROUBLE, "no-guard-file", w->notBefore); return T30W_SECOND; }
  w->sys.minutes(w->sys.me, T30W_MINUTES);
  t30w_tell(w, T30W_JOINING, "-", 0);
  const int e = w->sys.command(w->sys.me, 10);
  w->ours = false; w->idle = false;
  if (!e) { w->up = true; w->open = false; w->gen = 0; w->upAt = t30w_now(w); return 0; }
  if (e == ENETUNREACH || e == EPROTONOSUPPORT || e == ECONNREFUSED || e == ECANCELED) { t30w_calm(w); return 0; }
  if (e == EBUSY) { w->notBefore = t30w_now(w) + T30W_SECOND; return 500; }
  w->status.why = "fault"; t30w_fault(w);
  return 0;
}
static inline uint32_t t30w_listen(struct t30w *w)      // command 5 once more: macOS wants a new list
{
  const int e = w->sys.command(w->sys.me, 5);
  if (e == EBUSY || e == ECANCELED) { w->notBefore = t30w_now(w) + T30W_SECOND; return 500; }
  if (e) { w->status.why = "fault"; t30w_fault(w); }
  return 0;
}

// Nothing came in for a minute: ask the router, one question each time we are called, so that "off" is not kept waiting.
static inline bool t30w_silent(struct t30w *w, const struct t30w_link *l)
{
  const uint64_t now = t30w_now(w);
  if (l->in != w->in) { w->in = l->in; w->inAt = now; w->pings = 0; return false; }
  if (now - w->inAt < T30W_SILENT || now < w->pingAt || (w->memory.cut && now < w->memory.cut + T30W_CUT_AGAIN)) return false;
  const int r = w->sys.ping(w->sys.me);
  if (r < 0) { w->pings = 0; w->pingAt = now + 30 * T30W_SECOND; return false; }
  if (r > 0) { w->pings = 0; w->inAt = t30w_now(w); return false; }
  if (++w->pings < 3) return false;
  w->pings = 0;
  char line[256]; struct t30w_link again;      // the last word has the counter
  return w->sys.link(w->sys.me, line, sizeof(line)) && t30w_parse(line, &again) && again.radio == T30W_R_CONNECTED && !again.busy && again.in == w->in;
}
static inline uint32_t t30w_connected(struct t30w *w, const struct t30w_link *l)
{
  const uint64_t now = t30w_now(w);
  if (!w->open || w->gen != l->gen) {
    w->up = w->open = true; w->gen = l->gen; w->upAt = now; w->starting = w->byUser = w->asked = false; w->wrong = 0; w->stayAt = now; w->stayBad = 0; w->addressAt = 0;
    w->in = l->in; w->inAt = now; w->pings = 0; w->pingAt = 0; w->status.why = "-";
    if ((w->ours || !w->full) && !w->memory.good) { w->memory.good = true; t30w_save(w); }
  }
  if (now >= w->stayAt) {
    w->sys.minutes(w->sys.me, T30W_MINUTES);
    if (!w->sys.command(w->sys.me, 8)) { w->stayAt = now + T30W_STAY; w->stayBad = 0; }
    else { w->stayAt = now + t30w_longer(w->stayBad, 10, 160); if (w->stayBad < 10) w->stayBad++; return 500; }      // most likely just lost: look again
  }
  if (now - w->upAt >= T30W_GOOD) {
    if (!w->proven) { w->proven = true; t30w_calm(w); }      // not earlier: the first frames and addresses are as dangerous as the commands, and a panic in them would come at every start
    w->step = 0; w->status.tries = 0; if (w->memory.slow) { w->memory.slow = false; t30w_save(w); }
  }
  t30w_supplicant(w, false);
  if (now >= w->addressAt) {
    w->status.address = w->sys.address(w->sys.me); w->addressAt = now + (w->status.address ? 30 : 2) * T30W_SECOND;
    if (!w->status.address && !w->asked && now - w->upAt >= T30W_NO_ADDRESS) { w->asked = true; w->sys.log(w->sys.me, "no address yet: DHCP asked for"); w->sys.dhcp(w->sys.me); }
  }
  t30w_tell(w, T30W_CONNECTED, "-", 0);
  if (t30w_silent(w, l)) {
    w->memory.cut = t30w_now(w); t30w_save(w);
    w->sys.log(w->sys.me, "nothing comes in and the router does not answer: leaving and joining again");
    return t30w_leave(w, "silent", true);
  }
  return w->pings ? 500 : T30W_SECOND;      // a question without an answer took a second already
}

// What happened since the last call.
static inline void t30w_observe(struct t30w *w, const struct t30w_link *l)
{
  if (w->lostKnown && l->lost != w->lost && !w->open && (w->ours || !w->full)) w->wrong = l->reason == 15 ? w->wrong + 1 : 0;      // while it was open the password was right
  w->lost = l->lost; w->lostKnown = true;
  if (w->wrong >= T30W_WRONG && w->memory.good) w->step = sizeof(t30w_pause) / sizeof(*t30w_pause) - 1;      // it was right once, and 15 also comes when messages get lost: never for good, only slowly
  if (l->radio >= T30W_R_ASSOCIATED) { w->powered = true; w->swept = w->rested = false; return; }
  w->status.address = false;
  if (l->radio == T30W_R_OFF && w->powered) {      // it went off by itself (a fault, or the timer): that start-up is over, the next one counts
    if (w->up || !strcmp(w->status.why, "-")) w->status.why = "fault";
    w->starting = w->probed = w->powered = w->proven = w->up = w->open = false; w->faultAt = t30w_now(w) + T30W_AGAIN;
    return;
  }
  if (l->radio != T30W_R_OFF) { w->powered = true; w->swept = w->rested = false; }
  if (!w->up) return;
  w->up = w->open = false;
  if (l->radio == T30W_R_READY) { t30w_calm(w); w->status.why = l->reason == 4 ? "not-heard" : l->reason == 15 ? "keys" : "sent-away"; t30w_later(w); }
}
static inline void t30w_look(struct t30w *w)
{
  const uint64_t now = t30w_now(w); int t = 0; bool hot = w->memory.hot;
  if (now < w->lookAt) return;
  w->lookAt = now + T30W_LOOK;
  w->status.temperatureKnown = w->sys.temperature(w->sys.me, &t);
  if (w->status.temperatureKnown) { w->status.temperature = t; w->sawAt = now; hot = t >= T30W_HOT || (hot && t >= T30W_COOL); }
  else if (now - w->sawAt >= T30W_BLIND) hot = false;
  if (hot != w->memory.hot) { w->memory.hot = hot; t30w_save(w); }      // a service that comes again between 40 and 45 degrees must know it
}

// Another network was stored: leave the old one, then the join takes the new one (the supplicant reads its file anew by itself).
static inline uint32_t t30w_other(struct t30w *w, uint64_t network, bool linked)
{
  if (linked) {
    const uint32_t wait = t30w_leave(w, "new-network", true);
    if (wait) return wait;      // not now: this comes again
    w->sys.log(w->sys.me, "another network was stored: the old one is left");
  }
  w->memory.network = network; w->memory.good = false; w->wrong = 0; t30w_save(w);
  return 0;
}

// Returns the milliseconds until it wants to be called again.
static inline uint32_t t30w_once(struct t30w *w)
{
  struct t30w_sys *s = &w->sys; struct t30w_status *say = &w->status; struct t30w_link l; uint64_t stamp = 0, network = 0;
  if (!w->begun) {
    w->begun = true; s->load(s->me, &w->memory); w->sawAt = t30w_now(w);
    const int g = s->guard(s->me); w->frozen = g == 2;
    // The interface and the radio were new in the same start: most likely the interface did it, and it stays away now (menu-trying). So the radio gets one more try; if it freezes
    // again, "trying" is of a later start than "menu-trying", and that is the end of it until somebody says "on".
    if (w->frozen && s->menuSame && s->menuSame(s->me)) { s->guardClear(s->me); w->frozen = false; s->log(s->me, "macOS went down hard while the radio and the Wi-Fi interface were both new: the radio is tried once more, with an Ethernet interface"); }
    if (s->menuFlags) w->menuFlagsAre = s->menuFlags(s->me);
    if (g == 3) { s->log(s->me, "the last service was ended while a command to the radio was at work; no freeze is known: trying again"); s->guardClear(s->me); }
  }
  say->want = s->wanted(s->me, &stamp, &network);
  if (!w->memory.known || stamp != w->memory.stamp) {      // "on", or a network stored: a person wants it tried now
    if (w->memory.known) { w->byUser = true; w->step = 0; w->joinAt = 0; } else w->memory.network = network;
    w->memory.known = true; w->memory.stamp = stamp; w->memory.password = false; w->wrong = 0; t30w_save(w);
  }
  t30w_look(w);
  t30w_menuLook(w);
  if (w->frozen && s->guard(s->me) != 2) { w->frozen = false; s->log(s->me, "the guard was taken away: the radio may be used again"); }
  if (!s->link(s->me, say->line, sizeof(say->line)) || !t30w_parse(say->line, &l)) { say->line[0] = 0; t30w_tell(w, T30W_TROUBLE, "no-kernel-part", 0); return T30W_SECOND; }
  if (w->frozen) { t30w_tell(w, say->want ? T30W_FROZEN : T30W_OFF, "froze-while-starting", 0); return T30W_SECOND; }      // not even 0: do not touch the radio
  if (l.busy) { t30w_tell(w, say->state, say->why, say->next); return 250; }      // a command of somebody else, or of our predecessor
  t30w_observe(w, &l);
  if (w->wrong >= T30W_WRONG && !w->memory.password && !w->memory.good) { w->memory.password = true; t30w_save(w); }

  const bool linked = l.radio >= T30W_R_ASSOCIATED;
  if (say->want && !w->m.published && t30w_now(w) >= w->startAfter) { if (!t30w_menuMake(w)) return 500; t30w_menuLook(w); }      // also with no network stored: then the menu is the way to one
  const bool offInMenu = w->full && !w->m.power;
  if (!say->want || offInMenu || w->memory.hot || (!w->full && (w->memory.password || (!network && !linked)))) {
    if (l.radio != T30W_R_OFF || w->owed) {
      const uint32_t wait = t30w_switchOff(w);
      if (w->owed) t30w_tell(w, w->offBad ? T30W_TROUBLE : say->want ? say->state : T30W_OFF, w->offBad ? "not-off" : "-", 0);
      return wait;
    }
    t30w_isOff(w); t30w_rest(w); w->wrong = 0; w->step = 0; say->tries = 0; w->joinAt = 0; w->idle = false;
    if (!say->want) t30w_tell(w, T30W_OFF, "-", 0);
    else if (offInMenu) t30w_tell(w, T30W_OFF, "menu", 0);
    else if (w->memory.hot) t30w_tell(w, T30W_TOO_HOT, "-", 0);
    else if (w->memory.password) t30w_tell(w, T30W_PASSWORD, "-", 0);
    else t30w_tell(w, T30W_TROUBLE, "no-network-stored", 0);
    return T30W_SECOND;
  }
  if (w->owed) return t30w_switchOff(w);
  const uint64_t now = t30w_now(w);
  if (!linked && now < w->startAfter) { t30w_tell(w, T30W_WAITING, "-", w->startAfter); return T30W_SECOND; }
  if (now < w->notBefore) return 500;
  if (l.radio != T30W_R_READY) w->idle = false;
  if (w->full && w->m.want == T30W_A_LEAVE && linked) return t30w_leave(w, "left-in-menu", true);
  if (w->full && w->m.asks && network != w->memory.network) { w->memory.network = network; t30w_save(w); }      // stored, but macOS is the one who joins
  if (network && network != w->memory.network) return t30w_other(w, network, linked);
  switch (l.radio) {
    case T30W_R_OFF: return t30w_begin(w);
    case T30W_R_RADIO: return t30w_step(w, 4);
    case T30W_R_FIRMWARE: return t30w_step(w, 5);
    case T30W_R_READY:
      if (w->full && w->m.want == T30W_A_JOIN) return t30w_forMenu(w);
      if (w->full && w->m.want == T30W_A_SCAN) return t30w_listen(w);
      return t30w_weJoin(w, network) ? t30w_join(w, &l) : t30w_idle(w);
    case T30W_R_ASSOCIATED:
      if (!w->up || w->open) { w->up = true; w->open = false; w->upAt = now; }
      t30w_supplicant(w, false);
      if (now - w->upAt >= T30W_NO_KEYS) return t30w_leave(w, "no-keys", false);
      t30w_tell(w, T30W_JOINING, say->why, 0);
      return 500;
    default: return t30w_connected(w, &l);
  }
}
static inline uint32_t t30w_tick(struct t30w *w) { const uint32_t wait = t30w_once(w); return w->full && wait > T30W_LISTEN ? T30W_LISTEN : wait; }
// macOS goes down, or launchd ends us: that is no freeze. The radio is the kernel's from here on. atWork: a command was given up and goes on in the kernel. It may still freeze,
// so the guard is not taken away without a word; but it must not stand either, or every restart in that moment would block Wi-Fi.
static inline void t30w_end(struct t30w *w, bool atWork) { if (w->sys.menuGuard && w->sys.menuGuard(w->sys.me) == 1) w->sys.menuGuardClear(w->sys.me); if (w->sys.guard(w->sys.me) != 1) return; if (atWork) w->sys.guardEnded(w->sys.me); else w->sys.guardClear(w->sys.me); }
#endif
