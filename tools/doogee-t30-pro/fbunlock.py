#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Ask the T30 Pro bootloader to unlock. ERASES ALL DATA if it succeeds.
Needs --yes-erase-everything, and a volume button press on the tablet within 5 s.
Start with the tablet in bootloader fastboot. Never clears endpoint halts (see docs/doogee-t30-pro/SURVEY.md)."""
import sys,time,re,usb.core,usb.util,usb.backend.libusb1 as l1
if sys.argv[1:]!=['--yes-erase-everything']: sys.exit(__doc__)
be=l1.get_backend(find_library=lambda n:'/opt/homebrew/lib/libusb-1.0.dylib')
t0=time.time()
def log(*a): print(f"[{time.time()-t0:6.2f}]",*a,flush=True)
def find():
    for d in usb.core.find(find_all=True,backend=be,idVendor=0x0e8d,idProduct=0x201c):
        try:
            for c in d:
                for i in c:
                    if (i.bInterfaceClass,i.bInterfaceSubClass,i.bInterfaceProtocol)==(0xff,0x42,3): return d,i
        except usb.core.USBError: pass
hit=None
while time.time()-t0<60 and not hit: hit=find(); time.sleep(0.1)
if not hit: sys.exit("no tablet in bootloader fastboot")
d,i=hit
out=next(e for e in i if not e.bEndpointAddress&0x80); inn=next(e for e in i if e.bEndpointAddress&0x80)
usb.util.claim_interface(d,i.bInterfaceNumber)
def cmd(c,t=8000):
    log(">",c); d.write(out.bEndpointAddress,c.encode(),5000); info=[]
    while True:
        r=bytes(d.read(inn.bEndpointAddress,512,t)).decode('latin1'); log("<",r)
        if r[:4] in('OKAY','FAIL'): return r[:4]=='OKAY',r[4:],info
        info.append(r[4:])
if cmd("getvar:product")[1].strip()!='tb8781p1_64': sys.exit("unexpected device, stopping")
if cmd("getvar:unlocked")[1].strip()!='no': sys.exit("not reported as locked, stopping")
ok,msg,info=cmd("flashing get_unlock_ability")
if not ok or 'true' not in ' '.join(info+[msg]): sys.exit("bootloader does not confirm unlocking is allowed, stopping")
print("\n*** PRESS A VOLUME BUTTON ON THE TABLET NOW (5 seconds) ***\n",flush=True)
cmd("flashing unlock",120000)
time.sleep(4); cmd("getvar:unlocked")
log("done; tablet left in fastboot")
