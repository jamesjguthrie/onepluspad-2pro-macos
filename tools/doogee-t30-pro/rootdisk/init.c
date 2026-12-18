// SPDX-License-Identifier: BSD-2-Clause-Patent
// First program (/sbin/launchd) of the test root disk: static, plain arm64, no libraries. It starts the commands listed in
// /etc/t30-commands (one per line, words separated by single spaces) one after another and reports how each ended.
typedef long word; typedef unsigned long uword;
static word sys(word n, word a, word b, word c, word d, word e, word *second)
{
	register word x0 __asm__("x0") = a; register word x1 __asm__("x1") = b; register word x2 __asm__("x2") = c;
	register word x3 __asm__("x3") = d; register word x4 __asm__("x4") = e; register word x16 __asm__("x16") = n; word failed;
	__asm__ volatile("svc #0x80\n cset %0, cs" : "=r"(failed), "+r"(x0), "+r"(x1) : "r"(x2), "r"(x3), "r"(x4), "r"(x16) : "cc", "memory", "x17");
	if (second) *second = x1;
	return failed ? -x0 : x0;
}
enum { EXIT = 1, FORK = 2, READ = 3, WRITE = 4, OPEN = 5, WAIT4 = 7, EXECVE = 59, DUP2 = 90, SELECT = 93, SYNC = 36 };
static void say(const char *s) { word n = 0; while (s[n]) n++; sys(WRITE, 1, (word)s, n, 0, 0, 0); }
static void number(uword v, int base)
{
	char b[24]; int i = 23; b[i] = 0;
	do b[--i] = "0123456789abcdef"[v % base]; while (v /= base);
	say(b + i);
}
static void rest(word seconds) { word t[2] = { seconds, 0 }; sys(SELECT, 0, 0, 0, 0, (word)t, 0); }
static char text[4096];
void start(void)
{
	char *envp[] = { "PATH=/bin:/usr/bin:/sbin:/usr/sbin", "TERM=dumb", "HOME=/", 0 };
	word fd = sys(OPEN, (word)"/dev/console", 2, 0, 0, 0, 0);
	if (fd < 0) sys(EXIT, -fd, 0, 0, 0, 0, 0);	// XNU then panics and shows the number
	for (int i = 0; i < 3; i++) if (fd != i) sys(DUP2, fd, i, 0, 0, 0, 0);
	say("T30 PRO: first program started\n");
	fd = sys(OPEN, (word)"/etc/t30-commands", 0, 0, 0, 0, 0);
	word n = fd < 0 ? 0 : sys(READ, fd, (word)text, sizeof text - 1, 0, 0, 0);
	for (char *p = text; p < text + n && *p;) {
		char *argv[32]; int argc = 0;
		char *line = p;
		while (*p && *p != '\n') p++;
		*p++ = 0;
		say("T30 PRO: $ "); say(line); say("\n");
		for (char *q = line; *q && argc < 31;) {
			argv[argc++] = q;
			while (*q && *q != ' ') q++;
			if (*q) *q++ = 0;
		}
		argv[argc] = 0;
		if (!argc) continue;
		word child, status = 0, pid = sys(FORK, 0, 0, 0, 0, 0, &child);
		if (pid >= 0 && child) {
			word e = sys(EXECVE, (word)argv[0], (word)argv, (word)envp, 0, 0, 0);
			say("T30 PRO: cannot start it, error "); number(-e, 10); say("\n");
			sys(EXIT, 127, 0, 0, 0, 0, 0);
		}
		if (pid < 0) { say("T30 PRO: fork failed, error "); number(-pid, 10); say("\n"); continue; }
		sys(WAIT4, pid, (word)&status, 0, 0, 0, 0);
		status &= 0xffff;
		if (status & 0x7f) { say("T30 PRO: killed by signal "); number(status & 0x7f, 10); }
		else { say("T30 PRO: finished with code "); number(status >> 8 & 0xff, 10); }
		say("\n");
	}
	say("T30 PRO: all commands done\n");
	for (;;) rest(60);
}
