# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Names of the Objective-C methods in a shared cache library (for where.py)."""
import struct


def methods(cache, base):
    """sorted [(address of the code, method name)] of the library whose header is at base"""
    start = cache.ranges[0][0]; opts = struct.unpack_from('<Q', cache.main.data, 0x1d0)[0]
    names = start + struct.unpack('<Q', cache.read(start + opts + 48, 8))[0]; out = []
    n = struct.unpack_from('<I', cache.read(base, 32), 20)[0]; d = cache.read(base, 32 + n); at = 32
    for _ in range(struct.unpack_from('<I', d, 16)[0]):
        cmd, size = struct.unpack_from('<II', d, at)
        for s in range(struct.unpack_from('<I', d, at + 64)[0] if cmd == 0x19 else 0):
            o = at + 72 + 80 * s
            if d[o:o + 16].rstrip(b'\0') != b'__objc_methlist': continue
            va, length = struct.unpack_from('<QQ', d, o + 32); t = cache.read(va, length); i = 0
            while i + 8 <= length:
                flags, count = struct.unpack_from('<II', t, i)
                if flags & 0xfffc != 12 or not flags >> 31: i += 4; continue      # relative method lists only
                for m in range(count):
                    p = i + 8 + 12 * m; name, _, code = struct.unpack_from('<iii', t, p)
                    if code: out.append((va + p + 8 + code, '-' + cache.string(names + name)))
                i = i + 8 + 12 * count + 7 & ~7
        at += size
    return sorted(out)
