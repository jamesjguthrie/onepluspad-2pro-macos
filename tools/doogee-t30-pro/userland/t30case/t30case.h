// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30case.h   every decision of the keyboard case's service, without one system call: test.cpp runs it on a Mac against an invented kernel and an invented clock.
// The rules are those of README.txt: with the case on, the keyboard works until the battery dies, unless a computer answers on the cable.
// t30c_tick() gets the kernel's line, does at most one command, and says how long it can wait. It believes what the kernel SAYS, not what it did itself: a service that was killed just goes on.
// Nothing here knows a lid, a battery limit or the display. The battery's percentage has ONE use: a tablet that died of an empty battery is not counted as one that crashed.
// All times are milliseconds since the start of macOS, but for the days of hard ends (seconds since 1970).
#ifndef T30CASE_H
#define T30CASE_H
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
  T30C_START_AFTER = 60000,      // no command earlier after the start of macOS: log and shell first, also in a crash loop
  T30C_STEADY = 500,             // the case is on for so long: its contact bounced three times while it was put on (2026-12-31)
  T30C_LEASE = 60,               // s: without us the cable has the port back after it
  T30C_RENEW = 20000,
  T30C_LOOK = 3000,              // no request in it: a charger. The Mac's first request came after 0.16-0.24 s (measured once)
  T30C_LOOK_LONG = 8000,         // the same when the bus was reset: somebody is there, but slow
  T30C_LOOK_MOST = 10,           // s: what the kernel is told; then it ends the keyboard's devices by itself
  T30C_PAUSE = 1000,             // the look waits until nobody has typed for so long ...
  T30C_PAUSE_MOST = 10000,       // ... but not longer than this
  T30C_BEGIN_MOST = 15000,       // from "everyday" to port=case. The kernel says it at once; if the keyboard is not found, port=cable comes after up to 9 s
  T30C_TURN_MOST = 3000,         // from "look" or "stop" until the port shows it
  T30C_GOOD = 60000,             // keyboard for so long: it has worked
  T30C_UNKNOWN = 10000,          // cable=unknown for so long counts as a cable
  T30C_AFTER = 10000,            // the guard file stays for so long after the keyboard: switching back can go wrong too
  T30C_LATE = 3, T30C_DAY = 86400,      // so many hard ends within a day while the keyboard was on
  T30C_EMPTY = 5,                // percent
  T30C_WAIT_MOST = 2000,         // the longest wait in the kernel: a new setting and the end of the service must not wait longer
  T30C_FRESH = 30000,            // the status file at least this often
};
enum t30c_setting { T30C_CABLE, T30C_AUTO, T30C_KEYBOARD };      // 0 is the careful one: no file, or one that can not be read
enum t30c_cable { T30C_OUT, T30C_IN, T30C_NOT_KNOWN };
enum t30c_port { T30C_P_CABLE, T30C_P_CASE, T30C_P_LOOKING };
enum t30c_answer { T30C_NONE, T30C_CHARGER, T30C_COMPUTER };
enum t30c_guard { T30C_G_NONE, T30C_G_TRYING /* not yet 60 s of good use */, T30C_G_GOOD, T30C_G_LOW /* good, and the battery nearly empty */, T30C_G_LOW_TRYING /* nearly empty, and not yet 60 s */ };
enum t30c_state { T30C_S_NOTHING /* this kernel has no such part */, T30C_S_WAIT, T30C_S_CABLE, T30C_S_ASKING, T30C_S_BEGIN, T30C_S_KEYBOARD, T30C_S_HAND, T30C_S_BLOCKED };
static const char *const t30c_settings[] = { "cable", "auto", "keyboard" }, *const t30c_cables[] = { "out", "in", "unknown" }, *const t30c_ports[] = { "cable", "case", "looking" },
  *const t30c_answers[] = { "-", "charger", "computer" }, *const t30c_guards[] = { "none", "trying", "good", "low", "low-trying" },
  *const t30c_states[] = { "no-kernel-part", "waiting-for-the-start", "cable", "asking-the-cable", "switching-on", "keyboard", "trial-by-hand", "blocked" };

