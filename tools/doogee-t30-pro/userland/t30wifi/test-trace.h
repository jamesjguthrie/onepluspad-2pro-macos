// SPDX-License-Identifier: BSD-2-Clause-Patent
// test-trace.h   only for the test's build of t30wifid.c (-include): writes what makes a file safe on the disk, and each program started, into the file $T30WIFI_TRACE.
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static void traced(const char *what, const char *path)
{
  const char *to = getenv("T30WIFI_TRACE"), *name = strrchr(path, '/'); FILE *f = to ? fopen(to, "ae") : NULL;
  if (f) { fprintf(f, "%s %s\n", what, name ? name + 1 : path); fclose(f); }
}
static int tracedFull(int d, int r) { char p[1024] = "?"; if (r != -1 && !fcntl(d, F_GETPATH, p)) traced("full", p); return r; }
static int tracedRename(const char *a, const char *b) { const int r = rename(a, b); if (!r) traced("rename", b); return r; }
static int tracedSpawn(pid_t *pid, const char *p, const posix_spawn_file_actions_t *a, const posix_spawnattr_t *t, char *const v[], char *const e[]) { traced("spawn", p); return posix_spawn(pid, p, a, t, v, e); }
enum { REAL_FULL = F_FULLFSYNC };
#undef F_FULLFSYNC
#define F_FULLFSYNC REAL_FULL
#define fcntl(D, WHAT, ...) ((WHAT) == REAL_FULL ? tracedFull(D, fcntl(D, REAL_FULL)) : fcntl(D, WHAT, ##__VA_ARGS__))
#define rename tracedRename
#define posix_spawn tracedSpawn
