// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30tb [PART...]   what a program sees of the system's clock, for before and after droidvm-timebase-hz=24000000. Changes nothing.
//   PART = base cost mono timers (without PART: all four, about 45 s); quick = base and a short cost (3 s)
// Build on the Mac (the CPU option matters: the default writes instructions the A55 lacks):
//   clang -arch arm64e -mcpu=cortex-a55+pauth -mmacosx-version-min=26.0 -O2 -Wall -Wextra t30-timebase.c -framework CoreAudio -o t30tb
//   codesign -f -s - t30tb && python3 ../../tools/isa-check.py t30tb
// The measure is the hardware counter (CNTVCT_EL0, CNTFRQ_EL0) read directly: it runs at 13 MHz before and after, and programs may read it in
// both cases (the kernel leaves it open). The system's wall clock is computed FROM the timebase, so it cannot find a fault of the timebase alone;
// it is shown beside it. "stamp" is for a comparison with another computer's clock over some minutes.
#include <CoreAudio/HostTime.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <poll.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <setjmp.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static mach_timebase_info_data_t tb; static double tickNs, hwNs; static uint64_t hwHz; static int bad, good;
static void check(int ok, const char *what) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); if (ok) good++; else bad++; }
static inline uint64_t hw(void) { uint64_t v; __asm__ volatile("isb\n mrs %0, cntvct_el0" : "=r"(v) :: "memory"); return v; }
static inline unsigned cpu(void) { uint64_t v; __asm__ volatile("mrs %0, tpidr_el0" : "=r"(v)); return v & 0xfff; }      // XNU keeps the CPU's number there
static sigjmp_buf ill; static void trapped(int s) { (void)s; siglongjmp(ill, 1); }
static int byValue(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }

// ---- base
static int64_t number(const char *n) { int64_t v = 0; size_t z = sizeof(v); return sysctlbyname(n, &v, &z, NULL, 0) ? -1 : z == 4 ? (int64_t)*(int32_t *)&v : v; }
static void base(void)
{
  char args[1024] = ""; size_t z = sizeof(args) - 1; sysctlbyname("kern.bootargs", args, &z, NULL, 0); const char *a = strstr(args, "droidvm-timebase-hz=");
  printf("timebase %u/%u = %.6f MHz   hw.tbfrequency %lld   counter %llu Hz   argument %.*s   boot arguments %zu bytes\n", tb.numer, tb.denom, 1000 / tickNs, number("hw.tbfrequency"), hwHz,
         a ? (int)strcspn(a, " ") : 6, a ? a : "absent", strlen(args));
  printf("commpage user timebase %u (1 = programs read the counter themselves, 0 = through the kernel)\n", *(volatile const uint8_t *)(0xFFFFFC000ull + 0x90));
  double hz = AudioGetHostClockFrequency(); uint64_t s = AudioConvertNanosToHostTime(1000000000);
  printf("AudioGetHostClockFrequency %.0f, 1 s = %llu host ticks, host time / mach_absolute_time %.6f\n", hz, s, (double)AudioGetCurrentHostTime() / (double)mach_absolute_time());
  check(hz * tickNs > 0.999e9 && hz * tickNs < 1.001e9, "CoreAudio's host clock is the timebase");
  check(tb.numer * 3ull == tb.denom * 125ull, "the timebase is 24 MHz (125/3), as macOS 27 assumes");
  int64_t f = number("hw.tbfrequency"); check(f * tickNs > 0.999e9 && f * tickNs < 1.001e9, "hw.tbfrequency is the timebase");
  struct timeval v; uint64_t c0 = hw(), m0 = mach_absolute_time(), k0 = mach_continuous_time(), r0 = clock_gettime_nsec_np(CLOCK_REALTIME), u0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW); sleep(2);
  uint64_t c1 = hw(), m1 = mach_absolute_time(), k1 = mach_continuous_time(), r1 = clock_gettime_nsec_np(CLOCK_REALTIME), u1 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW); double t = (double)(c1 - c0) * hwNs;
  printf("2 s by the counter %.3f ms: mach %.3f, continuous %.3f, uptime %.3f, wall %.3f ms; mach ticks per counter tick %.6f\n", t / 1e6, (double)(m1 - m0) * tickNs / 1e6, (double)(k1 - k0) * tickNs / 1e6,
         (double)(u1 - u0) / 1e6, (double)(r1 - r0) / 1e6, (double)(m1 - m0) / (double)(c1 - c0));
  double d = (double)(m1 - m0) * tickNs / t; check(d > 0.9999 && d < 1.0001, "mach time runs as fast as the counter says"); d = (double)(r1 - r0) / t; check(d > 0.999 && d < 1.001, "the wall clock too (it may be steered a little)");
  gettimeofday(&v, NULL); printf("stamp: wall %ld.%06d counter %llu\n", v.tv_sec, v.tv_usec, hw());
}

