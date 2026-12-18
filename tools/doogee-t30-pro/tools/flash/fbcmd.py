#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Send commands to the bootloader's fastboot that write nothing, e.g. getvar:product, getvar:current-slot, reboot.
# usage: fbcmd.py [-w SECONDS] COMMAND...   waits up to SECONDS (default 60) for fastboot to appear; exit 0 if all answered OKAY
import sys, time, usb.core, usb.util, usb.backend.libusb1 as l1
a = sys.argv[1:]; wait = 60
if a[:1] == ['-w']: wait = float(a[1]); a = a[2:]
if not a or any(c.split(':')[0] not in ('getvar', 'reboot', 'reboot-bootloader') for c in a): sys.exit(open(__file__).read().split('\n')[2])
be = l1.get_backend(find_library=lambda n: '/opt/homebrew/lib/libusb-1.0.dylib')
def find():
    for d in usb.core.find(find_all=True, backend=be, idVendor=0x0e8d, idProduct=0x201c):
        try:
            for c in d:
                for i in c:
                    if (i.bInterfaceClass, i.bInterfaceSubClass, i.bInterfaceProtocol) == (0xff, 0x42, 3): return d, i
        except usb.core.USBError: pass
t = time.time(); h = None
while time.time() - t < wait and not h: h = find(); time.sleep(.2)
if not h: sys.exit(f'no fastboot after {wait:.0f} s')
print(f'fastboot after {time.time() - t:.1f} s', flush=True)
d, i = h; o = next(e for e in i if not e.bEndpointAddress & 0x80).bEndpointAddress; n = next(e for e in i if e.bEndpointAddress & 0x80).bEndpointAddress
usb.util.claim_interface(d, i.bInterfaceNumber); ok = True
for c in a:
    print('>', c, flush=True); d.write(o, c.encode(), 5000)
    while True:
        x = bytes(d.read(n, 512, 15000)).decode('latin1'); print('<', x.strip(), flush=True)
        if x[:4] != 'INFO': break
    ok = ok and x.startswith('OKAY')
sys.exit(0 if ok else 1)