// "v1 seq=N case=0/1 cable=0/1/unknown plug=N setups=N resets=N port=cable/case/looking left-ms=N quiet-ms=N proved=0/1 cut=0/1 last=WORD fails=N backfeed=0/1"
struct t30c_line { uint64_t seq, plug, setups, resets, left, quiet, fails; bool there /* the case */, proved, cut, backfeed; enum t30c_cable cable; enum t30c_port port; char last[32]; };
// What outlives a start of macOS. skip: this start stays with the cable, because the last one ended hard in the keyboard's first minute
struct t30c_memory { uint32_t early /* such ends in a row */, n; int64_t late[T30C_LATE]; bool skip; };
struct t30c_status { enum t30c_setting setting; enum t30c_state state; const char *why; char settingWhy[24]; bool there, proof; enum t30c_cable cable; enum t30c_port port; enum t30c_answer answer; uint64_t since, next; uint32_t bad; char last[32]; };

struct t30c_sys {
  void *me;
  uint64_t (*now)(void *me);
  int (*command)(void *me, const char *text);                                  // kern.t30_dock_run; 0 or errno. May take 4 s
  enum t30c_setting (*setting)(void *me, uint64_t *stamp, char why[24]);       // stamp: changes whenever somebody writes the file; "keyboard" of an earlier start is auto
  bool (*settingCable)(void *me, const char *why);                             // the service itself: off until the user says otherwise
  bool (*proof)(void *me); void (*proofGone)(void *me);
  enum t30c_guard (*guard)(void *me, bool *ours);                              // ours: of this start of macOS
  bool (*guardSet)(void *me, enum t30c_guard g); void (*guardClear)(void *me);      // true: it is on the disk
  void (*load)(void *me, struct t30c_memory *m); bool (*save)(void *me, const struct t30c_memory *m);
  int (*battery)(void *me);                                                    // percent, below 0: not known
  int64_t (*wall)(void *me);
  void (*publish)(void *me, const struct t30c_status *s); void (*log)(void *me, const char *line);
};

struct t30c {
  struct t30c_sys sys; uint64_t startAfter; struct t30c_memory memory; struct t30c_line l;
  bool begun;                                            // the files of the last start have been looked at
  enum t30c_setting setting; uint64_t stamp; bool stamped;
  bool distrust;                                         // our own 5 V came back: nothing more, whatever the files say
  enum t30c_guard guard;                                 // what is on the disk from us
  uint64_t batteryAt, countAt; bool low, countOwed;      // countOwed: a hard end is not in the file yet
  bool full;                                             // macOS has too many old devices: nothing before the case was off once, and then most likely the same again
  bool mine;                                             // this service began (or took over) the keyboard that runs
  bool foreign;                                          // ... and this one can not be taken over: a trial by hand
  uint64_t beginAt, failsAt, lookAt, stopAt;             // commands whose effect is not seen yet
  uint64_t onAt, renewAt, leaseAt, renewTry; bool good;
  uint32_t bad, refused, looksBad; uint64_t again;       // failures since the case came on; refused commands in a row; not before
  const char *badWhy;
  uint64_t caseAt, offAt;
  uint64_t unknownAt; bool cableIn, cableSeen; uint64_t plug;
  enum t30c_answer answer; uint64_t askAt, wantLookAt;   // askAt: since then the cable could have asked, 0: it can not
  uint64_t provedAt;
  struct t30c_status status, told; bool everTold; uint64_t toldAt;
};

