// SPDX-License-Identifier: BSD-2-Clause-Patent
// Makes the kernel ask the task-access server (Apple's taskgated): a program that is not root asks for the task port of another process.
// Root is never checked, and a process that changed its user is refused before the question, so both sides are started again as the user.
//   clang -arch arm64 -mmacosx-version-min=11.0 -o tasktest tasktest.c; codesign -f -s - [--entitlements FILE] tasktest
// usage: tasktest [TARGET_PROGRAM]   (another copy of this program, default itself). As root: both sides run as user 501; as a user: as that user
// AMFI decides first: in the guest these programs are platform programs, so only a declared debugger (com.apple.security.cs.debugger) gets as far as taskgated
#include <mach/mach.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
static pid_t start(const char *me, uid_t uid, const char *role, const char *arg) {
    pid_t p = fork();
    if (p) return p;
    if (getuid() == 0 && (setgid(20) || setuid(uid))) { perror("setuid"); _exit(99); }
    execl(me, me, role, arg, NULL); perror("exec"); _exit(98);
}
int main(int n, char **v) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (n > 2 && !strcmp(v[1], "target")) { sleep(120); return 0; }
    if (n > 2 && !strcmp(v[1], "ask")) {
        mach_port_t t = MACH_PORT_NULL; int pid = atoi(v[2]); pid_t seen = 0;
        kern_return_t k = task_for_pid(mach_task_self(), pid, &t);
        if (k == KERN_SUCCESS) pid_for_task(t, &seen);
        printf("T30 TASKTEST: uid %d asks for pid %d: %d (%s), port for pid %d\n", getuid(), pid, k, mach_error_string(k), seen);
        return k == KERN_SUCCESS && seen == pid ? 0 : 1;
    }
    uid_t uid = 501; int s = 0; const char *other = n > 1 ? v[1] : v[0];
    printf("T30 TASKTEST: begin %s -> %s\n", strrchr(v[0], '/') ? strrchr(v[0], '/') + 1 : v[0], strrchr(other, '/') ? strrchr(other, '/') + 1 : other);
    pid_t target = start(other, uid, "target", "-"); sleep(2);
    char a[16]; snprintf(a, sizeof a, "%d", target);
    pid_t ask = start(v[0], uid, "ask", a); waitpid(ask, &s, 0);
    if (WIFEXITED(s)) printf("T30 TASKTEST: end, exit %d\n", WEXITSTATUS(s)); else printf("T30 TASKTEST: end, signal %d\n", WTERMSIG(s));
    kill(target, SIGKILL); waitpid(target, &s, 0); return 0;
}
