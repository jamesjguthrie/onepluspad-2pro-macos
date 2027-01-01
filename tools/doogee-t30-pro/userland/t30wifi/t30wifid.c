// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30wifid.c   the Wi-Fi service: keeps the tablet connected without a Mac. The decisions are in t30wifid.h; here is only what touches the system.
//   t30wifid run [--after SECONDS]     the service itself (org.t30.wifi.plist)
//   t30wifi on | off | status          the same file under another name. on and off as root
//   t30wifi menu 0 | 1 | 2             what en1 is for macOS: 0 an Ethernet interface, 1 a Wi-Fi interface to look at (this service joins), 2 macOS decides. From 0 and to 0: at the next start
//   --dry DIR [--fast N]               for the test on a Mac: every path lies in DIR, commands go to programs in DIR, N seconds pass in one. Nothing outside DIR is used
// It never prints or stores a network name, a password, a hardware or an IP address.
#include "t30wifid.h"
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <libproc.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define KEEP "/private/var/t30wifi"
enum { LOG_MOST = 256 * 1024 };
static const char *dry = ""; static uint64_t fast = 1;
static volatile sig_atomic_t ending; static int wake[2] = { -1, -1 }, lockFile = -1;
static pid_t supplicant; static bool givenUp;      // givenUp: a command goes on in the kernel without us
extern char **environ;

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
// Whole or not at all. safe: when it returns true the file is on the disk under its name, not only in memory and not only in the flash chip's own cache.
static bool spill(const char *path, mode_t mode, bool safe, const char *text)
{
  char temp[1100]; const size_t n = strlen(text); snprintf(temp, sizeof(temp), "%s.new", path);
  unlink(temp);
  const int f = open(temp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (f < 0) return false;
  bool good = write(f, text, n) == (ssize_t)n && !fchmod(f, mode);
  if (safe) { good = good && !fsync(f); (void)fcntl(f, F_FULLFSYNC); }      // the second also asks the flash to empty its own memory; not every disk can
  close(f);
  good = good && !rename(temp, path);
  if (!good) unlink(temp);
  if (good && safe) {
    char dir[1100]; strlcpy(dir, path, sizeof(dir)); *strrchr(dir, '/') = 0;
    const int d = open(dir, O_RDONLY | O_CLOEXEC);
    good = d >= 0 && (fcntl(d, F_FULLFSYNC) != -1 || !fsync(d));      // the name too: fsync alone leaves the rename in the flash's cache, where a power loss takes it
    if (d >= 0) close(d);
    sync();
    if (!good) unlink(path);
  }
  return good;
}

// Time and this start of macOS. DIR/boot in the test: "NAME SECONDS NANOSECONDS-OF-THE-CLOCK-AT-THE-START".
static uint64_t dryStart;
static uint64_t now(void *me)
{
  (void)me; const uint64_t t = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);      // counts from the start of macOS, also in sleep; setting the clock does not move it
  return *dry ? (t - dryStart) / 1000000 * fast : t / 1000000;
}
struct start { char name[64]; long long seconds; };
static struct start thisStart(void)
{
  struct start s = { "-", 0 };
  if (*dry) { char b[256]; unsigned long long at = 0; if (slurp(in("/boot"), b, sizeof(b))) sscanf(b, "%63s %lld %llu", s.name, &s.seconds, &at); dryStart = at; return s; }
  struct timeval t = { 0 }; size_t n = sizeof(t); if (!sysctlbyname("kern.boottime", &t, &n, NULL, 0)) s.seconds = t.tv_sec;
  char name[64] = ""; n = sizeof(name); if (!sysctlbyname("kern.bootsessionuuid", name, &n, NULL, 0) && *name && !strchr(name, ' ')) strlcpy(s.name, name, sizeof(s.name));
  return s;
}
// kern.boottime alone is not enough: it moves when the clock is set, which happens just after Wi-Fi comes up. So the name of the start decides where there is one,
// and a clock that stands lower than in the file means a new start in any case.
static bool startOf(const char *text, struct start *s) { unsigned long long at; return sscanf(text, "v1 boottime=%lld start=%63s at=%llu", &s->seconds, s->name, &at) == 3; }
static bool sameName(const struct start *a, const struct start *b) { return strcmp(a->name, "-") && strcmp(b->name, "-") ? !strcmp(a->name, b->name) : a->seconds == b->seconds; }
static bool sameStart(const char *text)
{
  struct start then = { "", 0 }; const struct start is = thisStart(); unsigned long long at = 0;
  if (sscanf(text, "v1 boottime=%lld start=%63s at=%llu", &then.seconds, then.name, &at) != 3 || now(NULL) < at) return false;
  return sameName(&is, &then);
}
static void startLine(char *to, size_t size) { const struct start s = thisStart(); snprintf(to, size, "v1 boottime=%lld start=%s at=%llu\n", s.seconds, s.name, (unsigned long long)now(NULL)); }

