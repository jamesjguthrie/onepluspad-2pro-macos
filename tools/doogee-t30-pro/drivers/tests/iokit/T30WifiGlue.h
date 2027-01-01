// SPDX-License-Identifier: BSD-2-Clause-Patent
// For t30connshell-host.cpp: the kernel's network side as far as the real drivers/T30WifiGlue.h needs it (control socket, mbufs, a thread), and a made-up interface
// in place of its IOKit part, which is not tested here.
#pragma once
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include "kernel.h"
struct __mbuf { std::vector<uint8_t> b; __mbuf *next = nullptr; }; typedef __mbuf *mbuf_t; inline int gMbufs = 0; typedef int errno_t;
inline mbuf_t mbuf_next(mbuf_t m) { return m->next; } inline size_t mbuf_len(mbuf_t m) { return m->b.size(); } inline size_t mbuf_pkthdr_len(mbuf_t m) { size_t n = 0; for (; m; m = m->next) n += m->b.size(); return n; }
inline errno_t mbuf_copydata(mbuf_t m, size_t at, size_t n, void *to) { std::vector<uint8_t> all; for (; m; m = m->next) all.insert(all.end(), m->b.begin(), m->b.end()); if (at + n > all.size()) return EINVAL; memcpy(to, all.data() + at, n); return 0; }
inline void mbuf_freem(mbuf_t m) { while (m) { mbuf_t n = m->next; delete m; gMbufs--; m = n; } }
inline mbuf_t mbufOf(const std::vector<uint8_t> &v) { auto *m = new __mbuf; gMbufs += 2; m->b.assign(v.begin(), v.begin() + long(v.size() / 2)); m->next = new __mbuf; m->next->b.assign(v.begin() + long(v.size() / 2), v.end()); return m; }
struct sockaddr_ctl { uint32_t sc_unit; }; typedef struct Control *kern_ctl_ref; enum { CTL_FLAG_PRIVILEGED = 1, CTL_DATA_EOR = 2 };
struct kern_ctl_reg { char ctl_name[96]; uint32_t ctl_flags, ctl_sendsize, ctl_recvsize; errno_t (*ctl_connect)(kern_ctl_ref, sockaddr_ctl *, void **); errno_t (*ctl_disconnect)(kern_ctl_ref, uint32_t, void *); errno_t (*ctl_send)(kern_ctl_ref, uint32_t, void *, mbuf_t, int); };
struct Control { kern_ctl_reg r; }; inline Control gControl; inline std::mutex gNetLock; inline std::vector<std::vector<uint8_t>> gToSupplicant, gFramesIn; inline std::vector<bool> gLinks; inline int gPublished = 0; inline std::vector<std::thread> gThreads;
inline errno_t ctl_register(kern_ctl_reg *r, kern_ctl_ref *out) { gControl.r = *r; *out = &gControl; return 0; }
inline errno_t ctl_enqueuedata(kern_ctl_ref, uint32_t, void *p, size_t n, uint32_t) { std::lock_guard<std::mutex> g(gNetLock); gToSupplicant.emplace_back(static_cast<uint8_t *>(p), static_cast<uint8_t *>(p) + n); return 0; }
typedef int wait_result_t; typedef int thread_t; enum { KERN_SUCCESS = 0 };
inline int kernel_thread_start(void (*f)(void *, wait_result_t), void *me, thread_t *) { gThreads.emplace_back(f, me, 0); return 0; } inline void thread_deallocate(thread_t) {} inline thread_t current_thread() { return 0; } inline void thread_terminate(thread_t) {}
inline void hostNap(IOLock *l, void (*unlock)(IOLock *), void (*lock)(IOLock *)) { unlock(l); std::this_thread::sleep_for(std::chrono::microseconds(100)); lock(l); }
#define IOLockSleepDeadline(l, e, t, how) hostNap(l, hostUnlock, hostLock)
#define IOLockWakeup(l, e, one) ((void)0)
#ifndef NSEC_PER_USEC
#define NSEC_PER_USEC 1000ull
#endif
#define bzero(p, n) memset(p, 0, n)
#define T30_HOST_TEST 1
#pragma push_macro("IOMallocZeroData")
#undef IOMallocZeroData
#define IOMallocZeroData(n) calloc(1, n)      /* kept for good, so not counted */
#define clock_interval_to_deadline(n, unit, to) (*(to) = 0)
namespace t30glue {
static void setUp(bool up);
static void netInput(const uint8_t *p, uint32_t n) { std::lock_guard<std::mutex> g(gNetLock); gFramesIn.emplace_back(p, p + n); }
static void netFlush() {}
static void netLink(bool up) { setUp(up); std::lock_guard<std::mutex> g(gNetLock); gLinks.push_back(up); }
static bool publish(IOService *, const uint8_t *) { gPublished++; return true; }
}
#include "../../Sm8750WifiNet.h"
#include "../../T30WifiMenu.h"
#include "T30WifiGlue.host.inc"
#include "../../T30WifiFront.h"
#undef clock_interval_to_deadline
#pragma pop_macro("IOMallocZeroData")
