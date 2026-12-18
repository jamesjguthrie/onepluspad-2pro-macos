# SPDX-License-Identifier: BSD-2-Clause-Patent
import sys,time,zlib,struct,usb.core,usb.util,usb.backend.libusb1 as l1
import hashlib
img=open(sys.argv[1],'rb').read()
assert len(img)==0x4000000 and img[:8]==b'ANDROID!' and hashlib.sha256(img).hexdigest()==sys.argv[2]
be=l1.get_backend(find_library=lambda n:'/opt/homebrew/lib/libusb-1.0.dylib')
def find():
    for d in usb.core.find(find_all=True,backend=be,idVendor=0x0e8d,idProduct=0x201c):
        try:
            for c in d:
                for i in c:
                    if (i.bInterfaceClass,i.bInterfaceSubClass,i.bInterfaceProtocol)==(0xff,0x42,3): return d,i
        except usb.core.USBError: pass
t=time.time(); h=None
while time.time()-t<60 and not h: h=find(); time.sleep(.1)
if not h: sys.exit('no bootloader')
d,i=h; o=next(e for e in i if not e.bEndpointAddress&0x80).bEndpointAddress; n=next(e for e in i if e.bEndpointAddress&0x80).bEndpointAddress
usb.util.claim_interface(d,i.bInterfaceNumber)
def rd():
    while True:
        x=bytes(d.read(n,512,60000)).decode('latin1'); print('<',x.strip(),flush=True)
        if x[:4]!='INFO': return x
def cmd(c): print('>',c,flush=True); d.write(o,c.encode(),5000); return rd()
if cmd('getvar:product')!='OKAYtb8781p1_64' or cmd('getvar:unlocked')!='OKAYyes': sys.exit('wrong device state')
m=cmd('getvar:max-download-size')
if not m.startswith('OKAY') or int(m[4:],0)<len(img): sys.exit('too large for the bootloader')
if cmd('download:%08x'%len(img))!='DATA%08x'%len(img): sys.exit('download refused')
for p in range(0,len(img),16384): d.write(o,img[p:p+16384],10000)
if not rd().startswith('OKAY'): sys.exit('download failed')
ok=cmd('flash:boot_a').startswith('OKAY'); print('FLASH', 'OK' if ok else 'REFUSED'); cmd('reboot')
