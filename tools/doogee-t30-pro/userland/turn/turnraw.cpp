// SPDX-License-Identifier: MIT
// turnraw [RUNS=60]: the kernel's turn job (drivers/T30MaliTurn.h), handed to T30Mali as it is through its user client: right for every
// pixel, and how long it takes. Prints "TURNRAW: PASSED/FAILED". Uses buffers of its own only.
#include <IOKit/IOKitLib.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include "../../drivers/T30MaliABI.h"
#include "../../drivers/T30MaliTurn.h"
static io_connect_t conn;
static kern_return_t call(uint32_t m, const void *in, size_t n, void *out, size_t o) { return IOConnectCallStructMethod(conn, m, in, n, out, &o); }
struct Bo { uint64_t handle, va, bytes; uint32_t *p; };
static bool make(Bo *b, uint64_t bytes, uint32_t flags)
{
  T30MaliAbiBoCreate c = {bytes, flags, 0}; T30MaliAbiBoCreateReply r = {};
  kern_return_t k = call(T30MaliMethodBoCreate, &c, sizeof(c), &r, sizeof(r));
  if (k) { printf("TURNRAW| buffer of %llu bytes: %#x\n", bytes, k); return false; }
  T30MaliAbiBo h = {r.handle}; T30MaliAbiBoCpuMapReply m = {};
  if ((k = call(T30MaliMethodBoCpuMap, &h, sizeof(h), &m, sizeof(m)))) { printf("TURNRAW| map: %#x\n", k); return false; }
  mach_vm_address_t at = 0; mach_vm_size_t size = 0;
  if ((k = IOConnectMapMemory64(conn, m.token, mach_task_self(), &at, &size, kIOMapAnywhere))) { printf("TURNRAW| map memory: %#x\n", k); return false; }
  *b = {r.handle, r.gpu_va, r.bytes, reinterpret_cast<uint32_t *>(at)};
  return true;
}
int main(int argc, char **argv)
{
  const int runs = std::clamp(argc > 1 ? atoi(argv[1]) : 60, 1, 1000);
  constexpr uint32_t W = 2560, H = 1600;
  io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("T30Mali"));
  kern_return_t k = s ? IOServiceOpen(s, mach_task_self(), 0, &conn) : KERN_FAILURE;
  if (k) { printf("TURNRAW: FAILED, no T30Mali (%#x)\n", k); return 1; }
  Bo code, job, in, out;
  if (!make(&code, 4096, 0) || !make(&job, 4096, T30MaliBoNoExec) || !make(&in, W * H * 4, T30MaliBoNoExec) || !make(&out, W * H * 4, T30MaliBoNoExec)) {
    printf("TURNRAW: FAILED\n"); return 1;
  }
  for (unsigned i = 0; i < sizeof(t30turn::kShader) / 4; i++) code.p[i] = t30turn::kShader[i];
  uint32_t *line = static_cast<uint32_t *>(malloc(W * 4)), *panel = static_cast<uint32_t *>(malloc(W * H * 4));
  for (uint32_t y = 0; y < H; y++) { for (uint32_t x = 0; x < W; x++) line[x] = x | y << 12; memcpy(in.p + y * W, line, W * 4); }
  memset(out.p, 0xcc, W * H * 4);
  mach_timebase_info_data_t tb; mach_timebase_info(&tb);
  double *t = static_cast<double *>(malloc(runs * sizeof(double)));
  int bad = 0;
  for (int i = 0; i < runs; i++) {
    const t30turn::Params p = {in.va, out.va, W * 4, H * 4, W, H};
    const unsigned slot = i % 8;
    t30turn::build(job.p + slot * t30turn::kRecordBytes / 4, job.va + slot * t30turn::kRecordBytes, code.va, p);
    __asm__ volatile("dsb sy" ::: "memory");
    struct { T30MaliAbiSubmit s; uint64_t bo[4]; } q = {};
    q.s.jc = job.va + slot * t30turn::kRecordBytes; q.s.bo_count = 4;
    q.bo[0] = code.handle; q.bo[1] = job.handle; q.bo[2] = in.handle; q.bo[3] = out.handle;
    T30MaliAbiSubmitReply r = {}; T30MaliAbiWaitReply w = {2, 0};
    const uint64_t a = mach_absolute_time();
    k = call(T30MaliMethodSubmit, &q, sizeof(q), &r, sizeof(r));
    T30MaliAbiWait wait = {r.fence, 5000000000ull};
    if (!k) k = call(T30MaliMethodWaitFence, &wait, sizeof(wait), &w, sizeof(w));
    t[i] = double(mach_absolute_time() - a) * tb.numer / tb.denom / 1e6;
    if (k || w.result) { printf("TURNRAW| run %d: call %#x, result %d, exception status %#x\n", i, k, w.result, job.p[slot * t30turn::kRecordBytes / 4]); if (++bad > 2) break; }
  }
  memcpy(panel, out.p, W * H * 4);
  unsigned long wrong = 0;
  for (uint32_t py = 0; py < W; py++) for (uint32_t px = 0; px < H; px++) wrong += panel[py * H + px] != ((py | (H - 1 - px) << 12) | 0xff000000u);
  std::sort(t, t + runs);
  printf("TURNRAW: %s, %lu of %u pixels wrong, %d runs failed; ms min %.2f median %.2f max %.2f (%d runs)\n", bad || wrong ? "FAILED" : "PASSED", wrong, W * H, bad,
         t[0], t[runs / 2], t[runs - 1], runs);
  return bad || wrong;
}