// The log
static void note(void *me, const char *line)
{
  (void)me; struct stat s; char when[40]; const time_t t = time(NULL); struct tm l;
  const char *path = in("/private/var/log/t30wifi.log");
  if (!lstat(path, &s) && s.st_size > LOG_MOST - 512) rename(path, in("/private/var/log/t30wifi.log.1"));
  FILE *f = fopen(path, "ae"); if (!f) return;
  localtime_r(&t, &l); strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", &l);
  fprintf(f, "%s %s\n", when, line); fclose(f);
}
__attribute__((format(printf, 1, 2))) static void notef(const char *format, ...) { char b[400]; va_list a; va_start(a, format); vsnprintf(b, sizeof(b), format, a); va_end(a); note(NULL, b); }

// Waiting that ends when a signal comes
static void onSignal(int n) { const int e = errno; if (n == SIGTERM || n == SIGINT) ending = 1; if (write(wake[1], "", 1) < 0) { } errno = e; }
static void nap(uint64_t ms) { struct pollfd p = { wake[0], POLLIN, 0 }; char b[64]; if (poll(&p, 1, (int)ms) > 0) while (read(wake[0], b, sizeof(b)) > 0) { } }
static uint64_t clockMs(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) / 1000000; }

static bool spawn(pid_t *pid, const char *program, char *const argv[], const char *output, int pipeOut)
{
  posix_spawn_file_actions_t a; posix_spawnattr_t t; sigset_t none, all; sigemptyset(&none); sigfillset(&all);
  posix_spawn_file_actions_init(&a); posix_spawnattr_init(&t);
  posix_spawn_file_actions_addopen(&a, 0, "/dev/null", O_RDONLY, 0);
  if (output) posix_spawn_file_actions_addopen(&a, 1, output, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW, 0600);
  else posix_spawn_file_actions_adddup2(&a, pipeOut, 1);
  if (output) posix_spawn_file_actions_adddup2(&a, 1, 2); else posix_spawn_file_actions_addopen(&a, 2, "/dev/null", O_WRONLY, 0);
  posix_spawnattr_setsigmask(&t, &none); posix_spawnattr_setsigdefault(&t, &all);
  posix_spawnattr_setflags(&t, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_CLOEXEC_DEFAULT);
  const int e = posix_spawn(pid, program, &a, &t, argv, environ);
  posix_spawn_file_actions_destroy(&a); posix_spawnattr_destroy(&t);
  return !e;
}
// Runs a program for at most limit ms, and not on after "off": that has 2 s. Its exit code, or -1.
static int run(char *const argv[], char *out, size_t size, uint64_t limit)
{
  int p[2], status = 0; pid_t pid; size_t n = 0; char waste[256];
  if (size) *out = 0;
  const char *on = in(KEEP "/on"); uint64_t look = 0;
  if (pipe(p)) return -1;
  fcntl(p[0], F_SETFD, FD_CLOEXEC); fcntl(p[1], F_SETFD, FD_CLOEXEC); fcntl(p[0], F_SETFL, O_NONBLOCK);
  const bool good = spawn(&pid, argv[0], argv, NULL, p[1]); close(p[1]);
  if (!good) { close(p[0]); return -1; }
  const uint64_t end = clockMs() + limit; pid_t done = 0;
  for (bool open = true; !done;) {
    struct pollfd f = { p[0], POLLIN, 0 };
    if (open && poll(&f, 1, 20) > 0) { const bool keep = n + 1 < size; const ssize_t r = read(p[0], keep ? out + n : waste, keep ? size - 1 - n : sizeof(waste)); if (r > 0 && keep) out[n += (size_t)r] = 0; if (!r) open = false; }
    else if (!open) usleep(5000);
    done = waitpid(pid, &status, WNOHANG);
    bool stop = ending || clockMs() > end;
    if (!stop && clockMs() >= look) { look = clockMs() + 200; stop = access(on, F_OK) && errno == ENOENT; }
    if (!done && stop) { kill(pid, SIGKILL); waitpid(pid, &status, 0); done = pid; status = 1; }
  }
  if (size > 1 && n + 1 < size) { const ssize_t r = read(p[0], out + n, size - 1 - n); if (r > 0) out[n += (size_t)r] = 0; }
  close(p[0]);
  return done == pid && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// The driver
static bool link_(void *me, char *to, size_t size)
{
  (void)me; *to = 0;
  if (*dry) { if (!slurp(in("/link"), to, size)) return false; }
  else { size_t n = size - 1; if (sysctlbyname("kern.t30_wifi_link", to, &n, NULL, 0)) { *to = 0; return false; } to[n < size ? n : size - 1] = 0; }
  for (char *p = to; *p; p++) if (*p < ' ' || *p > '~') { *p = 0; break; }      // one line
  return *to != 0;
}
static int sysctlSet(const char *name, int v) { return sysctlbyname(name, NULL, NULL, &v, sizeof(v)) ? errno : 0; }
// A command may take 20 s in the kernel (11), and a process can not leave the kernel before: so a child asks, and a shutdown never has to wait for us.
static int command(void *me, int what)
{
  (void)me; int status = 0; char n[12]; snprintf(n, sizeof(n), "%d", what);
  if (!*dry && what == 8) return sysctlSet("kern.t30_wifi", 8);      // no waiting in this one
  if (ending) return ECANCELED;
  pid_t pid;
  if (*dry) { char *const argv[] = { (char *)in("/driver"), n, NULL }; if (!spawn(&pid, argv[0], argv, "/dev/null", -1)) return ENXIO; }
  else {
    pid = fork();
    if (pid < 0) return EBUSY;      // no process to be had: the same as "not now"
    if (!pid) { close(lockFile); signal(SIGTERM, SIG_DFL); signal(SIGINT, SIG_DFL); _exit(sysctlSet("kern.t30_wifi", what)); }
  }
  uint64_t end = 0;
  for (;;) {
    const pid_t d = waitpid(pid, &status, WNOHANG);
    if (d == pid) break;
    if (d < 0) return EIO;
    if (ending && !end) end = clockMs() + 3000;      // the guard stays on the disk for these moments; then we go, and the kernel ends the command itself
    if (end && clockMs() > end) { givenUp = true; return ECANCELED; }
    nap(20);
  }
  return WIFEXITED(status) ? WEXITSTATUS(status) : EIO;
}
static void minutes(void *me, int v)
{
  (void)me;
  if (*dry) { char t[16]; snprintf(t, sizeof(t), "%d\n", v); spill(in("/minutes"), 0600, false, t); return; }
  int is = 0; size_t n = sizeof(is);
  if (sysctlbyname("kern.t30_wifi_minutes", &is, &n, NULL, 0) || is != v) sysctlSet("kern.t30_wifi_minutes", v);
}

// macOS's Wi-Fi menu
static bool menu(void *me, char *to, size_t size)
{
  (void)me; *to = 0;
  if (*dry) return slurp(in("/menu"), to, size) != 0 && (to[strcspn(to, "\n")] = 0, true);
  size_t n = size - 1;
  if (sysctlbyname("kern.t30_wifi_menu_state", to, &n, NULL, 0)) { *to = 0; return false; }
  to[n < size ? n : size - 1] = 0;
  return true;
}
static int menuWish(void *me) { (void)me; char t[16]; return slurp(in(KEEP "/menu"), t, sizeof(t)) && *t >= '0' && *t <= '2' && (t[1] == '\n' || !t[1]) ? *t - '0' : 0; }
static int menuSet(void *me, int v)
{
  (void)me;
  if (*dry) { char t[16]; snprintf(t, sizeof(t), "%d\n", v); return spill(in("/menu-set"), 0600, false, t) ? 0 : EIO; }
  return sysctlSet("kern.t30_wifi_menu", v);
}

// Files
static uint64_t stampOf(const char *path, bool *there)
{
  struct stat s;
  if ((*there = !stat(path, &s) && S_ISREG(s.st_mode) && (s.st_size || !strstr(path, "profile")))) return ((uint64_t)s.st_mtimespec.tv_sec * 1000000007ull) ^ ((uint64_t)s.st_mtimespec.tv_nsec << 20) ^ s.st_ino * 0x9e3779b97f4a7c15ull ^ 1;
  return 0;
}
static bool wanted(void *me, uint64_t *stamp, uint64_t *network)
{
  (void)me; bool on, stored; const uint64_t a = stampOf(in(KEEP "/on"), &on), b = stampOf(in(KEEP "/profile"), &stored);
  *network = stored ? b ? b : 1 : 0;
  *stamp = a ^ (b << 1 | b >> 63);
  return on;
}
static int guardOf(const char *path)
{
  char t[256]; struct stat s;
  if (lstat(in(path), &s)) return errno == ENOENT ? 0 : 2;
  slurp(in(path), t, sizeof(t));
  if (strstr(t, "\nended\n")) return 3;
  return sameStart(t) ? 1 : 2;      // not to be read: the careful answer
}
static bool guardTo(const char *path) { char t[256]; startLine(t, sizeof(t)); return spill(in(path), 0600, true, t); }
static void gone(const char *path)
{
  if (unlink(in(path))) return;
  const int d = open(in(KEEP), O_RDONLY | O_CLOEXEC); if (d >= 0) { fsync(d); close(d); }
}
static int guard(void *me) { (void)me; return guardOf(KEEP "/trying"); }
static bool guardSet(void *me) { (void)me; return guardTo(KEEP "/trying"); }
static void guardClear(void *me) { (void)me; gone(KEEP "/trying"); }
// Whole, but not flushed: we have no time left at a shutdown, and macOS writes it out itself when it goes down in order. If it does not, the guard stands: right too.
static void guardEnded(void *me) { (void)me; char t[256]; startLine(t, sizeof(t)); strlcat(t, "ended\n", sizeof(t)); spill(in(KEEP "/trying"), 0600, false, t); }
static int menuGuard(void *me) { (void)me; return guardOf(KEEP "/menu-trying"); }
static bool menuGuardSet(void *me) { (void)me; return guardTo(KEEP "/menu-trying"); }
static void menuGuardClear(void *me) { (void)me; gone(KEEP "/menu-trying"); }
static bool menuSame(void *me)
{
  (void)me; char a[256], b[256]; struct start x = { "", 0 }, y = { "", 0 };
  if (guardOf(KEEP "/trying") != 2 || guardOf(KEEP "/menu-trying") != 2) return false;
  slurp(in(KEEP "/trying"), a, sizeof(a)); slurp(in(KEEP "/menu-trying"), b, sizeof(b));
  return startOf(a, &x) && startOf(b, &y) && sameName(&x, &y);
}
static uint32_t menuFlags(void *me) { (void)me; return (access(in(KEEP "/menu-off"), F_OK) ? 0 : T30W_F_OFF) | (access(in(KEEP "/menu-owner"), F_OK) ? 0 : T30W_F_OWNER); }
static void menuFlag(void *me, uint32_t which, bool on)
{
  (void)me; const char *path = which == T30W_F_OFF ? KEEP "/menu-off" : KEEP "/menu-owner";
  if (!on) gone(path); else if (!spill(in(path), 0600, false, "1\n")) note(NULL, "a file of the menu can not be written");
}
static void load(void *me, struct t30w_memory *m)
{
  (void)me; char t[1024]; memset(m, 0, sizeof(*m)); slurp(in(KEEP "/starts"), t, sizeof(t)); const char *p = strchr(t, '\n');
  if (!p || !sameStart(t)) return;
  unsigned known, tested, slow, password, good, hot, n; unsigned long long s[T30W_STARTS], stamp, network, cut;
  if (sscanf(p, " known=%u tested=%u slow=%u password=%u good=%u hot=%u stamp=%llx network=%llx cut=%llu n=%u %llu %llu %llu", &known, &tested, &slow, &password, &good, &hot, &stamp, &network, &cut, &n, &s[0], &s[1], &s[2]) != 10 + T30W_STARTS || n > T30W_STARTS) return;
  m->known = known; m->tested = tested; m->slow = slow; m->password = password; m->good = good; m->hot = hot; m->stamp = stamp; m->network = network; m->cut = cut; m->n = n;
  for (unsigned i = 0; i < T30W_STARTS; i++) m->start[i] = s[i];
}
static void save(void *me, const struct t30w_memory *m)
{
  (void)me; char t[1024]; startLine(t, sizeof(t)); const size_t n = strlen(t);
  snprintf(t + n, sizeof(t) - n, "known=%u tested=%u slow=%u password=%u good=%u hot=%u stamp=%llx network=%llx cut=%llu n=%u %llu %llu %llu\n", m->known, m->tested, m->slow, m->password, m->good, m->hot, (unsigned long long)m->stamp, (unsigned long long)m->network, (unsigned long long)m->cut, m->n,
           (unsigned long long)m->start[0], (unsigned long long)m->start[1], (unsigned long long)m->start[2]);
  if (!spill(in(KEEP "/starts"), 0600, false, t)) note(NULL, "the file \"starts\" can not be written");
}

// The supplicant
static bool isSupplicant(pid_t pid)
{
  char path[PROC_PIDPATHINFO_MAXSIZE];
  if (pid <= 0 || proc_pidpath(pid, path, sizeof(path)) <= 0) return false;
  if (*dry) return !strcmp(path, in(KEEP "/t30supplicant"));
  const char *name = strrchr(path, '/');
  return name && !strcmp(name, "/t30supplicant");
}
static int others(int signal)      // how many run that are not ours; signal 0 only counts
{
  static pid_t list[8192]; const int n = proc_listallpids(list, sizeof(list)); int found = 0;
  for (int i = 0; i < n && i < 8192; i++) if (list[i] != supplicant && isSupplicant(list[i])) { found++; if (signal) kill(list[i], signal); }
  return found;
}
static int child(void *me)
{
  (void)me; int status; static uint64_t nextCount; static int counted;
  if (supplicant) {
    if (waitpid(supplicant, &status, WNOHANG) == 0) return 1;
    notef("the supplicant ended by itself (%s %d)", WIFSIGNALED(status) ? "signal" : "code", WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
    supplicant = 0; nextCount = 0;
  }
  if (now(NULL) >= nextCount) { counted = others(0); nextCount = now(NULL) + 5000; }
  return counted ? 2 : 0;
}
static void oursStop(void)
{
  int status;
  if (!supplicant) return;
  kill(supplicant, SIGTERM);
  for (int i = 0; i < 100; i++) { if (waitpid(supplicant, &status, WNOHANG)) { supplicant = 0; return; } usleep(10000); }
  kill(supplicant, SIGKILL); waitpid(supplicant, &status, 0); supplicant = 0;
}
static void childStop(void *me) { (void)me; oursStop(); for (int i = 0; i < 60 && others(i == 0 ? SIGTERM : i == 40 ? SIGKILL : 0); i++) usleep(10000); }
static bool childStart(void *me)
{
  childStop(me);
  char *const argv[] = { (char *)in(KEEP "/t30supplicant"), "--profile", (char *)in(KEEP "/profile"), NULL };
  if (spawn(&supplicant, argv[0], argv, in(KEEP "/supplicant.log"), -1)) return true;
  supplicant = 0;
  return false;
}
static void trim(void)      // the supplicant's own log: it is open for appending there, so emptying it is enough
{
  struct stat s; const char *path = in(KEEP "/supplicant.log");
  if (!lstat(path, &s) && S_ISREG(s.st_mode)) { if (s.st_mode & 077) chmod(path, 0600); if (s.st_size > LOG_MOST) truncate(path, 0); }
}

// The network
static const char *ipconfig(void) { return *dry ? in("/ipconfig") : "/usr/sbin/ipconfig"; }
static bool address(void *me)
{
  (void)me; struct ifaddrs *all, *i; bool found = false;
  if (*dry) return !access(in("/address"), F_OK);
  if (getifaddrs(&all)) return false;
  for (i = all; i; i = i->ifa_next) if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && !strcmp(i->ifa_name, "en1")) {
    const uint32_t a = ntohl(((struct sockaddr_in *)(void *)i->ifa_addr)->sin_addr.s_addr);
    if (a && a >> 16 != 0xa9fe) found = true;      // 169.254: macOS gave itself one because nobody answered
  }
  freeifaddrs(all);
  return found;
}
static void dhcp(void *me) { (void)me; char *const argv[] = { (char *)ipconfig(), "set", "en1", "DHCP", NULL }; if (run(argv, NULL, 0, 3000)) note(NULL, "ipconfig set failed"); }
static void menuKick(void *me) { (void)me; char *const argv[] = { (char *)(*dry ? in("/launchctl") : "/bin/launchctl"), "kickstart", "-k", "system/com.apple.airportd", NULL }; if (run(argv, NULL, 0, 5000)) note(NULL, "launchctl kickstart failed"); }
static int ping(void *me)
{
  (void)me; char router[64]; struct in_addr a;
  char *const ask[] = { (char *)ipconfig(), "getoption", "en1", "router", NULL };
  if (run(ask, router, sizeof(router), 1000)) return -1;
  router[strcspn(router, " \r\n")] = 0;
  if (inet_pton(AF_INET, router, &a) != 1 || !a.s_addr) return -1;
  char *const argv[] = { (char *)(*dry ? in("/ping") : "/sbin/ping"), "-n", "-c", "1", "-t", "1", "-b", "en1", router, NULL };
  return run(argv, NULL, 0, 1500) == 0;
}
static bool temperature(void *me, int *t)
{
  (void)me; long long v = 0; bool good = false;
  if (*dry) { char b[32]; return slurp(in("/temperature"), b, sizeof(b)) && sscanf(b, "%d", t) == 1; }
  const io_service_t s = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching("AppleSmartBattery"));
  if (!s) return false;
  CFTypeRef p = IORegistryEntryCreateCFProperty(s, CFSTR("Temperature"), kCFAllocatorDefault, 0);
  if (p) { good = CFGetTypeID(p) == CFNumberGetTypeID() && CFNumberGetValue((CFNumberRef)p, kCFNumberLongLongType, &v) && v > -5000 && v < 20000; CFRelease(p); }
  IOObjectRelease(s); *t = (int)v;
  return good;
}

