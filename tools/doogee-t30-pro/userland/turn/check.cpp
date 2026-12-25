// SPDX-License-Identifier: MIT
// check: builds the kernel's turn job in memory and has Mesa's decoder print it, to compare with its print of PanVK's own (check.sh). Build machine only.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "T30MaliTurn.h"
extern "C" {
struct pandecode_context;
struct pandecode_context *pandecode_create_context(bool to_stderr);
void pandecode_inject_mmap(struct pandecode_context *, uint64_t, void *, unsigned, const char *);
void pandecode_jc(struct pandecode_context *, uint64_t, uint64_t);
void pandecode_destroy_context(struct pandecode_context *);
}
int main()
{
  auto *job = static_cast<uint32_t *>(aligned_alloc(4096, 4096)), *code = static_cast<uint32_t *>(aligned_alloc(4096, 4096));
  memset(job, 0xee, 4096); memset(code, 0, 4096); memcpy(code, t30turn::kShader, sizeof(t30turn::kShader));
  const t30turn::Params p = {0xef047000, 0xee0a7000, 10240, 6400, 2560, 1600};
  if (!t30turn::fits(p)) return 1;
  t30turn::build(job, 0xee093000, 0xee0a3000, p);
  auto *c = pandecode_create_context(true);
  pandecode_inject_mmap(c, 0xee093000, job, 4096, "job"); pandecode_inject_mmap(c, 0xee0a3000, code, 4096, "code");
  pandecode_jc(c, 0xee093000, 0x90930000);
  pandecode_destroy_context(c);
  return 0;
}
