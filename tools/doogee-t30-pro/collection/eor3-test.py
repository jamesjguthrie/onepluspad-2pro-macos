#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Test armv82.py's EOR3 replacement (macOS: needs clang and objdump). usage: eor3-test.py
1. For every choice of registers among v0-v3 (all ways of being equal) and 200 random ones: the replacement, run on a model of the
   registers, gives what EOR3 gives, and changes no other register.
2. EOR3, EOR and B encodings equal the assembler's."""
import os, random, re, subprocess, sys, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import armv82

def run(words, regs):
    r = list(regs)
    for w in words:
        assert w & 0xffe0fc00 == 0x6e201c00, hex(w)
        r[w & 31] = r[w >> 5 & 31] ^ r[w >> 16 & 31]
    return r

def eor3(d, n, m, a): return 0xce000000 | m << 16 | a << 10 | n << 5 | d

cases = [(d, n, m, a) for d in range(4) for n in range(4) for m in range(4) for a in range(4)]
rnd = random.Random(1); cases += [tuple(rnd.randrange(32) for _ in range(4)) for _ in range(200)]
bad = 0
for d, n, m, a in cases:
    w = eor3(d, n, m, a); assert armv82.is_eor3(w) and not armv82.translate(w)
    regs = [rnd.getrandbits(128) for _ in range(32)]
    want = list(regs); want[d] = regs[n] ^ regs[m] ^ regs[a]
    if run(armv82.eor3_words(w), regs) != want: bad += 1; print('WRONG', d, n, m, a)
print(f'model: {len(cases) - bad} of {len(cases)} right')

asm, mine = [], []
for d, n, m, a in cases[256:]:
    asm.append(f'eor3 v{d}.16b, v{n}.16b, v{m}.16b, v{a}.16b'); mine.append(eor3(d, n, m, a))
    for w in armv82.eor3_words(eor3(d, n, m, a)):
        asm.append(f'eor v{w & 31}.16b, v{w >> 5 & 31}.16b, v{w >> 16 & 31}.16b'); mine.append(w)
for off in (4, -4, 1 << 20, -(1 << 20), (1 << 27) - 4, -(1 << 27)):
    at = len(mine) * 4; asm.append(f'b .{off:+d}'); mine.append(armv82.branch(at, at + off))
with tempfile.TemporaryDirectory() as t:
    open(f'{t}/a.s', 'w').write('\n'.join(asm) + '\n')
    subprocess.run(['clang', '-c', '-target', 'arm64-apple-macos', '-march=armv8.2-a+sha3', f'{t}/a.s', '-o', f'{t}/a.o'], check=True)
    out = subprocess.run(['objdump', '-d', f'{t}/a.o'], capture_output=True, text=True, check=True).stdout
theirs = [int(x, 16) for x in re.findall(r'^\s*[0-9a-f]+:\s+([0-9a-f]{8})\s', out, re.M)]
diff = sum(x != y for x, y in zip(mine, theirs)) + abs(len(mine) - len(theirs))
print(f'encodings: {len(mine) - diff} of {len(mine)} equal the assembler\'s')
try: armv82.branch(0, 1 << 27); sys.exit('branch out of range not refused')
except ValueError: pass
sys.exit(1 if bad or diff else 0)
