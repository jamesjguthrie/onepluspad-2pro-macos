# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Give every file of a raw APFS container to root:wheel. usage: root-owner.py IMAGE UID GID
XNU takes a shared cache only from files that root owns and that carry the "restricted" flag, as on an installed macOS; files marked
"nodump" here get that flag instead. Directories marked "opaque" with the attribute com.apple.fs.firmlinX become macOS's firmlinks (the
System volume's /private and so on, that lead into the Data volume), which only Apple's tools may create. Changes the owner in the file system tree's nodes and their checksums."""
import struct, sys
B = 4096; path = sys.argv[1]; owners = struct.pack('<II', int(sys.argv[2]), int(sys.argv[3])), struct.pack('<II', 99, 99)     # 99: a volume mounted without owners
def fletcher(b):
    s1 = s2 = 0
    for v in struct.unpack('<1022I', b[8:]): s1 = (s1 + v) % 0xffffffff; s2 = (s2 + s1) % 0xffffffff
    c1 = 0xffffffff - (s1 + s2) % 0xffffffff
    return struct.pack('<II', c1, 0xffffffff - (s1 + c1) % 0xffffffff)
d = bytearray(open(path, 'rb').read()); nodes = changed = marked = links = 0
for at in range(0, len(d), B):
    kind, sub = struct.unpack_from('<II', d, at + 24)
    if kind & 0xffff not in (2, 3) or sub != 0xe or fletcher(d[at:at + B]) != d[at:at + 8]: continue     # file system tree nodes only
    b, n = bytearray(d[at:at + B]), 0
    while (i := b.find(b'com.apple.fs.firmlinX\0')) >= 0: b[i:i + 21] = b'com.apple.fs.firmlink'; links += 1; n += 1
    for old in owners:
      i = 56
      while (i := b.find(old, i)) >= 0:
        if struct.unpack_from('<H', b, i + 8)[0] & 0xf000 in (0x4000, 0x8000, 0xa000):     # flags uid gid mode
            b[i:i + 8] = bytes(8); n += 1
            if b[i - 4:i] == b'\1\0\0\0': b[i - 4:i] = struct.pack('<I', 0x80000); marked += 1
            if b[i - 4:i] == b'\x08\0\0\0': b[i - 4:i] = struct.pack('<I', 0x900000)      # SF_FIRMLINK and SF_NOUNLINK, as Apple's
        i += 8
    if n: b[:8] = fletcher(b); d[at:at + B] = b; nodes += 1; changed += n
open(path, 'wb').write(d); print(f'{changed} owners in {nodes} nodes changed to root, {marked} files marked restricted, {links} firmlinks')
