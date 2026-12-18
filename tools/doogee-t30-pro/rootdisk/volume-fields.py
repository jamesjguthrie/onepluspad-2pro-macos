# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Set volume limits, roles and the volume group of a raw APFS container that is not attached. usage: volume-fields.py IMAGE [NAME=ROLE ...]
Without roles: allow 8 volumes (mkfs allows one per 512 MiB). With roles (letters as diskutil's: S D B V X H): sets them by volume name and
puts S and D in one volume group and gives the S volume the fixed UUID ROOT (boot arguments rd=uuid boot-uuid=ROOT), as macOS has them; diskutil refuses some of these on an image. Changes every copy of the superblocks
and their checksums. Offsets: Apple File System Reference, and the original project's apfs-add-volumes.py."""
import mmap, struct, sys, uuid
B = 4096; ROLES = {'S': 1, 'D': 0x40, 'B': 0x10, 'V': 8, 'X': 0x100, 'H': 0x140}; GROUPED = 0x10; ROOT = '7A30B007-0000-4000-8000-000000000001'     # APFS_FEATURE_VOLGRP_SYSTEM_INO_SPACE
want = dict(a.rsplit('=', 1) for a in sys.argv[2:])
def fletcher(b):
    s1 = s2 = 0
    for v in struct.unpack('<1022I', b[8:]): s1 = (s1 + v) % 0xffffffff; s2 = (s2 + s1) % 0xffffffff
    c1 = 0xffffffff - (s1 + s2) % 0xffffffff
    return struct.pack('<II', c1, 0xffffffff - (s1 + c1) % 0xffffffff)
def blocks(d, magic):
    at = d.find(magic)
    while at >= 0:
        if at % B == 32 and fletcher(b := bytearray(d[at - 32:at - 32 + B])) == b[:8]: yield at - 32, b
        at = d.find(magic, at + 4)
with open(sys.argv[1], 'r+b') as f, mmap.mmap(f.fileno(), 0) as d:
    def put(at, b): b[:8] = fletcher(b); d[at:at + B] = bytes(b)
    if not want:
        n = 0
        for at, b in blocks(d, b'NXSB'): struct.pack_into('<I', b, 180, 8); put(at, b); n += 1
        if not n: sys.exit('no APFS container found')
        print(f'{n} container superblocks: up to 8 volumes'); sys.exit()
    found = [(at, b, b[704:960].split(b'\0')[0].decode()) for at, b in blocks(d, b'APSB')]
    if missing := set(want) - {n for _, _, n in found}: sys.exit(f'no volume {missing}')
    group = next(bytes(b[240:256]) for _, b, n in found if want.get(n) == 'D') if 'D' in want.values() else None     # the D volume's UUID
    for at, b, n in found:
        if n not in want: continue
        struct.pack_into('<H', b, 964, ROLES[want[n]])
        if want[n] == 'S': b[240:256] = uuid.UUID(ROOT).bytes
        if group and want[n] in 'SD':
            b[1008:1024] = group; struct.pack_into('<Q', b, 40, struct.unpack_from('<Q', b, 40)[0] | GROUPED)
        put(at, b)
    print('roles:', ', '.join(f'{n} {r}' for n, r in want.items()))
