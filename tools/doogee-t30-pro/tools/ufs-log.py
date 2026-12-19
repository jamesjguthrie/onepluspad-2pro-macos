#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The console texts that drivers/T30Ufs.cpp saved (t30-ufs-log=1). usage: ufs-log.py LAST_8_MIB_OF_THE_WINDOW [OUTDIR]   lists them, and writes
start-N.txt (and start-N-panic.txt: the console's last text at a panic in that start)"""
import struct, sys
from pathlib import Path
d = Path(sys.argv[1]).read_bytes(); S = 1 << 20; assert len(d) == 8 * S, 'must be 8 MiB'
logs = sorted((n, i, size, lost) for i in range(8) for m, n, size, lost in [struct.unpack_from('<8s3Q', d, i * S)] if m == b'T30LOG1\0' and size <= S - 4096)
for n, i, size, lost in logs:
    t = d[i * S + 4096:i * S + 4096 + size]; print(f'start {n}: {size} bytes, {lost} lost, last line: {t.decode("latin1").rstrip().splitlines()[-1][:110] if t.strip() else "-"}')
    if len(sys.argv) > 2: Path(sys.argv[2]).mkdir(parents=True, exist_ok=True); (Path(sys.argv[2]) / f'start-{n}.txt').write_bytes(t)
if not logs: print('no saved log')
P = 16 * 4096      # a panic's text: the last 16 blocks of a place, { "T30PANIC", start, bytes, us, saves }, then the text (drivers/T30Ufs.cpp)
for n, i, size, lost in logs:
    m, pn, pb, us, saves = struct.unpack_from('<8s4Q', d, i * S + S - P)
    if m != b'T30PANIC' or pn != n or pb > P - 4096: continue
    t = d[i * S + S - P + 4096:i * S + S - P + 4096 + pb]
    print(f'start {n}: PANIC text saved, {pb} bytes, {us / 1e6:.3f} s after the kernel started, save {saves}; first panic line:',
          next((l for l in t.decode('latin1').splitlines() if l.startswith('panic(')), '-')[:110])
    if len(sys.argv) > 2: (Path(sys.argv[2]) / f'start-{n}-panic.txt').write_bytes(t)
