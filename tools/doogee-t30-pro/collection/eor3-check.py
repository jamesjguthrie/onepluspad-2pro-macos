#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check link.py's EOR3 stubs in a linked collection against Apple's. usage: eor3-check.py ORIGINAL_KC LINKED_KC KC_TOOLS_DIR BUNDLE_ID
For each EOR3 of the kext in ORIGINAL_KC: the same place in LINKED_KC branches into a stub, and the stub, run on a model of the vector
registers from there, gives what the EOR3 gives (with every later EOR3 of its run) and branches back right after the run."""
import random, struct, sys
from pathlib import Path
sys.path.insert(0, sys.argv[3]); sys.path.insert(0, str(Path(__file__).parent))
import fileset_kc, armv82
old, new = (fileset_kc.Kernelcache(Path(p).read_bytes()) for p in sys.argv[1:3]); name = sys.argv[4]
text = lambda kc: next(s for s in kc.macho(name)['segments'] if s['name'] == '__TEXT_EXEC')
a, b = text(old), text(new); shift = b['va'] - a['va']
word = lambda kc, va: struct.unpack_from('<I', kc.data, va - kc.base)[0]
words = struct.unpack_from(f'<{a["size"] // 4}I', old.data, a['va'] - old.base)
sites = [a['va'] + 4 * i for i, w in enumerate(words) if armv82.is_eor3(w)]
inside = lambda va: b['va'] <= va < b['va'] + b['size']
rnd = random.Random(2); bad = 0
for va in sites:
    regs = [rnd.getrandbits(128) for _ in range(32)]; want = list(regs); k = va
    while k < a['va'] + a['size'] and armv82.is_eor3(w := word(old, k)):
        want[w & 31] = want[w >> 5 & 31] ^ want[w >> 16 & 31] ^ want[w >> 10 & 31]; k += 4
    back = k + shift; pc = va + shift; r = list(regs); steps = 0
    w = word(new, pc)
    if w & 0xfc000000 != 0x14000000: print(f'{pc:#x}: not a branch'); bad += 1; continue
    while steps < 1000:
        w = word(new, pc); steps += 1
        if w & 0xfc000000 == 0x14000000:
            to = pc + ((w & 0x3ffffff) ^ 0x2000000) * 4 - (1 << 27) if w & 0x2000000 else pc + (w & 0x3ffffff) * 4
            if inside(to) and steps > 1: pc = to; break
            if inside(to) and steps == 1 or not inside(to) and steps > 1: print(f'{va + shift:#x}: odd branch at {pc:#x}'); bad += 1; break
            pc = to; continue
        if w & 0xffe0fc00 != 0x6e201c00: print(f'{pc:#x}: unexpected {w:#010x} in the stub'); bad += 1; break
        r[w & 31] = r[w >> 5 & 31] ^ r[w >> 16 & 31]; pc += 4
    if pc != back or r != want: print(f'{va + shift:#x}: WRONG (back to {pc:#x}, expected {back:#x})'); bad += 1
left = sum(armv82.is_eor3(w) for w in struct.unpack_from(f'<{b["size"] // 4}I', new.data, b['va'] - new.base))
print(f'{name}: {len(sites) - bad} of {len(sites)} EOR3 right through their stubs; EOR3 left in its code: {left}')
sys.exit(1 if bad or left or not sites else 0)
