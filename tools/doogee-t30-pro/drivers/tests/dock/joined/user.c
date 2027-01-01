// SPDX-License-Identifier: BSD-2-Clause-Patent
// user.c   the REAL command() and ask() of userland/t30case/t30case.c, whose system calls go to joined.cpp instead of the kernel. Built with -fexceptions: a killed service leaves by one
#include <stddef.h>
int joined_sysctl(const char *name, void *old, size_t *oldlen, void *neu, size_t newlen);
#include <sys/sysctl.h>
#define sysctlbyname joined_sysctl
#define main t30case_main
#include "t30case.c"
int user_command(const char *text) { return command(NULL, text); }
const char *user_ask(uint64_t seq, uint32_t most, char *to, size_t size) { return ask(seq, most, to, size); }
