// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30-cpufreq: the CPUs' real clock, measured. A chain of dependent ADDs runs at one per cycle on both of the tablet's cores
// (Cortex-A55 and Cortex-A76: ADD latency 1), so cycles / time = the clock. Time is mach_absolute_time with the kernel's
// timebase (the tablet's 13 MHz counter, 1000/13). The CPU a measurement ran on comes from TPIDR_EL0 (XNU keeps the CPU number in
// bits 11:0 and the cluster in 19:12, machine_machdep.h), read before and after: a measurement that changed CPU is not counted.
// Read only: it changes no setting.
//
// Phases: "all"  8 threads at once (every CPU busy), 30 measurements of ~20 ms each (short: fewer moves between CPUs);
//         "bg"   one thread at QOS_CLASS_BACKGROUND (efficiency cores), 10 x ~100 ms;
//         "ui"   one thread at QOS_CLASS_USER_INTERACTIVE (performance cores preferred), 10 x ~100 ms;
//         "ramp" one thread at USER_INTERACTIVE after 1 s idle, 20 x ~20 ms: does the clock change with load?
// Output: "CPUFREQ| ..." lines, per phase and CPU: count, min/median/max MHz; last "CPUFREQ: cluster C (cpus ...): N MHz".
// Exit 0 if every phase measured something, 1 otherwise.
//
// Build (build host, panvk-host image): clang -target arm64e-apple-macos14.0 -mcpu=cortex-a55+pauth -isysroot /sdk -O2 -Wall
//        -o t30-cpufreq t30-cpufreq.c, then rcodesign sign; its CDHash goes into the payload's trust cache.
#include <mach/mach_time.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

#define MAXCPU 16
#define ADDS 1000                      // dependent ADDs per loop pass (.rept below)

static mach_timebase_info_data_t tb;

static inline uint64_t tpidr(void) { uint64_t v; __asm__ volatile("mrs %0, TPIDR_EL0" : "=r"(v)); return v; }
static inline unsigned cpu_now(void) { return (unsigned)(tpidr() & 0xfff); }
static inline unsigned cluster_now(void) { return (unsigned)(tpidr() >> 12 & 0xff); }

static uint64_t chain(uint64_t passes)
{
    uint64_t x = 0;
    __asm__ volatile("1:\n"
                     ".rept 1000\n"
                     "add %[x], %[x], #1\n"
                     ".endr\n"
                     "subs %[n], %[n], #1\n"
                     "b.ne 1b\n"
                     : [x] "+r"(x), [n] "+r"(passes)
                     :
                     : "cc");
    return x;
}

static uint64_t ns_of(uint64_t ticks) { return ticks * tb.numer / tb.denom; }

struct sample { unsigned cpu, cluster; double mhz; };

// one measurement of `passes` loop passes; cpu = -1u if the thread moved
static struct sample measure(uint64_t passes)
{
    struct sample s;
    const uint64_t before = tpidr(), t0 = mach_absolute_time();
    chain(passes);
    const uint64_t t1 = mach_absolute_time(), after = tpidr();
    const double us = (double)ns_of(t1 - t0) / 1000.0;
    s.cpu = (before & 0xfff) == (after & 0xfff) ? (unsigned)(before & 0xfff) : -1u;
    s.cluster = (unsigned)(before >> 12 & 0xff);
    s.mhz = us > 0 ? (double)passes * ADDS / us : 0;
    return s;
}

// loop passes for about `ms` milliseconds at the clock just measured
static uint64_t passes_for(double ms)
{
    struct sample s = measure(2000);              // ~1 ms at 2 GHz
    if (s.mhz < 1) s.mhz = 1;
    uint64_t p = (uint64_t)(s.mhz * 1000.0 * ms / ADDS);
    return p ? p : 1;
}

static int cmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

struct result { struct sample s[64]; int n; };

static void report(const char *phase, struct result *r, int nr)
{
    int moved = 0;
    for (unsigned cpu = 0; cpu < MAXCPU; cpu++) {
        double v[1024]; int n = 0; unsigned cluster = 0;
        for (int i = 0; i < nr; i++)
            for (int j = 0; j < r[i].n; j++)
                if (r[i].s[j].cpu == cpu && n < 1024) { v[n++] = r[i].s[j].mhz; cluster = r[i].s[j].cluster; }
        if (!n) continue;
        qsort(v, n, sizeof(v[0]), cmp);
        printf("CPUFREQ| %-4s cpu%u (cluster %u): %2d measurements, min %.0f median %.0f max %.0f MHz\n", phase, cpu, cluster, n,
               v[0], v[n / 2], v[n - 1]);
    }
    for (int i = 0; i < nr; i++) for (int j = 0; j < r[i].n; j++) moved += r[i].s[j].cpu == -1u;
    if (moved) printf("CPUFREQ| %-4s %d measurement(s) not counted: the thread changed CPU\n", phase, moved);
    fflush(stdout);
}