// ---- cost: threads of all kinds spin over all CPUs; a batch counts for a CPU when it began and ended there without a longer stop in between
enum { CPUS = 64, KEEP = 400, CALLS = 1000, KINDS = 7 };
static const char *kindName[KINDS] = { "mach_absolute", "mach_continuous", "mach_approximate", "uptime_raw ns", "gettimeofday", "counter itself", "CPU MHz" };
static double got[CPUS][KINDS][KEEP]; static atomic_int have[CPUS][KINDS]; static atomic_bool stop; static int costTenths;
static double batch(int kind, unsigned *where)
{
  uint64_t sum = 0; struct timeval v; unsigned c = cpu(); uint64_t a = hw();
  switch (kind) {
  case 0: for (int i = 0; i < CALLS; i++) sum += mach_absolute_time(); break;
  case 1: for (int i = 0; i < CALLS; i++) sum += mach_continuous_time(); break;
  case 2: for (int i = 0; i < CALLS; i++) sum += mach_approximate_time(); break;
  case 3: for (int i = 0; i < CALLS; i++) sum += clock_gettime_nsec_np(CLOCK_UPTIME_RAW); break;
  case 4: for (int i = 0; i < CALLS; i++) { gettimeofday(&v, NULL); sum += (uint64_t)v.tv_usec; } break;
  case 5: for (int i = 0; i < CALLS; i++) sum += hw(); break;
  default: for (int i = 0; i < CALLS; i++) __asm__ volatile(".rept 64\n add %0, %0, #1\n .endr" : "+r"(sum)); }      // one a cycle on the A55 and the A76
  uint64_t b = hw(); __asm__ volatile("" :: "r"(sum)); *where = cpu() == c ? c : CPUS; double ns = (double)(b - a) * hwNs; return kind == 6 ? 64.0 * CALLS * 1000 / ns : ns / CALLS;
}
static void *spin(void *me)
{
  static const qos_class_t q[3] = { QOS_CLASS_USER_INTERACTIVE, QOS_CLASS_DEFAULT, QOS_CLASS_BACKGROUND }; pthread_set_qos_class_self_np(q[(intptr_t)me % 3], 0);
  for (int k = 0; !atomic_load(&stop); k = (k + 1) % KINDS) { unsigned c; double x = batch(k, &c); if (c < CPUS) { int i = atomic_fetch_add(&have[c][k], 1); if (i < KEEP) got[c][k][i] = x; } }
  return NULL;
}
static void cost(void)
{
  enum { T = 12 }; pthread_t t[T]; memset(have, 0, sizeof(have)); atomic_store(&stop, false);
  for (intptr_t i = 0; i < T; i++) pthread_create(&t[i], NULL, spin, (void *)i);
  usleep((useconds_t)costTenths * 100000); atomic_store(&stop, true); for (int i = 0; i < T; i++) pthread_join(t[i], NULL);
  printf("cost of one call in ns, best / median, per CPU (tablet: 0-5 = Cortex-A55, 6-7 = Cortex-A76); under full load\ncpu batches"); for (int k = 0; k < KINDS; k++) printf(" %17s", kindName[k]); printf("\n");
  double worst[2] = { 0, 0 }; int seen = 0; long cpus = sysconf(_SC_NPROCESSORS_ONLN);
  for (int c = 0; c < CPUS; c++) {
    int n0 = atomic_load(&have[c][0]); if (!n0) continue; seen++; printf("%3d %7d", c, n0);
    for (int k = 0; k < KINDS; k++) { int n = atomic_load(&have[c][k]); if (n > KEEP) n = KEEP; if (!n) { printf(" %17s", "-"); continue; }
      qsort(got[c][k], (size_t)n, sizeof(double), byValue); double best = k == 6 ? got[c][k][n - 1] : got[c][k][0], mid = got[c][k][n / 2]; printf(" %8.1f %8.1f", best, mid); if (!k && best > worst[c >= 6]) worst[c >= 6] = best; }
    printf("\n");
  }
  printf("mach_absolute_time, the slowest CPU's best: A55 %.1f ns, A76 %.1f ns\n", worst[0], worst[1]); check(seen == cpus, "every CPU was measured (if not: run again)");
}

