#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""What would be on the flash chip after a power cut? usage (macOS): ufs-powercut.py DISK.img CUTS SEED WRITES.log [WRITES2.log ...]
DISK.img: the system disk before the first log. WRITES.log: from loader/qemu.py with UFSRW=1, in the order of the starts; cuts are made in the last one.
A cut keeps every write before the last flush. Of the writes after it, which the chip may still have had in its cache, it keeps none, all or a random
part (also parts of one write). Each result must pass fsck_apfs, and hold every file that rootdisk/tests/persist.c had saved by then, with the right contents.
Also checks that no write went outside the window. KEEP=N:FILE saves the main container after cut N. NOFLUSH=1 (control, must fail): the chip ignores every flush."""
import os, random, re, struct, subprocess, sys, tempfile
from pathlib import Path
B = 4096; AT, SIZE = 358400 + 6144 * 256, 3072 * 256       # the window in the emulated chip, in blocks
disk, cuts, seed, logs = Path(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3]), sys.argv[4:]
rnd = random.Random(seed)
def entries(path):
    d = memoryview(Path(path).read_bytes()); magic, _, n, size = struct.unpack_from('<QQQI', d)
    assert magic == 0x6a736677736872 and size == B, 'not a write log'
    at, out = B, []
    while at + B <= len(d):
        sector, count, flags, _ = struct.unpack_from('<4Q', d, at)
        if flags & ~15 or (not count and not flags) or at + B + count * B > len(d): break
        data = None if flags & 4 else d[at + B:at + B + count * B]
        out.append((sector, count, flags, data)); at += B + (0 if flags & 4 else count * B)
    assert len(out) >= n, f'{path}: {len(out)} of {n} entries'
    return out
def contents(k):
    v = k * 2654435761 & 0xffffffff | 1; size = 4096 + (k * 7919 & 0xffffffff) % 50 * 5003; o = bytearray()
    while len(o) < size: v ^= v << 13 & 0xffffffff; v ^= v >> 17; v ^= v << 5 & 0xffffffff; o += struct.pack('<I', v)
    o[:16] = b'T30PERSIST\0\0' + struct.pack('<I', k); return bytes(o[:size])
g = disk.open('rb'); g.seek(2 * B + 128); e = g.read(128); first, last = struct.unpack_from('<QQ', e, 32)       # the main container is partition 2
size = last + 1 - first
T = Path(tempfile.mkdtemp(prefix='powercut')); base = T / 'base.img'
with base.open('wb') as o: g.seek(first * B); [o.write(g.read(1 << 20 if i < (size >> 8) else (size & 255) * B)) for i in range((size >> 8) + 1)]
all_ = [entries(l) for l in logs]; writes = [w for l in all_ for w in l if w[1]]
outside = [w for w in writes if w[0] < AT or w[0] + w[1] > AT + SIZE]
print(f'{len(writes)} writes, {sum(w[1] for w in writes) * B >> 20} MiB, {sum(1 for l in all_ for w in l if w[2] & 1)} flushes, {sum(1 for w in writes if w[2] & 2)} written through; outside the window: {len(outside)}')
def put(f, sector, data):
    at = sector - AT - first
    if 0 <= at and at + len(data) // B <= size: f.seek(at * B); f.write(data)
with base.open('r+b') as f:
    for l in all_[:-1]:
        for s, c, fl, d in l:
            if c and d is not None: put(f, s, d)
log = all_[-1]; marks = []       # marks: (position, file number) of the first block of each file
for l, is_last in [(l, l is log) for l in all_]:
    for i, (s, c, fl, d) in enumerate(l):
        if d is None: continue
        for b in range(c):
            if bytes(d[b * B:b * B + 12]) == b'T30PERSIST\0\0': marks.append((i if is_last else -1, struct.unpack_from('<I', d, b * B + 12)[0]))
def run(*a): return subprocess.run(a, capture_output=True, text=True)
bad = len(outside); start = [i for i, k in marks if i >= 0]; before = [i for i in range(1, len(log)) if log[i][2] & 1 and log[i - 1][1]]; kinds = ('none', 'all', 'part', 'part', 'torn')
for n in range(cuts):
    # a third just before a flush (most writes open), a third while files are being saved, the rest anywhere; the last one is the end of the log
    p = len(log) if n == cuts - 1 else rnd.choice(before) if n % 3 == 0 else rnd.randrange(min(start), max(start)) if start and n % 3 == 1 else rnd.randrange(1, len(log)); kind = kinds[n % 5]
    flushed = -1 if os.environ.get('NOFLUSH') else max([i for i in range(p) if log[i][2] & 1], default=-1)
    img = T / 'cut.img'; img.unlink(missing_ok=True); subprocess.check_call(['cp', '-c', base, img]); lost = open_ = 0
    with img.open('r+b') as f:
        for i, (s, c, fl, d) in enumerate(log[:p]):
            if not c or d is None: continue
            if i < flushed or fl & 2: put(f, s, d); continue
            open_ += 1
            if kind == 'all' or kind == 'part' and rnd.random() < .5: put(f, s, d)
            elif kind == 'torn' and rnd.random() < .7:
                for b in range(c):
                    if rnd.random() < .6: put(f, s + b, d[b * B:b * B + B])
            else: lost += 1
    if os.environ.get('KEEP', '').split(':')[0] == str(n): subprocess.check_call(['cp', '-c', img, os.environ['KEEP'].split(':')[1]])
    need = max([k for i, k in marks if i < p], default=0)      # file k is begun only when k - 1 is safe
    why = []; att = run('hdiutil', 'attach', '-nobrowse', '-nomount', '-readonly', '-imagekey', 'diskimage-class=CRawDiskImage', str(img)); have = -1
    devs = re.findall(r'(/dev/disk\d+)\s+(?:EF57347C\S*)?', att.stdout)
    if att.returncode or not devs: why.append('not attached: ' + (att.stderr or att.stdout).strip()[:100])
    else:
        c = run('fsck_apfs', '-n', devs[0]); text = c.stdout + c.stderr
        if c.returncode or 'appears to be OK' not in text: why.append(f'fsck {c.returncode}: ' + '; '.join(l for l in text.splitlines() if 'rror' in l or 'nvalid' in l or 'arning' in l)[:300])
        data = next((v for v in re.findall(r'(/dev/disk\d+s\d+)', att.stdout) if 'Volume Name:               Data' in run('diskutil', 'info', v).stdout), None)
        m = T / 'm'; m.mkdir(exist_ok=True)
        r = run('diskutil', 'mount', 'readOnly', 'nobrowse', '-mountPoint', str(m), data) if data else None
        if not r or r.returncode: why.append('Data not mounted: ' + (r.stdout + r.stderr if r else att.stdout).strip()[:200])
        else:
            files = sorted((m / 'private/var/db/t30persist').glob('f.*')) if (m / 'private/var/db/t30persist').is_dir() else []
            nums = [int(x.name[2:]) for x in files]; have = len(nums)
            if nums != list(range(have)): why.append('a file is missing in between')
            if have < need: why.append(f'SAVED FILES LOST: {have} of {need}')
            why += [f'file {k} wrong' for k, x in zip(nums, files) if x.read_bytes() != contents(k)]
            run('diskutil', 'unmount', 'force', str(m))
        run('hdiutil', 'detach', '-force', devs[0])
    bad += bool(why); print(f'cut {n}: at {p} of {len(log)}, {open_} writes not yet safe, {kind}: {lost} lost; {have} files, {need} were promised: {"; ".join(why) or "OK"}', flush=True)
subprocess.run(['rm', '-rf', str(T)]); print(f'POWERCUT: {"FAILED, " + str(bad) + " bad" if bad else "PASSED"}, {cuts} cuts'); sys.exit(bool(bad))
