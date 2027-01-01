// SPDX-License-Identifier: BSD-2-Clause-Patent
// test.c   virt_compat_fjcvtzs as it is in the kernel source against this Mac's own FJCVTZS
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include "fn.inc"
static uint64_t bad;
static void one(uint64_t d) { uint32_t w; uint64_t f; __asm__("fmov d0, %2\n\t.inst 0x1e7e0000\n\tmov %w0, w0\n\tmrs %1, nzcv" : "=r"(w), "=r"(f) : "r"(d) : "x0", "d0", "cc"); bool z; uint32_t v = virt_compat_fjcvtzs(d, &z); if (v != w || (uint32_t)f != (z ? 0x40000000u : 0)) if (__atomic_fetch_add(&bad, 1, 0) < 10) printf("%016llx: %08x %08llx, ours %08x %d\n", d, w, f, v, z); }
static void *run(void *a) { uint64_t s = 0x9e3779b97f4a7c15ull * ((uint64_t)a + 1); for (long i = 0; i < 60000000; i++) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; uint64_t d = s; if (i & 1) d = (s & 0x800fffffffffffffull) | (uint64_t)(1020 + (s >> 52) % 70) << 52; if ((i & 7) == 3) { double x = (int32_t)s; memcpy(&d, &x, 8); } if ((i & 7) == 5) { double x = (double)(int64_t)(s >> 28) - 34359738368.0; memcpy(&d, &x, 8); } one(d); } return 0; }
int main(void) { double e[] = { 0.0, -0.0, 1, -1, 0.5, -0.5, 2147483647., 2147483648., -2147483648., -2147483649., 4294967296., 4294967295., 2147483647.5, -2147483648.5, 9007199254740992., 1e300, -1e300, 5e-324, 1./0, -1./0, 0./0 }; for (unsigned i = 0; i < sizeof e / 8; i++) { uint64_t d; memcpy(&d, &e[i], 8); one(d); } for (uint64_t x = 0; x < 2048; x++) for (uint64_t k = 0; k < 53; k++) for (int n = 0; n < 2; n++) { uint64_t t = (uint64_t)n << 63 | x << 52; one(t | (k < 52 ? 1ull << k : 0)); one(t | ((1ull << k) - 1)); one(t | (0xfffffffffffffull & ~((1ull << (k > 51 ? 51 : k)) - 1))); }
  pthread_t t[8]; for (uint64_t i = 0; i < 8; i++) pthread_create(&t[i], 0, run, (void *)i); for (int i = 0; i < 8; i++) pthread_join(t[i], 0); printf("%s: 480 million random values, %llu wrong\n", bad ? "FAILED" : "GOOD", bad); return bad != 0; }
