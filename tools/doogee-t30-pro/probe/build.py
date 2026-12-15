#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the probe and put it in place of the kernel in the tablet's own stock boot image.
usage: build.py STOCK_BOOT.img   (needs clang, ld.lld, Pillow, pyelftools)"""
import sys,os,struct,gzip,subprocess
from PIL import Image,ImageDraw,ImageFont
from elftools.elf.elffile import ELFFile
os.chdir(os.path.dirname(os.path.abspath(__file__))); os.makedirs('out',exist_ok=True)
f=ImageFont.load_default_imagefont() if hasattr(ImageFont,'load_default_imagefont') else ImageFont.load_default()
FW,FH=6,11; g=[]
for c in range(32,127):
    im=Image.new('1',(FW,FH)); ImageDraw.Draw(im).text((0,0),chr(c),fill=1,font=f)
    g+=[sum((1 if im.getpixel((x,y)) else 0)<<(FW-1-x) for x in range(FW)) for y in range(FH)]
open('out/font.h','w').write(f'#define FW {FW}\n#define FH {FH}\nstatic const unsigned char font[]={{{",".join(map(str,g))}}};\n')
C=['clang','--target=aarch64-none-elf','-march=armv8-a','-O2','-ffreestanding','-fno-stack-protector','-fno-builtin','-mgeneral-regs-only','-mstrict-align','-fpie','-fvisibility=hidden','-Wall','-Iout']
for s in('head.S','probe.c'): subprocess.check_call(C+['-c',s,'-o',f'out/{s}.o'])
subprocess.check_call(['ld.lld','-static','-T','probe.ld','-o','out/probe.elf','out/head.S.o','out/probe.c.o'])
e=ELFFile(open('out/probe.elf','rb')); assert not [s for s in e.iter_sections() if s['sh_type'] in('SHT_RELA','SHT_REL') and s['sh_size']]
end=[s for s in e.get_section_by_name('.symtab').iter_symbols() if s.name=='_end'][0]['st_value']; img=bytearray(end)
for s in e.iter_sections():
    if s['sh_flags']&2 and s['sh_type']!='SHT_NOBITS': img[s['sh_addr']:s['sh_addr']+s['sh_size']]=s.data()
open('out/Image','wb').write(img)
st=bytearray(open(sys.argv[1],'rb').read()); assert st[:8]==b'ANDROID!' and struct.unpack('<I',st[40:44])[0]==4
up=lambda x:(x+4095)&~4095; ks,rs=struct.unpack('<II',st[8:16])
z=gzip.compress(bytes(img),9,mtime=0); rd=st[4096+up(ks):4096+up(ks)+rs]
vb=struct.unpack('>Q',st[-64+20:-64+28])[0]
new=bytearray(st); new[4096:vb]=bytes(vb-4096); struct.pack_into('<I',new,8,len(z)); struct.pack_into('<I',new,1580,0)
new[4096:4096+len(z)]=z; o=4096+up(len(z)); new[o:o+rs]=rd; assert o+rs<=vb and len(new)==len(st)
open('out/boot-probe.img','wb').write(new); print('Image',len(img),'gz',len(z),'boot image',len(new),'vbmeta kept at',hex(vb))