// ---- the kernel's line ----
static inline const char *t30c_field(const char *line, const char *name)
{
  const size_t n = strlen(name);
  for (const char *p = line; (p = strchr(p, ' ')); ) { p++; if (!strncmp(p, name, n) && p[n] == '=') return p + n + 1; }
  return NULL;
}
static inline bool t30c_number(const char *line, const char *name, uint64_t most, uint64_t *to)
{
  const char *p = t30c_field(line, name); uint64_t v = 0; unsigned n = 0;
  if (!p) return false;
  for (; *p >= '0' && *p <= '9' && n < 19; p++, n++) v = v * 10 + (uint64_t)(*p - '0');
  if (!n || (*p && *p != ' ') || v > most) return false;
  *to = v; return true;
}
static inline bool t30c_word(const char *line, const char *name, const char *const *words, unsigned count, unsigned *to)
{
  const char *p = t30c_field(line, name); if (!p) return false;
  const size_t n = strcspn(p, " ");
  for (unsigned i = 0; i < count; i++) if (strlen(words[i]) == n && !strncmp(p, words[i], n)) { *to = i; return true; }
  return false;
}
// Whole or not at all: a line that lacks a field is no line. Fields that are new are passed over
static inline bool t30c_parse(const char *line, struct t30c_line *l)
{
  static const char *const cables[] = { "0", "1", "unknown" }; const uint64_t any = ~0ull; uint64_t there, proved, cut, backfeed; unsigned cable, port;
  memset(l, 0, sizeof(*l));
  if (strncmp(line, "v1 ", 3) || !t30c_number(line, "seq", any, &l->seq) || !t30c_number(line, "case", 1, &there) || !t30c_word(line, "cable", cables, 3, &cable) || !t30c_number(line, "plug", any, &l->plug) ||
      !t30c_number(line, "setups", any, &l->setups) || !t30c_number(line, "resets", any, &l->resets) || !t30c_word(line, "port", t30c_ports, 3, &port) || !t30c_number(line, "left-ms", any, &l->left) ||
      !t30c_number(line, "quiet-ms", any, &l->quiet) || !t30c_number(line, "proved", 1, &proved) || !t30c_number(line, "cut", 1, &cut) || !t30c_number(line, "fails", any, &l->fails) || !t30c_number(line, "backfeed", 1, &backfeed)) return false;
  const char *w = t30c_field(line, "last"); if (!w) return false;
  const size_t n = strcspn(w, " "); if (!n || n >= sizeof(l->last)) return false;
  memcpy(l->last, w, n); l->last[n] = 0;
  l->there = there; l->proved = proved; l->cut = cut; l->backfeed = backfeed; l->cable = (enum t30c_cable)cable; l->port = (enum t30c_port)port;
  return true;
}

// ---- small parts ----
static inline void t30c_init(struct t30c *c, const struct t30c_sys *sys, uint64_t startAfter) { memset(c, 0, sizeof(*c)); c->sys = *sys; c->startAfter = startAfter; c->status.why = "-"; c->badWhy = "-"; }
static inline uint64_t t30c_now(struct t30c *c) { return c->sys.now(c->sys.me); }
static inline void t30c_log(struct t30c *c, const char *line) { c->sys.log(c->sys.me, line); }
static inline uint32_t t30c_until(uint64_t now, uint64_t at) { const uint64_t d = at > now ? at - now : 1; return d > T30C_WAIT_MOST ? T30C_WAIT_MOST : (uint32_t)d; }

static inline uint32_t t30c_tell(struct t30c *c, enum t30c_state state, const char *why, uint64_t next, uint32_t wait)      // the status file and, when something changed, the log
{
  struct t30c_status *s = &c->status; const struct t30c_status *t = &c->told; const uint64_t now = t30c_now(c);
  if (!c->everTold || s->state != state) s->since = now;
  s->state = state; s->why = why; s->next = next > now ? next : 0; s->setting = c->setting; s->bad = c->bad; s->answer = c->answer;
  s->there = c->l.there; s->cable = c->l.cable; s->port = c->l.port; snprintf(s->last, sizeof(s->last), "%s", *c->l.last ? c->l.last : "-");
  const bool changed = !c->everTold || s->state != t->state || strcmp(why, t->why) || s->setting != t->setting || s->answer != t->answer || s->there != t->there || s->cable != t->cable;
  if (!changed && s->next == t->next && s->port == t->port && s->bad == t->bad && s->proof == t->proof && !strcmp(s->last, t->last) && now - c->toldAt < T30C_FRESH) return wait;
  c->sys.publish(c->sys.me, s);
  if (changed) {
    char line[200]; snprintf(line, sizeof(line), "%s%s%s; setting %s, case %s, cable %s%s%s, last end %s", t30c_states[state], strcmp(why, "-") ? ": " : "", strcmp(why, "-") ? why : "", t30c_settings[c->setting], s->there ? "on" : "off",
                             t30c_cables[s->cable], c->answer ? ", a " : "", c->answer ? t30c_answers[c->answer] : "", s->last);
    t30c_log(c, line);
  }
  c->told = *s; c->toldAt = now; c->everTold = true;
  return wait;
}
static inline uint64_t t30c_pause(uint32_t n) { return n <= 1 ? 2000 : n == 2 ? 10000 : 60000; }
static inline int t30c_say(struct t30c *c, const char *text)      // a command; the log has its failures
{
  const int e = c->sys.command(c->sys.me, text);
  if (e) { char line[100]; snprintf(line, sizeof(line), "\"%s\" was not taken: error %d", text, e); t30c_log(c, line); }
  return e;
}
static inline void t30c_switchOff(struct t30c *c, const char *why)      // the setting, by the service itself
{
  char line[100]; snprintf(line, sizeof(line), "THE SETTING IS NOW cable: %s. Again: t30case auto", why); t30c_log(c, line);
  if (!c->sys.settingCable(c->sys.me, why)) { c->distrust = true; t30c_log(c, "the setting can not be written: nothing more until the service begins again"); }
}

