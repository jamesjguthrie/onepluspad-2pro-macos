// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30case.c   the keyboard case's service: with the case on, the keyboard works unless a computer answers on the cable. The decisions are in t30case.h; here is only what touches the system.
//   t30cased run [--after SECONDS]                the service itself (org.t30.case.plist)
//   t30case auto | keyboard | cable | status      the same file under another name. The first three as root
//   --dry DIR                                     for the test on a Mac: every path lies in DIR, the kernel is the files DIR/line, DIR/refuse and DIR/commands. Nothing outside DIR is used
// It stores and logs nothing about the keys, not even when somebody typed.
#include "t30case.h"
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

#define KEEP "/private/var/t30case"
enum { LOG_MOST = 256 * 1024 };
static const char *dry = ""; static volatile sig_atomic_t ending; static int wake[2] = { -1, -1 };

static const char *in(const char *path)      // a few at a time
{
  static char ring[8][1024]; static unsigned at; char *to = ring[at++ % 8];
  snprintf(to, sizeof(ring[0]), "%s%s", dry, path);
  return to;
}
static size_t slurp(const char *path, char *to, size_t size)      // text; 0: nothing there
{
  const int f = open(path, O_RDONLY | O_CLOEXEC); size_t n = 0; ssize_t r;
  if (f >= 0) { while (n < size - 1 && (r = read(f, to + n, size - 1 - n)) > 0) n += (size_t)r; close(f); }
  to[n] = 0;
  return n;
}
static bool flushed(const char *path)      // the name of a file too: fsync alone leaves it in the flash's cache, where a power loss takes it
{
  char dir[1100]; strlcpy(dir, path, sizeof(dir)); *strrchr(dir, '/') = 0;
  const int d = open(dir, O_RDONLY | O_CLOEXEC); if (d < 0) return false;
  const bool good = fcntl(d, F_FULLFSYNC) != -1 || !fsync(d); close(d);
  return good;
}
// Whole or not at all. safe: when it returns true the file is on the disk under its name
static bool spill(const char *path, mode_t mode, bool safe, const char *text)
{
  char temp[1100]; const size_t n = strlen(text); snprintf(temp, sizeof(temp), "%s.new", path);
  unlink(temp);
  const int f = open(temp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600); if (f < 0) return false;
  bool good = write(f, text, n) == (ssize_t)n && !fchmod(f, mode);
  if (safe) good = good && (fcntl(f, F_FULLFSYNC) != -1 || !fsync(f));
  close(f);
  good = good && !rename(temp, path);
  if (!good) unlink(temp);
  return good && (!safe || flushed(path));
}
static void gone(const char *path) { const char *p = in(path); if (!unlink(p)) flushed(p); }

static uint64_t clockMs(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) / 1000000; }      // since the start of macOS; setting the clock does not move it
static uint64_t now(void *me) { (void)me; return clockMs(); }
static int64_t wall(void *me) { (void)me; return time(NULL); }
static const char *thisStart(void)      // its name. "-": there is none, then no setting but cable counts, because a crash could not be told from a start
{
  static char name[64]; size_t n = sizeof(name); if (*name) return name;
  if (*dry) { slurp(in("/boot"), name, sizeof(name)); name[strcspn(name, "\n")] = 0; }
  else if (sysctlbyname("kern.bootsessionuuid", name, &n, NULL, 0)) *name = 0;
  if (!*name || strchr(name, ' ')) strlcpy(name, "-", sizeof(name));
  return name;
}

static void note(void *me, const char *line)
{
  (void)me; struct stat s; char when[40]; const time_t t = time(NULL); struct tm l; const char *path = in("/private/var/log/t30case.log");
  if (!lstat(path, &s) && s.st_size > LOG_MOST - 512) rename(path, in("/private/var/log/t30case.log.1"));
  FILE *f = fopen(path, "ae"); if (!f) return;
  localtime_r(&t, &l); strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", &l); fprintf(f, "%s %s\n", when, line); fclose(f);
}

// Waiting that ends when a signal comes
static void onSignal(int n) { (void)n; const int e = errno; ending = 1; if (write(wake[1], "", 1) < 0) { } errno = e; }
static void nap(uint64_t ms) { fd_set r; FD_ZERO(&r); FD_SET(wake[0], &r); struct timeval t = { (time_t)(ms / 1000), (suseconds_t)(ms % 1000 * 1000) }; if (!ending) select(wake[0] + 1, &r, NULL, NULL, &t); }

