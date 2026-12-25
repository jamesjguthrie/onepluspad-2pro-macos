// SPDX-License-Identifier: MIT
// t30prof PID THREADNAME SECONDS OUT   samples ONE thread's call stack about once a millisecond (the thread is stopped for some 20 us each time)
// and writes the raw addresses and the list of loaded images; prof.py makes a profile of them on the Mac. Root, SIP off.
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/mach_vm.h>
#include <mach-o/dyld_images.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MASK 0x00007fffffffffffull
enum { kDepth = 48, kStack = 24576 };
static int readAt(task_t t, uint64_t at, void *to, size_t n)
{
  mach_vm_size_t got = 0;
  return mach_vm_read_overwrite(t, at, n, (mach_vm_address_t)(uintptr_t)to, &got) == KERN_SUCCESS && got == n;
}
int main(int argc, char **argv)
{
  if (argc < 5) { fprintf(stderr, "usage: t30prof PID THREADNAME SECONDS OUT\n"); return 2; }
  task_t task; kern_return_t kr = task_for_pid(mach_task_self(), atoi(argv[1]), &task);
  if (kr) { fprintf(stderr, "task_for_pid: %s\n", mach_error_string(kr)); return 1; }
  thread_act_array_t list; mach_msg_type_number_t n = 0; thread_act_t thread = 0;
  if ((kr = task_threads(task, &list, &n))) { fprintf(stderr, "task_threads: %s\n", mach_error_string(kr)); return 1; }
  for (mach_msg_type_number_t i = 0; i < n; i++) {
    thread_extended_info_data_t e; mach_msg_type_number_t c = THREAD_EXTENDED_INFO_COUNT;
    if (!thread_info(list[i], THREAD_EXTENDED_INFO, (thread_info_t)&e, &c) && !strcmp(e.pth_name, argv[2])) thread = list[i];
  }
  if (!thread) { fprintf(stderr, "no thread named %s\n", argv[2]); return 1; }
  FILE *out = fopen(argv[4], "w"); if (!out) { perror(argv[4]); return 1; }
  struct task_dyld_info d; mach_msg_type_number_t c = TASK_DYLD_INFO_COUNT; struct dyld_all_image_infos all;
  if (!task_info(task, TASK_DYLD_INFO, (task_info_t)&d, &c) && readAt(task, d.all_image_info_addr, &all, sizeof(all))) {
    struct dyld_image_info *im = malloc(all.infoArrayCount * sizeof(*im));
    if (im && readAt(task, (uint64_t)(uintptr_t)all.infoArray, im, all.infoArrayCount * sizeof(*im)))
      for (uint32_t i = 0; i < all.infoArrayCount; i++) {
        char path[512] = {0}; const uint64_t p = (uint64_t)(uintptr_t)im[i].imageFilePath;
        const size_t first = 512 - (p & 511);
        if (readAt(task, p, path, first)) { if (!memchr(path, 0, first)) readAt(task, p + first, path + first, 511 - first); }
        fprintf(out, "I %llx %s\n", (unsigned long long)(uintptr_t)im[i].imageLoadAddress, path);
      }
  }
  mach_timebase_info_data_t tb; mach_timebase_info(&tb);
  const uint64_t step = 1000000ull * tb.denom / tb.numer, end = mach_absolute_time() + (uint64_t)(atof(argv[3]) * 1e9) * tb.denom / tb.numer;
  static uint8_t stack[kStack]; unsigned samples = 0, bad = 0; uint64_t stopped = 0;
  for (uint64_t next = mach_absolute_time(); next < end; next += step) {
    mach_wait_until(next);
    arm_thread_state64_t s; mach_msg_type_number_t sc = ARM_THREAD_STATE64_COUNT; uint64_t pc[kDepth]; int depth = 0;
    const uint64_t t0 = mach_absolute_time();
    if (thread_suspend(thread)) break;
    kr = thread_get_state(thread, ARM_THREAD_STATE64, (thread_state_t)&s, &sc);
    uint64_t sp = 0; size_t have = 0;
    if (!kr) {
      sp = arm_thread_state64_get_sp(s);
      for (have = kStack; have >= 2048 && !readAt(task, sp, stack, have); have /= 2) {}
    }
    thread_resume(thread);
    stopped += mach_absolute_time() - t0;
    if (kr) { bad++; continue; }
    pc[depth++] = (uint64_t)arm_thread_state64_get_pc(s) & MASK; pc[depth++] = (uint64_t)arm_thread_state64_get_lr(s) & MASK;
    for (uint64_t fp = arm_thread_state64_get_fp(s); depth < kDepth && fp >= sp && fp + 16 <= sp + have && !(fp & 7);) {
      uint64_t f[2]; memcpy(f, stack + (fp - sp), 16);
      if (!f[1]) break;
      pc[depth++] = f[1] & MASK;
      if ((f[0] & MASK) <= fp) break;
      fp = f[0] & MASK;
    }
    fprintf(out, "S"); for (int i = 0; i < depth; i++) fprintf(out, " %llx", (unsigned long long)pc[i]); fprintf(out, "\n");
    samples++;
    const uint64_t now = mach_absolute_time(); if (now > next + step) next = now - step;
  }
  fclose(out);
  printf("%u samples, %u without a state, stopped %.0f us each\n", samples, bad, samples ? (double)stopped * tb.numer / tb.denom / 1e3 / samples : 0);
  return 0;
}
