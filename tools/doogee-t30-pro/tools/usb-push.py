#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Copy a file to the tablet over the USB command line (t30-usb-shell=1). usage (macOS):
  usb-push.py LOCAL REMOTE      REMOTE: a file path on the tablet; it is written in pieces and checked piece by piece (MD5),
                                a piece that arrives wrong is sent again; the whole file's SHA-256 is compared at the end.
The tablet's terminal is put in raw mode for each piece (stty raw -echo), and back with stty sane."""
import hashlib, os, re, select, sys, time, types
# port(), send() and command() from usb-shell.py: only its definitions, not its command-line part
_src = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'usb-shell.py')).read()
us = types.ModuleType('usbshell'); exec(compile(_src[:_src.index('\na = sys.argv[1:]')], 'usb-shell.py', 'exec'), us.__dict__)

PIECE = int(os.environ.get('T30PUSH_PIECE', 1 << 20))

def wait_for(f, pattern, limit):
    got = b''; end = time.time() + limit
    while time.time() < end:
        if not select.select([f], [], [], .2)[0]: continue
        d = os.read(f, 65536)
        if not d: break
        got += d; m = re.search(pattern, got)
        if m: return m, got
    return None, got

def piece(f, data, remote, offset, tries=4):
    want = hashlib.md5(data).hexdigest()
    for t in range(tries):
        mark = f'{os.getpid()}x{int(time.time() * 1000) % 1000000}'
        # the tty goes raw before READY is printed; head reads exactly len(data) bytes, dd puts them at the offset
        cmd = (f"stty raw -echo; printf 'R%s%s\\n' EADY {mark}; head -c {len(data)} > /private/var/tmp/t30push.piece; stty sane; "
               f"printf 'M%s %s\\n' {mark} $(md5 -q /private/var/tmp/t30push.piece)\n")
        us.send(f, b'\x15' + cmd.encode())
        m, _ = wait_for(f, rb'READY' + mark.encode() + rb'\r?\n', 20)
        if not m: sys.exit('no READY from the tablet')
        us.send(f, data)
        m, got = wait_for(f, rb'M' + mark.encode() + rb' ([0-9a-f]{32})', 60 + len(data) / 20000)
        if m and m[1].decode() == want:
            code, out = us.command(f, f"dd if=/private/var/tmp/t30push.piece of='{remote}' bs=65536 seek={offset // 65536} conv=notrunc 2>/dev/null; echo ok", 60)
            if code == 0 and b'ok' in out: return t
            sys.exit(f'dd on the tablet failed: {out!r}')
        # a short piece leaves head waiting: end it, then try again
        us.send(f, b'\x04' * 4); time.sleep(.5); us.send(f, b'\x03'); us.command(f, 'stty sane', 10)
        print(f'\n  piece at {offset} arrived wrong (try {t + 1}), again', file=sys.stderr)
    sys.exit(f'piece at {offset} failed {tries} times')

def main():
    if len(sys.argv) != 3: sys.exit(__doc__)
    local, remote = sys.argv[1], sys.argv[2]
    assert PIECE % 65536 == 0
    blob = open(local, 'rb').read(); f = us.port(); t0 = time.time(); again = 0
    code, out = us.command(f, f"rm -f '{remote}' && : > '{remote}' && echo ok", 20)
    if code != 0: sys.exit(f'cannot create {remote}: {out!r}')
    for off in range(0, len(blob), PIECE):
        again += piece(f, blob[off:off + PIECE], remote, off)
        done = off + len(blob[off:off + PIECE]); s = time.time() - t0
        print(f'\r  {done >> 10} of {len(blob) >> 10} KiB, {done / s / 1024:.0f} KiB/s, {again} sent again', end='', file=sys.stderr)
    print(file=sys.stderr)
    code, out = us.command(f, f"rm -f /private/var/tmp/t30push.piece; shasum -a 256 '{remote}' | cut -c1-64", 300)
    want = hashlib.sha256(blob).hexdigest()
    got = out.decode().strip().split()[-1] if out else ''
    print(f'{remote}: {len(blob)} bytes in {time.time() - t0:.0f} s, SHA-256 {"matches" if got == want else "DIFFERS: " + got}')
    sys.exit(0 if got == want else 1)

main()
