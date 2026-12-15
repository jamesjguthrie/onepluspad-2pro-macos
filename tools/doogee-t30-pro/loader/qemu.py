#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run a qemu-target image on QEMU's virt machine with the tablet's memory map. The framebuffer is ordinary memory
at the tablet's address; it is saved as a picture at the end.  usage: qemu.py IMAGE OUTDIR [SECONDS] [CPU]"""
import json, os, socket, subprocess, sys, time
from pathlib import Path
from PIL import Image
img, out = sys.argv[1], Path(sys.argv[2]); secs = float(sys.argv[3]) if len(sys.argv) > 3 else 20
cpu = sys.argv[4] if len(sys.argv) > 4 else 'cortex-a55'
out.mkdir(parents=True, exist_ok=True)
q = subprocess.Popen(['qemu-system-aarch64', '-M', 'virt,gic-version=3,highmem=on', '-cpu', f'{cpu},cntfrq=13000000', '-m', '8G',
    '-nographic', '-monitor', 'none', '-serial', f'file:{out}/serial.txt', '-no-reboot', '-kernel', img, '-nic', 'none',
    '-d', 'guest_errors,int', '-D', f'{out}/qemu.log', *(['-dtb', os.environ['DTB']] if os.environ.get('DTB') else []), '-qmp', f'unix:{out}/qmp,server=on,wait=off'])
time.sleep(secs)
s = socket.socket(socket.AF_UNIX); s.connect(f'{out}/qmp'); f = s.makefile('rw')
def cmd(name, **args):
    f.write(json.dumps({'execute': name, 'arguments': args}) + '\n'); f.flush()
    while True:
        r = json.loads(f.readline())
        if 'return' in r or 'error' in r: return r
f.readline(); cmd('qmp_capabilities'); cmd('stop')
(out / 'regs.txt').write_text(cmd('human-monitor-command', **{'command-line': 'info registers'})['return'])
# Symbolised registers and call chain, read through the guest's own translation.
import bisect, re
syms = []
for l in subprocess.run(['llvm-nm', '-n', '--defined-only', '/kernel'], capture_output=True, text=True).stdout.splitlines():
    p = l.split(); syms.append((int(p[0], 16), p[-1]))
def name(a):
    i = bisect.bisect(syms, (a, '~')) - 1
    return f'{syms[i][1]}+{a - syms[i][0]:#x}' if 0 <= i and a >> 32 == 0xfffffff0 else ''
def hmp(c): return cmd('human-monitor-command', **{'command-line': c})['return']
def mem(a, n=1): return [int(x, 16) for l in hmp(f'x/{n}gx {a:#x}').splitlines() if ':' in l for x in re.findall(r'0x[0-9a-f]+', l.split(':', 1)[1])]
regs = {k: int(v, 16) for k, v in re.findall(r'([A-Z]+\d*)=([0-9a-f]{16})', (out / 'regs.txt').read_text())}
print('PC', hex(regs['PC']), name(regs['PC'])); fp, lr = regs['X29'], regs['X30']
for _ in range(40):
    print('  ', hex(lr), name(lr))
    m = mem(fp, 2) if fp else []
    if len(m) < 2: break
    fp, lr = m
addr = {n: a for a, n in syms}
def string(a, n=400): return b''.join(x.to_bytes(8, 'little') for x in mem(a, n // 8)).split(b'\0')[0].decode('latin1')
if '_port_crumb' in addr: print('port_crumb', mem(addr['_port_crumb']))
for s_ in ('_panicstr', '_debugger_panic_str'):
    if s_ in addr and (m := mem(addr[s_])) and m[0]: print(s_, string(m[0]))
log = (out / 'qemu.log').read_text()
for a in dict.fromkeys(re.findall(r'with ELR (0x[0-9a-f]+)', log)): print('exception at', a, name(int(a, 16)))
print(cmd('pmemsave', val=0xfce2c000, size=1600 * 2560 * 4, filename=f'{out}/fb.raw'))
cmd('pmemsave', val=0x4811f000, size=0x40000, filename=f'{out}/pstore.raw')
cmd('quit'); q.wait()
z = (out / 'pstore.raw').read_bytes(); n = int.from_bytes(z[8:12], 'little')
print('persistent log:', z[:4], n, 'bytes, ends', z[12:12 + n][-160:])
Image.frombytes('RGBA', (1600, 2560), (out / 'fb.raw').read_bytes(), 'raw', 'BGRA').convert('RGB').save(out / 'fb.png')
(out / 'fb.raw').unlink(); print((out / 'serial.txt').read_text()[-3000:])