// ---- the kernel ----
static int command(void *me, const char *text)      // up to 4 s in the kernel. The lease covers us if it takes longer
{
  (void)me;
  if (*dry) {
    FILE *f = fopen(in("/commands"), "ae"); if (f) { fprintf(f, "%s\n", text); fclose(f); }
    char t[16]; return slurp(in("/refuse"), t, sizeof(t)) ? atoi(t) : 0;
  }
  return sysctlbyname("kern.t30_dock_run", NULL, NULL, (void *)(uintptr_t)text, strlen(text) + 1) ? errno : 0;
}
// Waits until something is new after `seq`, at most `most` ms. NULL: this kernel has no such part; "": not to be read
static const char *ask(uint64_t seq, uint32_t most, char *to, size_t size)
{
  *to = 0;
  if (*dry) {
    for (const uint64_t until = clockMs() + most;; nap(10)) { struct t30c_line l; const size_t n = slurp(in("/line"), to, size); if (!n) return NULL; to[strcspn(to, "\n")] = 0; if (!t30c_parse(to, &l) || l.seq != seq || clockMs() >= until || ending) return to; }
  }
  char wish[48]; snprintf(wish, sizeof(wish), "%llu %u", (unsigned long long)seq, most); size_t n = size - 1;
  if (sysctlbyname("kern.t30_dock_wait", to, &n, wish, strlen(wish) + 1)) { const int e = errno; *to = 0; return e == ENOENT ? NULL : ""; }
  to[n] = 0; to[strcspn(to, "\r\n")] = 0;
  return to;
}
static int battery(void *me)      // for the guard file alone (t30case.h)
{
  (void)me; int v = -1;
  if (*dry) { char t[16]; return slurp(in("/battery"), t, sizeof(t)) ? atoi(t) : -1; }
  const io_service_t s = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching("AppleSmartBattery")); if (!s) return -1;
  CFTypeRef p = IORegistryEntryCreateCFProperty(s, CFSTR("CurrentCapacity"), kCFAllocatorDefault, 0);
  if (p) { if (CFGetTypeID(p) != CFNumberGetTypeID() || !CFNumberGetValue((CFNumberRef)p, kCFNumberIntType, &v) || v > 100) v = -1; CFRelease(p); }
  IOObjectRelease(s);
  return v;
}

