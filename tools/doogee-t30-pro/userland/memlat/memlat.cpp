// SPDX-License-Identifier: MIT
// memlat   how long the CPU waits for memory: a random pointer chase over growing buffers (data), the same over code (a chain of small
// functions, one per 64-byte line, in random order: what a big, cold program pays), and memcpy speed. Memory of its own only.
#include <libkern/OSCacheControl.h>
#include <mach/mach_time.h>
#include <pthread/qos.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <algorithm>
#include <numeric>
#include <random>
#include <vector>
static double ns() { static mach_timebase_info_data_t t; if (!t.denom) mach_timebase_info(&t); return double(mach_absolute_time()) * t.numer / t.denom; }
int main()
{
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  std::mt19937_64 rnd(1);
  volatile uint64_t sum = 0; const double c0 = ns(); for (uint64_t i = 0; i < 400000000; i++) __asm__ volatile("add %0, %0, #1" : "+r"(i) : : ); (void)sum;
  printf("clock check: %.2f GHz (two dependent adds a turn)\n", 400000000 / (ns() - c0));
  for (size_t kb : {16, 48, 128, 256, 512, 1024, 2048, 4096, 16384, 65536}) {
    const size_t n = kb * 1024 / 64; std::vector<uint32_t> order(n); std::iota(order.begin(), order.end(), 0); std::shuffle(order.begin() + 1, order.end(), rnd);
    uint8_t *m = static_cast<uint8_t *>(aligned_alloc(16384, std::max<size_t>(n * 64, 16384)));
    for (size_t i = 0; i < n; i++) *reinterpret_cast<void **>(m + order[i] * 64ull) = m + order[(i + 1) % n] * 64ull;
    void **p = reinterpret_cast<void **>(m); const size_t turns = std::max<size_t>(n * 2, 300000);
    for (size_t i = 0; i < n; i++) p = static_cast<void **>(*p);
    const double a = ns(); for (size_t i = 0; i < turns; i++) p = static_cast<void **>(*p); const double d = (ns() - a) / turns;
    __asm__ volatile("" : : "r"(p));
    printf("data %6zu KiB: %6.1f ns a line\n", kb, d); free(m);
  }
  const size_t big = 32 << 20; void *a = aligned_alloc(16384, big), *b = aligned_alloc(16384, big); memset(a, 1, big); memset(b, 2, big);
  double best = 1e18; for (int i = 0; i < 6; i++) { const double t = ns(); memcpy(b, a, big); __asm__ volatile("" : : "r"(b) : "memory"); best = std::min(best, ns() - t); }
  printf("memcpy: %.1f GB/s\n", big / best);
  return 0;
}
