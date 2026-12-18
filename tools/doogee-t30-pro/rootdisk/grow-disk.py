# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Grow a disk made by gpt.py: its main container (the second partition) to fill a disk of BLOCKS blocks of 4096 bytes.
usage: grow-disk.py split IN.img ISC.img MAIN.img BLOCKS      write both containers out; MAIN.img sparse, already of the grown size
       grow-disk.py join ISC.img MAIN.img OUT.img BLOCKS      write the disk sparse (only MAIN's data extents are copied)
Between the two, grow the APFS container in MAIN.img to the file's end (grow-disk.sh does it with diskutil). The partition and GUID
names, kinds and the iBoot system container stay as gpt.py made them; the backup table is at BLOCKS - 1."""
import os, struct, sys, uuid, zlib
B = 4096
KINDS = '69646961-6700-11AA-AA11-00306543ECAC', '7C3457EF-0000-11AA-AA11-00306543ECAC'
NAMES = 'iBootSystemContainer', 'Container'
name_id = lambda n: uuid.uuid5(uuid.NAMESPACE_URL, f't30 {n}').bytes_le

def layout(blocks):
    """last usable block and backup header of a disk of this many blocks"""
    return blocks - 6, blocks - 1                       # as gpt.py: one free block, 4 blocks of entries, the header

def read_parts(path):
    with open(path, 'rb') as f:
        f.seek(B); h = f.read(92)
        if h[:8] != b'EFI PART' or struct.unpack_from('<Q', h, 72)[0] != 2: sys.exit(f'{path}: not a disk of gpt.py')
        f.seek(2 * B); e = f.read(4 * B)
    parts = []
    for i in range(2):
        kind, _, a, z = struct.unpack_from('<16s16sQQ', e, 128 * i)
        if uuid.UUID(bytes_le=kind) != uuid.UUID(KINDS[i]): sys.exit(f'{path}: partition {i + 1} is not {NAMES[i]}')
        parts.append((a, z))
    return parts

def copy(src, dst, at_src, at_dst, n):
    """copy n bytes, skipping holes of src (dst is sparse and zero there already)"""
    end = at_src + n; fi, fo = src.fileno(), dst.fileno(); pos = at_src
    while pos < end:
        try: pos = os.lseek(fi, pos, os.SEEK_DATA)
        except OSError: break                            # no data left
        if pos >= end: break
        hole = min(os.lseek(fi, pos, os.SEEK_HOLE), end)
        while pos < hole:
            k = min(hole - pos, 64 << 20); d = os.pread(fi, k, pos)
            if any(d): os.pwrite(fo, d, at_dst + pos - at_src)
            pos += k

def split(src, isc, main, blocks):
    (ia, iz), (ma, mz) = read_parts(src)
    last_usable = layout(blocks)[0]
    if last_usable - ma + 1 <= mz - ma + 1: sys.exit('the new disk is not larger')
    with open(src, 'rb') as f:
        f.seek(ia * B); open(isc, 'wb').write(f.read((iz - ia + 1) * B))
        with open(main, 'wb') as o:
            copy(f, o, ma * B, 0, (mz - ma + 1) * B); o.truncate((last_usable - ma + 1) * B)
    print(f'{main}: {mz - ma + 1} -> {last_usable - ma + 1} blocks')

def join(isc, main, out, blocks):
    first_main = (8 + os.path.getsize(isc) // B + 7) & -8
    last_usable, backup = layout(blocks)
    if os.path.getsize(main) != (last_usable - first_main + 1) * B: sys.exit(f'{main}: not of the size split made')
    parts = ((8, 8 + os.path.getsize(isc) // B - 1, KINDS[0], NAMES[0]), (first_main, last_usable, KINDS[1], NAMES[1]))
    entries = b''.join(struct.pack('<16s16sQQQ72s', uuid.UUID(k).bytes_le, name_id(n), a, z, 0, n.encode('utf-16le')) for a, z, k, n in parts).ljust(4 * B, b'\0')
    def header(me, other, table):
        h = struct.pack('<8sIIIIQQQQ16sQIII', b'EFI PART', 0x10000, 92, 0, 0, me, other, 6, last_usable, name_id('disk'), table, 128, 128, zlib.crc32(entries))
        return (h[:16] + struct.pack('<I', zlib.crc32(h)) + h[20:]).ljust(B, b'\0')
    mbr = bytearray(B); mbr[446:462] = struct.pack('<B3sB3sII', 0, b'\0\2\0', 0xee, b'\xff\xff\xff', 1, min(backup, 0xffffffff)); mbr[510:512] = b'\x55\xaa'
    with open(out, 'wb') as f:
        f.truncate(blocks * B)
        f.write(mbr + header(1, backup, 2) + entries)
        f.seek(8 * B); f.write(open(isc, 'rb').read())
        with open(main, 'rb') as m: copy(m, f, 0, first_main * B, os.path.getsize(main))
        f.seek((backup - 4) * B); f.write(entries + header(backup, 1, backup - 4))
    print(f'{out}: {blocks} blocks, iBootSystemContainer at block 8, Container at block {first_main} to {last_usable}')

if __name__ == '__main__':
    if len(sys.argv) != 6 or sys.argv[1] not in ('split', 'join'): sys.exit(__doc__)
    (split if sys.argv[1] == 'split' else join)(*sys.argv[2:5], int(sys.argv[5]))
