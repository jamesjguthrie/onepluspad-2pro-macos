// SPDX-License-Identifier: MIT
// idlecache   does cached data survive a pause? Reads a buffer until it is cached, pauses (asleep: the core idles; or spinning: it does not), and
// times the next read of it, line by line in random order. Also says on how many of the pauses the thread came back on the same core.
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <algorithm>
#include <atomic>
#include <numeric>
#include <random>
#include <vector>
static mach_timebase_info_data_t tb; static double us(uint64_t t) { return double(t) * tb.numer / tb.denom / 1e3; }
static void wait(double u, bool sleep) { const uint64_t end = mach_absolute_time() + uint64_t(u * 1e3 * tb.denom / tb.numer); if (sleep) mach_wait_until(end); else while (mach_absolute_time() < end) __asm__ volatile("isb"); }
static std::atomic<bool> gRun{true};
static void *spin(void *) { pthread_set_qos_class_self_np(QOS_CLASS_BACKGROUND, 0); while (gRun) for (int i = 0; i < 1000; i++) __asm__ volatile("isb"); return nullptr; }
int main(int argc, char **)
{
  mach_timebase_info(&tb); pthread_setname_np("idlecache"); sched_param sp = {79}; pthread_setschedparam(pthread_self(), SCHED_RR, &sp); std::mt19937_64 rnd(1);
  std::vector<pthread_t> others; if (argc > 1) for (int i = 0; i < 8; i++) { pthread_t t; pthread_create(&t, nullptr, spin, nullptr); others.push_back(t); }
  for (size_t kb : {32, 192, 640}) {
    const size_t n = kb * 1024 / 64; std::vector<uint32_t> o(n); std::iota(o.begin(), o.end(), 0); std::shuffle(o.begin() + 1, o.end(), rnd);
    uint8_t *m = static_cast<uint8_t *>(aligned_alloc(16384, std::max<size_t>(n * 64, 16384))); for (size_t i = 0; i < n; i++) *reinterpret_cast<void **>(m + o[i] * 64ull) = m + o[(i + 1) % n] * 64ull;
    auto walk = [&] { void **p = reinterpret_cast<void **>(m); for (size_t i = 0; i < n; i++) p = static_cast<void **>(*p); __asm__ volatile("" : : "r"(p)); };
    for (double pause : {100., 1000., 10000.}) for (bool sleep : {false, true}) {
      std::vector<double> t; int same = 0; const int turns = pause > 5000 ? 25 : 60;
      for (int i = 0; i < turns; i++) { for (int k = 0; k < 6; k++) walk(); size_t a = 0, b = 0; pthread_cpu_number_np(&a); wait(pause, sleep); pthread_cpu_number_np(&b); const uint64_t s = mach_absolute_time(); walk(); t.push_back(us(mach_absolute_time() - s) * 1e3 / double(n)); same += a == b; }
      std::sort(t.begin(), t.end()); printf("%4zu KiB, %5.1f ms %s: %6.1f ns a line (90%% %6.1f), same core %d of %d\n", kb, pause / 1e3, sleep ? "asleep  " : "spinning", t[t.size() / 2], t[t.size() * 9 / 10], same, turns);
    }
    free(m);
  }
  gRun = false; for (pthread_t t : others) pthread_join(t, nullptr);
  return 0;
}