// ---- mono: no thread may read less than any thread has already published; and mach time must stay at a fixed distance from the counter on every CPU
enum { ROUNDS = 200000 }; static _Atomic uint64_t top[2]; static atomic_ulong back[2]; static double low[CPUS], high[CPUS]; static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER; static uint64_t firstHw, firstMach;
static void *mono1(void *me)
{
  pthread_set_qos_class_self_np((intptr_t)me % 2 ? QOS_CLASS_BACKGROUND : QOS_CLASS_USER_INTERACTIVE, 0); double lo[CPUS], hi[CPUS]; for (int c = 0; c < CPUS; c++) { lo[c] = 1e18; hi[c] = -1e18; }
  for (int i = 0; i < ROUNDS; i++) for (int k = 0; k < 2; k++) {
    uint64_t seen = atomic_load_explicit(&top[k], memory_order_acquire), t = k ? mach_continuous_time() : mach_absolute_time(); if (t < seen) atomic_fetch_add(&back[k], 1);
    while (t > seen && !atomic_compare_exchange_weak_explicit(&top[k], &seen, t, memory_order_acq_rel, memory_order_acquire)) { }
    if (k || i % 4) continue;
    unsigned c = cpu(); uint64_t a = hw(), m = mach_absolute_time(), b = hw(); if (c != cpu() || c >= CPUS || (double)(b - a) * hwNs > 3000) continue;
    // where the mach reading must lie: between the two counter readings
    double at = (double)(int64_t)(m - firstMach) * tickNs, from = (double)(a - firstHw) * hwNs, to = (double)(b - firstHw) * hwNs; if (at - to < lo[c]) lo[c] = at - to; if (at - from > hi[c]) hi[c] = at - from;
  }
  pthread_mutex_lock(&lock); for (int c = 0; c < CPUS; c++) { if (lo[c] < low[c]) low[c] = lo[c]; if (hi[c] > high[c]) high[c] = hi[c]; } pthread_mutex_unlock(&lock); return NULL;
}
static void mono(void)
{
  enum { T = 16 }; pthread_t t[T]; for (int c = 0; c < CPUS; c++) { low[c] = 1e18; high[c] = -1e18; }
  uint64_t gap = ~0ull; for (int i = 0; i < 1000; i++) { uint64_t a = hw(), m = mach_absolute_time(), b = hw(); if (b - a < gap) { gap = b - a; firstHw = a; firstMach = m; } }
  for (intptr_t i = 0; i < T; i++) pthread_create(&t[i], NULL, mono1, (void *)i);
  for (int i = 0; i < T; i++) pthread_join(t[i], NULL);
  double l = 1e18, h = -1e18; int n = 0; printf("mach time against the counter, ns, per CPU (earliest .. latest it can have been):"); for (int c = 0; c < CPUS; c++) if (high[c] > -1e17) { n++; printf(" %d:%.0f..%.0f", c, low[c], high[c]); if (low[c] < l) l = low[c]; if (high[c] > h) h = high[c]; }
  printf("\n%d CPUs, %d threads x %d reads: went back %lu (absolute), %lu (continuous)\n", n, T, ROUNDS, atomic_load(&back[0]), atomic_load(&back[1]));
  check(!atomic_load(&back[0]) && !atomic_load(&back[1]), "time never goes back, over all CPUs"); check(l > -5000 && h < 5000, "every CPU has the same distance to the counter (5 us)");
}