static void publish(void *me, const struct t30w_status *s)
{
  char t[1024], degrees[24] = "unknown"; const long long wall = time(NULL); const uint64_t n = now(me);
  if (s->temperatureKnown) snprintf(degrees, sizeof(degrees), "%s%d.%02d", s->temperature < 0 ? "-" : "", abs(s->temperature) / 100, abs(s->temperature) % 100);
  snprintf(t, sizeof(t), "want=%s\nstate=%s\nwhy=%s\nsince=%lld\ntries=%u\nnext=%lld\nlink=%s\naddress=%s\ntemperature=%s\nmenu=%s%s\nupdated=%lld\n", s->want ? "yes" : "no", t30w_name[s->state], s->why, wall - (long long)((n - s->since) / 1000), s->tries,
           s->next > n ? wall + (long long)((s->next - n + 999) / 1000) : 0ll, s->line, s->address ? "yes" : "no", degrees,
           s->menu == 2 ? "macos-decides" : s->menu ? "look-only" : "none", s->menu ? s->adopted ? ",airportd" : ",no-airportd" : "", wall);
  spill(in("/private/var/run/t30wifi.status"), 0644, false, t);
}

static int service(uint64_t after)
{
  if (!*dry && geteuid()) { fprintf(stderr, "t30wifid: run as root\n"); return 77; }
  umask(022);
  lockFile = open(in("/private/var/run/t30wifid.lock"), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (lockFile < 0 || flock(lockFile, LOCK_EX | LOCK_NB)) { fprintf(stderr, "t30wifid: runs already\n"); return 75; }
  if (pipe(wake)) return 71;
  for (int i = 0; i < 2; i++) { fcntl(wake[i], F_SETFL, O_NONBLOCK); fcntl(wake[i], F_SETFD, FD_CLOEXEC); }
  struct sigaction a = { .sa_handler = onSignal, .sa_flags = SA_RESTART }; sigaction(SIGTERM, &a, NULL); sigaction(SIGINT, &a, NULL); sigaction(SIGCHLD, &a, NULL);
  signal(SIGHUP, SIG_IGN); signal(SIGPIPE, SIG_IGN);
  (void)thisStart();      // the test's clock
  const struct t30w_sys sys = { NULL, now, link_, command, minutes, wanted, guard, guardSet, guardClear, guardEnded, load, save, child, childStart, childStop, address, dhcp, ping, temperature, publish, note,
                               menu, menuWish, menuSet, menuGuard, menuGuardSet, menuGuardClear, menuSame, menuFlags, menuFlag, menuKick };
  static struct t30w w; t30w_init(&w, &sys, after * 1000); note(NULL, "the service begins");
  uint64_t look = 0;
  while (!ending) {
    const uint32_t wait = t30w_tick(&w);
    if (now(NULL) >= look) { look = now(NULL) + 60000; trim(); }
    if (wait && !ending) nap((wait + fast - 1) / fast);
  }
  t30w_end(&w, givenUp); note(NULL, "the service ends; the radio is left to the driver");
  return 0;      // the supplicant is launchd's to end, with the rest of our process group: a connection that lives on may still need it for a moment
}

static int turn(bool on)
{
  if (!*dry && geteuid()) { fprintf(stderr, "t30wifi: as root, please (sudo t30wifi %s)\n", on ? "on" : "off"); return 77; }
  (void)thisStart();
  if (!on) { if (unlink(in(KEEP "/on")) && errno != ENOENT) { perror("t30wifi"); return 74; } sync(); puts("Wi-Fi off: the radio goes off within about 2 seconds (a start-up under way ends first)"); return 0; }
  const bool froze = guard(NULL) == 2;
  if (froze && unlink(in(KEEP "/trying"))) { perror("t30wifi"); return 74; }      // only that of an earlier start: a start-up that runs now keeps its guard
  if (!spill(in(KEEP "/on"), 0644, true, "on\n")) { perror("t30wifi"); return 74; }
  if (froze) puts("the tablet froze the last time the radio started; trying again because you ask for it");
  puts("Wi-Fi on: see t30wifi status");
  return 0;
}
static int menuTurn(const char *to)
{
  if (!*dry && geteuid()) { fprintf(stderr, "t30wifi: as root, please (sudo t30wifi menu %s)\n", to); return 77; }
  if (strlen(to) != 1 || *to < '0' || *to > '2') { fprintf(stderr, "usage: t30wifi menu 0 | 1 | 2\n"); return 64; }
  char t[4], line[256]; snprintf(t, sizeof(t), "%s\n", to); (void)thisStart();
  if (*to != '0' && !menu(NULL, line, sizeof(line))) { fputs("t30wifi: this image's driver has no part for macOS's Wi-Fi menu; nothing was changed\n", stderr); return 69; }
  const bool radio = guard(NULL) == 2;
  const bool again = menuGuard(NULL) == 2;
  if (!spill(in(KEEP "/menu"), 0644, true, t)) { perror("t30wifi"); return 74; }      // first the wish, then the guard: if the power goes in between, the guard stands
  if (again) { gone(KEEP "/menu-trying"); if (*to != '0') puts("macOS went down hard the last time the Wi-Fi interface was new; trying again because you ask for it"); }
  if (radio) puts("the radio itself is still blocked, because macOS went down hard in its start-up: t30wifi on");
  puts(*to == '0' ? "en1 is an Ethernet interface from the next start of macOS on" : *to == '1' ? "en1 is a Wi-Fi interface to look at: at once if it is one already, else from the next start of macOS on"
                                                                                   : "macOS decides about Wi-Fi: at once if en1 is a Wi-Fi interface already, else from the next start of macOS on");
  return 0;
}
static int status(void)
{
  char t[2048]; const char *u;
  if (!slurp(in("/private/var/run/t30wifi.status"), t, sizeof(t))) { puts("state=none\nthe service has written nothing yet: does it run? (launchctl print system/org.t30.wifi)"); return 1; }
  fputs(t, stdout);
  if ((u = strstr(t, "\nupdated=")) && llabs(time(NULL) - atoll(u + 9)) > 90) { puts("OLD: the service has not written for more than 90 seconds"); return 1; }
  return 0;
}

int main(int argc, char **argv)
{
  const char *what = NULL, *more1 = NULL; uint64_t after = T30W_START_AFTER / 1000; bool good = true;
  for (int i = 1; i < argc; i++) {
    const bool more = i + 1 < argc;
    if (!strcmp(argv[i], "--after") && more) after = strtoull(argv[++i], NULL, 10);
    else if (!strcmp(argv[i], "--dry") && more) dry = argv[++i];
    else if (!strcmp(argv[i], "--fast") && more) fast = strtoull(argv[++i], NULL, 10);
    else if (!what) what = argv[i];
    else if (!more1 && !strcmp(what, "menu")) more1 = argv[i];
    else good = false;
  }
  if (strlen(dry) > 700 || !fast || fast > 1000 || (fast > 1 && !*dry)) good = false;
  if (good && what && !strcmp(what, "run")) return service(after);
  if (good && what && !strcmp(what, "on")) return turn(true);
  if (good && what && !strcmp(what, "off")) return turn(false);
  if (good && what && !strcmp(what, "status")) return status();
  if (good && what && !strcmp(what, "menu") && more1) return menuTurn(more1);
  fprintf(stderr, "usage: t30wifi on | off | status | menu 0 | 1 | 2\n       t30wifid run [--after SECONDS]\n");
  return 64;
}