// ---- files. setting: "auto", "cable [WHY]" or "keyboard START"; proved: one line beginning with "proved "; trying: the guard; crashes: what it has shown ----
static enum t30c_setting setting(void *me, uint64_t *stamp, char why[24])
{
  (void)me; char t[160], word[16] = "", more[64] = ""; struct stat s; const char *path = in(KEEP "/setting");
  *stamp = stat(path, &s) ? 0 : ((uint64_t)s.st_mtimespec.tv_sec * 1000000007ull) ^ ((uint64_t)s.st_mtimespec.tv_nsec << 20) ^ s.st_ino * 0x9e3779b97f4a7c15ull ^ 1;
  slurp(path, t, sizeof(t)); const int n = sscanf(t, "%15s %63s", word, more); strlcpy(why, "-", 24);
  if (!strcmp(thisStart(), "-")) { strlcpy(why, "no-name-of-this-start", 24); return T30C_CABLE; }
  if (n == 1 && !strcmp(word, "auto")) return T30C_AUTO;
  if (n == 2 && !strcmp(word, "keyboard")) return strcmp(more, thisStart()) ? T30C_AUTO : T30C_KEYBOARD;      // only until the next start
  if (n >= 1 && !strcmp(word, "cable")) { if (n == 2) strlcpy(why, more, 24); return T30C_CABLE; }
  strlcpy(why, n < 1 ? "nothing-set-yet" : "file-not-readable", 24);
  return T30C_CABLE;
}
static bool settingCable(void *me, const char *why) { (void)me; char t[80]; snprintf(t, sizeof(t), "cable %s\n", why); return spill(in(KEEP "/setting"), 0644, true, t); }
static bool proof(void *me) { (void)me; char t[16]; return slurp(in(KEEP "/proved"), t, sizeof(t)) > 7 && !strncmp(t, "proved ", 7); }
static void proofGone(void *me) { (void)me; gone(KEEP "/proved"); }
static enum t30c_guard guard(void *me, bool *ours)
{
  (void)me; char t[160], start[64] = "", kind[16] = ""; struct stat s; *ours = false;
  if (lstat(in(KEEP "/trying"), &s)) return errno == ENOENT ? T30C_G_NONE : T30C_G_TRYING;
  slurp(in(KEEP "/trying"), t, sizeof(t));
  if (sscanf(t, "v1 start=%63s kind=%15s", start, kind) != 2) return T30C_G_TRYING;      // the careful answer
  *ours = !strcmp(start, thisStart());
  return !strcmp(kind, "good") ? T30C_G_GOOD : !strcmp(kind, "low") ? T30C_G_LOW : !strcmp(kind, "low-trying") ? T30C_G_LOW_TRYING : T30C_G_TRYING;
}
static bool guardSet(void *me, enum t30c_guard g) { (void)me; char t[160]; snprintf(t, sizeof(t), "v1 start=%s kind=%s\n", thisStart(), t30c_guards[g]); return spill(in(KEEP "/trying"), 0600, true, t); }
static void guardClear(void *me) { (void)me; gone(KEEP "/trying"); }
static void load(void *me, struct t30c_memory *m)
{
  (void)me; char t[256], start[64] = ""; unsigned early = 0, n = 0; long long a[T30C_LATE] = { 0 }; memset(m, 0, sizeof(*m)); slurp(in(KEEP "/crashes"), t, sizeof(t));
  if (sscanf(t, "v1 early=%u skip=%63s n=%u %lld %lld %lld", &early, start, &n, &a[0], &a[1], &a[2]) != 3 + T30C_LATE || n > T30C_LATE) return;
  m->early = early; m->skip = !strcmp(start, thisStart()); m->n = n; for (unsigned i = 0; i < T30C_LATE; i++) m->late[i] = a[i];
}
static bool save(void *me, const struct t30c_memory *m)
{
  (void)me; char t[256]; snprintf(t, sizeof(t), "v1 early=%u skip=%s n=%u %lld %lld %lld\n", m->early, m->skip ? thisStart() : "-", m->n, (long long)m->late[0], (long long)m->late[1], (long long)m->late[2]);
  return spill(in(KEEP "/crashes"), 0600, true, t);
}
static void publish(void *me, const struct t30c_status *s)
{
  char t[1024]; const long long w = time(NULL); const uint64_t n = now(me);
  snprintf(t, sizeof(t), "setting=%s\nsetting-why=%s\nstate=%s\nwhy=%s\nsince=%lld\nnext=%lld\ncase=%s\ncable=%s\non-the-cable=%s\nport=%s\nproof=%s\nfailures=%u\nlast-end=%s\nupdated=%lld\n", t30c_settings[s->setting], s->settingWhy, t30c_states[s->state], s->why,
           w - (long long)((n - s->since) / 1000), s->next > n ? w + (long long)((s->next - n + 999) / 1000) : 0ll, s->there ? "on" : "off", t30c_cables[s->cable], t30c_answers[s->answer], t30c_ports[s->port], s->proof ? "yes" : "no", s->bad, s->last, w);
  spill(in("/private/var/run/t30case.status"), 0644, false, t);
}

static int service(uint64_t after)
{
  if (!*dry && geteuid()) { fprintf(stderr, "t30cased: run as root\n"); return 77; }
  umask(022); mkdir(in(KEEP), 0755);
  const int lock = open(in("/private/var/run/t30cased.lock"), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) { fprintf(stderr, "t30cased: runs already\n"); return 75; }
  if (pipe(wake)) return 71;
  for (int i = 0; i < 2; i++) { fcntl(wake[i], F_SETFL, O_NONBLOCK); fcntl(wake[i], F_SETFD, FD_CLOEXEC); }
  struct sigaction a = { .sa_handler = onSignal }; sigaction(SIGTERM, &a, NULL); sigaction(SIGINT, &a, NULL); signal(SIGHUP, SIG_IGN); signal(SIGPIPE, SIG_IGN);
  const struct t30c_sys sys = { NULL, now, command, setting, settingCable, proof, proofGone, guard, guardSet, guardClear, load, save, battery, wall, publish, note };
  static struct t30c c; static char line[1024]; uint32_t wait = 1; t30c_init(&c, &sys, after * 1000); note(NULL, "the service begins");
  while (!ending) {
    const uint64_t from = clockMs(); const char *l = ask(c.l.seq, wait, line, sizeof(line)); if (ending) break;
    wait = t30c_tick(&c, l);
    if (!l || !*l) nap(wait); else if (clockMs() - from < 20) nap(20);      // a kernel that does not wait must not make us run in circles
  }
  t30c_end(&c); note(NULL, "the service ends");
  return 0;
}

