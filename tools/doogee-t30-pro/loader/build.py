#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the loader with a kernel and an Apple device tree appended to it.

usage: build.py TARGET KERNEL ADT OUT_IMAGE [--args "boot arguments"] [--ramdisk IMAGE, with its trust cache in IMAGE.tc | --trustcache IMAGE.tc, the disk is elsewhere] [--stock-boot BOOT.img --out-boot OUT.img]
TARGET is tablet or qemu (no watchdog). Needs clang, ld.lld and Pillow."""
import argparse, gzip, os, struct, subprocess, sys
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont
HERE = Path(__file__).resolve().parent
ap = argparse.ArgumentParser()
ap.add_argument('target', choices=('tablet', 'qemu')); ap.add_argument('kernel', type=Path); ap.add_argument('adt', type=Path)
ap.add_argument('out', type=Path); ap.add_argument('--args', default='-v panic-spin=1')
ap.add_argument('--ramdisk', type=Path); ap.add_argument('--trustcache', type=Path); ap.add_argument('--stock-boot', type=Path); ap.add_argument('--out-boot', type=Path)
a = ap.parse_args()
work = a.out.resolve().parent / f'obj-{a.target}'; work.mkdir(parents=True, exist_ok=True)

FW, FH, font = 6, 11, []
f = ImageFont.load_default_imagefont() if hasattr(ImageFont, 'load_default_imagefont') else ImageFont.load_default()
for c in range(32, 127):
    im = Image.new('1', (FW, FH)); ImageDraw.Draw(im).text((0, 0), chr(c), fill=1, font=f)
    font += [sum((1 if im.getpixel((x, y)) else 0) << (FW - 1 - x) for x in range(FW)) for y in range(FH)]
(work / 'font.h').write_text(f'#define FW {FW}\n#define FH {FH}\nstatic const unsigned char font[]={{{",".join(map(str, font))}}};\n')
(work / 'payload.h').write_text(f'#define WATCHDOG {int(a.target == "tablet")}\n#define FB_SIZE 0x30d4000UL\n')

# Kernel: every segment with addresses, taken straight from the Mach-O. No slide is applied, so no rebasing is needed.
k = a.kernel.read_bytes()
magic, cpu, sub, kind, ncmds, _, flags = struct.unpack_from('<7I', k)
if magic != 0xfeedfacf or cpu != 0x100000c or sub & 0xff == 2 or kind not in (2, 12):
    sys.exit('The kernel must be a plain arm64 Mach-O executable or kernel collection')
at, segs, entry = 32, [], None
for _ in range(ncmds):
    cmd, size = struct.unpack_from('<II', k, at)
    if cmd == 0x19:
        name = k[at + 8:at + 24].rstrip(b'\0').decode()
        va, vs, fo, fs = struct.unpack_from('<4Q', k, at + 24)
        if vs: segs.append((name, va, vs, fo, fs))
    elif cmd == 5:
        entry = struct.unpack_from('<Q', k, at + 16 + 32 * 8)[0]
    at += size
base = min(s[1] for s in segs); virt = base
end = max(s[1] + s[2] for s in segs); adt = a.adt.read_bytes()
args = a.args.encode()
if len(args) > 1023: sys.exit('Boot arguments are limited to 1023 bytes')
loaded = [s for s in segs if s[4]]
if kind == 12:  # A collection is a flat image with large holes where kexts were left out: carry only the parts that are not zero.
    if any(va - base != fo for _, va, _, fo, _ in loaded): sys.exit('The collection is not a flat image')
    P, runs = 0x4000, []
    for o in range(0, len(k), P):
        if not any(k[o:o + P]): continue
        if runs and runs[-1][1] == o: runs[-1][1] = min(o + P, len(k))
        else: runs.append([o, min(o + P, len(k))])
    loaded = [(f'part {o:#x}', base + o, e - o, o, e - o) for o, e in runs]
# The disk and its trust cache follow the kernel in memory; zero pages are left out like the collection's. The loader writes their
# addresses into the device tree.
parts, extra = [(va, vs, k, fo, fs) for _, va, vs, fo, fs in loaded], []
if a.ramdisk or a.trustcache:
    for name, data in ([('RAMDisk', a.ramdisk.read_bytes())] if a.ramdisk else []) + [('TrustCache', (a.trustcache or Path(f'{a.ramdisk}.tc')).read_bytes())]:
        P, start = 0x4000, None; at = (end + P - 1) & -P; key = name.encode().ljust(32, b'\0') + struct.pack('<I', 16) + bytes(16)
        if name == 'RAMDisk' and len(data) % 4096 or adt.count(key) != 1: sys.exit(f'{name}: not whole 4 KiB blocks, or no place in the device tree')
        for o in range(0, len(data) + P, P):
            used = o < len(data) and any(data[o:o + P])
            if used and start is None: start = o
            if not used and start is not None:
                n = min(o, len(data)) - start; parts.append((at + start, n, data, start, n)); start = None
        extra.append((at, len(data), adt.index(key) + 36)); end = at + len(data)
extra = [(0, 0, 0)] * (2 - len(extra)) + extra       # without a disk the trust cache stays the second one
# Free memory below the kernel's range: the loader writes up to 64 (base, size) pairs here (kernel: arm_vm_outside_init)
key = b'darwinboot-memory-outside'.ljust(32, b'\0') + struct.pack('<I', 1024) + bytes(1024)
outside = (adt.index(key) + 36, 64) if adt.count(key) == 1 else (0, 0)
body, off, table = b'', 128 + 1024 + 32 * len(parts), b''
for va, vs, data, fo, fs in parts:
    if va & 7: sys.exit(f'{va:#x} is not aligned')
    table += struct.pack('<4Q', va, vs, off + len(body), fs); body += data[fo:fo + fs] + bytes(-fs % 8)
adt_off = off + len(body); body += adt + bytes(-len(adt) % 8)
payload = struct.pack('<16Q', 0x4c50554e58303354, len(parts), virt, entry, end, adt_off, len(adt), off + len(body), *extra[0], *extra[1], *outside) + args.ljust(1024, b'\0') + table + body

C = ['clang', '--target=aarch64-none-elf', '-march=armv8-a', '-O2', '-ffreestanding', '-fno-stack-protector', '-fno-builtin',
     '-mgeneral-regs-only', '-mstrict-align', '-fpie', '-fvisibility=hidden', '-Wall', '-Werror', f'-I{work}']
for s in ('head.S', 'loader.c'): subprocess.check_call(C + ['-c', str(HERE / s), '-o', str(work / f'{s}.o')])
subprocess.check_call(['ld.lld', '-static', '--no-dynamic-linker', '-T', str(HERE / 'loader.ld'), '--oformat', 'binary', '-o', str(work / 'loader.bin'),
                       str(work / 'head.S.o'), str(work / 'loader.c.o')])
code = bytearray((work / 'loader.bin').read_bytes())
size, = struct.unpack_from('<Q', code, 16); code += bytes(size - len(code))
image = code + payload; image += bytes(-len(image) % 4096)
struct.pack_into('<Q', image, 16, len(image))
a.out.write_bytes(image)
print(f'kernel {base:#x}..{end:#x} entry {entry:#x}, {len(parts)} segments, disk {extra[0][1]:#x}, image {len(image)} bytes, outside memory list {"yes" if outside[0] else "no"}')

if a.stock_boot:
    st = a.stock_boot.read_bytes()
    if st[:8] != b'ANDROID!' or struct.unpack_from('<I', st, 40)[0] != 4: sys.exit('Expected a version 4 boot image')
    up = lambda x: (x + 4095) & ~4095
    ks, rs = struct.unpack_from('<II', st, 8); rd = st[4096 + up(ks):4096 + up(ks) + rs]
    if st[-64:-60] != b'AVBf': sys.exit('Expected a verification footer at the end of the boot image')
    vb, vs = struct.unpack('>QQ', st[-64 + 20:-64 + 36]); meta = st[vb:vb + vs]
    z = gzip.compress(bytes(image), 9, mtime=0); o = 4096 + up(len(z)); at = max(vb, up(o + rs))
    if at + up(vs) > len(st) - 4096: sys.exit('The image does not fit in the boot partition')
    new = bytearray(st); new[4096:at] = bytes(at - 4096)
    if at != vb:      # larger than the stock image: its verification data moves behind ours (as before, it does not match: unlocked only)
        new[at:at + up(vs)] = meta.ljust(up(vs), b'\0'); struct.pack_into('>QQ', new, len(new) - 64 + 12, at, at)
    struct.pack_into('<I', new, 8, len(z)); struct.pack_into('<I', new, 1580, 0)
    new[4096:4096 + len(z)] = z; new[o:o + rs] = rd
    a.out_boot.write_bytes(new); print(f'boot image {len(new)} bytes, kernel part {len(z)}, verification data at {at:#x}')