// ---- timers
static dispatch_semaphore_t sem; static int kq; static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static struct timespec span(uint64_t ns) { return (struct timespec){ (time_t)(ns / 1000000000), (long)(ns % 1000000000) }; }
static void tNanosleep(uint64_t ns) { struct timespec t = span(ns); while (nanosleep(&t, &t) && errno == EINTR) { } }
static void tWaitUntil(uint64_t ns) { mach_wait_until(mach_absolute_time() + (uint64_t)((double)ns / tickNs)); }
static void tAfter(uint64_t ns) { dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)ns), dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{ dispatch_semaphore_signal(sem); }); dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER); }
static void tSource(uint64_t ns)
{
  dispatch_source_t s = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, DISPATCH_TIMER_STRICT, dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0)); dispatch_source_set_timer(s, dispatch_time(DISPATCH_TIME_NOW, (int64_t)ns), DISPATCH_TIME_FOREVER, 0);
  dispatch_source_set_event_handler(s, ^{ dispatch_semaphore_signal(sem); }); dispatch_resume(s); dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER); dispatch_source_cancel(s); dispatch_release(s);
}
static void tWait(uint64_t ns) { static dispatch_semaphore_t never; if (!never) never = dispatch_semaphore_create(0); dispatch_semaphore_wait(never, dispatch_time(DISPATCH_TIME_NOW, (int64_t)ns)); }
static void tKqueue(uint64_t ns) { struct kevent64_s e, r; EV_SET64(&e, 1, EVFILT_TIMER, EV_ADD | EV_ONESHOT, NOTE_NSECONDS | NOTE_CRITICAL, (int64_t)ns, 0, 0, 0); if (kevent64(kq, &e, 1, &r, 1, 0, NULL) != 1) { perror("kevent64"); exit(3); } }
static void tKmach(uint64_t ns) { struct kevent64_s e, r; EV_SET64(&e, 2, EVFILT_TIMER, EV_ADD | EV_ONESHOT, NOTE_MACHTIME | NOTE_ABSOLUTE | NOTE_CRITICAL, (int64_t)(mach_absolute_time() + (uint64_t)((double)ns / tickNs)), 0, 0, 0); if (kevent64(kq, &e, 1, &r, 1, 0, NULL) != 1) { perror("kevent64 mach"); exit(3); } }
static void tPoll(uint64_t ns) { poll(NULL, 0, (int)(ns / 1000000)); }
static void tCond(uint64_t ns) { struct timeval v; gettimeofday(&v, NULL); struct timespec t = span((uint64_t)v.tv_sec * 1000000000 + (uint64_t)v.tv_usec * 1000 + ns); pthread_mutex_lock(&m); while (pthread_cond_timedwait(&cv, &m, &t) == 0) { } pthread_mutex_unlock(&m); }
static void tCondRel(uint64_t ns) { struct timespec t = span(ns); pthread_mutex_lock(&m); pthread_cond_timedwait_relative_np(&cv, &m, &t); pthread_mutex_unlock(&m); }
static void tApple(uint64_t ns) { mach_wait_until(mach_absolute_time() + ns * 3 / 125); }      // Swift's Task.sleep and CoreAudio reckon so: 24 MHz built in
static void timers(void)
{
  static const struct { const char *name; void (*wait)(uint64_t); int apple; } w[] = { { "nanosleep", tNanosleep, 0 }, { "mach_wait_until", tWaitUntil, 0 }, { "dispatch_after", tAfter, 0 }, { "dispatch timer strict", tSource, 0 }, { "dispatch semaphore", tWait, 0 },
    { "kqueue ns", tKqueue, 0 }, { "kqueue mach ticks", tKmach, 0 }, { "poll", tPoll, 0 }, { "cond_timedwait", tCond, 0 }, { "cond relative", tCondRel, 0 }, { "24 MHz BUILT IN", tApple, 1 } };
  static const struct { int ms, n; } ask[4] = { { 1, 40 }, { 10, 20 }, { 100, 5 }, { 1000, 2 } };
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0); sem = dispatch_semaphore_create(0); kq = kqueue(); int early = 0, late = 0, wall = 0; double apple = 0;
  printf("timers: ms by the counter, least / median / most [median by the wall clock]\n");
  for (unsigned i = 0; i < sizeof(w) / sizeof(*w); i++) {
    printf("%-22s", w[i].name);
    for (int k = 0; k < 4; k++) { double h[40], r[40]; int n = ask[k].n; const double want = ask[k].ms;
      for (int j = 0; j < n; j++) { uint64_t r0 = clock_gettime_nsec_np(CLOCK_REALTIME), c0 = hw(); w[i].wait((uint64_t)ask[k].ms * 1000000); uint64_t c1 = hw(), r1 = clock_gettime_nsec_np(CLOCK_REALTIME); h[j] = (double)(c1 - c0) * hwNs / 1e6; r[j] = (double)(int64_t)(r1 - r0) / 1e6; }
      qsort(h, (size_t)n, sizeof(double), byValue); qsort(r, (size_t)n, sizeof(double), byValue); printf(" | %d: %.2f / %.2f / %.2f [%.2f]", ask[k].ms, h[0], h[n / 2], h[n - 1], r[n / 2]);
      if (w[i].apple) { if (ask[k].ms == 1000) apple = h[0] / want; }
      else { if (h[0] < want * 0.9999 - 0.002) early++; if (h[n / 2] > want * 1.1 + 2) late++; if (r[n / 2] < h[n / 2] * 0.999 - 0.05 || r[n / 2] > h[n / 2] * 1.001 + 0.05) wall++; } }
    printf("\n"); fflush(stdout);
  }
  check(!early, "no timer came early"); check(!late, "no median later than 10 % + 2 ms (a busy system fails this too)"); check(!wall, "the wall clock measures the same");
  printf("a wait reckoned with 24 MHz lasts %.4f times too long\n", apple); check(apple > 0.999 && apple < 1.05, "code with 24 MHz built in (CoreAudio, Swift) waits rightly"); close(kq);
}

