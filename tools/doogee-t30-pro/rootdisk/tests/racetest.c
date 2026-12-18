// SPDX-License-Identifier: BSD-2-Clause-Patent
// Several threads, then several processes, run the same code for the first time at once. On a CPU without pointer authentication most of its
// instructions trap and are rewritten by the kernel (arm64e-compat), so the threads keep meeting in the middle of a rewriting.
// Every block also counts, so that an instruction run twice, skipped or run half written shows up in the sum.
//   clang -arch arm64e -O1 -o racetest racetest.c; codesign -f -s - racetest     (passes on a Mac too, where nothing traps)
#include <pthread.h>
#include <ptrauth.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
// Each round has its own code: a page is rewritten only once per boot, so code that has run once tests nothing the second time.
#ifndef ROUNDS
#define ROUNDS 1
#define BLOCKS 4000
#else
#define BLOCKS 1000
#endif
#define STR2(x) #x
#define STR(x) STR2(x)
// uint64_t NAME(uint64_t data[]): x10 = signed data pointer, x11 = sum. One block adds 1 (call + retab) + 1 (braaz) + 1 (blraaz) + data[0] (ldraa) + data[0] (ldapr) + data[200] (ldraa, emulated: too far for ldur)
#define BURST(NAME) __asm__(".text\n.p2align 14\n.space 65536\n_" NAME ":\npacibsp\nstp x29, x30, [sp, #-16]!\nmov x11, #0\nmov x12, x0\nmov x10, x0\npacdza x10\n" \
	".rept " STR(BLOCKS) "\n" \
	"pacia x0, x1\nxpaci x0\n" \
	"bl 1f\nb 2f\n1: pacibsp\nadd x11, x11, #1\nretab\n2:\n" \
	"adr x9, 3f\npaciza x9\nbraaz x9\n.long 0\n3: add x11, x11, #1\n" \
	"adr x9, 4f\npaciza x9\nblraaz x9\nb 5f\n4: add x11, x11, #1\nret\n5:\n" \
	"ldraa x9, [x10]\nadd x11, x11, x9\nldapr x9, [x12]\nadd x11, x11, x9\nldraa x9, [x10, #1600]\nadd x11, x11, x9\n" \
	".endr\nmov x0, x11\nldp x29, x30, [sp], #16\nretab\n")
// All rounds have the same size, so round N starts N * (distance of the first two) further on.
#define PAIR(N) BURST("burst_threads" #N); BURST("burst_processes" #N);
PAIR(0) PAIR(1)
#if ROUNDS > 1
PAIR(2) PAIR(3) PAIR(4) PAIR(5) PAIR(6) PAIR(7) PAIR(8) PAIR(9) PAIR(10) PAIR(11) PAIR(12) PAIR(13) PAIR(14) PAIR(15) PAIR(16) PAIR(17) PAIR(18) PAIR(19)
extern uint64_t burst_threads19(uint64_t *);
#endif
typedef uint64_t burst_t(uint64_t *);
extern burst_t burst_threads0, burst_processes0, burst_threads1;
static uint64_t data[256] = { [0] = 10, [200] = 1000 };
static const uint64_t want = BLOCKS * (3 + 10 + 10 + 1000ull);
static _Atomic int ready; static int threads; static uint64_t sum[8]; static uint64_t (*volatile burst)(uint64_t *);
static void *run(void *a) { ready++; while (ready < threads) usleep(50); sum[(long)a] = burst(data); return 0; }
static int together(int n, uint64_t (*f)(uint64_t *)) {
	pthread_t t[8]; int good = 0; threads = n; ready = 0; burst = f;
	for (long i = 0; i < n; i++) pthread_create(&t[i], 0, run, (void *)i);
	for (int i = 0; i < n; i++) { pthread_join(t[i], 0); if (sum[i] == want) good++; else dprintf(1, "T30 RACETEST: sum %llu instead of %llu\n", sum[i], want); }
	return good;
}
// Which CPUs do threads really run on? The number above is only what the system reports.
static _Atomic unsigned used;
static void *spin(void *a) { for (time_t end = time(0) + 3; time(0) < end;) for (int i = 0; i < 1000; i++) { size_t c = 0; if (pthread_cpu_number_np(&c) == 0 && c < 32) used |= 1u << c; } return 0; }
int main(void) {
	dprintf(1, "T30 RACETEST: begin, %ld CPUs\n", sysconf(_SC_NPROCESSORS_ONLN));
	uintptr_t t0 = (uintptr_t)ptrauth_strip((void *)burst_threads0, ptrauth_key_function_pointer), p0 = (uintptr_t)ptrauth_strip((void *)burst_processes0, ptrauth_key_function_pointer);
	uintptr_t step = (uintptr_t)ptrauth_strip((void *)burst_threads1, ptrauth_key_function_pointer) - t0;
	int good = 0, processes = 0;
	for (int r = 0; r < ROUNDS; r++) {
		burst_t *ft = (burst_t *)ptrauth_sign_unauthenticated((void *)(t0 + r * step), ptrauth_key_function_pointer, 0), *fp = (burst_t *)ptrauth_sign_unauthenticated((void *)(p0 + r * step), ptrauth_key_function_pointer, 0);
		int go[2]; char c; good += together(8, ft); pipe(go);
		for (int i = 0; i < 6; i++) if (fork() == 0) { close(go[1]); read(go[0], &c, 1); _exit(together(2, fp) == 2 ? 0 : 1); }
		close(go[0]); usleep(ROUNDS > 1 ? 300000 : 1000000); close(go[1]);      // all start at the end of the pipe
		for (int i = 0, s; i < 6; i++) if (wait(&s) > 0) { if (s == 0) processes++; else dprintf(1, "T30 RACETEST: round %d: process status %#x\n", r + 1, s); }
		if (ROUNDS > 1 && (r + 1) % 5 == 0) dprintf(1, "T30 RACETEST: round %d of %d: %d threads, %d processes right\n", r + 1, ROUNDS, good, processes);
	}
	dprintf(1, "T30 RACETEST: %d of %d threads right\n", good, 8 * ROUNDS);
	dprintf(1, "T30 RACETEST: %d of %d processes right\n", processes, 6 * ROUNDS);
	pthread_t t[16]; for (int i = 0; i < 16; i++) pthread_create(&t[i], 0, spin, 0);
	for (int i = 0; i < 16; i++) pthread_join(t[i], 0);
	dprintf(1, "T30 RACETEST: threads ran on %d CPUs (mask %#x)\n", __builtin_popcount(used), used);
	dprintf(1, "T30 RACETEST: %s\n", good == 8 * ROUNDS && processes == 6 * ROUNDS ? "PASSED" : "FAILED");
	return !(good == 8 * ROUNDS && processes == 6 * ROUNDS);
}