static int turn(enum t30c_setting to)
{
  if (!*dry && geteuid()) { fprintf(stderr, "t30case: as root, please (sudo t30case %s)\n", t30c_settings[to]); return 77; }
  if (to != T30C_CABLE && !strcmp(thisStart(), "-")) { fputs("t30case: this start of macOS has no name (kern.bootsessionuuid); nothing was changed\n", stderr); return 69; }
  char t[100]; bool ours; mkdir(in(KEEP), 0755);
  if (to != T30C_CABLE) { if (guard(NULL, &ours) && !ours) guardClear(NULL); gone(KEEP "/crashes"); }      // somebody asks for it: the old crashes do not count any more. The guard of this start stays
  snprintf(t, sizeof(t), "%s%s%s\n", t30c_settings[to], to == T30C_KEYBOARD ? " " : "", to == T30C_KEYBOARD ? thisStart() : "");
  if (!spill(in(KEEP "/setting"), 0644, true, t)) { perror("t30case"); return 74; }
  puts(to == T30C_AUTO ? "auto: with the case on the keyboard works, unless a computer is on the cable" : to == T30C_CABLE ? "cable: the case stays off, the port goes back within about 3 seconds" :
       "keyboard: with the case on the keyboard works, also with a computer on the cable (no log, no shell over USB then). Until the next start, then auto. Taking the case off always gives the cable back");
  if (to != T30C_CABLE && !proof(NULL)) puts("BUT the 5 V proof is missing (" KEEP "/proved): until it is there the port stays with the cable");
  return 0;
}
static int status(void)
{
  static const char *const words[][2] = {
    { "state=no-kernel-part", "this image's kernel has no kern.t30_dock_wait: the service does nothing" }, { "why=cut-until-the-next-start", "the kernel has cut the case's 5 V: restart to use the keyboard" },
    { "why=too-many-old-devices", "macOS still holds too many devices of earlier keyboard uses: restart to use the keyboard" },
    { "why=three-failures", "it failed three times: take the case off once and put it on again" }, { "why=5-volt-proof-missing", "the 5 V proof is not stored: see the README" },
    { "why=crashed-last-time", "the last start ended hard just after the keyboard came on: the next start tries again, or t30case auto" }, { "why=voltage-came-back", "the case's 5 V came back at USB-C: do not use the keyboard before this is understood" },
    { "setting-why=two-crashes", "switched off by the service after two hard ends in a row: t30case auto tries again" }, { "setting-why=three-crashes-in-a-day", "switched off by the service after three hard ends within a day: t30case auto tries again" },
    { "why=kernel-line-not-readable", "the kernel's line can not be read: the port goes to the cable" }, { "state=trial-by-hand", "a keyboard trial by hand runs; the service leaves it alone" } };
  char t[2048]; const char *u;
  if (!slurp(in("/private/var/run/t30case.status"), t, sizeof(t))) { puts("state=none\nthe service has written nothing yet: does it run? (launchctl print system/org.t30.case)"); return 1; }
  fputs(t, stdout);
  for (size_t i = 0; i < sizeof(words) / sizeof(*words); i++) { char l[80]; snprintf(l, sizeof(l), "\n%s\n", words[i][0]); if (strstr(t, l)) printf("-> %s\n", words[i][1]); }      // none of them is the first line
  if ((u = strstr(t, "\nupdated=")) && llabs(time(NULL) - atoll(u + 9)) > 90) { puts("OLD: the service has not written for more than 90 seconds"); return 1; }
  return 0;
}

int main(int argc, char **argv)
{
  const char *what = NULL; uint64_t after = T30C_START_AFTER / 1000; bool good = true;
  for (int i = 1; i < argc; i++) {
    const bool more = i + 1 < argc;
    if (!strcmp(argv[i], "--after") && more) { char *e; after = strtoull(argv[++i], &e, 10); good &= *argv[i] && !*e && after <= 3600; }
    else if (!strcmp(argv[i], "--dry") && more) dry = argv[++i];
    else if (!what) what = argv[i];
    else good = false;
  }
  if (strlen(dry) > 700) good = false;
  if (good && what && !strcmp(what, "run")) return service(after);
  for (int i = 0; good && what && i < 3; i++) if (!strcmp(what, t30c_settings[i])) return turn((enum t30c_setting)i);
  if (good && what && !strcmp(what, "status")) return status();
  fprintf(stderr, "usage: t30case auto | keyboard | cable | status\n       t30cased run [--after SECONDS]\n");
  return 64;
}
