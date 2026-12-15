# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run out/boot-probe.img's kernel in Unicorn; save the screen to out/screen.png. usage: emu.py some.dtb"""
import sys,struct,zlib,time
from unicorn import *; from unicorn.arm64_const import *
from PIL import Image
b=open('out/boot-probe.img','rb').read(); ks=struct.unpack('<I',b[8:12])[0]; k=zlib.decompress(b[4096:4096+ks],31)
assert k==open('out/Image','rb').read() and k[56:60]==b'ARMd'
u=Uc(UC_ARCH_ARM64,UC_MODE_ARM); BASE=0x40000000; FB=0xfce2c000; SZ=0x30d4000
u.mem_map(BASE,0x100000); u.mem_write(BASE,b'\xa5'*0x100000); u.mem_write(BASE,k+b'') 
u.mem_map(0x47c00000,0x200000); u.mem_write(0x47c80000,open(sys.argv[1],'rb').read()); u.mem_map(FB,SZ)
w=[]; t0=time.time()
def wr(uc,off,size,val,d):
    w.append((time.time()-t0,off,val))
    if off==0x14: uc.emu_stop()
u.mmio_map(0x10007000,0x1000,lambda uc,o,s,d:{0:0x5d,4:0xf808}.get(o,0),None,wr,None)
bad=[]
def inv(uc,a,ad,s,v,d): bad.append((a,hex(ad),s,hex(uc.reg_read(UC_ARM64_REG_PC)))); return False
u.hook_add(UC_HOOK_MEM_INVALID,inv)
u.reg_write(UC_ARM64_REG_X0,0x47c80000)
try: u.emu_start(BASE,0,timeout=110*1000000)
except UcError as e: print('ERR',e,hex(u.reg_read(UC_ARM64_REG_PC)),bad)
fb=bytes(u.mem_read(FB,SZ)); n=1600*4*2560
Image.frombuffer('RGBA',(1600,2560),fb[:n],'raw','BGRA',0,1).convert('RGB').resize((800,1280)).save('out/screen.png')
print('pages equal',fb[:n]==fb[n:2*n]==fb[2*n:3*n],'tail untouched',not any(fb[3*n:]),'wdt writes',len(w)); print([(round(a,1),hex(o),hex(v)) for a,o,v in w[:3]+w[-2:]])
