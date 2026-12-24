#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The tablet's command line over USB (t30-usb-shell=1). usage (macOS):
  usb-shell.py                    a terminal; leave it with Ctrl-] (the shell on the tablet goes on)
  usb-shell.py [-t SECONDS] CMD   run one command, print what it writes, end with its exit code (124: no answer in time)
Only one program at a time may use the port."""
import fcntl, os, re, select, sys, termios, time, tty
PORT = os.environ.get('T30SHELL', '/dev/cu.usbmodemT30LOG3')
def port():
    if not os.path.exists(PORT): sys.exit(f'{PORT} is not there: is macOS running on the tablet?')
    f = os.open(PORT, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK); tty.setraw(f, termios.TCSANOW)
    try: fcntl.ioctl(f, termios.TIOCEXCL)
    except OSError: pass
    return f
def send(f, b):
    while b:
        select.select([], [f], []); b = b[os.write(f, b[:256]):]
def command(f, text, limit):
    mark = f'{os.getpid()}x{int(time.time() * 1000) % 1000000}'
    # the marks are typed in two halves, so that the echo of the line is not taken for them
    send(f, b'\x15' + f"printf '\\n%s%s\\n' B {mark}; {{ {text}\n}}; printf '\\n%s%s %d\\n' E {mark} $?\n".encode()); got = b''; end = time.time() + limit
    while time.time() < end:
        if not select.select([f], [], [], .2)[0]: continue
        d = os.read(f, 65536)
        if not d: break
        got += d; m = re.search(rb'\nE' + mark.encode() + rb' (\d+)\r?\n', got)
        if m:
            b = got.find(b'\nB' + mark.encode()); out = got[got.index(b'\n', b + 1) + 1:m.start()]
            return int(m[1]), re.sub(rb'^(> )+', b'', re.sub(rb'\r+\n', b'\n', out).rstrip(b'\r'))   # the tty may send \r twice when its queue is full
    return 124, got
def terminal(f):
    print('connected, leave with Ctrl-]\r'); old = termios.tcgetattr(0); size = os.get_terminal_size()
    try:
        tty.setraw(0); send(f, f'\x15stty rows {size.lines} cols {size.columns}; clear\n'.encode())
        while True:
            for s in select.select([0, f], [], [])[0]:
                d = os.read(s, 4096)
                if not d or s == 0 and b'\x1d' in d: return
                if s == 0: send(f, d)
                else: os.write(1, d)
    except OSError: pass
    finally: termios.tcsetattr(0, termios.TCSADRAIN, old); print('\nclosed')
a = sys.argv[1:]; limit = 30
if a[:1] == ['-t']: limit = float(a[1]); a = a[2:]
f = port()
if a:
    # The terminal keeps only 1 KB of typed text while a command runs. More than that blocks the port for good, Ctrl-C too: ask first whether the last command has ended.
    if len(' '.join(a)) > 500 and command(f, ':', 5)[0] == 124: sys.exit('the tablet is still busy with an earlier command: nothing sent')
    code, out = command(f, ' '.join(a), limit); sys.stdout.buffer.write(out + (b'' if out.endswith(b'\n') or not out else b'\n')); sys.exit(code)
terminal(f)
