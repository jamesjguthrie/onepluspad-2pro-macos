// SPDX-License-Identifier: MIT
// t30race [SECONDS=6]   one connection to T30Mali used by many threads at once, on the tablet, as root.
//   map     how long mapping and unmapping a 16 KiB buffer takes while another thread waits for the GPU (what the Metal driver does)
//   verify  four threads hand in chains, wait and check every value the GPU wrote, a fifth makes, maps, unmaps and frees buffers
//   close   the connection is closed in the middle of waits, submissions and mappings: every call must come back, and the next one must work
// A chain is a row of "write value" jobs (as in the driver's self-test); the values change with every chain. A chain has to be written anew
// before it is handed in again: the GPU refuses one with finished jobs, and every refusal is a GPU reset, for the desktop too (the first
// version did that 12,000 times). So any failed chain ends the whole program's work at once. Exit 0: all right.
#include <IOKit/IOKitLib.h>
#include <mach/mach_time.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <random>
#include <thread>
#include <vector>
#include "../../drivers/T30MaliABI.h"
static double ms() { static mach_timebase_info_data_t b; if (!b.denom) mach_timebase_info(&b); return double(mach_absolute_time()) * b.numer / b.denom / 1e6; }
static io_service_t gService;
static io_connect_t open1() { io_connect_t c = 0; return IOServiceOpen(gService, mach_task_self(), 0, &c) == KERN_SUCCESS ? c : 0; }
template <typename I, typename O> static kern_return_t call(io_connect_t c, uint32_t method, const I &in, O *out) { size_t n = out ? sizeof(O) : 0; return IOConnectCallStructMethod(c, method, &in, sizeof(I), out, out ? &n : nullptr); }
struct Bo {
  T30MaliAbiBoCreateReply r = {}; uint32_t token = 0; mach_vm_address_t at = 0; mach_vm_size_t size = 0;
  kern_return_t make(io_connect_t c, uint64_t bytes) { T30MaliAbiBoCreate in = {bytes, T30MaliBoNoExec, 0}; return call(c, T30MaliMethodBoCreate, in, &r); }
  kern_return_t map(io_connect_t c)
  {
    T30MaliAbiBo in = {r.handle}; T30MaliAbiBoCpuMapReply m = {};
    if (kern_return_t k = call(c, T30MaliMethodBoCpuMap, in, &m)) return k;
    token = m.token; return IOConnectMapMemory64(c, token, mach_task_self(), &at, &size, kIOMapAnywhere);
  }
  kern_return_t unmap(io_connect_t c) { const kern_return_t k = IOConnectUnmapMemory64(c, token, mach_task_self(), at); at = 0; return k; }
  kern_return_t drop(io_connect_t c) { T30MaliAbiBo in = {r.handle}; return call<T30MaliAbiBo, T30MaliAbiStatus>(c, T30MaliMethodBoFree, in, nullptr); }
};
struct Chain {      // n jobs, each writes one word of data
  Bo job, data; unsigned n = 0;
  kern_return_t make(io_connect_t c, unsigned jobs)
  {
    n = jobs;
    for (Bo *b : {&job, &data}) { if (kern_return_t k = b->make(c, b == &job ? uint64_t(n) * 128 : uint64_t(n) * 4)) return k; if (kern_return_t k = b->map(c)) return k; }
    return KERN_SUCCESS;
  }
  void write(uint32_t seed)
  {
    volatile uint32_t *j = reinterpret_cast<volatile uint32_t *>(job.at), *d = reinterpret_cast<volatile uint32_t *>(data.at);
    for (unsigned i = 0; i < n; i++, j += 32) {
      const uint64_t next = i + 1 < n ? job.r.gpu_va + (i + 1) * 128ull : 0, to = data.r.gpu_va + i * 4ull;
      for (unsigned w = 0; w < 32; w++) j[w] = 0;
      j[4] = 1u | (2u << 1) | ((i % 65535 + 1) << 16); j[5] = i ? (i - 1) % 65535 + 1 : 0; j[6] = uint32_t(next); j[7] = uint32_t(next >> 32);
      j[8] = uint32_t(to); j[9] = uint32_t(to >> 32); j[10] = 6; j[12] = seed + i; d[i] = 0;
    }
    __asm__ volatile("dsb sy" ::: "memory");
  }
  kern_return_t submit(io_connect_t c, uint64_t *fence)
  {
    struct { T30MaliAbiSubmit s; uint64_t bos[2]; } in = {}; T30MaliAbiSubmitReply r = {};
    in.s.jc = job.r.gpu_va; in.s.bo_count = 2; in.bos[0] = job.r.handle; in.bos[1] = data.r.handle;
    const kern_return_t k = call(c, T30MaliMethodSubmit, in, &r); *fence = r.fence; return k;
  }
  unsigned wrong(uint32_t seed) const { const volatile uint32_t *d = reinterpret_cast<const volatile uint32_t *>(data.at); unsigned w = 0; for (unsigned i = 0; i < n; i++) w += d[i] != seed + i; return w; }
};
static kern_return_t waitFence(io_connect_t c, uint64_t fence, int32_t *result) { T30MaliAbiWait in = {fence, 3000000000ull}; T30MaliAbiWaitReply r = {}; r.result = 9; const kern_return_t k = call(c, T30MaliMethodWaitFence, in, &r); *result = r.result; return k; }
static T30MaliAbiStatus status(io_connect_t c) { T30MaliAbiStatus s = {}; size_t n = sizeof(s); IOConnectCallStructMethod(c, T30MaliMethodGetStatus, nullptr, 0, &s, &n); return s; }
static void line(const char *what, std::vector<double> &v) { if (v.empty()) { printf("  %-22s none\n", what); return; } std::sort(v.begin(), v.end()); printf("  %-22s %5zu times, median %7.3f ms, nine of ten under %7.3f, most %7.3f\n", what, v.size(), v[v.size() / 2], v[v.size() * 9 / 10], v.back()); }
static int bad;
static std::atomic<bool> gHalt{false};      // a chain failed: nobody hands in another one
static bool good(io_connect_t c, uint32_t seed) { Chain x; uint64_t f = 0; int32_t r = 9; if (x.make(c, 64)) return false; x.write(seed); return !x.submit(c, &f) && !waitFence(c, f, &r) && !r && !x.wrong(seed); }

