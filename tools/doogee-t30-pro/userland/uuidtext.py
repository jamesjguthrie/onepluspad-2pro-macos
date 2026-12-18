#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Write the file that Apple's logd_helper makes once per system from the whole shared cache: the texts of all log messages, for "log show"
(/private/var/db/uuidtext/dsc/CACHE-UUID). If it is there, logd_helper does not read the cache, which is not complete on our disk.
usage: uuidtext.py CACHE_DIR OUT_DIR [REFERENCE]      REFERENCE: a file written by logd_helper from the same cache, to compare with"""
import struct, sys
from pathlib import Path
import dsc
cache = dsc.Cache(sys.argv[1]); base = cache.ranges[0][0]; ranges, images = [], []
for name, va in cache.images().items():
    n = struct.unpack_from('<I', cache.read(va, 32), 20)[0]; d = cache.read(va, 32 + n); at, uuid, text = 32, bytes(16), 0
    for _ in range(struct.unpack_from('<I', d, 16)[0]):
        cmd, size = struct.unpack_from('<II', d, at)
        if cmd == 0x1b: uuid = d[at + 8:at + 24]
        segment = d[at + 8:at + 24].rstrip(b'\0') if cmd == 0x19 else None
        if segment == b'__TEXT': text = struct.unpack_from('<Q', d, at + 32)[0]
        if segment in (b'__TEXT', b'__CTF'):
            for s in range(struct.unpack_from('<I', d, at + 64)[0]):
                o = at + 72 + 80 * s; a, z = struct.unpack_from('<QQ', d, o + 32)
                if z and (segment == b'__CTF' or d[o:o + 16].rstrip(b'\0') in (b'__cstring', b'__oslogstring')): ranges.append((a - base, z, va))
        at += size
    images.append((va, text, uuid, name.encode() + b'\0'))
images.sort(); ranges.sort(); index = {i[0]: k for k, i in enumerate(images)}
start = at = 16 + 24 * len(ranges) + 32 * len(images); head = bytearray(struct.pack('<4sHHII', b'hcsd', 2, 0, len(ranges), len(images))); body = bytearray()
place = {}      # the table is sorted by address, the texts are stored image by image
for a, z, va in sorted(ranges, key=lambda r: (r[2], r[0])): place[a] = start + len(body); body += cache.read(base + a, z)
for a, z, va in ranges: head += struct.pack('<QIIQ', a, place[a], z, index[va])
at = start + len(body); paths = bytearray()
for va, text, uuid, name in images: head += struct.pack('<QI16sI', va - base, text, uuid, at + len(paths)); paths += name
out = Path(sys.argv[2]); out.mkdir(parents=True, exist_ok=True); data = bytes(head + body + paths)
name = bytes(cache.main.data[0x58:0x68]).hex().upper(); (out / name).write_bytes(data)
print(name, len(ranges), 'texts', len(images), 'images', len(data), 'bytes')
if len(sys.argv) > 3:
    ref = Path(sys.argv[3]).read_bytes()
    print('reference:', 'identical' if ref == data else f'DIFFERENT, {len(ref)} bytes, first at {next((i for i, (x, y) in enumerate(zip(ref, data)) if x != y), min(len(ref), len(data)))}')
