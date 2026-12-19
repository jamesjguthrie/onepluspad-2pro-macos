// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30-memtest: fills free memory with patterns on all CPUs and checks it. For the tablet only, as root.
//   clang -arch arm64e -O2 -Wall -Wextra -o t30-memtest t30-memtest.c; codesign -f -s - t30-memtest   (its hash must be in the trust cache)
// usage: t30-memtest [-m MiB | -r MiB_LEFT_FREE] [-p PASSES] [-t THREADS] [-n] [-f]
//   -m: test this much; default: all free memory less -r (default 512 MiB). -n: do not wire the memory.
//   -f: test the test: flip one bit after each fill; it must then fail with exactly one error per pattern and pass.
// The memory is wired (mlock), so that every page stays in RAM: not compressed, not paged out. The wire limits are raised for the
// run and put back afterwards. Prints MEMTEST lines; the last is "MEMTEST: PASSED ..." or "MEMTEST: FAILED ...". Exit 0 only if passed.
#include <errno.h>
#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

enum { PATTERNS = 8, MAX_THREADS = 64, SHOWN = 32 };
static const char *names[PATTERNS] = {"zeros", "ones", "0x55", "0xaa", "address", "inverted address", "walking one", "random"};
static uint64_t *mem; static size_t words; static unsigned threads = 8, pattern, pass;
static atomic_ullong errors, pass_errors; static pthread_mutex_t print_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t old_global, old_user; static int limits_raised;

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static inline uint64_t mix(uint64_t x) {      // splitmix64: the value of word x in the random pattern, the same when checked
  x += 0x9e3779b97f4a7c15ull; x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull; x = (x ^ (x >> 27)) * 0x94d049bb133111ebull; return x ^ (x >> 31);
}

static inline uint64_t want(size_t i) {
  switch (pattern) {
  case 0: return 0;
  case 1: return ~0ull;
  case 2: return 0x5555555555555555ull;
  case 3: return 0xaaaaaaaaaaaaaaaaull;
  case 4: return (uint64_t)(uintptr_t)&mem[i];
  case 5: return ~(uint64_t)(uintptr_t)&mem[i];
  case 6: return 1ull << ((i + pass) & 63);
  default: return mix(i ^ ((uint64_t)pass << 48));
  }
}

static void slice(unsigned k, size_t *a, size_t *b) { size_t n = words / threads; *a = k * n; *b = k + 1 == threads ? words : *a + n; }

static void *fill(void *arg) {
  size_t a, b; slice((unsigned)(uintptr_t)arg, &a, &b);
  for (size_t i = a; i < b; i++) mem[i] = want(i);
  return NULL;
}

static void *check(void *arg) {
  size_t a, b; slice((unsigned)(uintptr_t)arg, &a, &b);
  for (size_t i = a; i < b; i++) {
    uint64_t w = want(i), g = ((volatile uint64_t *)mem)[i];
    if (g == w) continue;
    unsigned long long n = atomic_fetch_add(&errors, 1); atomic_fetch_add(&pass_errors, 1);
    uint64_t again = ((volatile uint64_t *)mem)[i];      // read again: a fault that stays is in the memory, one that goes was on the way
    if (n < SHOWN) {
      pthread_mutex_lock(&print_lock);
      printf("MEMTEST ERROR pass %u %s: offset 0x%zx (address %p): want %016llx got %016llx (bits %016llx), read again %016llx\n",
             pass + 1, names[pattern], i * 8, (void *)&mem[i], (unsigned long long)w, (unsigned long long)g,
             (unsigned long long)(w ^ g), (unsigned long long)again);
      fflush(stdout); pthread_mutex_unlock(&print_lock);
    }
  }
  return NULL;
}

static double run(void *(*f)(void *)) {
  pthread_t t[MAX_THREADS]; double s = now();
  for (unsigned k = 0; k < threads; k++) pthread_create(&t[k], NULL, f, (void *)(uintptr_t)k);
  for (unsigned k = 0; k < threads; k++) pthread_join(t[k], NULL);
  return now() - s;
}

static uint64_t sysctl64(const char *name) { uint64_t v = 0; size_t n = sizeof v; return sysctlbyname(name, &v, &n, NULL, 0) ? 0 : v; }

static void put_back(void) {
  if (!limits_raised) return;
  limits_raised = 0;
  sysctlbyname("vm.user_wire_limit", NULL, NULL, &old_user, sizeof old_user);
  sysctlbyname("vm.global_user_wire_limit", NULL, NULL, &old_global, sizeof old_global);
}

static void stop(int sig) { put_back(); signal(sig, SIG_DFL); raise(sig); }

static uint64_t free_pages(void) {
  vm_statistics64_data_t v; mach_msg_type_number_t n = HOST_VM_INFO64_COUNT;
  return host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&v, &n) == KERN_SUCCESS ? v.free_count : 0;
}

