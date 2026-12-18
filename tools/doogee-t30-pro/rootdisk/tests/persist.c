// SPDX-License-Identifier: BSD-2-Clause-Patent
// Are files still there after a restart or a power cut? At each start: checks every file of the starts before, then saves 40 more, one after the
// other, each one safely (F_FULLFSYNC) before the next begins. tools/ufs-powercut.py checks the same files in disks cut off at any moment.
//   clang -arch arm64e -O2 -o persist persist.c; codesign -f -s - persist
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#define DIR_ "/private/var/db/t30persist"
enum { MAX_SIZE = 300000, PER_START = 40 };
static uint8_t want[MAX_SIZE], got[MAX_SIZE + 1];

static size_t make(unsigned k)       // also in ufs-powercut.py
{
  const size_t size = 4096 + k * 7919u % 50 * 5003;
  uint32_t v = k * 2654435761u | 1;
  for (size_t i = 0; i + 4 <= MAX_SIZE; i += 4) { v ^= v << 13; v ^= v >> 17; v ^= v << 5; memcpy(want + i, &v, 4); }
  memcpy(want, "T30PERSIST", 10); memset(want + 10, 0, 6); memcpy(want + 12, &k, 4);
  return size;
}
static int fail(const char *what, unsigned k) { printf("PERSIST: %s %u: %s\nPERSIST: FAILED\n", what, k, strerror(errno)); return 1; }

int main(void)
{
  char path[96], part[96];
  setvbuf(stdout, 0, _IOLBF, 0);
  mkdir(DIR_, 0755);
  int dir = open(DIR_, O_RDONLY); if (dir < 0) return fail("folder", 0);
  unsigned n = 0, wrong = 0;
  for (;; n++) {
    snprintf(path, sizeof path, DIR_ "/f.%05u", n);
    int f = open(path, O_RDONLY); if (f < 0) break;
    const size_t size = make(n); ssize_t have = 0, r;
    while (have <= MAX_SIZE && (r = read(f, got + have, (size_t)(MAX_SIZE + 1 - have))) > 0) have += r;
    close(f);
    if ((size_t)have != size || memcmp(want, got, size)) { printf("PERSIST: file %u WRONG (%zd bytes of %zu)\n", n, have, size); wrong++; }
  }
  unsigned files = 0; DIR *d = opendir(DIR_); struct dirent *e; while (d && (e = readdir(d))) files += !strncmp(e->d_name, "f.", 2); if (d) closedir(d);
  printf("PERSIST: %u files of earlier starts, %u wrong, %u after a gap\n", n, wrong, files - n);
  if (files != n) wrong++;
  snprintf(part, sizeof part, DIR_ "/part");
  for (unsigned k = n; k < n + PER_START; k++) {
    const size_t size = make(k); size_t at = 0;
    int f = open(part, O_WRONLY | O_CREAT | O_TRUNC, 0644); if (f < 0) return fail("new file", k);
    while (at < size) { const ssize_t w = write(f, want + at, size - at < 65536 ? size - at : 65536); if (w <= 0) return fail("write", k); at += (size_t)w; }
    if (fcntl(f, F_FULLFSYNC)) return fail("save", k);
    close(f); snprintf(path, sizeof path, DIR_ "/f.%05u", k);
    if (rename(part, path)) return fail("rename", k);
    if (fcntl(dir, F_FULLFSYNC)) return fail("save folder", k);
  }
  printf("PERSIST: %u more files saved, now %u\nPERSIST: %s\n", PER_START, n + PER_START, wrong ? "FAILED" : "PASSED");
  return 0;
}
