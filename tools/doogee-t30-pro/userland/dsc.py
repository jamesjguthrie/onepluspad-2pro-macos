# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read Apple's split dyld shared cache: files, mappings, signatures and images."""
import bisect, hashlib, mmap, struct
from pathlib import Path


class Part:
    """One file of the cache."""
    def __init__(self, path):
        self.path, self.name = path, path.name
        with open(path, 'rb') as f: self.data = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        d = self.data
        assert d[:7] == b'dyld_v1', path
        self.size = len(d)
        self.header_size, n = struct.unpack_from('<II', d, 16)
        self.sig_off, self.sig_size = struct.unpack_from('<QQ', d, 40)
        self.maps = [struct.unpack_from('<QQQII', d, self.header_size + 32 * i) for i in range(n)]     # va size off max init
        off, n = struct.unpack_from('<II', d, 0x138)
        self.slide = [struct.unpack_from('<QQQQQQII', d, off + 56 * i) for i in range(n)]              # va size off slideoff slidesize flags max init

    def signature(self):
        """(cdhash, hash type, page size, number of pages, offset of the hashes in the file)"""
        d, s = self.data, self.sig_off
        magic, _, n = struct.unpack_from('>III', d, s); assert magic == 0xfade0cc0, self.name
        best = None
        for i in range(n):
            kind, o = struct.unpack_from('>II', d, s + 12 + 8 * i); at = s + o
            if struct.unpack_from('>I', d, at)[0] != 0xfade0c02: continue
            _, length, version, flags, hash_off, ident, special, code, limit, hsize, htype, platform, shift = struct.unpack_from('>9I4B', d, at)
            h = {1: hashlib.sha1, 2: hashlib.sha256}[htype](d[at:at + length]).digest()[:20]
            if best is None or htype > best[1]: best = (h.hex(), htype, 1 << shift, code, at + hash_off, bytes(d[at + ident:at + ident + 60]).split(b'\0')[0].decode())
        return best


class Cache:
    def __init__(self, folder):
        self.parts = [Part(p) for p in sorted(Path(folder).glob('dyld_shared_cache_arm64e*')) if p.suffix not in ('.map', '.atlas', '.symbols')]
        self.ranges = sorted((va, va + size, off, p) for p in self.parts for va, size, off, *_ in p.maps)
        self.starts = [r[0] for r in self.ranges]
        self.main = next(p for p in self.parts if p.name == 'dyld_shared_cache_arm64e')

    def find(self, va):
        i = bisect.bisect(self.starts, va) - 1
        if i >= 0 and va < self.ranges[i][1]: return self.ranges[i][3], va - self.ranges[i][0] + self.ranges[i][2]

    def read(self, va, n):
        p, o = self.find(va); return p.data[o:o + n]

    def string(self, va):
        return self.read(va, 1024).split(b'\0')[0].decode()

    def images(self):
        """install name -> address of its Mach-O header"""
        d = self.main.data; off, n = struct.unpack_from('<II', d, 0x1c0); out = {}
        if not n: off, n = struct.unpack_from('<II', d, 0x18)
        for i in range(n):
            va, _, _, path = struct.unpack_from('<QQQI', d, off + 32 * i); out[bytes(d[path:path + 1024]).split(b'\0')[0].decode()] = va
        return out

    def macho(self, va):
        """segments [(name, va, size)] and linked libraries [(command, name)]"""
        n = struct.unpack_from('<I', self.read(va, 32), 20)[0]; d = self.read(va, 32 + n); at, segs, libs = 32, [], []
        for _ in range(struct.unpack_from('<I', d, 16)[0]):
            cmd, size = struct.unpack_from('<II', d, at)
            if cmd == 0x19: segs.append((d[at + 8:at + 24].rstrip(b'\0').decode(), *struct.unpack_from('<QQ', d, at + 24)))
            elif cmd & 0x7fffffff in (0xc, 0x18, 0x1f, 0x23): o = struct.unpack_from('<I', d, at + 8)[0]; libs.append((cmd, d[at + o:at + size].split(b'\0')[0].decode()))
            at += size
        return segs, libs

    def exports(self, va):
        """(file offset in the __LINKEDIT part, size) of the image's export table, or None"""
        n = struct.unpack_from('<I', self.read(va, 32), 20)[0]; d = self.read(va, 32 + n); at = 32
        for _ in range(struct.unpack_from('<I', d, 16)[0]):
            cmd, size = struct.unpack_from('<II', d, at)
            if cmd == 0x80000033: return struct.unpack_from('<II', d, at + 8)
            at += size