struct job { uint64_t passes; int count; qos_class_t qos; struct result *out; atomic_int *start; };      // start: all wait until it is 0
static struct result all[MAXCPU], one;
static double best[256][2];                        // per cluster: sum, count (for the summary)

static void *worker(void *p)
{
    struct job *j = p;
    if (j->qos != QOS_CLASS_UNSPECIFIED) pthread_set_qos_class_self_np(j->qos, 0);
    if (j->start) { atomic_fetch_sub(j->start, 1); while (atomic_load(j->start) > 0) {} }      // macOS has no pthread_barrier
    for (int i = 0; i < j->count && j->out->n < 64; i++) j->out->s[j->out->n++] = measure(j->passes);
    return NULL;
}

static int run_one(const char *phase, qos_class_t qos, uint64_t passes, int count)
{
    memset(&one, 0, sizeof(one));
    struct job j = { passes, count, qos, &one, NULL };
    pthread_t t;
    pthread_create(&t, NULL, worker, &j);
    pthread_join(t, NULL);
    report(phase, &one, 1);
    int good = 0;
    for (int i = 0; i < one.n; i++) good += one.s[i].cpu != -1u;
    return good;
}

int main(void)
{
    mach_timebase_info(&tb);
    int ncpu = 0; size_t len = sizeof(ncpu);
    sysctlbyname("hw.ncpu", &ncpu, &len, NULL, 0);
    if (ncpu < 1 || ncpu > MAXCPU) ncpu = ncpu < 1 ? 1 : MAXCPU;
    uint64_t hz = 0; len = sizeof(hz);
    sysctlbyname("hw.cpufrequency", &hz, &len, NULL, 0);
    int levels = 0; len = sizeof(levels);
    sysctlbyname("hw.nperflevels", &levels, &len, NULL, 0);
    printf("CPUFREQ| start: %d CPUs, timebase %u/%u, hw.cpufrequency %llu, hw.nperflevels %d, this thread on cpu%u (cluster %u)\n",
           ncpu, tb.numer, tb.denom, (unsigned long long)hz, levels, cpu_now(), cluster_now());
    fflush(stdout);

    const uint64_t t0 = mach_absolute_time();
    const uint64_t p100 = passes_for(100), p20 = passes_for(20);
    int ok = 0;

    // all CPUs busy
    atomic_int start = ncpu;
    pthread_t t[MAXCPU];
    struct job j[MAXCPU];
    for (int i = 0; i < ncpu; i++) {
        j[i] = (struct job){ p20, 30, QOS_CLASS_UNSPECIFIED, &all[i], &start };
        pthread_create(&t[i], NULL, worker, &j[i]);
    }
    for (int i = 0; i < ncpu; i++) pthread_join(t[i], NULL);
    report("all", all, ncpu);
    int good = 0;
    for (int i = 0; i < ncpu; i++) for (int k = 0; k < all[i].n; k++)
        if (all[i].s[k].cpu != -1u) { good++; best[all[i].s[k].cluster][0] += all[i].s[k].mhz; best[all[i].s[k].cluster][1]++; }
    ok += good > 0;

    ok += run_one("bg", QOS_CLASS_BACKGROUND, p100, 10) > 0;
    ok += run_one("ui", QOS_CLASS_USER_INTERACTIVE, p100, 10) > 0;
    sleep(1);
    ok += run_one("ramp", QOS_CLASS_USER_INTERACTIVE, p20, 20) > 0;
    printf("CPUFREQ| ramp, in order:");
    for (int i = 0; i < one.n; i++) printf(" %.0f", one.s[i].mhz);
    printf("\n");

    for (unsigned c = 0; c < 256; c++) {
        if (!best[c][1]) continue;
        char cpus[64] = ""; size_t at = 0;
        for (int i = 0; i < ncpu; i++)
            for (int k = 0; k < all[i].n; k++)
                if (all[i].s[k].cluster == c && all[i].s[k].cpu != -1u) {
                    char one_cpu[8]; snprintf(one_cpu, sizeof(one_cpu), "%u", all[i].s[k].cpu);
                    if (!strstr(cpus, one_cpu) && at + strlen(one_cpu) + 2 < sizeof(cpus)) at += (size_t)snprintf(cpus + at, sizeof(cpus) - at, "%s%s", at ? "," : "", one_cpu);
                    break;
                }
        printf("CPUFREQ: cluster %u (cpus %s): %.0f MHz average with all CPUs busy\n", c, cpus, best[c][0] / best[c][1]);
    }
    printf("CPUFREQ: %s, %d of 4 phases measured, %.1f s\n", ok == 4 ? "DONE" : "INCOMPLETE", ok, ns_of(mach_absolute_time() - t0) / 1e9);
    return ok == 4 ? 0 : 1;
}
