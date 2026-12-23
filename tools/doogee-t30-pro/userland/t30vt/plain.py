#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""plain.py MACHO   replace the pointer-authentication instructions of a thin arm64e file, in place, BEFORE it is signed.
The tablet's kernel does the same at run time in the loaded pages (arm64e-compat), and reads of the file then show the changed pages. CoreMedia checks
the signature of every plug-in each time a program looks for a decoder: after the first use it found "code or signature have been modified" (-67061)
and left ours out. With nothing left to replace, the file stays as it was signed. The rules are the ones for our kernel drivers, collection/armv82.py.
The result is for cores without pointer authentication only: it does not run on a Mac."""
import struct, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'collection'))
from armv82 import NOP, translate
HINTS = {0xd503237f, 0xd503233f, 0xd50323ff, 0xd50323bf, 0xd50320ff}      # PACIBSP, PACIASP, AUTIBSP, AUTIASP, XPACLRI: hints, NOP on these cores already

def main(path):
    d = bytearray(Path(path).read_bytes()); magic, cpu, _, _, count = struct.unpack_from('<IiiII', d)
    assert magic == 0xfeedfacf and cpu == 0x100000c, 'not a thin arm64 file'
    at, code, data = 32, [], []
    for _ in range(count):
        cmd, size = struct.unpack_from('<II', d, at)
        if cmd == 0x19:
            for i in range(struct.unpack_from('<I', d, at + 64)[0]):
                s = at + 72 + 80 * i; bytes_, offset = struct.unpack_from('<QI', d, s + 40); flags = struct.unpack_from('<I', d, s + 64)[0]
                if flags & 0x80000400: code.append((offset, offset + bytes_))
        elif cmd == 0x29:      # LC_DATA_IN_CODE: jump tables
            o, n = struct.unpack_from('<II', d, at + 8); data += [(a, a + l) for a, l, _ in struct.iter_unpack('<IHH', d[o:o + n])]
        assert cmd != 0x1d or not struct.unpack_from('<I', d, at + 12)[0] or '-s' in sys.argv, 'already signed: sign afterwards'
        at += size
    kinds = {}
    for a, e in code:
        for p in range(a, e & ~3, 4):
            if any(x <= p < y for x, y in data): continue
            w = struct.unpack_from('<I', d, p)[0]; r = (NOP, 'hint') if w in HINTS else translate(w)
            if r and r[0] != w: struct.pack_into('<I', d, p, r[0]); kinds[r[1]] = kinds.get(r[1], 0) + 1
    Path(path).write_bytes(d); print(f'{path}: replaced', ', '.join(f'{v} {k}' for k, v in sorted(kinds.items())) or 'nothing')
main(sys.argv[1])
