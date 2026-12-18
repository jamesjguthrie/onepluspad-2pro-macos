#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Choose the pages of Apple's shared cache that a small system needs. The cache stays Apple's, signatures included; pages left out become
holes, and XNU names each missing one it meets ("rejecting invalid page ... from offset ... in file").

usage: pick.py CACHE_DIR EXTRA.txt OUT.pack LIBRARY ...     EXTRA.txt: lines "FILE OFFSET" learnt from such messages (may be missing)
LIBRARY '-': no whole libraries, only what EXTRA.txt names. '+shared': add what belongs to no single image"""
import json, struct, sys
from pathlib import Path
import dsc
P = 0x4000
cache, pages = dsc.Cache(sys.argv[1]), {}


def add(part, off, size):
    if size > 0: pages.setdefault(part.name, set()).update(range(off // P, (off + size - 1) // P + 1))


images = cache.images(); todo, need = [] if sys.argv[4:] == ['-'] else ['/usr/lib/dyld', *sys.argv[4:]], set()     # dyld runs from its copy in the cache
linkedit = next(p for p in cache.parts if p.name.endswith('.dyldlinkedit'))
while todo:
    name = todo.pop()
    if name in need: continue
    if name == '+shared':      # what belongs to no single image (stubs, merged pointers and strings, Objective-C's tables): for learning runs
        owned = {}
        for i in images.values():
            for seg, va, size in cache.macho(i)[0]:
                if size and seg != '__LINKEDIT' and not seg.startswith('__OBJC_R'):
                    part, off = cache.find(va); owned.setdefault(part.name, set()).update(range(off // P, (off + size - 1) // P + 1))
        for part in cache.parts:
            if part is not linkedit: pages.setdefault(part.name, set()).update(set(range((part.size + P - 1) // P)) - owned.get(part.name, set()))
        va, size = struct.unpack_from('<QQ', cache.main.data, 0x108); add(*cache.find(va), size)      # dyld's index of library names
        continue
    if name not in images:
        print('not in the cache:', name); continue
    need.add(name); segs, libs = cache.macho(images[name]); todo += [l for _, l in libs]
    if e := cache.exports(images[name]): add(linkedit, *e)
    for seg, va, size in segs:
        if seg == '__LINKEDIT' or seg.startswith('__OBJC_R') or not size: continue      # shared by all images: learnt page by page
        part, off = cache.find(va); add(part, off, size)
for part in cache.parts:
    add(part, 0, P); add(part, part.sig_off, part.sig_size)
    for s in part.slide: add(part, s[3], s[4])
    if part.maps[0][1] > 0x7c00000: add(part, 0x7c00000, P)      # touched in every large text file (seen in QEMU)
add(cache.main, 0, cache.main.size)
prebuilt, prebuilt_end, names = (struct.unpack_from('<Q', cache.main.data, o)[0] for o in (0x148, 0x150, 0x160))
for va, size in ((prebuilt, prebuilt_end - prebuilt), (names, 0x51000)):     # dyld's prebuilt records and its library-name table
    part, off = cache.find(va); add(part, off, size)
by_name = {p.name: p for p in cache.parts}; extra = Path(sys.argv[2])
for line in extra.read_text().split('\n') if extra.is_file() else ():
    if line: name, off = line.split(); add(by_name[name], int(off, 16), P)
index, blob = [], bytearray()
for part in cache.parts:
    runs = []
    for p in sorted(pages[part.name]):
        chunk = part.data[p * P:min((p + 1) * P, part.size)]
        if runs and runs[-1][0] + runs[-1][1] == p * P: runs[-1][1] += len(chunk)
        else: runs.append([p * P, len(chunk)])
        blob += chunk
    index.append([part.name, part.size, runs])
head = json.dumps(index).encode()
Path(sys.argv[3]).write_bytes(struct.pack('<Q', len(head)) + head + blob)
print(f'{len(need)} libraries, {sum(map(len, pages.values()))} pages, {len(blob) / 1e6:.1f} MB of {sum(p.size for p in cache.parts) / 1e6:.0f} MB')
