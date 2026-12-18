#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Write data into a partition through the bootloader's fastboot, in Android sparse pieces of at most one download (64 MiB). ASK THE USER BEFORE.
# usage: fbsparse.py PART MIB=FILE [MIB=FILE ...]   each FILE (.zst is unpacked on the fly) goes to PART from MIB MiB on, in the order given
# Zero blocks go as FILL chunks, the rest of the partition as DONT_CARE (the bootloader skips those, it does not erase).
# NOREBOOT=1: stay in fastboot afterwards (for a further write). SIM=IMAGEFILE: no USB; apply the pieces to IMAGEFILE the way lk_b does (its code read on 2026-12-18: 64-bit block positions,
#   FILL size counted in 32 bits, every chunk checked against the partition, written blocks must equal total_blks)
import os, struct, subprocess, sys, time, hashlib
BS = 4096; MiB = 1 << 20; RAW, FILL, DC = 0xCAC1, 0xCAC2, 0xCAC3
PARTS = {'super': 0x240000000, 'boot_a': 0x4000000,   # from the GPT; only these may be written
         'metadata': 0x2000000, 'userdata': 0x38fd7f8000}
FILLMAX = 1 << 30                                      # lk counts a FILL chunk's bytes in 32 bits

def blocks(path):                                      # the file in pieces of 4 MiB, the last one padded to a block
    p = subprocess.Popen(['zstd', '-dcq', path], stdout=subprocess.PIPE) if path.endswith('.zst') else None
    f = p.stdout if p else open(path, 'rb')
    while True:
        b = bytearray()
        while len(b) < 4 * MiB:
            x = f.read(4 * MiB - len(b))
            if not x: break
            b += x
        if not b: break
        if len(b) % BS: b += bytes(BS - len(b) % BS)
        yield bytes(b)
    if p and p.wait(): sys.exit('zstd failed')

def pieces(start, path, total, limit):
    """sparse images, each at most limit bytes, that together write path from block start on"""
    zero = bytes(BS); blk = start; ch = []; size = 28; first = start; h = hashlib.sha256(); n = 0
    def piece():
        c = ([(DC, first, b'')] if first else []) + ch
        if blk < total: c.append((DC, total - blk, b''))
        out = [struct.pack('<IHHHHIIII', 0xed26ff3a, 1, 0, 28, 12, BS, total, len(c), 0)]
        for t, k, d in c:
            d = b''.join(d) if isinstance(d, list) else d; out += [struct.pack('<HHII', t, 0, k, 12 + len(d)), d]
        s = b''.join(out); assert len(s) <= limit; return s
    for buf in blocks(path):
        h.update(buf); n += len(buf)
        for i in range(0, len(buf), BS):
            b = buf[i:i + BS]; z = b == zero
            if blk + 1 > total: sys.exit('does not fit into the partition')
            if ch and ch[-1][0] == (FILL if z else RAW) and (not z and size + BS + 24 <= limit or z and (ch[-1][1] + 1) * BS < FILLMAX):
                t, k, d = ch[-1]; ch[-1] = (t, k + 1, d)
                if not z: d.append(b); size += BS
            else:
                need = 12 + (4 if z else BS)
                if size + need + 24 > limit or len(ch) > 60000:
                    yield piece(); ch = []; size = 28; first = blk
                ch.append((FILL, 1, struct.pack('<I', 0)) if z else (RAW, 1, [b])); size += need
            blk += 1
    if ch: yield piece()
    print(f'{path}: {n} bytes from block {start}, SHA-256 {h.hexdigest()[:16]}', flush=True)