static void mapPart(double seconds)
{
  const io_connect_t c = open1(); std::atomic<bool> stop{false}; std::vector<double> map, unmap, chain;
  std::thread waiter([&] { Chain x; if (x.make(c, 16000)) { puts("  no long chain"); bad++; return; } uint32_t seed = 1; while (!stop && !gHalt) { uint64_t f = 0; int32_t r = 9; x.write(++seed); const double t = ms(); if (x.submit(c, &f) || waitFence(c, f, &r) || r) { printf("  the long chain failed (%d)\n", r); gHalt = true; bad++; return; } chain.push_back(ms() - t); if (x.wrong(seed)) { puts("  wrong values"); bad++; } } });
  const double end = ms() + seconds * 1000;
  while (ms() < end && !gHalt) {
    Bo b; if (b.make(c, 16384)) { bad++; break; }
    const double t0 = ms(); if (b.map(c)) { bad++; break; } const double t1 = ms(); *reinterpret_cast<volatile uint32_t *>(b.at) = 5; const double t2 = ms(); if (b.unmap(c)) bad++; const double t3 = ms();
    b.drop(c); map.push_back(t1 - t0); unmap.push_back(t3 - t2); std::this_thread::sleep_for(std::chrono::milliseconds(3));
  }
  stop = true; waiter.join(); line("GPU chain", chain); line("map 16 KiB", map); line("unmap", unmap); IOServiceClose(c);
}
static void verifyPart(double seconds)
{
  const io_connect_t c = open1(); std::atomic<bool> stop{false}; std::atomic<unsigned> chains{0}, wrong{0}, failed{0}, churned{0}; std::vector<std::thread> all;
  for (unsigned id = 0; id < 4; id++) all.emplace_back([&, id] {
    std::mt19937 g(id); Chain x; if (x.make(c, 50 + 700 * id)) { failed++; return; }
    while (!stop && !gHalt) { const uint32_t seed = g(); uint64_t f = 0; int32_t r = 9; x.write(seed); if (x.submit(c, &f) || waitFence(c, f, &r) || r) { gHalt = true; failed++; return; } wrong += x.wrong(seed); chains++; }
  });
  all.emplace_back([&] { std::mt19937 g(77); while (!stop) { Bo b; if (b.make(c, 4096u << g() % 8) || b.map(c)) { failed++; return; } *reinterpret_cast<volatile uint32_t *>(b.at + b.size - 4) = 7; if (b.unmap(c) || b.drop(c)) { failed++; return; } churned++; } });
  std::this_thread::sleep_for(std::chrono::duration<double>(seconds)); stop = true; for (auto &t : all) t.join();
  const T30MaliAbiStatus s = status(c); printf("  %u chains, %u wrong values, %u failed calls, %u buffers made and mapped beside them, %llu faults, %llu failed chains\n", chains.load(), wrong.load(), failed.load(), churned.load(), s.faults, s.jobs_failed);
  if (wrong || failed || s.faults || s.jobs_failed || !chains) bad++;
  IOServiceClose(c);
}
static void closePart(double seconds)
{
  std::mt19937 g(5); const double end = ms() + seconds * 1000; unsigned rounds = 0, inWait = 0, refused = 0; double most = 0; std::atomic<unsigned> odd{0};
  while (ms() < end && !gHalt) {
    const io_connect_t c = open1(); if (!c) { puts("  cannot open"); bad++; break; }
    std::atomic<unsigned> waiting{0}, cut{0}; std::atomic<bool> stop{false}; std::vector<std::thread> all; Chain x[2]; std::mutex writing[2]; bool closed = false;      // the views go with the connection: nobody may be writing through one then
    if (x[0].make(c, 4000) || x[1].make(c, 3000)) { bad++; break; }
    for (int i = 0; i < 2; i++) all.emplace_back([&, i] { Chain &y = x[i]; while (!stop && !gHalt) { uint64_t f = 0; int32_t r = 9; { std::lock_guard l(writing[i]); if (closed) return; y.write(rounds); } if (y.submit(c, &f)) { cut++; return; } waiting++; const kern_return_t k = waitFence(c, f, &r); waiting--; if (k) { cut++; return; } if (r < 0) { odd++; gHalt = true; } } });
    all.emplace_back([&] { while (!stop) { Bo b; if (b.make(c, 65536)) { cut++; return; } if (b.map(c)) { cut++; return; } if (b.unmap(c)) { cut++; return; } if (b.drop(c)) { cut++; return; } } });
    std::this_thread::sleep_for(std::chrono::microseconds(500 + g() % 6000)); inWait += waiting > 0;
    { std::scoped_lock l(writing[0], writing[1]); const double t = ms(); IOServiceClose(c); most = std::max(most, ms() - t); closed = true; }
    stop = true; for (auto &t2 : all) t2.join(); refused += cut; rounds++;
  }
  const io_connect_t c = open1(); const bool ok = c && good(c, 1234); printf("  %u connections closed under load, %u of them in the middle of a wait, %u calls refused after it, a close took at most %.1f ms, %u chains failed; a new connection %s\n", rounds, inWait, refused, most, odd.load(), ok ? "works" : "DOES NOT WORK");
  if (!ok || !rounds || odd) bad++; if (c) IOServiceClose(c);
}
int main(int argc, char **argv)
{
  const double s = argc > 1 ? atof(argv[1]) : 6; setvbuf(stdout, nullptr, _IOLBF, 0);
  gService = IOServiceGetMatchingService(0, IOServiceMatching("T30Mali")); io_connect_t c = gService ? open1() : 0; if (!c) { puts("t30race: no T30Mali"); return 1; }
  const T30MaliAbiStatus before = status(c); puts("map:"); mapPart(s); puts("verify:"); verifyPart(s); puts("close:"); closePart(s);
  const T30MaliAbiStatus after = status(c); if (after.resets != before.resets) { printf("GPU resets: %llu\n", after.resets - before.resets); bad++; }
  printf(bad ? "T30RACE: %d WRONG\n" : "T30RACE: ALL GOOD\n", bad); return bad != 0;
}
