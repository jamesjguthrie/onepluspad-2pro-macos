#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Which parts of a UFS driver can QEMU's emulated UFS controller test? Drives it register by register (qtest, no kernel):
enable, link start, NOP, unit descriptors, SCSI reads, with the descriptor layout planned for the tablet's driver.
usage, in the doogee-qemu container: python3 ufs-qemu-probe.py   (needs no files; uses a throw-away 64 MiB disk in /tmp)"""
import hashlib, struct, subprocess, sys, time

disk = '/tmp/ufs.img'; boot = '/tmp/boot.img'
data = b''.join(hashlib.sha256(i.to_bytes(4, 'little')).digest() for i in range(64 << 15))
open(disk, 'wb').write(data); open(boot, 'wb').write(b'\x5a' * (4 << 20))
q = subprocess.Popen(['qemu-system-aarch64', '-M', 'virt,gic-version=3,highmem=on', '-cpu', 'cortex-a55', '-m', '1G', '-display', 'none', '-monitor', 'none', '-serial', 'none',
    '-nic', 'none', '-S', '-qtest', 'stdio', '-qtest-log', '/dev/null',
    '-drive', f'file={boot},if=none,id=b,format=raw', '-drive', f'file={disk},if=none,id=d,format=raw',
    '-device', 'ufs,id=u,addr=1', '-device', 'ufs-lu,bus=u,drive=b,lun=0', '-device', 'ufs-lu,bus=u,drive=d,lun=2'], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
def ask(line):
    q.stdin.write(line + '\n'); q.stdin.flush()
    while True:
        r = q.stdout.readline()
        if not r: sys.exit(f'QEMU ended at: {line}')
        if not r.startswith('IRQ'): break
    if not r.startswith('OK'): sys.exit(f'{line}: {r}')
    return r.split()[1:]
def rd(a): return int(ask(f'readl {a:#x}')[0], 16)
def wr(a, v): ask(f'writel {a:#x} {v:#x}')
def put(a, b): ask(f'write {a:#x} {len(b):#x} 0x{b.hex()}')
def get(a, n): return bytes.fromhex(ask(f'read {a:#x} {n:#x}')[0][2:])

cfg, hc = 0x4010000000 + (1 << 15), 0x10000000        # PCI device 1; its registers go to the start of the PCI window
print(f'PCI id {rd(cfg):#010x}')
wr(cfg + 0x10, hc); wr(cfg + 4, 6)
print(f'CAP {rd(hc):#x} VER {rd(hc + 8):#x}')
wr(hc + 0x34, 1); print(f'after enable: HCE {rd(hc + 0x34):#x} HCS {rd(hc + 0x30):#x}')
def uic(cmd, arg1=0, arg3=0):
    wr(hc + 0x20, 1 << 10); wr(hc + 0x94, arg1); wr(hc + 0x98, 0); wr(hc + 0x9c, arg3); wr(hc + 0x90, cmd)
    for _ in range(50):
        if rd(hc + 0x20) & (1 << 10): break
        time.sleep(0.005)
    else: return 'no completion'
    return rd(hc + 0x98) & 0xff
print('DME_SET  (vendor and speed settings):', uic(2, 0x155e << 16))
print('DME_GET  (lanes, gears):             ', uic(1, 0x1561 << 16))
print('DME_LINKSTARTUP:                     ', uic(0x16), f'HCS {rd(hc + 0x30):#x}')

utrl, ucd, buf = 0x50000000, 0x50010000, 0x50100000   # one 4 KiB command descriptor per slot: request, response at 512, PRDT at 1024
wr(hc + 0x50, utrl); wr(hc + 0x54, 0); wr(hc + 0x60, 1)
def run(upiu, direction=0, segs=(), slot=0, step=1):
    d, c = utrl + 32 * slot * step, ucd + 4096 * slot
    put(c, upiu.ljust(1024, b'\0') + b''.join(struct.pack('<QII', a, 0, n - 1) for a, n in segs))
    put(d, struct.pack('<8I', 1 << 28 | direction << 25 | 1 << 24, 0, 0xf, 0, c, 0, (512 // 4) << 16 | 512 // 4, ((1024 // 4) << 16 | len(segs)) if segs else 0))
    wr(hc + 0x58, 1 << slot)
    for _ in range(200):
        if not rd(hc + 0x58) >> slot & 1: break
        time.sleep(0.005)
    else: return 'timeout', b''
    return struct.unpack('<8I', get(d, 32))[2] & 0xff, get(c + 512, 512)
ocs, r = run(bytes(32)); print(f'NOP: OCS {ocs} answer {r[0]:#x} (0x20 wanted)')
for lun in range(3):
    ocs, r = run(bytes([0x16, 0, 0, 0, 0, 1] + [0] * 6 + [1, 2, lun, 0, 0, 0, 0, 255]).ljust(32, b'\0'))
    print(f'unit descriptor {lun}: OCS {ocs} response {r[6]} enabled {r[32 + 3]} block 2^{r[32 + 10]} blocks {int.from_bytes(r[32 + 11:32 + 19], "big")}')
def scsi(cdb, size, segs, slot=0):
    return run(bytes([1, 0x40, 2, slot, 0, 0, 0, 0, 0, 0, 0, 0]) + size.to_bytes(4, 'big') + cdb.ljust(16, b'\0'), 2, segs, slot)
for i in range(3):
    ocs, r = run(bytes([1, 0, 2, 0] + [0] * 8).ljust(32, b'\0')); print(f'TEST UNIT READY: OCS {ocs} status {r[7]:#x} sense {r[36]:#x}')
    if not r[7]: break
ocs, r = scsi(bytes([0x9e, 0x10] + [0] * 8) + (32).to_bytes(4, 'big'), 32, [(buf, 32)])
c = get(buf, 12); print(f'READ CAPACITY(16): OCS {ocs} status {r[7]} last block {int.from_bytes(c[:8], "big")} block size {int.from_bytes(c[8:], "big")}')
good = 0
# an entry of the PRDT holds at most 256 KiB
for slot, lba, blocks, segs in ((0, 1, 1, [(buf, 4096)]), (1, 77, 4, [(buf + 0x10000, 4096), (buf + 0x30000, 12288)]), (31, 1000, 256, [(buf + 0x100000 * (i + 1), 256 << 10) for i in range(4)])):
    put(segs[0][0], b'\xee' * 64)
    ocs, r = scsi(bytes([0x88, 0]) + lba.to_bytes(8, 'big') + blocks.to_bytes(4, 'big'), blocks * 4096, segs, slot)
    if ocs == 'timeout': print('READ(16): timeout'); continue
    same = len(segs) and b''.join(get(a, n) for a, n in segs)[:blocks * 4096] == data[lba * 4096:(lba + blocks) * 4096]
    good += same; print(f'READ(16) slot {slot} block {lba} count {blocks}: OCS {ocs} status {r[7]}, data {"right" if same else "WRONG"}')
print('reads right:', good, 'of 3')
q.kill()
