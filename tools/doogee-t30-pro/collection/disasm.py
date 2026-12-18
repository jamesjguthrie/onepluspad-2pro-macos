#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Disassemble one kext of a collection with its own and the kernel's symbol names.  usage: disasm.py KC KC_TOOLS_DIR BUNDLE_ID [SYMBOL ...]"""
import re, subprocess, sys, tempfile
from pathlib import Path
sys.path.insert(0, sys.argv[2])
import fileset_kc
kc = fileset_kc.Kernelcache(Path(sys.argv[1]).read_bytes()); name = sys.argv[3]
syms = {}
for n in ('com.apple.kernel', name):
    for s, kind, sect, desc, value in kc.symbols(kc.macho(n)):
        if value and not kind & 0xe0: syms[value] = s
site = {s[0]: s[2] for s in kc.chained_sites()}
text = next(x for s in kc.macho(name)['segments'] for x in s['sections'] if x['segment' if 'segment' in x else 'name'] in ('__TEXT_EXEC', '__text') and x['name'] == '__text' and s['name'] == '__TEXT_EXEC')
with tempfile.TemporaryDirectory() as t:
    at = text['va'] - kc.base
    Path(t, 'a.bin').write_bytes(kc.data[at:at + text['size']])
    subprocess.run(['llvm-objcopy', '-I', 'binary', '-O', 'elf64-littleaarch64', f'{t}/a.bin', f'{t}/a.o'], check=True)
    out = subprocess.run(['llvm-objdump', '-D', '--no-show-raw-insn', '--mattr=+all', f'--adjust-vma={text["va"]:#x}', f'{t}/a.o'], capture_output=True, text=True, check=True).stdout
show, want = not sys.argv[4:], set(sys.argv[4:]); page = {}
for line in out.splitlines():
    m = re.match(r'\s*([0-9a-f]+):\s+(\S+)\s*(.*)', line)
    if not m: continue
    va, op, args = int(m[1], 16), m[2], re.sub(r'<.*', '', m[3])
    if va in syms:
        if sys.argv[4:]: show = syms[va] in want
        if show: print(f'\n{syms[va]}:')
    note = ''
    if op == 'adrp':
        r, v = args.split(',')[:2]; page[r] = int(v.strip().split()[0], 16)
    elif m2 := re.match(r'(?:add|ldr\w*|str\w*)', op):
        q = re.search(r'\b(x\d+)(?:, #(0x[0-9a-f]+|\d+))?\]?$', args)
        if q and q[1] in page:
            t_ = page[q[1]] + int(q[2] or '0', 0); p = site.get(t_)
            note = f'; {t_:#x} {syms.get(t_, "")}' + (f' -> {syms.get(p, hex(p))}' if p else '')
    elif op in ('b', 'bl'):
        note = '; ' + syms.get(int(args.split()[0], 16), '')
    if show: print(f'{va:#x}: {op:8} {args} {note}')