// ---- hard ends ----
static inline enum t30c_guard t30c_kind(const struct t30c *c) { return c->good ? c->low ? T30C_G_LOW : T30C_G_GOOD : c->low ? T30C_G_LOW_TRYING : T30C_G_TRYING; }
static inline bool t30c_guardTo(struct t30c *c, enum t30c_guard g) { if (c->guard == g) return true; if (!c->sys.guardSet(c->sys.me, g)) return false; c->guard = g; return true; }
static inline void t30c_guardGone(struct t30c *c) { if (c->guard) { c->sys.guardClear(c->sys.me); c->guard = T30C_G_NONE; } }
static inline void t30c_counted(struct t30c *c)      // the count first, then the guard away: a power cut in between counts twice, never not at all. A full disk: tried again
{
  const uint64_t now = t30c_now(c); if (!c->countOwed || now < c->countAt) return;
  if (!c->sys.save(c->sys.me, &c->memory)) { if (!c->countAt) t30c_log(c, "the file \"crashes\" can not be written"); c->countAt = now + 10000; return; }
  c->countOwed = false; if (!c->guard) c->sys.guardClear(c->sys.me);      // c->guard: the file is this start's already
}
static inline void t30c_lastStart(struct t30c *c)      // once, before anything else: did the last start end hard while the keyboard was on?
{
  bool ours = false; struct t30c_memory *m = &c->memory; c->begun = true;
  c->sys.load(c->sys.me, m);
  const enum t30c_guard g = c->sys.guard(c->sys.me, &ours);
  if (g == T30C_G_NONE) return;
  if (ours) { c->guard = g; c->good = g == T30C_G_GOOD || g == T30C_G_LOW; c->low = g == T30C_G_LOW || g == T30C_G_LOW_TRYING; c->offAt = t30c_now(c); return; }      // only the service was killed
  const char *off = NULL;
  if (g == T30C_G_TRYING) {
    m->skip = true;
    if (++m->early >= 2) { off = "two-crashes"; m->early = 0; }
    t30c_log(c, "the last start ended hard in the keyboard's first minute: this start stays with the cable");
  } else if (g == T30C_G_LOW_TRYING) {      // switching on may have taken the last of the battery, or it was a crash: nobody can tell. So every second start at most, and never the setting
    const int p = c->sys.battery(c->sys.me); m->skip = p <= T30C_EMPTY + 3;      // not read (-1): skip. Clearly charged since: switching on cannot take the last of it again
    t30c_log(c, m->skip ? "the last start ended in the keyboard's first minute with a nearly empty battery: this start stays with the cable" : "the last start ended in the keyboard's first minute with a nearly empty battery; it is charged now: not counted");
  } else if (g == T30C_G_GOOD) {
    const int64_t day = c->sys.wall(c->sys.me); uint32_t n = 0;
    for (uint32_t i = 0; i < m->n; i++) if (llabs(day - m->late[i]) < T30C_DAY) m->late[n++] = m->late[i];      // also those "in the future": the clock may have been wrong
    if (n == T30C_LATE) memmove(m->late, m->late + 1, sizeof(*m->late) * --n);
    m->late[n++] = day; m->n = n; m->early = 0;
    t30c_log(c, "the last start ended hard while the keyboard was on");
    if (n >= T30C_LATE) { off = "three-crashes-in-a-day"; m->n = 0; }
  } else t30c_log(c, "the last start ended with an empty battery while the keyboard was on: not counted");
  if (off) t30c_switchOff(c, off);
  c->countOwed = true; t30c_counted(c);
}
static inline void t30c_battery(struct t30c *c)      // for the guard file alone: at 5 % and below the next hard end is the battery's
{
  const uint64_t now = t30c_now(c); if (now < c->batteryAt) return;
  c->batteryAt = now + 30000; const int p = c->sys.battery(c->sys.me);
  if (p < 0) return;
  c->low = p <= T30C_EMPTY || (c->low && p <= T30C_EMPTY + 3);
  if (c->guard) t30c_guardTo(c, t30c_kind(c));
}

