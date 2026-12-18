/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Unpack a decmpfs LZBITMAP resource fork. usage: unzbm FORK SIZE OUT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "libzbitmap.h"
int main(int c, char **v) {
  FILE *f = fopen(v[1], "rb"); fseek(f, 0, 2); size_t n = ftell(f); rewind(f);
  uint8_t *b = malloc(n); if (fread(b, 1, n, f) != n) return 1;
  uint64_t size = strtoull(v[2], 0, 0), done = 0; FILE *o = fopen(v[3], "wb");
  uint32_t *t = (uint32_t *)b, blocks = (size + 65535) / 65536; uint8_t out[65536];
  if (t[0] != 4 * (blocks + 1)) { fprintf(stderr, "%s: table %u blocks %u\n", v[1], t[0], blocks); return 2; }
  for (uint32_t i = 0; i < blocks; i++) {
    uint64_t want = size - done < 65536 ? size - done : 65536; uint8_t *s = b + t[i]; size_t l = t[i + 1] - t[i], got = 0;
    if (t[i + 1] > n) return 3;
    if (*s == 0xff) { got = l - 1; if (got != want) return 4; memcpy(out, s + 1, got); }
    else { int e = zbm_decompress(out, want, s, l, &got); if (e || got != want) { fprintf(stderr, "%s: block %u error %d got %zu\n", v[1], i, e, got); return 5; } }
    if (fwrite(out, 1, got, o) != got) return 6;
    done += got;
  }
  return fclose(o);
}
