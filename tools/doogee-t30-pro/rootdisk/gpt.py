# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Join two raw APFS containers into a disk laid out like a Mac's: GPT with 4096-byte blocks, the iBoot system container (xART and Hardware
volumes, where apfs_boot_util looks for them) and the main container. usage: gpt.py ISC.img MAIN.img OUT.img"""
import struct, sys, uuid, zlib
B = 4096; isc, main, out = sys.argv[1:]
KINDS = '69646961-6700-11AA-AA11-00306543ECAC', '7C3457EF-0000-11AA-AA11-00306543ECAC'
parts, at = [], 8
for path, kind, name in ((isc, KINDS[0], 'iBootSystemContainer'), (main, KINDS[1], 'Container')):
    data = open(path, 'rb').read()
    if len(data) % B: sys.exit(f'{path}: not whole blocks')
    parts.append((at, data, kind, name)); at = (at + len(data) // B + 7) & -8
last = at + 5                                           # backup: 4 blocks of entries, then the header
name_id = lambda n: uuid.uuid5(uuid.NAMESPACE_URL, f't30 {n}').bytes_le
entries = b''.join(struct.pack('<16s16sQQQ72s', uuid.UUID(k).bytes_le, name_id(n), a, a + len(d) // B - 1, 0, n.encode('utf-16le')) for a, d, k, n in parts).ljust(4 * B, b'\0')
def header(me, other, table):
    h = struct.pack('<8sIIIIQQQQ16sQIII', b'EFI PART', 0x10000, 92, 0, 0, me, other, 6, at, name_id('disk'), table, 128, 128, zlib.crc32(entries))
    return (h[:16] + struct.pack('<I', zlib.crc32(h)) + h[20:]).ljust(B, b'\0')
mbr = bytearray(B); mbr[446:462] = struct.pack('<B3sB3sII', 0, b'\0\2\0', 0xee, b'\xff\xff\xff', 1, last); mbr[510:512] = b'\x55\xaa'
with open(out, 'wb') as f:
    f.write(mbr + header(1, last, 2) + entries)
    for a, d, *_ in parts: f.seek(a * B); f.write(d)
    f.seek((last - 4) * B); f.write(entries + header(last, 1, last - 4))
print(f'{out}: {last + 1} blocks, ' + ', '.join(f'{n} at block {a}' for a, _, _, n in parts))
