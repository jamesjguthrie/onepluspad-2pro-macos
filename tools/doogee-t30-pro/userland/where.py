#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Name the addresses of "log-kills: crash" reports. usage: where.py CACHE_DIR LOG
Addresses in the shared cache become library`exported symbol or -method+offset (the nearest one before, so private functions show as their neighbour),
those in the program itself main+offset."""
import re, sys
from pathlib import Path
import dsc, objc
cache = dsc.Cache(sys.argv[1]); log = Path(sys.argv[2]).read_bytes().decode('latin1'); tables = {}
linkedit = next(p for p in cache.parts if p.name.endswith('.dyldlinkedit'))
first = re.search(r'shared_region: mapping\[0\]: address:0x([0-9a-f]+)', log); slide = int(first[1], 16) - cache.ranges[0][0] if first else 0
segs = sorted((va, va + size, name, base) for name, base in cache.images().items() for seg, va, size in cache.macho(base)[0] if size and seg != '__LINKEDIT' and not seg.startswith('__OBJC_R'))


def symbols(name, base):
    if name not in tables:
        out = []; e = cache.exports(base)
        if e:
            off, size = e; d = linkedit.data[off:off + size]; todo = [(0, b'')]
            def num(i):
                v = s = 0
                while True:
                    b = d[i]; i += 1; v |= (b & 127) << s; s += 7
                    if b < 128: return v, i
            while todo:
                i, pre = todo.pop(); n, i = num(i)
                if n:
                    flags, j = num(i)
                    if not flags & 8: out.append((base + num(j)[0], pre.decode()))
                i += n; kids = d[i]; i += 1
                for _ in range(kids):
                    end = d.index(b'\0', i); text = d[i:end]; to, i = num(end + 1); todo.append((to, pre + text))
        tables[name] = sorted(out + objc.methods(cache, base))
    return tables[name]


def where(a, header):
    va = a - slide
    for lo, hi, name, base in segs:
        if lo <= va < hi:
            near = [s for s in symbols(name, base) if s[0] <= va]
            return f"{name.split('/')[-1]}`" + (f'{near[-1][1]}+{va - near[-1][0]:#x}' if near else '?') + f' ({va:#x})'
    return f'main+{a - header:#x}' if 0 <= a - header < 0x1000000 else f'{a:#x}'


header = 0
for line in log.split('\n'):
    if 'log-kills: crash' in line:
        header = int(re.search(r'header 0x([0-9a-f]+)', line)[1], 16); print(line[line.index('log-kills'):].split(' header')[0])
        for r in ('pc', 'lr'): print('  ', r, where(int(re.search(rf' {r} 0x([0-9a-f]+)', line)[1], 16), header))
    elif m := re.search(r'log-kills: frame (\d+) 0x([0-9a-f]+)', line): print('   frame', m[1], where(int(m[2], 16), header))
    elif m := re.search(r'log-kills: (pool .*)|T30 LOGDTEST: (sample .*)', line): print(m[1] or '== ' + m[2])
    elif m := re.search(r'log-kills: (x\d+ .*)', line): print('  ', m[1])
