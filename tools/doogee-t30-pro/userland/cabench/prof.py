#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# prof.py PROFILE[.gz] SYMDIR [MINPCT=1.5] [ROOT]   own and inclusive shares of cabench's stacks. SYMDIR/<image>.sym = `nm -n -U IMAGE | c++filt -n`.
# ROOT: only samples with this text in a frame's name, their stacks cut there.
import bisect,collections,glob,gzip,os,re,sys
f,symdir=sys.argv[1:3]; lim=float(sys.argv[3]) if len(sys.argv)>3 else 1.5; root=sys.argv[4] if len(sys.argv)>4 else None
im=[];S=[]
for l in (gzip.open if f.endswith('.gz') else open)(f,'rt'):
    if l[0]=='I': _,a,p=l.rstrip('\n').split(' ',2); im.append((int(a,16),os.path.basename(p)))
    elif l[0]=='S': S.append([int(x,16) for x in l.split()[1:]])
im.sort(); starts=[a for a,_ in im]; sym={}
for a,n in im:
    p=os.path.join(symdir,n+'.sym')
    if os.path.exists(p):
        t=[]
        for l in open(p):
            m=re.match(r'([0-9a-f]+) [tT] (.*)',l)
            if m: t.append((int(m[1],16),re.sub(r'\[[0-9a-f]{8,}\]','',m[2]).replace('metal2vulkan_runtime::','m2v::')))
        sym[n]=([x[0] for x in t],[x[1] for x in t])
def rust(n):
    m=re.match(r'_*_R\w+',n)
    if not m: return n
    o=[];i=0;t=n
    while i<len(t):
        q=re.compile(r'(?<![0-9])([1-9]\d?)_?(?=[A-Za-z_])').search(t,i)
        if not q: break
        k=int(q[1]); w=t[q.end():q.end()+k]
        if len(w)==k and re.fullmatch(r'\w+',w) and k>1: o.append(w); i=q.end()+k
        else: i=q.end()
    o=[w for w in o if w not in ('metal2vulkan_runtime','core','alloc','std')]
    return '::'.join(o[:7]) or n
memo={}
def name(pc,ret):
    k=(pc,ret)
    if k in memo: return memo[k]
    i=bisect.bisect(starts,pc)-1; a,n=im[i]; off=pc-a-(4 if ret else 0)
    if n in sym:
        t=sym[n]; j=bisect.bisect(t[0],off)-1; r=rust(t[1][j])[:140] if j>=0 else n
    else: r='['+n+']'
    memo[k]=r; return r
own=collections.Counter(); inc=collections.Counter(); img=collections.Counter(); pcs=collections.Counter(); total=0
for s in S:
    # the link register is a caller only where the function has not saved it: kept if its frame differs from the next return address
    st=[name(s[0],False)]+[name(p,True) for p in s[2:]]
    if len(s)>1 and (len(s)<3 or s[1]!=s[2]):
        l=name(s[1],True)
        if l!=st[0]: st.insert(1,l)
    if root:
        k=next((i for i in range(len(st)-1,-1,-1) if root in st[i]),None)
        if k is None: continue
        st=st[:k+1]
    total+=1; own[st[0]]+=1; img[im[bisect.bisect(starts,s[0])-1][1]]+=1
    for n in set(st): inc[n]+=1
print(total,'of',len(S),'samples'); print('-- by image'); [print(f'{c/total*100:5.1f}%  {n}') for n,c in img.most_common(12)]
print('-- with everything they call'); [print(f'{c/total*100:5.1f}%  {n}') for n,c in inc.most_common(400) if c/total*100>=lim]
print('-- own'); [print(f'{c/total*100:5.1f}%  {n}') for n,c in own.most_common(45)]
