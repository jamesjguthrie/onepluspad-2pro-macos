// SPDX-License-Identifier: BSD-2-Clause-Patent
// A shell on the tablet for the Mac, over drivers/T30Usb.cpp's /dev/t30usb (boot argument t30-usb-shell=1): root, no password, for whoever holds the cable.
// The shell runs on a pseudo-terminal and goes on when the Mac closes the port. After it exits a new one starts. Started by org.t30.shell.plist.
// After the OnePlus project's userland/usb-shell/sm8750-usb-shell.c, Copyright (c) 2026 Leo Zhang: select() instead of poll(), and only the terminal's
// side non-blocking, so that the two directions can not wait for each other.
//   clang -arch arm64e -O2 -Wall -Wextra -o t30-shell t30-shell.c; codesign -f -s - t30-shell
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <unistd.h>
#include <util.h>

static int again(ssize_t n) { return n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK); }

int main(int argc, char **argv)
{
  const char *device = argc > 1 ? argv[1] : "/dev/t30usb";
  signal(SIGPIPE, SIG_IGN);
  for (int tries = 0;; sleep(1)) {
    const int usb = open(device, O_RDWR | O_NOCTTY);
    if (usb < 0) { if (++tries > 30) { fprintf(stderr, "T30 SHELL: no %s, stopped\n", device); return 0; } continue; }      // started without t30-usb-shell=1
    fprintf(stderr, "T30 SHELL: ready\n");
    for (int usbGone = 0; !usbGone;) {
      struct winsize size = {.ws_row = 40, .ws_col = 120};
      int term = -1;
      const pid_t pid = forkpty(&term, NULL, NULL, &size);
      if (pid < 0) { fprintf(stderr, "T30 SHELL: no terminal: %s\n", strerror(errno)); break; }
      if (!pid) {
        setenv("TERM", "xterm-256color", 1); setenv("HOME", "/var/root", 1); setenv("PATH", "/usr/bin:/bin:/usr/sbin:/sbin:/usr/local/t30", 1); setenv("PS1", "T30 \\w \\$ ", 1);
        if (chdir("/var/root")) {}
        execl("/bin/bash", "-bash", "--noprofile", (char *)NULL);
        _exit(127);
      }
      fcntl(term, F_SETFL, fcntl(term, F_GETFL) | O_NONBLOCK);
      char in[4096], out[4096];
      size_t inAt = 0, inEnd = 0, outAt = 0, outEnd = (size_t)snprintf(out, sizeof(out), "\r\nT30 Pro, macOS on the tablet. \"exit\" starts a new shell.\r\n");
      for (int ended = 0; !usbGone && (!ended || outAt < outEnd);) {
        fd_set r, w; FD_ZERO(&r); FD_ZERO(&w);
        if (!ended && inAt == inEnd) FD_SET(usb, &r);
        if (!ended && outAt == outEnd) FD_SET(term, &r);
        if (!ended && inAt < inEnd) FD_SET(term, &w);
        if (outAt < outEnd) FD_SET(usb, &w);
        if (select((usb > term ? usb : term) + 1, &r, &w, NULL, NULL) < 0) { if (errno == EINTR) continue; usbGone = 1; break; }
        ssize_t n;
        if (FD_ISSET(usb, &w)) { n = write(usb, out + outAt, outEnd - outAt); if (n > 0) outAt += (size_t)n; else if (!again(n)) usbGone = 1; }
        if (FD_ISSET(term, &r)) { n = read(term, out, sizeof(out)); if (n > 0) { outAt = 0; outEnd = (size_t)n; } else if (!again(n)) ended = 1; }
        if (FD_ISSET(usb, &r)) { n = read(usb, in, sizeof(in)); if (n > 0) { inAt = 0; inEnd = (size_t)n; } else if (!again(n)) usbGone = 1; }
        if (FD_ISSET(term, &w)) { n = write(term, in + inAt, inEnd - inAt); if (n > 0) inAt += (size_t)n; else if (!again(n)) ended = 1; }
      }
      close(term); kill(pid, SIGHUP); waitpid(pid, NULL, 0);
    }
    close(usb);
  }
}