// ---- what the line says ----
static inline void t30c_ended(struct t30c *c, bool failed, const char *why)      // the keyboard is not on any more
{
  const uint64_t now = t30c_now(c);
  c->mine = false; c->beginAt = c->lookAt = c->stopAt = c->onAt = c->wantLookAt = 0; c->offAt = now;
  if (!failed) return;
  c->bad++; c->badWhy = why; c->again = now + t30c_pause(c->bad);
  char line[100]; snprintf(line, sizeof(line), "failure %u: %s, last end %s", c->bad, why, c->l.last); t30c_log(c, line);
}
static inline void t30c_see(struct t30c *c)
{
  const struct t30c_line *l = &c->l; const uint64_t now = t30c_now(c);
  // the case. Off once: a new try for everything
  if (!l->there) { c->caseAt = 0; c->bad = c->refused = c->looksBad = 0; c->again = 0; c->full = false; } else if (!c->caseAt) c->caseAt = now;
  // the cable. Not known: as before for 10 s, then as a cable that is in
  if (l->cable != T30C_NOT_KNOWN) { c->cableIn = l->cable == T30C_IN; c->cableSeen = true; c->unknownAt = 0; }
  else { if (!c->unknownAt) c->unknownAt = now; if (!c->cableSeen || now - c->unknownAt >= T30C_UNKNOWN) c->cableIn = true; }
  if (!c->cableIn || l->plug != c->plug) { c->answer = T30C_NONE; c->askAt = c->wantLookAt = 0; c->looksBad = 0; }      // the answer holds until the cable is out
  c->plug = l->plug;
  // the port
  if (l->port == T30C_P_CASE) {
    c->askAt = 0;
    if (c->mine && l->left > T30C_LEASE * 1000) c->mine = false;      // ours ended and a trial by hand began between two looks
    if (c->beginAt) { c->beginAt = 0; c->mine = true; c->onAt = now; }
    if (c->lookAt && now - c->lookAt >= T30C_TURN_MOST) { c->lookAt = 0; c->looksBad++; c->again = now + 2000; t30c_log(c, "the look did not begin"); }
    if (c->stopAt && now - c->stopAt >= T30C_TURN_MOST) c->stopAt = 0;      // told again
    if (c->mine && !c->onAt) c->onAt = now;
  } else {
    const bool full = l->port == T30C_P_CABLE && !strcmp(l->last, "full"); c->foreign = false;
    if (c->mine) { c->full = full; t30c_ended(c, !full && l->there && !c->stopAt && !c->lookAt && now < c->leaseAt, "the keyboard ended by itself"); }      // no failure: the case came off, told to, our look, or we were too late with the lease. Also back to a look that is not over yet: an "everyday" after it that failed
    if (l->port == T30C_P_LOOKING) c->lookAt = c->onAt = 0;
    if (l->port == T30C_P_CABLE && c->beginAt && (!l->there || l->cut)) { c->beginAt = 0; c->offAt = now; }
    if (c->beginAt && ((l->port == T30C_P_CABLE && l->fails > c->failsAt) || now - c->beginAt >= T30C_BEGIN_MOST)) { c->full = full; t30c_ended(c, !full, "the keyboard did not begin"); }
    if (c->stopAt && now - c->stopAt >= T30C_TURN_MOST) c->stopAt = 0;
    if (c->cableIn && !c->beginAt) {      // whoever is on the cable can ask now
      if (!c->askAt) c->askAt = now;
      if (l->setups) c->answer = T30C_COMPUTER;      // also after "charger": the case was off meanwhile and somebody asked after all
      else if (!c->answer && now - c->askAt >= (l->resets ? T30C_LOOK_LONG : T30C_LOOK)) c->answer = T30C_CHARGER;
    }
  }
}

