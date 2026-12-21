// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30-clock: checks of the Mach timebase as user programs see it. One CLOCKTEST| line per check, then
// "CLOCKTEST: PASSED n/m" or "CLOCKTEST: FAILED bad/m".
//
// macOS 27 code takes the timebase as Apple's 24 MHz (125/3) without asking: CoreAudio's host clock frequency is a fixed
// 24000000 and Swift concurrency converts deadlines as ns * 3 / 125. The kernel's droidvm-timebase-hz=24000000 scales the
// tablet's 13 MHz counter to that rate. These checks show which timebase a program gets, that every clock agrees with the
// hardware counter at its own frequency, that sleeps last what they ask, that the time never goes back across CPUs, and
// what a call of mach_absolute_time costs.
//
// Build (Mac): clang -arch arm64e -O2 -Wall -o t30-clock t30-clock.c && codesign -s - -f t30-clock
#include <dispatch/dispatch.h>
#include <errno.h>
#include <mach/mach_time.h>
#include <math.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static int good, bad;
static mach_timebase_info_data_t tb;

static void line(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("CLOCKTEST| ");
    vprintf(fmt, ap);
    printf("\n");
    fflush(stdout);
    va_end(ap);
}

static void check(int ok, const char *fmt, ...)
{
    va_list ap;
    char text[512];
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    line("%s: %s", ok ? "ok" : "FAIL", text);
    if (ok)
        good++;
    else
        bad++;
}

static double ticks_ns(uint64_t ticks) {return (double)ticks * tb.numer / tb.denom;}
static uint64_t gtod_ns(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000000000ull + (uint64_t)tv.tv_usec * 1000ull;
}

// The hardware counter, read directly (the kernel leaves EL0 access on); 0 if the read traps.
static sigjmp_buf ill;
static void on_ill(int sig) {(void)sig; siglongjmp(ill, 1);}
static int counter(uint64_t *value, uint64_t *freq)
{
    struct sigaction sa = {.sa_handler = on_ill}, old_ill, old_bus;
    int ok = 0;
    sigaction(SIGILL, &sa, &old_ill);
    sigaction(SIGBUS, &sa, &old_bus);
    if (!sigsetjmp(ill, 1)) {
        uint64_t v, f;
        __asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(v) :: "memory");
        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
        *value = v;
        *freq = f;
        ok = 1;
    }
    sigaction(SIGILL, &old_ill, NULL);
    sigaction(SIGBUS, &old_bus, NULL);
    return ok;
}

static void sleep_ns(uint64_t ns)
{
    struct timespec ts = {.tv_sec = (time_t)(ns / 1000000000ull), .tv_nsec = (long)(ns % 1000000000ull)};
    while (nanosleep(&ts, &ts) && errno == EINTR) {}
}

// Every CPU at once: no thread may read a time below one another thread has already published.
enum {kThreads = 8, kRounds = 100000};
static _Atomic uint64_t newest_abs, newest_cont;
static _Atomic unsigned long back_abs, back_cont;
static void raise_to(_Atomic uint64_t *newest, uint64_t t)
{
    uint64_t seen = atomic_load_explicit(newest, memory_order_relaxed);
    while (t > seen && !atomic_compare_exchange_weak_explicit(newest, &seen, t, memory_order_release, memory_order_relaxed)) {}
}
static void *mono_thread(void *arg)
{
    (void)arg;
    uint64_t last_abs = 0, last_cont = 0;
    for (int i = 0; i < kRounds; i++) {
        uint64_t before = atomic_load_explicit(&newest_abs, memory_order_acquire);
        uint64_t t = mach_absolute_time();
        if (t < before || t < last_abs)
            atomic_fetch_add(&back_abs, 1);
        last_abs = t;
        raise_to(&newest_abs, t);
        before = atomic_load_explicit(&newest_cont, memory_order_acquire);
        t = mach_continuous_time();
        if (t < before || t < last_cont)
            atomic_fetch_add(&back_cont, 1);
        last_cont = t;
        raise_to(&newest_cont, t);
    }
    return NULL;
}

