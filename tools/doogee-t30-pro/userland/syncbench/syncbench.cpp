// SPDX-License-Identifier: MIT
// syncbench [RUNS=40]   how long T30Mali's cache maintenance (BoSync) of a screen-sized import takes, by one call and split over several
// threads (dispatch_apply). Memory of its own only; submits nothing to the GPU.
#include <IOKit/IOKitLib.h>
#include <dispatch/dispatch.h>
#include <mach/mach_time.h>
#include <pthread/qos.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <vector>
#include "../../drivers/T30MaliABI.h"
static io_connect_t conn;
static kern_return_t call(uint32_t m, const void *in, size_t n, void *out, size_t o) { return IOConnectCallStructMethod(conn, m, in, n, out, out ? &o : nullptr); }
static kern_return_t sync(uint64_t handle, uint64_t offset, uint64_t bytes, uint32_t op)
{
  struct { T30MaliAbiSync s; T30MaliAbiSyncRange r; } q = {{op, 1}, {handle, offset, bytes}};
  return call(T30MaliMethodBoSync, &q, sizeof(q), nullptr, 0);
}
int main(int argc, char **argv)
{
  const int runs = std::clamp(argc > 1 ? atoi(argv[1]) : 40, 3, 500);
  constexpr uint64_t bytes = 2560 * 1600 * 4;
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("T30Mali"));
  kern_return_t k = s ? IOServiceOpen(s, mach_task_self(), 0, &conn) : KERN_FAILURE;
  if (k) { printf("SYNCBENCH: no T30Mali (%#x)\n", k); return 1; }
  void *p = nullptr;
  if (posix_memalign(&p, 16384, bytes)) return 1;
  memset(p, 1, bytes);
  T30MaliAbiBoImport im = {uint64_t(p), bytes}; T30MaliAbiBoCreateReply r = {};
  if ((k = call(T30MaliMethodBoImport, &im, sizeof(im), &r, sizeof(r)))) { printf("SYNCBENCH: import %#x\n", k); return 1; }
  mach_timebase_info_data_t tb; mach_timebase_info(&tb);
  dispatch_queue_t queue = dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0);
  for (int dirty = 0; dirty < 2; dirty++)
    for (unsigned parts : {1u, 2u, 3u, 4u, 6u, 8u}) {
      std::vector<double> t; __block kern_return_t bad = 0;
      for (int i = 0; i < runs; i++) {
        if (dirty) memset(p, i, bytes);
        else usleep(3000);
        const uint64_t a = mach_absolute_time(), step = (bytes / parts + 16383) & ~16383ull;
        if (parts == 1) bad |= sync(r.handle, 0, bytes, T30MaliSyncClean);
        else dispatch_apply(parts, queue, ^(size_t n) { const uint64_t from = n * step; if (from < bytes) { const kern_return_t e = sync(r.handle, from, std::min(step, bytes - from), T30MaliSyncClean); if (e) bad = e; } });
        t.push_back(double(mach_absolute_time() - a) * tb.numer / tb.denom / 1e6);
      }
      std::sort(t.begin(), t.end());
      printf("%s, %u part%s: median %.2f ms, 90%% %.2f, max %.2f%s\n", dirty ? "just written" : "untouched   ", parts, parts > 1 ? "s" : " ", t[t.size() / 2], t[t.size() * 9 / 10], t.back(), bad ? " ERROR" : "");
    }
  IOServiceClose(conn);
  return 0;
}
