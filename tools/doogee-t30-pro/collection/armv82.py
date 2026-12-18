# SPDX-License-Identifier: BSD-2-Clause-Patent AND MIT
"""Rewrite arm64e kext code, one instruction for one, for cores without pointer authentication (Cortex-A55/A76, ARMv8.2).

Idea and most of the table: ProjectMalum's malum-xlate (MIT, Copyright (c) 2026 cam396). Without keys a signed pointer is the pointer, so
signing, authenticating and stripping become NOP and the authenticating branches become plain ones. PACIBSP, BTI and the other hints already
do nothing on these cores. This gives compatibility, not the protection the instructions are for.
"""
NOP = 0xd503201f


def translate(w):
    """The replacement for the instruction word W and its kind, or None if it stays."""
    if w in (0xd65f0bff, 0xd65f0fff): return 0xd65f03c0, 'ret'                                  # RETAA, RETAB
    if w & 0xfffff800 == 0xd71f0800 or w & 0xfffff81f == 0xd61f081f: return 0xd61f0000 | w & 0x3e0, 'br'     # BRA[AB], BRA[AB]Z
    if w & 0xfffff800 == 0xd73f0800 or w & 0xfffff81f == 0xd63f081f: return 0xd63f0000 | w & 0x3e0, 'blr'    # BLRA[AB], BLRA[AB]Z
    if w & 0xffffe000 == 0xdac10000 or w & 0xffffe3e0 == 0xdac123e0 or w & 0xfffffbe0 == 0xdac143e0:
        return NOP, 'pac'                                                                       # PAC*/AUT*, their zero forms, XPACI/XPACD
    if w & 0xffe0fc00 == 0x9ac03000: return 0xaa1f03e0 | w & 31, 'pacga'                        # PACGA -> MOV Xd, XZR
    if w & 0xff200400 == 0xf8200400:                                                            # LDRAA, LDRAB
        offset = (w >> 12 & 0x1ff) - (w >> 22 & 1) * 512
        offset, regs = offset * 8, w & 0x3ff
        if w >> 11 & 1:                                                                         # with write-back
            if -256 <= offset < 256: return 0xf8400c00 | (offset & 0x1ff) << 12 | regs, 'ldra'
        elif offset >= 0: return 0xf9400000 | offset // 8 << 10 | regs, 'ldra'
        elif offset >= -256: return 0xf8400000 | (offset & 0x1ff) << 12 | regs, 'ldra'
        raise ValueError(f'LDRAA/LDRAB offset {offset} has no one-instruction equivalent')
    if w & 0xffffffe0 == 0xd51b42a0 or w & 0xfffff0ff == 0xd503405f: return NOP, 'dit'          # MSR DIT
    if w & 0xffffffe0 == 0xd53b42a0: return 0xaa1f03e0 | w & 31, 'dit'                          # MRS Xt, DIT -> MOV Xt, XZR
    if w == 0xd50330ff: return 0xd5033fdf, 'sb'                                                 # SB -> ISB
    return None


# SHA-3's EOR3 has no one-instruction equivalent: link.py moves it into a stub (eor3_words) and branches there and back (branch).
def is_eor3(w): return w & 0xffe08000 == 0xce000000                                         # EOR3 Vd.16B, Vn.16B, Vm.16B, Va.16B


def eor3_words(w):
    """Two EOR Vd.16B (or none) that leave Vd = Vn ^ Vm ^ Va, as EOR3 does, for any registers equal to each other."""
    d, n, m, a = w & 31, w >> 5 & 31, w >> 16 & 31, w >> 10 & 31
    eor = lambda x, y: 0x6e201c00 | y << 16 | x << 5 | d                                      # EOR Vd.16B, Vx.16B, Vy.16B
    for z, x, y in ((a, n, m), (m, n, a), (n, m, a)):                                         # the last one read must not be Vd:
        if z != d: return [eor(x, y), eor(d, z)]                                              # the first EOR has overwritten it
    return []                                                                                 # all four the same: Vd ^ Vd ^ Vd = Vd


def branch(at, to, link=False):
    """B (or BL) at address AT to address TO"""
    off = to - at
    if off % 4 or not -(1 << 27) <= off < 1 << 27: raise ValueError(f'no branch from {at:#x} to {to:#x}')
    return (0x94000000 if link else 0x14000000) | off >> 2 & 0x3ffffff