static double cost_ns(uint64_t (*fn)(void), int n)
{
    uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    volatile uint64_t sink = 0;
    for (int i = 0; i < n; i++)
        sink += fn();
    (void)sink;
    return (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start) / n;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    mach_timebase_info(&tb);
    double hz = 1e9 * tb.denom / tb.numer;
    int64_t tbfreq = 0;
    size_t len = sizeof tbfreq;
    if (sysctlbyname("hw.tbfrequency", &tbfreq, &len, NULL, 0))
        tbfreq = -1;
    char args[1024] = "";
    len = sizeof args - 1;
    sysctlbyname("kern.bootargs", args, &len, NULL, 0);
    line("timebase %u/%u = %.0f Hz, hw.tbfrequency %lld, droidvm-timebase-hz %s", tb.numer, tb.denom, hz, (long long)tbfreq,
         strstr(args, "droidvm-timebase-hz=") ? strstr(args, "droidvm-timebase-hz=") + 20 : "(not given)");
    check(tbfreq <= 0 || (tbfreq > hz * 0.999 && tbfreq < hz * 1.001), "hw.tbfrequency agrees with mach_timebase_info");
    check(tb.numer * 3ull == tb.denom * 125ull, "the timebase is Apple's 24 MHz, as CoreAudio and Swift concurrency assume");

    // One second against the hardware counter, the wall clock and the uptime clock.
    uint64_t c0 = 0, c1 = 0, f = 0;
    int have_counter = counter(&c0, &f);
    uint64_t m0 = mach_absolute_time(), g0 = gtod_ns(), u0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    sleep_ns(1000000000ull);
    uint64_t m1 = mach_absolute_time(), g1 = gtod_ns(), u1 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    have_counter = have_counter && counter(&c1, &f);
    double mach_ns = ticks_ns(m1 - m0);
    if (have_counter) {
        double hw_ns = (double)(c1 - c0) * 1e9 / (double)f;
        line("hardware counter %llu Hz; over the sleep %llu counter ticks, %llu Mach ticks (ratio %.6f, expected %.6f)",
             (unsigned long long)f, (unsigned long long)(c1 - c0), (unsigned long long)(m1 - m0),
             (double)(m1 - m0) / (double)(c1 - c0), hz / (double)f);
        check(mach_ns > hw_ns * 0.999 && mach_ns < hw_ns * 1.001,
              "Mach time runs at the hardware counter's real rate (%.3f ms against %.3f ms)", mach_ns / 1e6, hw_ns / 1e6);
    } else {
        line("hardware counter not readable from user space");
    }
    check(mach_ns >= 1e9 && mach_ns < 1.25e9, "a 1 s nanosleep lasts 1 s by Mach time (%.3f ms)", mach_ns / 1e6);
    check(fabs((double)(g1 - g0) - mach_ns) < mach_ns * 0.001 + 2e6, "gettimeofday agrees (%.3f ms)", (double)(g1 - g0) / 1e6);
    check(fabs((double)(u1 - u0) - mach_ns) < 1e5, "CLOCK_UPTIME_RAW agrees (%.3f ms)", (double)(u1 - u0) / 1e6);
    double assumed = (double)(m1 - m0) * 125.0 / 3.0;
    check(assumed > mach_ns * 0.999 && assumed < mach_ns * 1.001,
          "ticks taken as 24 MHz give the real time (%.3f ms; a Swift Task.sleep(1 s) lasts %.3f s here)", assumed / 1e6,
          mach_ns / assumed);

    // Short sleeps and a dispatch timer: the kernel's decrementer must convert deadlines the same way.
    static const uint64_t asks[] = {1000000ull, 10000000ull, 100000000ull};
    for (unsigned i = 0; i < sizeof asks / sizeof *asks; i++) {
        uint64_t a = mach_absolute_time();
        sleep_ns(asks[i]);
        double took = ticks_ns(mach_absolute_time() - a);
        check(took >= asks[i] && took < asks[i] * 1.5 + 20e6, "nanosleep %llu ms lasts %.3f ms", (unsigned long long)(asks[i] / 1000000),
              took / 1e6);
    }
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    uint64_t d0 = mach_absolute_time();
    __block uint64_t d1 = 0;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC), dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
        d1 = mach_absolute_time();
        dispatch_semaphore_signal(done);
    });
    long waited = dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC));
    check(!waited && ticks_ns(d1 - d0) >= 500e6 && ticks_ns(d1 - d0) < 750e6 + 20e6, "dispatch_after 500 ms fires after %.3f ms",
          waited ? -1.0 : ticks_ns(d1 - d0) / 1e6);

    uint64_t a0 = mach_absolute_time(), k0 = mach_continuous_time();
    uint64_t gap0 = k0 - a0;
    sleep_ns(200000000ull);
    uint64_t a1 = mach_absolute_time(), k1 = mach_continuous_time();
    check(k0 >= a0 && k1 >= a1 && (k1 - a1) - gap0 < (uint64_t)(hz / 100),
          "mach_continuous_time = absolute + time asleep (gap %llu then %llu ticks)", (unsigned long long)gap0,
          (unsigned long long)(k1 - a1));

    // All CPUs at once.
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    pthread_t t[kThreads];
    int n = cpus > 0 && cpus < kThreads ? (int)cpus : kThreads;
    for (int i = 0; i < n; i++)
        pthread_create(&t[i], NULL, mono_thread, NULL);
    for (int i = 0; i < n; i++)
        pthread_join(t[i], NULL);
    check(atomic_load(&back_abs) == 0, "mach_absolute_time never goes back, %d threads x %d reads (%lu back)", n, kRounds,
          atomic_load(&back_abs));
    check(atomic_load(&back_cont) == 0, "mach_continuous_time never goes back, %d threads x %d reads (%lu back)", n, kRounds,
          atomic_load(&back_cont));

    double c_abs = cost_ns(mach_absolute_time, 200000), c_cont = cost_ns(mach_continuous_time, 200000),
           c_approx = cost_ns(mach_approximate_time, 200000);
    line("cost per call: mach_absolute_time %.1f ns, mach_continuous_time %.1f ns, mach_approximate_time %.1f ns", c_abs, c_cont,
         c_approx);
    check(c_abs < 100000 && c_cont < 100000, "a clock read costs under 100 us");

    printf("CLOCKTEST: %s %d/%d\n", bad ? "FAILED" : "PASSED", bad ? bad : good, good + bad);
    return bad ? 1 : 0;
}