// ---- what to do ----
static inline uint32_t t30c_begin(struct t30c *c)      // the port is not the case's and should be
{
  const uint64_t now = t30c_now(c); const struct t30c_line *l = &c->l;
  if (c->beginAt) return t30c_tell(c, T30C_S_BEGIN, "-", 0, 200);
  if (now - c->caseAt < T30C_STEADY) return t30c_tell(c, T30C_S_CABLE, "case-just-put-on", c->caseAt + T30C_STEADY, t30c_until(now, c->caseAt + T30C_STEADY));
  if (c->bad >= 3 || l->fails >= 3) return t30c_tell(c, T30C_S_BLOCKED, "three-failures", 0, T30C_WAIT_MOST);
  if (now < c->again) return t30c_tell(c, T30C_S_CABLE, c->badWhy, c->again, t30c_until(now, c->again));
  if (!l->proved) {      // once in a start of macOS: the kernel keeps it
    if (now < c->provedAt) return t30c_tell(c, T30C_S_CABLE, "proof-not-taken", c->provedAt, t30c_until(now, c->provedAt));
    if (!t30c_say(c, "passed-before")) { c->refused = 0; c->provedAt = t30c_now(c) + 10000; return 50; }      // taken, so the next line says proved=1. If not: not again and again
    c->refused++; c->badWhy = "proof-not-taken"; c->again = t30c_now(c) + t30c_pause(c->refused);
    return 50;
  }
  if (!t30c_guardTo(c, t30c_kind(c)) && !c->good) {      // without it a crash would come again at every start. Once the keyboard has worked in this start, a full disk is no reason
    c->badWhy = "no-guard-file"; c->again = now + 60000; return 50;
  }
  char text[24]; snprintf(text, sizeof(text), "everyday %d", T30C_LEASE);
  const uint64_t fails = l->fails, before = t30c_now(c); const int e = t30c_say(c, text); const uint64_t after = t30c_now(c);
  if (e) {      // nothing was switched: again and again, but seldom
    c->refused++; c->badWhy = e == EBUSY ? "port-busy" : e == EINVAL ? "kernel-without-everyday" : e == ETIMEDOUT ? "no-answer-from-the-kernel" : "refused-by-the-kernel"; c->again = after + t30c_pause(c->refused); c->offAt = after;
    return 50;
  }
  c->refused = 0; c->beginAt = after ? after : 1; c->failsAt = fails; c->leaseAt = before + T30C_LEASE * 1000; c->renewAt = after + T30C_RENEW; c->onAt = 0; c->renewTry = 0;      // leaseAt: the earliest moment at which it can end by itself
  return t30c_tell(c, T30C_S_BEGIN, "-", 0, 100);
}
static inline uint32_t t30c_keyboard(struct t30c *c, bool ask, bool stop)      // the port is the case's. ask: somebody new is on the cable; stop: it should not be
{
  const uint64_t now = t30c_now(c); const struct t30c_line *l = &c->l; char text[24];
  if (!c->mine && !c->foreign) {      // from a service before this one, or a trial by hand: only the first can be renewed. To end: it gets 1 s
    if (now < c->renewTry) return t30c_tell(c, T30C_S_HAND, "-", c->renewTry, t30c_until(now, c->renewTry));
    snprintf(text, sizeof(text), "renew %d", stop ? 1 : T30C_LEASE);
    const int e = t30c_say(c, text); const uint64_t after = t30c_now(c);
    if (e == EBUSY || e == ETIMEDOUT) { c->renewTry = after + 2000; return 50; }
    if (e) { c->foreign = true; return t30c_tell(c, T30C_S_HAND, "-", 0, T30C_WAIT_MOST); }
    t30c_log(c, stop ? "the keyboard of an earlier service ends" : "the keyboard of an earlier service is taken over");
    c->mine = true; c->onAt = after; c->leaseAt = now + (stop ? 1000 : T30C_LEASE * 1000); c->renewAt = after + T30C_RENEW; if (stop) c->stopAt = after;
    return 50;
  }
  if (c->foreign) return t30c_tell(c, T30C_S_HAND, "-", 0, T30C_WAIT_MOST);      // it ends by its own time. Never stopped from here: somebody is testing
  if (!l->there) return t30c_tell(c, T30C_S_CABLE, "no-case", 0, 200);      // the kernel is at it
  if (stop) {
    if (!c->stopAt) { if (now < c->again) return t30c_until(now, c->again); if (t30c_say(c, "stop")) c->again = t30c_now(c) + 1000; else c->stopAt = t30c_now(c); }
    return t30c_tell(c, T30C_S_CABLE, "-", 0, 200);
  }
  if (now - c->onAt >= T30C_GOOD && (!c->good || c->bad || c->memory.early)) {      // it has worked. Late hard ends are counted from here on
    c->good = true; c->bad = 0;
    if (c->memory.early) { c->memory.early = 0; c->sys.save(c->sys.me, &c->memory); }
    if (!t30c_guardTo(c, t30c_kind(c))) t30c_log(c, "the guard file can not be written");
  }
  if (now >= c->renewAt) {      // before the look: waiting for a pause in the typing must not use up the lease
    snprintf(text, sizeof(text), "renew %d", T30C_LEASE);
    const int e = t30c_say(c, text);
    if (e == EPERM) { c->mine = false; c->foreign = true; return 50; }      // no keyboard of ours is on: it has just ended, which the next line says, or this is a trial by hand
    if (!e) { c->leaseAt = now + T30C_LEASE * 1000; c->renewAt = t30c_now(c) + T30C_RENEW; } else c->renewAt = t30c_now(c) + 2000;
    return 50;
  }
  if (ask) {
    if (c->lookAt) return t30c_tell(c, T30C_S_ASKING, "-", 0, 100);
    if (!c->wantLookAt) c->wantLookAt = now;
    if (now < c->again) return t30c_until(now, c->again);
    if (l->quiet < T30C_PAUSE && now - c->wantLookAt < T30C_PAUSE_MOST) return 100;      // and not one word of it, not even that a cable is in: the log and the status would say that somebody typed just now. The look tells it
    if (c->looksBad >= 3) {      // a kernel that can not look: then the whole way back. A computer wins, so the question is asked in any case
      if (!c->stopAt) { if (t30c_say(c, "stop")) c->again = t30c_now(c) + 1000; else c->stopAt = t30c_now(c); }
      return 200;
    }
    snprintf(text, sizeof(text), "look %d", T30C_LOOK_MOST); const int e = t30c_say(c, text);
    if (e) { c->looksBad++; c->again = t30c_now(c) + 2000; if (e == EPERM) c->renewAt = 0; }      // EPERM: perhaps it is not ours any more, and renewing tells
    else c->lookAt = t30c_now(c);
    return 50;
  }
  c->lookAt = c->wantLookAt = 0;
  return t30c_tell(c, T30C_S_KEYBOARD, "-", 0, t30c_until(now, c->good ? c->renewAt : c->onAt + T30C_GOOD < c->renewAt ? c->onAt + T30C_GOOD : c->renewAt));
}

