// SPDX-License-Identifier: MIT
// t30cores PID SECONDS   which cores a process's threads run on: per thread the time on the performance and the efficiency cores (as the
// kernel counts it), cycles per microsecond where counted, and how busy each CPU was. Reads only; another user's process needs root.
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define FLAVOR_THREADCOUNTS 34      // PROC_PIDTHREADCOUNTS and
#define PROC_PIDLISTTHREADIDS 28    // are in xnu's bsd/sys/proc_info_private.h
struct level { uint64_t instructions, cycles, user, system, energy; };
struct counts { uint16_t len, r0; uint32_t r1; struct level level[4]; };
struct one { uint64_t id; int ok; struct counts c; char name[64]; };
static mach_timebase_info_data_t tb;
static int read_threads(int pid, struct one *t, int max)
{
  static uint64_t ids[4096];
  int n = proc_pidinfo(pid, PROC_PIDLISTTHREADIDS, 0, ids, sizeof(ids)) / (int)sizeof(ids[0]);
  if (n > max) n = max;
  for (int i = 0; i < n; i++) {
    struct proc_threadinfo info;
    t[i].id = ids[i]; t[i].name[0] = 0;
    if (proc_pidinfo(pid, PROC_PIDTHREADID64INFO, ids[i], &info, sizeof(info)) > 0) snprintf(t[i].name, sizeof(t[i].name), "%s (pri %d)", info.pth_name[0] ? info.pth_name : "-", info.pth_curpri);
    memset(&t[i].c, 0, sizeof(t[i].c));
    t[i].ok = proc_pidinfo(pid, FLAVOR_THREADCOUNTS, ids[i], &t[i].c, sizeof(t[i].c)) > 0;
    // no counts by kind of core on this kernel: the plain times, shown as the first column
    if (!t[i].ok && proc_pidinfo(pid, PROC_PIDTHREADID64INFO, ids[i], &info, sizeof(info)) > 0) {      // in ns, the counts in mach units
      t[i].c.level[0].user = info.pth_user_time * tb.denom / tb.numer; t[i].c.level[0].system = info.pth_system_time * tb.denom / tb.numer;
    }
  }
  return n;
}
static int cpus(unsigned (*out)[4])
{
  natural_t n = 0; processor_info_array_t a; mach_msg_type_number_t c;
  if (host_processor_info(mach_host_self(), PROCESSOR_CPU_LOAD_INFO, &n, &a, &c)) return 0;
  for (natural_t i = 0; i < n && i < 16; i++) for (int k = 0; k < 4; k++) out[i][k] = (unsigned)a[4 * i + (unsigned)k];
  vm_deallocate(mach_task_self(), (vm_address_t)a, c * sizeof(*a));
  return (int)n;
}
static int byTime(const void *a, const void *b)
{
  const double x = *(const double *)a, y = *(const double *)b;
  return x < y ? 1 : x > y ? -1 : 0;
}
int main(int argc, char **argv)
{
  if (argc < 3) { fprintf(stderr, "usage: t30cores PID SECONDS\n"); return 2; }
  const int pid = atoi(argv[1]); const double seconds = atof(argv[2]);
  static struct one a[1024], b[1024];
  unsigned ca[16][4], cb[16][4];
  mach_timebase_info(&tb);
  cpus(ca); const int na = read_threads(pid, a, 1024); const uint64_t t0 = mach_absolute_time();
  usleep((useconds_t)(seconds * 1e6));
  const int nc = cpus(cb), nb = read_threads(pid, b, 1024);
  const double ms = (double)(mach_absolute_time() - t0) * tb.numer / tb.denom / 1e6;
  struct row { double total, t[2], mhz[2]; const char *name; } r[1024]; int n = 0, refused = 0;
  double sum[2] = {0, 0};
  for (int i = 0; i < nb; i++) {
    refused += !b[i].ok;
    const struct one *o = NULL;
    for (int j = 0; j < na; j++) if (a[j].id == b[i].id) o = &a[j];
    struct row x = {0, {0, 0}, {0, 0}, b[i].name};
    for (int l = 0; l < 2; l++) {
      const struct level *p = &b[i].c.level[l]; const struct level zero = {0}, *q = o ? &o->c.level[l] : &zero;
      x.t[l] = (double)(p->user + p->system - q->user - q->system) * tb.numer / tb.denom / 1e6;
      x.mhz[l] = x.t[l] > 0 ? (double)(p->cycles - q->cycles) / x.t[l] / 1e3 : 0;
      sum[l] += x.t[l];
    }
    x.total = x.t[0] + x.t[1];
    if (x.total > 0) r[n++] = x;
  }
  qsort(r, (size_t)n, sizeof(r[0]), byTime);
  printf("%.0f ms, %d threads (%d refused); percent of one core on: performance, efficiency (refused: all in the first); MHz while there\n", ms, nb, refused);
  for (int i = 0; i < n && i < 8; i++) printf("%6.1f %6.1f   %5.0f %5.0f  %s\n", r[i].t[0] / ms * 100, r[i].t[1] / ms * 100, r[i].mhz[0], r[i].mhz[1], r[i].name);
  printf("%6.1f %6.1f   the whole process\ncpu busy %%:", sum[0] / ms * 100, sum[1] / ms * 100);
  for (int i = 0; i < nc && i < 16; i++) {
    unsigned d[4], all = 0;
    for (int k = 0; k < 4; k++) all += d[k] = cb[i][k] - ca[i][k];
    printf(" %d:%u", i, all ? 100 - d[CPU_STATE_IDLE] * 100 / all : 0);
  }
  printf("\n");
  return 0;
}