int main(int c, char **v)
{
  setvbuf(stdout, NULL, _IOLBF, 0); mach_timebase_info(&tb); tickNs = (double)tb.numer / tb.denom;
  struct sigaction s = { .sa_handler = trapped }, o, p; sigaction(SIGILL, &s, &o); sigaction(SIGBUS, &s, &p); if (sigsetjmp(ill, 1)) { printf("programs may not read the counter: nothing to measure with\n"); return 2; }
  __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hwHz)); (void)hw(); sigaction(SIGILL, &o, NULL); sigaction(SIGBUS, &p, NULL); if (!hwHz) { printf("the counter's frequency is 0\n"); return 2; }
  hwNs = 1e9 / (double)hwHz; int all = c < 2; unsigned did = 0;
  static const char *part[5] = { "base", "cost", "mono", "timers", "quick" }; for (int i = 1; i < c; i++) { int k = 0; while (k < 5 && strcmp(v[i], part[k])) k++; if (k == 5) { printf("t30tb [base] [cost] [mono] [timers] [quick]\n"); return 2; } did |= k == 4 ? 16u | 1u : 1u << k; }
  if (all || did & 1) base();
  if (all || did & (2 | 16)) { costTenths = all || did & 2 ? 60 : 10; cost(); }
  if (all || did & 4) mono();
  if (all || did & 8) timers();
  printf("T30TB: %d good, %d bad\n", good, bad); return bad != 0;
}