// line: what the kernel said just now; NULL: it has no such part; "": it could not be read, or came too late. Returns how long the next read may wait, in ms
static inline uint32_t t30c_tick(struct t30c *c, const char *line)
{
  const uint64_t now = t30c_now(c); struct t30c_line l; uint64_t stamp = 0;
  if (!line) { memset(&c->l, 0, sizeof(c->l)); c->setting = c->sys.setting(c->sys.me, &stamp, c->status.settingWhy); c->status.proof = c->sys.proof(c->sys.me); return t30c_tell(c, T30C_S_NOTHING, "-", 0, T30C_WAIT_MOST); }
  if (!c->begun) t30c_lastStart(c);
  t30c_counted(c);
  const enum t30c_setting s = c->sys.setting(c->sys.me, &stamp, c->status.settingWhy);
  if (c->stamped && stamp != c->stamp) { c->bad = c->refused = c->looksBad = 0; c->again = 0; c->full = false; if (s != T30C_CABLE) { c->sys.load(c->sys.me, &c->memory); c->foreign = c->distrust = false; } }      // a person asked: `t30case auto` has also taken the file of the crashes away
  c->setting = s; c->stamp = stamp; c->stamped = true;
  c->status.proof = c->sys.proof(c->sys.me);
  if (!t30c_parse(line, &l)) return t30c_tell(c, c->mine ? T30C_S_KEYBOARD : T30C_S_BLOCKED, "kernel-line-not-readable", 0, 1000);      // no command without eyes: the lease then gives the port to the cable
  c->l = l; t30c_see(c); t30c_battery(c);
  if (l.backfeed) {      // our own 5 V reached USB-C: the proof was wrong
    if (c->status.proof) { c->sys.proofGone(c->sys.me); t30c_log(c, "OUR OWN 5 V CAME BACK AT USB-C: the proof is withdrawn"); c->status.proof = false; }
    if (c->setting != T30C_CABLE && !c->distrust) t30c_switchOff(c, "voltage-came-back");
  }
  if (c->guard && !c->mine && !c->beginAt && l.port == T30C_P_CABLE && now - c->offAt >= T30C_AFTER) t30c_guardGone(c);      // it was on and is off again in order
  const char *no = l.backfeed ? "voltage-came-back" : l.cut ? "cut-until-the-next-start" : c->distrust ? "setting-not-written" : c->setting == T30C_CABLE ? "-" : c->memory.skip ? "crashed-last-time" : !c->status.proof ? "5-volt-proof-missing" : c->full ? "too-many-old-devices" : NULL;      // NULL: the keyboard may be on
  if (now < c->startAfter) return t30c_tell(c, l.port == T30C_P_CASE ? T30C_S_HAND : T30C_S_WAIT, "-", c->startAfter, t30c_until(now, c->startAfter));
  const bool looks = c->setting == T30C_AUTO && c->cableIn, ask = looks && !c->answer, computer = looks && c->answer == T30C_COMPUTER;
  if (l.port == T30C_P_CASE && !l.cut) return t30c_keyboard(c, ask, no || computer);
  if (no) return t30c_tell(c, strcmp(no, "-") ? T30C_S_BLOCKED : T30C_S_CABLE, no, 0, c->guard ? 1000 : T30C_WAIT_MOST);
  if (!l.there) return t30c_tell(c, T30C_S_CABLE, "no-case", 0, ask ? 500 : T30C_WAIT_MOST);
  if (computer && l.port == T30C_P_LOOKING && !c->stopAt) { c->stopAt = now; t30c_say(c, "stop"); return 50; }      // the keyboard's devices end now, not after the look's 10 s: macOS shows its own keyboard sooner
  if (computer) return t30c_tell(c, T30C_S_CABLE, "a-computer-is-on-the-cable", 0, T30C_WAIT_MOST);
  if (ask) return t30c_tell(c, T30C_S_ASKING, "-", 0, 100);      // the port is with the cable anyway, or the look is under way
  return t30c_begin(c);
}
static inline void t30c_end(struct t30c *c)      // the service is ended in order: at a shutdown, or by launchctl
{
  if (!c->begun) { bool ours = false; if (c->sys.guard(c->sys.me, &ours) && ours) c->sys.guardClear(c->sys.me); return; }      // ended before its first look, after a service that was killed
  if (c->mine || c->beginAt || c->l.port == T30C_P_LOOKING) { t30c_say(c, "stop"); c->mine = false; c->beginAt = 0; }
  t30c_guardGone(c);      // what comes now is a shutdown, and the kernel cuts by itself
}
#endif