def simulate(img, s, part):                            # what lk_b's sparse writer does with one download
    m, maj, mi, fh, chs, bs, tb, tc, _ = struct.unpack('<IHHHHIIII', s[:28])
    assert m == 0xed26ff3a and fh == 28 and chs == 12 and tb * bs <= part, 'header'
    p = 28; x = 0
    for _ in range(tc):
        t, _, k, ts = struct.unpack('<HHII', s[p:p + 12]); d = s[p + 12:p + ts]; p += ts
        assert part // bs >= k and (x + k) * bs <= part and tb - x >= k, 'chunk bounds'
        if t == RAW:
            assert ts == 12 + (k * bs & 0xffffffff); img.seek(x * bs); img.write(d)
        elif t == FILL:
            assert ts == 16 and k * bs < 1 << 32; img.seek(x * bs); img.write(d * (k * bs // 4))
        elif t == DC: assert ts == 12
        else: raise AssertionError('type')
        x += k
    assert x == tb and p == len(s), 'written blocks'

def usb():
    import usb.core, usb.util, usb.backend.libusb1 as l1
    be = l1.get_backend(find_library=lambda n: '/opt/homebrew/lib/libusb-1.0.dylib')
    def find():
        for d in usb.core.find(find_all=True, backend=be, idVendor=0x0e8d, idProduct=0x201c):
            try:
                for c in d:
                    for i in c:
                        if (i.bInterfaceClass, i.bInterfaceSubClass, i.bInterfaceProtocol) == (0xff, 0x42, 3): return d, i
            except usb.core.USBError: pass
    t = time.time(); h = None
    while time.time() - t < 60 and not h: h = find(); time.sleep(.1)
    if not h: sys.exit('no bootloader')
    d, i = h; o = next(e for e in i if not e.bEndpointAddress & 0x80).bEndpointAddress; n = next(e for e in i if e.bEndpointAddress & 0x80).bEndpointAddress
    usb.util.claim_interface(d, i.bInterfaceNumber)
    def rd(quiet=False):
        while True:
            x = bytes(d.read(n, 512, 900000)).decode('latin1')
            if not quiet or x[:4] not in ('OKAY', 'DATA'): print('<', x.strip(), flush=True)
            if x[:4] != 'INFO': return x
    def cmd(c, quiet=False):
        if not quiet: print('>', c, flush=True)
        d.write(o, c.encode(), 5000); return rd(quiet)
    def send(s):
        if cmd('download:%08x' % len(s), True) != 'DATA%08x' % len(s): sys.exit('download refused')
        for p in range(0, len(s), MiB): d.write(o, s[p:p + MiB], 30000)
        if not rd(True).startswith('OKAY'): sys.exit('download failed')
    return cmd, send

def main():
    a = sys.argv[1:]
    if len(a) < 2 or a[0] not in PARTS or not all('=' in x for x in a[1:]): sys.exit(open(__file__).read().split('\n')[2])
    part = a[0]; size = PARTS[part]; total = size // BS; sim = os.environ.get('SIM')
    if sim:
        img = open(sim, 'r+b'); limit = 0x4000000
        def flash(s): simulate(img, s, size)
    else:
        cmd, send = usb()
        if cmd('getvar:product') != 'OKAYtb8781p1_64' or cmd('getvar:unlocked') != 'OKAYyes': sys.exit('wrong device state')
        m = cmd('getvar:max-download-size'); limit = int(m[4:], 0) if m.startswith('OKAY') else 0
        if limit < 16 * MiB: sys.exit('no usable download size')
        def flash(s):
            send(s); r = cmd('flash:' + part, True)
            if not r.startswith('OKAY'): print('FLASH REFUSED', r); cmd('reboot'); sys.exit(1)
    t = time.time(); k = 0; sent = 0
    for x in a[1:]:
        mib, path = x.split('=', 1)
        for s in pieces(int(mib) * MiB // BS, path, total, limit):
            flash(s); k += 1; sent += len(s)
            if k % 10 == 0: print(f'{k} pieces, {sent // MiB} MiB sent, {time.time() - t:.0f} s', flush=True)
    print(f'FLASH OK: {k} pieces, {sent // MiB} MiB sent, {time.time() - t:.0f} s', flush=True)
    if not sim and not os.environ.get('NOREBOOT'): cmd('reboot')
main()
