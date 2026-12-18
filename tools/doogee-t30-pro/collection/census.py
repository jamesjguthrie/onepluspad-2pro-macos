#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""List the instructions in a kernel collection's kexts that a Cortex-A55 cannot decode.

usage: census.py KC KC_TOOLS_DIR [BUNDLE_ID ...]   (no IDs: every kext but the kernel)
Needs llvm-objcopy and llvm-objdump. Constant tables inside __text show up as unknown or odd words too."""
import collections, plistlib, re, subprocess, sys, tempfile
from pathlib import Path
sys.path.insert(0, sys.argv[2])
import fileset_kc
kc = fileset_kc.Kernelcache(Path(sys.argv[1]).read_bytes())
names = sys.argv[3:] or [n for n in kc.entries if n != 'com.apple.kernel']


def disassemble(elf, *flags):
    out = {}
    text = subprocess.run(['llvm-objdump', '-D', '--no-show-raw-insn', *flags, elf], capture_output=True, text=True, check=True).stdout
    for line in text.splitlines():
        m = re.match(r'\s*([0-9a-f]+):\s+(\S+)\s*(.*)', line)
        if m: out[int(m[1], 16)] = (m[2], m[3])
    return out


total = collections.Counter(); where = collections.defaultdict(set); examples = {}
with tempfile.TemporaryDirectory() as t:
    for name in names:
        for seg in kc.macho(name)['segments']:
            for sec in seg['sections']:
                if seg['name'] != '__TEXT_EXEC' or sec['name'] != '__text' or not sec['size']: continue
                at = sec['va'] - kc.base
                Path(t, 'a.bin').write_bytes(kc.data[at:at + sec['size']])
                subprocess.run(['llvm-objcopy', '-I', 'binary', '-O', 'elf64-littleaarch64', f'{t}/a.bin', f'{t}/a.o'], check=True)
                plain = disassemble(f'{t}/a.o', '--mcpu=cortex-a55'); full = disassemble(f'{t}/a.o', '--mattr=+all')
                for a, (op, args) in plain.items():
                    if op == '<unknown>' and full.get(a, (op,))[0] not in ('<unknown>', 'udf'):
                        f, rest = full[a]
                        key = f if f not in ('msr', 'mrs', 'sys') else f'{f} {rest}'
                        total[key] += 1; where[key].add(name); examples.setdefault(key, (name, hex(sec['va'] + a), rest))
for key, n in total.most_common():
    print(f'{n:8} {key:28} in {len(where[key]):3} kexts, e.g. {examples[key]}')
