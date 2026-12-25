#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# stalls.py PROFILE.gz IMAGEDIR   the kind of instruction each busy sample stands on (the oldest one not finished), and how many stand at the start of a cache line
import bisect,collections,gzip,os,struct,sys
f,d=sys.argv[1:3]; im=[];S=[]
for l in gzip.open(f,'rt'):
    if l[0]=='I': _,a,p=l.rstrip('\n').split(' ',2); im.append((int(a,16),os.path.basename(p)))
    elif l[0]=='S': S.append([int(x,16) for x in l.split()[1:]])
im.sort(); st=[a for a,_ in im]; data={}
def text(n):
    if n not in data:
        p=os.path.join(d,n); data[n]=open(p,'rb').read() if os.path.exists(p) else None
    return data[n]
def kind(w):
    if w&0x3b000000==0x39000000 or w&0x3b200c00 in(0x38000400,0x38000c00,0x38000000,0x38200800):
        load=(w>>22)&3; return 'load' if load and not ((w>>22)&3==2 and (w>>30)==0 and (w>>26)&1) else 'store'
    if w&0x3a000000==0x28000000: return 'load pair' if w>>22&1 else 'store pair'
    if w&0x3f000000==0x08000000: return 'atomic/exclusive'
    if w&0x3b200c00==0x38200000: return 'atomic/exclusive'
    if w&0x7c000000==0x14000000 or w&0xff000010==0x54000000 or w&0x7e000000==0x34000000 or w&0x7e000000==0x36000000 or w&0xfe000000==0xd6000000: return 'branch'
    if w&0xffffffff==0xd503237f or w&0xfffffc00==0xdac10000 or w&0xffff0000==0xdac10000 or w&0xfffff000==0xd5032000: return 'pointer auth/hint'
    if w&0xffc00000==0xd5000000: return 'system'
    return 'other'
c=collections.Counter(); line=collections.Counter(); tot=0; other=collections.Counter()
for s in S:
    i=bisect.bisect(st,s[0])-1; a,n=im[i]; t=text(n)
    if t is None: other[n]+=1; continue
    o=s[0]-a; tot+=1; c[(n,kind(struct.unpack_from('<I',t,o)[0]))]+=1; line[o%64//4]+=1
print(tot,'samples in',', '.join(sorted({n for n,_ in c})),'| elsewhere:',dict(other.most_common(6)))
for (n,k),v in c.most_common(18): print(f'{v/tot*100:5.1f}%  {k:18} {n}')
print('place in the 64-byte line (6 % each if even):',' '.join(f'{line[i]/tot*100:.0f}' for i in range(16)))
