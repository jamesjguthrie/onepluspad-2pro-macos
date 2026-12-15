#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read the Doogee T30 Pro bootloader's variables, then restart the tablet. Sends only getvar and reboot.

Needs pyusb and Homebrew's libusb on an Apple Silicon Mac. Never clears endpoint halts, which the
standard macOS fastboot does before this bootloader stops answering.
"""
import sys,time,re,usb.core,usb.util,usb.backend.libusb1 as l1
be=l1.get_backend(find_library=lambda n:'/opt/homebrew/lib/libusb-1.0.dylib')
t0=time.time()
def log(*a): print(f"[{time.time()-t0:6.2f}]",*a,flush=True)
def red(s): return re.sub(r'(?i)((?:serial|imei)[^:]*:\s*).*',r'\1<redacted>',s)
def find():
    for d in usb.core.find(find_all=True,backend=be):
        try:
            for c in d:
                for i in c:
                    if (i.bInterfaceClass,i.bInterfaceSubClass,i.bInterfaceProtocol)==(0xff,0x42,3): return d,i
        except usb.core.USBError: pass
hit=None
while time.time()-t0<60 and not hit:
    hit=find(); time.sleep(0.1)
if not hit: log("no fastboot device"); sys.exit(1)
d,i=hit
log(f"found {d.idVendor:04x}:{d.idProduct:04x} speed={d.speed} if={i.bInterfaceNumber}")
out=next(e for e in i if not e.bEndpointAddress&0x80); inn=next(e for e in i if e.bEndpointAddress&0x80)
log(f"out={out.bEndpointAddress:#x}/{out.wMaxPacketSize} in={inn.bEndpointAddress:#x}/{inn.wMaxPacketSize}")
try:
    usb.util.claim_interface(d,i.bInterfaceNumber); log("claimed")
    def cmd(c):
        log(">",c); d.write(out.bEndpointAddress,c.encode(),5000)
        while True:
            r=bytes(d.read(inn.bEndpointAddress,512,8000)).decode('latin1'); log("<",red(r))
            if r[:4] in('OKAY','FAIL'): return r
    cmd("getvar:product"); cmd("getvar:all")
    for v in sys.argv[1:]: cmd("getvar:"+v)
    cmd("reboot")
except usb.core.USBError as e: log("USB error:",e)
tend=time.time()+25; last=None
while time.time()<tend:
    p=[f"{x.idVendor:04x}:{x.idProduct:04x}" for x in usb.core.find(find_all=True,backend=be) if x.idVendor in(0x0e8d,0x18d1,0x2207)]
    if p!=last: log("usb:",p); last=p
    time.sleep(0.2)