int main(int argc, char **argv) {
  long mib = 0, left = 512; unsigned passes = 1; int wire = 1, flip = 0, c;
  while ((c = getopt(argc, argv, "m:r:p:t:nf")) != -1) switch (c) {
    case 'm': mib = atol(optarg); break;
    case 'r': left = atol(optarg); break;
    case 'p': passes = (unsigned)atoi(optarg); break;
    case 't': threads = (unsigned)atoi(optarg); break;
    case 'n': wire = 0; break;
    case 'f': flip = 1; break;
    default: fprintf(stderr, "usage: t30-memtest [-m MiB | -r MiB_LEFT_FREE] [-p PASSES] [-t THREADS] [-n] [-f]\n"); return 2;
  }
  if (!threads || threads > MAX_THREADS || !passes) { fprintf(stderr, "bad -t or -p\n"); return 2; }
  setvbuf(stdout, NULL, _IOLBF, 0);
  uint64_t page = (uint64_t)sysconf(_SC_PAGESIZE), memsize = sysctl64("hw.memsize"), freeb = free_pages() * page;
  printf("MEMTEST hw.memsize %llu, %llu MiB free, page %llu bytes, %u threads\n", (unsigned long long)memsize,
         (unsigned long long)(freeb >> 20), (unsigned long long)page, threads);
  uint64_t size = mib > 0 ? (uint64_t)mib << 20 : freeb > ((uint64_t)left << 20) + (64 << 20) ? freeb - ((uint64_t)left << 20) : 0;
  size &= ~((uint64_t)(64 << 20) - 1);      // whole 64 MiB pieces
  if (!size) { printf("MEMTEST: FAILED (nothing to test: %llu MiB free)\n", (unsigned long long)(freeb >> 20)); return 1; }

  signal(SIGINT, stop); signal(SIGTERM, stop); signal(SIGHUP, SIG_IGN);
  if (wire) {
    struct rlimit r = {RLIM_INFINITY, RLIM_INFINITY}; setrlimit(RLIMIT_MEMLOCK, &r);
    old_global = sysctl64("vm.global_user_wire_limit"); old_user = sysctl64("vm.user_wire_limit");
    uint64_t lim = memsize; limits_raised = 1; atexit(put_back);
    if (sysctlbyname("vm.global_user_wire_limit", NULL, NULL, &lim, sizeof lim) ||
        sysctlbyname("vm.user_wire_limit", NULL, NULL, &lim, sizeof lim))
      printf("MEMTEST note: wire limits not raised (%s); they are %llu and %llu MiB\n", strerror(errno),
             (unsigned long long)(old_global >> 20), (unsigned long long)(old_user >> 20));
  }
  mem = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (mem == MAP_FAILED) { printf("MEMTEST: FAILED (mmap of %llu MiB: %s)\n", (unsigned long long)(size >> 20), strerror(errno)); return 1; }
  if (wire) {      // in 64 MiB pieces, so that a limit leaves the pieces before it wired; only wired memory is tested
    double s = now(); uint64_t done = 0;
    for (; done < size; done += 64 << 20)
      if (mlock((char *)mem + done, 64 << 20)) {
        printf("MEMTEST note: wiring stopped after %llu MiB: %s\n", (unsigned long long)(done >> 20), strerror(errno)); break;
      }
    if (!done) { printf("MEMTEST: FAILED (nothing could be wired)\n"); return 1; }
    size = done;
    printf("MEMTEST wired %llu MiB in %.1f s, %llu MiB still free\n", (unsigned long long)(size >> 20), now() - s,
           (unsigned long long)(free_pages() * page >> 20));
  }
  words = size / 8;
  double start = now();
  for (pass = 0; pass < passes; pass++) {
    atomic_store(&pass_errors, 0);
    for (pattern = 0; pattern < PATTERNS; pattern++) {
      double w = run(fill);
      if (flip) mem[(words / 2 + pattern * 4099 + pass * 8191) % words] ^= 1ull << ((pattern * 7 + pass) & 63);
      double r = run(check);
      printf("MEMTEST pass %u/%u %-16s write %5.2f s (%5.0f MB/s), check %5.2f s (%5.0f MB/s), errors so far %llu\n", pass + 1, passes,
             names[pattern], w, size / w / 1e6, r, size / r / 1e6, (unsigned long long)atomic_load(&errors));
    }
    printf("MEMTEST pass %u/%u done: %llu errors, %.0f s so far\n", pass + 1, passes, (unsigned long long)atomic_load(&pass_errors), now() - start);
  }
  unsigned long long e = atomic_load(&errors);
  put_back();
  if (flip) { int ok = e == (unsigned long long)passes * PATTERNS;
    printf("MEMTEST SELF-TEST: %s, %llu errors found for %u bits flipped\n", ok ? "PASSED" : "FAILED", e, passes * PATTERNS); return ok ? 0 : 1; }
  if (e) printf("MEMTEST: FAILED, %llu bad words in %llu MiB (%s), %u passes, %.0f s\n", e, (unsigned long long)(size >> 20),
                wire ? "wired" : "not wired", passes, now() - start);
  else printf("MEMTEST: PASSED, %llu MiB (%s), %u passes of %d patterns, no errors, %.0f s\n", (unsigned long long)(size >> 20),
              wire ? "wired" : "not wired", passes, PATTERNS, now() - start);
  return e ? 1 : 0;
}
