#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Add the shared cache pages that a kernel log names as missing to EXTRA.txt. usage: learn.py CACHE_DIR LOG EXTRA.txt [TOUCHED.bin]
Relocated pages have no file name in the log; their address and the cache's slide (boot argument shared-region-trace=2) identify them."""
import re, sys
from pathlib import Path
import dsc
log = Path(sys.argv[2]).read_bytes().decode('latin1'); extra = Path(sys.argv[3]); cache = None; new = set()
have = set(extra.read_text().splitlines()) if extra.is_file() else set()
first = re.search(r'shared_region: mapping\[0\]: address:0x([0-9a-f]+)', log)
for va, off, name in re.findall(r'rejecting invalid page at address 0x([0-9a-f]+) from offset 0x([0-9a-f]+) in file "([^"]*)"', log):
    if 'dyld_shared_cache' in name: new.add(f"{name.split('/')[-1]} {int(off, 16):x}")
    elif first:
        cache = cache or dsc.Cache(sys.argv[1]); at = cache.find(int(va, 16) - int(first[1], 16) + cache.ranges[0][0])
        if at: new.add(f'{at[0].name} {at[1]:x}')
        else: print('outside the cache:', va)
holes = re.findall(r'cs_native4k: hole ([0-9a-f]{8}) 0x([0-9a-f]+)', log)      # cs-native4k-holes=2
if holes:
    cache = cache or dsc.Cache(sys.argv[1]); names = {p.signature()[0][:8]: p.name for p in cache.parts}
    new |= {f'{names[h]} {int(o, 16) & ~0x3fff:x}' for h, o in holes if h in names}
if len(sys.argv) > 4 and Path(sys.argv[4]).is_file():      # list of used blocks, written by loader/qemu.py (cs-native4k-touched=1)
    import struct
    d = Path(sys.argv[4]).read_bytes(); cache = cache or dsc.Cache(sys.argv[1]); names = {int(p.signature()[0][:8], 16): p.name for p in cache.parts}
    used = {(names[e >> 32], (e & 0xffffffff) << 14) for e, in struct.iter_unpack('<Q', d) if e >> 32 in names}
    new |= {f'{n} {o:x}' for n, o in used}; print(len(used), 'used cache blocks,', len(d) // 8, 'entries')
extra.write_text('\n'.join(sorted(have | new)) + '\n')
print(len(new - have), 'new pages:', '; '.join(sorted(new - have)[:4]), f'({len(new & have)} already there)' if new & have else '')
