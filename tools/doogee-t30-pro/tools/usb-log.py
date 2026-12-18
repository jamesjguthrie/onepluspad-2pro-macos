#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Save the live log that drivers/T30Usb.cpp sends over USB. usage (macOS): usb-log.py FILE [SECONDS] [PORT]
Waits for the tablet's serial port, shows and saves everything, and waits again when it goes away. Nothing is sent to the tablet.
The memory of the text still holds the end of Android's kernel log: what comes before XNU's first line goes to FILE.before (private)."""
import glob, os, select, sys, termios, time, tty
out, limit = open(sys.argv[1], 'ab', buffering=0), time.time() + float(sys.argv[2] if len(sys.argv) > 2 else 1e9); port = sys.argv[3] if len(sys.argv) > 3 else '/dev/cu.usbmodemT30LOG1'
begin = time.time(); say = lambda t: print(f'[{time.time() - begin:.1f} s] {t}', file=sys.stderr, flush=True); say('waiting for the tablet'); total = 0
MARK = b'Darwin Kernel Version'; held, since = b'', None      # held: text of which it is not known yet whether it is Android's; None: decided
def show(d): out.write(d); sys.stdout.buffer.write(d); sys.stdout.flush()
def decide(force=False):
    global held
    i = held.find(MARK); i = held.rfind(b'\n', 0, i) + 1 if i >= 0 else 0 if force else -1
    if i < 0: return
    if i: open(sys.argv[1] + '.before', 'ab').write(held[:i])
    d, held = held[i:], None; show(d)
while time.time() < limit:
    found = glob.glob(port)
    if not found: time.sleep(.1); continue
    try:
        f = os.open(found[0], os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK); tty.setraw(f, termios.TCSANOW); say(f'connected: {found[0]}')
        while time.time() < limit:
            if not select.select([f], [], [], .5)[0]:
                if held and time.time() - since > 5: decide(True)
                if not os.path.exists(found[0]): break
                continue
            d = os.read(f, 65536)
            if not d: break
            total += len(d)
            if held is None: show(d)
            else:
                since = since or time.time(); held += d; decide(len(held) > 600000 or time.time() - since > 10)
    except OSError as e: say(f'lost: {e.strerror}')
    try: os.close(f)
    except (OSError, NameError): pass
    say(f'{total} bytes so far'); time.sleep(.3)
if held: decide(True)
say(f'end, {total} bytes')
