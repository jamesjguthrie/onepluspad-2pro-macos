// SPDX-License-Identifier: BSD-2-Clause-Patent
// Reads the tablet's lk_b and boot_b through the disk that drivers/T30Ufs.cpp publishes, alone and with 8 threads, and checks that nothing can be
// written. Only opens the disk for writing to see that this is refused; never calls write().   usage: ufstest SHA256_OF_LK_B SHA256_OF_BOOT_B (starts)
//   clang -arch arm64e -O2 -o ufstest ufstest.c; codesign -f -s - ufstest
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/disk.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

// SHA-256 of its own, so that the test needs no further library
static const uint32_t K[64] = {
  0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
  0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
  0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
  0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
#define R(x, n) ((x) >> (n) | (x) << (32 - (n)))
static void mix(uint32_t h[8], const uint8_t *p)
{
  uint32_t w[64], s[8];
  for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4*i] << 24 | p[4*i+1] << 16 | p[4*i+2] << 8 | p[4*i+3];
  for (int i = 16; i < 64; i++) w[i] = w[i-16] + w[i-7] + (R(w[i-15], 7) ^ R(w[i-15], 18) ^ w[i-15] >> 3) + (R(w[i-2], 17) ^ R(w[i-2], 19) ^ w[i-2] >> 10);
  for (int i = 0; i < 8; i++) s[i] = h[i];
  for (int i = 0; i < 64; i++) {
    uint32_t a = s[7] + (R(s[4], 6) ^ R(s[4], 11) ^ R(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + K[i] + w[i];
    uint32_t b = (R(s[0], 2) ^ R(s[0], 13) ^ R(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
    for (int k = 7; k > 0; k--) s[k] = s[k-1];
    s[4] += a; s[0] = a + b;
  }
  for (int i = 0; i < 8; i++) h[i] += s[i];
}

static char name[64];
struct job { int part; size_t step; int ok; char got[17]; double mbs, readmbs; const char *want; };
static void *reader(void *x)
{
  struct job *j = x; char path[80]; struct timespec a, b;
  uint32_t h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
  snprintf(path, sizeof path, "%ss%d", name, j->part);
  int fd = open(path, O_RDONLY); uint8_t *m = valloc(j->step); uint64_t n = 0, ns = 0; ssize_t k = 0;
  if (fd < 0 || !m) { printf("UFSDISK: %s: %s\n", path, strerror(errno)); return 0; }
  clock_gettime(CLOCK_MONOTONIC, &a);
  for (;;) {
    uint64_t from = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW); k = read(fd, m, j->step); ns += clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - from;
    if (k <= 0) break;
    for (ssize_t i = 0; i + 64 <= k; i += 64) mix(h, m + i); n += (uint64_t)k;
  }
  if (k < 0) printf("UFSDISK: read of %s: %s\n", path, strerror(errno));
  clock_gettime(CLOCK_MONOTONIC, &b); close(fd); free(m);
  uint8_t last[64] = {0x80}; for (int i = 0; i < 8; i++) last[63 - i] = (uint8_t)(n * 8 >> 8 * i);
  mix(h, last);
  snprintf(j->got, sizeof j->got, "%08x%08x", h[0], h[1]);
  j->ok = k == 0 && !strcmp(j->got, j->want); j->mbs = (double)n / 1e6 / ((double)(b.tv_sec - a.tv_sec) + (double)(b.tv_nsec - a.tv_nsec) / 1e9);
  j->readmbs = ns ? (double)n * 1e3 / (double)ns : 0;
  return 0;
}

int main(int argc, char **argv)
{
  if (argc != 3) return 2;
  setvbuf(stdout, 0, _IOLBF, 0);
  uint64_t blocks = 0; uint32_t size = 0, writable = 1; int fd = -1;
  for (int t = 0; t < 60 && fd < 0; t++) {
    for (int d = 0; d < 10 && fd < 0; d++) {        // the disk whose 51st partition (lk_b) has 1024 blocks of 4 KiB
      char path[80]; snprintf(name, sizeof name, "/dev/rdisk%d", d); snprintf(path, sizeof path, "%ss51", name);
      if ((fd = open(path, O_RDONLY)) < 0) continue;
      if (ioctl(fd, DKIOCGETBLOCKCOUNT, &blocks) || ioctl(fd, DKIOCGETBLOCKSIZE, &size) || blocks != 1024 || size != 4096) { close(fd); fd = -1; }
    }
    if (fd < 0) sleep(1);
  }
  if (fd < 0) { printf("UFSDISK: FAILED, no disk\n"); return 1; }
  ioctl(fd, DKIOCISWRITABLE, &writable); close(fd);
  int good = !writable, refused = 0;
  const char *ends[3] = {"", "s51", "s52"};
  for (int i = 0; i < 3; i++) {
    char path[80]; snprintf(path, sizeof path, "%s%s", name, ends[i]);
    int w = open(path, O_RDWR); if (w < 0) refused++; else close(w);
  }
  printf("UFSDISK: %s found, writable: %s, opening for writing refused %d of 3 times\n", name, writable ? "YES" : "no", refused);
  good &= refused == 3;
  struct job one[2] = {{51, 1 << 20, .want = argv[1]}, {52, 1 << 20, .want = argv[2]}}, many[8]; pthread_t t[8];
  for (int i = 0; i < 2; i++) { reader(&one[i]); good &= one[i].ok; printf("UFSDISK: partition %d: %s %s, reading %.0f MB/s, with checksum %.0f MB/s\n", one[i].part, one[i].got, one[i].ok ? "RIGHT" : "WRONG", one[i].readmbs, one[i].mbs); }
  int right = 0;
  for (int i = 0; i < 8; i++) { many[i] = (struct job){i & 1 ? 52 : 51, (size_t)4096 << i, .want = argv[1 + (i & 1)]}; if (pthread_create(&t[i], 0, reader, &many[i])) return 1; }
  for (int i = 0; i < 8; i++) { pthread_join(t[i], 0); right += many[i].ok; }
  printf("UFSDISK: at the same time: %d of 8 right\n", right);
  printf("UFSDISK: %s\n", good && right == 8 ? "PASSED" : "FAILED");
  return 0;
}
