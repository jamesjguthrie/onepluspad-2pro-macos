// SPDX-License-Identifier: BSD-2-Clause-Patent
// frint.c [LOG2]   vec.inc (the kernel's emulation) against the instructions themselves: on this Mac the processor's own, on the tablet the kernel's traps
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include "vec.inc"
typedef __uint128_t Q;
typedef void (*F)(Q *q, uint64_t *s);   // s: fpcr, fpsr, nzcv, x9
#define V(I) static void v_##I(Q *q, uint64_t *s) { __asm__ volatile("ldp q0, q1, [%0]\n ldp q2, q3, [%0, #32]\n ldr q31, [%0, #496]\n mrs x10, fpcr\n ldp x11, x12, [%1]\n ldp x13, x9, [%1, #16]\n msr fpcr, x11\n msr fpsr, x12\n msr nzcv, x13\n .inst 0x" #I "\n mrs x13, nzcv\n mrs x12, fpsr\n msr fpcr, x10\n stp x12, x13, [%1, #8]\n stp q0, q1, [%0]\n stp q2, q3, [%0, #32]\n str q31, [%0, #496]\n" :: "r"(q), "r"(s) : "x9", "x10", "x11", "x12", "x13", "v0", "v1", "v2", "v3", "v31", "cc", "memory"); }
#define ALL(X) X(ce220c20) X(ce210000) X(ce237fe3) X(ce820020) X(ce820420) X(ce82fc20) X(ce9f8021) X(ce628c20) X(ce608c00) X(ce7f8c22) \
 X(1e284020) X(1e28c020) X(1e294020) X(1e29c020) X(1e684020) X(1e68c020) X(1e694020) X(1e69c020) X(1e68401f) X(1e694000) \
 X(0e21e820) X(4e21e820) X(4e61e820) X(2e21e820) X(6e21e820) X(6e61e820) X(0e21f820) X(4e21f820) X(4e61f820) X(2e21f820) X(6e21f820) X(6e61f820) X(4e61e800) \
 X(ba00052f) X(ba018521) X(ba1f8528) X(ba0a0526) X(3a00092d) X(3a00492d)
ALL(V)
#define T(I) { 0x##I, v_##I },
static const struct { uint32_t i; F f; } t[] = { ALL(T) };
enum { NT = sizeof t / sizeof *t };
static uint64_t bad, done; static long rounds;
static uint64_t val(uint64_t *r) { uint64_t s = *r; s ^= s << 13; s ^= s >> 7; s ^= s << 17; *r = s; uint64_t k = (s >> 40) & 15, a = s * 0x9e3779b97f4a7c15ull; double x; float f[2];
	static const double e[] = { 0., -0., .5, -.5, 1.5, 2.5, 2147483647., 2147483648., -2147483648., -2147483649., 2147483647.5, -2147483648.5, 9223372036854775808., -9223372036854775808., 9223372036854774784., 1e300, 5e-324, 1. / 0, -1. / 0, 0. / 0, 1e-310, 2147483646.5, .49999999999999994, 4503599627370497.5 };
	switch (k) { case 0: case 1: case 2: return a; case 3: x = e[a % 24]; memcpy(&a, &x, 8); return a; case 4: f[0] = e[a % 24]; f[1] = -e[(a >> 32) % 24]; memcpy(&a, f, 8); return a;
	case 5: x = (int32_t)a; memcpy(&a, &x, 8); return a; case 6: x = (int64_t)a; memcpy(&a, &x, 8); return a; case 7: x = (int32_t)a / 2.; memcpy(&a, &x, 8); return a; case 8: f[0] = (int32_t)a / 2.f; f[1] = (int64_t)a; memcpy(&a, f, 8); return a;
	case 9: case 10: return (a & 0x807fffff807fffffull) | (120 + (s >> 8) % 70) << 23 | (120 + (s >> 20) % 70) << 55; case 11: return a & 0x807fffff807fffffull; case 12: return a & 0x800fffffffffffffull;
	default: return (a & 0x800fffffffffffffull) | (1015 + (s >> 8) % 75) << 52; } }
static void *run(void *a) { uint64_t r = 0x9e3779b97f4a7c15ull * ((uint64_t)a + 1), n = 0, b = 0; Q q[32] = { 0 }, p[32]; for (long k = 0; k < rounds; k++) for (int j = 0; j < NT; j++) {
	for (int i = 0; i < 5; i++) { int w = i == 4 ? 31 : i; uint64_t lo = val(&r); q[w] = (Q)val(&r) << 64 | lo; } memcpy(p, q, sizeof q); uint64_t c = val(&r), s[4] = { (c >> 5 & 7) << 22, 0, (c >> 9 & 15) << 28, val(&r) }, o[4]; memcpy(o, s, sizeof s);
	t[j].f(q, s); uint32_t sr = 0, fl = (uint32_t)o[2]; uint64_t x = o[3]; bool ok = virt_compat_vector(t[j].i, p, (uint32_t)o[0], &sr) || virt_compat_flags(t[j].i, x, &fl); n++;
	if (!ok || memcmp(p, q, sizeof q) || sr != (uint32_t)s[1] || fl != (uint32_t)s[2]) { b++; if (__atomic_fetch_add(&bad, 1, 0) < 12) printf("VTEST: %08x fpcr %llx: %016llx%016llx fpsr %llx nzcv %llx, ours %016llx%016llx %x %x; q1 %016llx%016llx\n", t[j].i, o[0], (uint64_t)(q[t[j].i & 31] >> 64), (uint64_t)q[t[j].i & 31], s[1], s[2], (uint64_t)(p[t[j].i & 31] >> 64), (uint64_t)p[t[j].i & 31], sr, fl, (uint64_t)(p[1] >> 64), (uint64_t)p[1]); }
	} __atomic_fetch_add(&done, n, 0); return 0; }
int main(int c, char **v) { rounds = 1l << (c > 1 ? atoi(v[1]) : 20); struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a); pthread_t h[4]; for (uint64_t i = 0; i < 4; i++) pthread_create(&h[i], 0, run, (void *)i); for (int i = 0; i < 4; i++) pthread_join(h[i], 0); clock_gettime(CLOCK_MONOTONIC, &b);
	double s = b.tv_sec - a.tv_sec + (b.tv_nsec - a.tv_nsec) / 1e9; printf("VTEST: %s, %d instructions, %llu results, %llu wrong, %.2f us each, %.1f s\n", bad ? "FAILED" : "PASSED", NT, done, bad, s * 1e6 / (done / 4.), s); return bad != 0; }
