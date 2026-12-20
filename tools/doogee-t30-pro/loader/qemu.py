#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run a qemu-target image on QEMU's virt machine with the tablet's memory map. The framebuffer is ordinary memory
at the tablet's address; it is saved as a picture at the end.  usage: qemu.py IMAGE OUTDIR [SECONDS] [CPU]"""
import json, os, re, socket, subprocess, sys, time
from pathlib import Path
from PIL import Image
img, out = sys.argv[1], Path(sys.argv[2]); secs = float(sys.argv[3]) if len(sys.argv) > 3 else 20
cpu = sys.argv[4] if len(sys.argv) > 4 else 'cortex-a55'
out.mkdir(parents=True, exist_ok=True)
# UFS=DISK: QEMU's UFS controller (a PCI device) with that disk as unit 2, and two boot units, as on the tablet. The machine waits until its registers are at 0x10000000.
ufs = []
if os.environ.get('UFS'):
    (out / 'boot-unit.img').write_bytes(bytes(4 << 20))
    ufs = ['-S', '-qtest', f'unix:{out}/qtest,server=on,wait=off', '-qtest-log', '/dev/null', '-device', 'ufs,id=u,addr=1']
    for lun, file in (0, out / 'boot-unit.img'), (1, out / 'boot-unit.img'), (2, os.environ['UFS']):
        # UFSBAD=SECTOR (512 bytes each): reads of it fail, to see what the driver does then
        if lun == 2 and os.environ.get('UFSRW'):      # UFSRW=1: writable, and every write and flush goes into writes.log in its order (dm-log-writes format; userland: tools/ufs-powercut.py)
            (out / 'writes.log').unlink(missing_ok=True); (out / 'writes.log').touch()
            fault = os.environ.get('UFSBAD')      # here: writes to that sector fail
            ufs += ['-blockdev', f'driver=file,node-name=u2file,filename={file}', *(['-blockdev', f'driver=blkdebug,node-name=u2bad,image=u2file,inject-error.0.event=none,inject-error.0.iotype=write,inject-error.0.errno=5,inject-error.0.sector={fault}'] if fault else []),
                    '-blockdev', f'driver=file,node-name=u2log,filename={out}/writes.log',
                    '-blockdev', 'driver=blklogwrites,node-name=u2,file=' + ('u2bad' if fault else 'u2file') + ',log=u2log,log-sector-size=4096,log-super-update-interval=64', '-device', 'ufs-lu,bus=u,drive=u2,lun=2']
            continue
        if lun == 2 and os.environ.get('UFSSNAP'):    # UFSSNAP=1: writable for the guest, but the writes go to a temporary overlay (TMPDIR) that is dropped at exit; the image itself stays untouched, so several runs can share it
            ufs += ['-drive', f'file={file},if=none,id=u2,format=raw,snapshot=on', '-device', 'ufs-lu,bus=u,drive=u2,lun=2']
            continue
        bad = lun == 2 and os.environ.get('UFSBAD')
        source = f'file.driver=blkdebug,file.image.filename={file},file.inject-error.0.event=read_aio,file.inject-error.0.sector={bad}' if bad else f'file={file}'
        ufs += ['-drive', f'{source},if=none,id=u{lun},format=raw,readonly=on', '-device', f'ufs-lu,bus=u,drive=u{lun},lun={lun}']
q = subprocess.Popen(['qemu-system-aarch64', '-M', 'virt,gic-version=3,highmem=on', '-cpu', f'{cpu},cntfrq=13000000', '-smp', os.environ.get('CPUS') or '1', '-m', '8G',
    '-nographic', '-monitor', 'none', '-serial', f'file:{out}/serial.txt', '-action', 'reboot=shutdown,shutdown=pause', '-kernel', img, '-nic', 'none', *ufs,
    '-name', 'debug-threads=on', '-d', os.environ.get('QLOG') or 'guest_errors,int', '-D', f'{out}/qemu.log', *(['-dtb', os.environ['DTB']] if os.environ.get('DTB') else []), '-qmp', f'unix:{out}/qmp,server=on,wait=off'])
if os.environ.get('STALL'):      # STALL=1: the longest time each thread of QEMU was stuck in a disk write (state D), sampled every 10 ms -> stall.txt
    import threading
    def watch():
        since, longest, last, delay = {}, {}, {}, {}
        while q.poll() is None:
            now = time.time()
            for d in Path(f'/proc/{q.pid}/task').iterdir():
                try: name_, state = re.search(r'\((.*)\) (\S)', (d / 'stat').read_text()).groups()
                except (OSError, AttributeError): continue
                k = f'{d.name} {name_}'
                try: late = int((d / 'schedstat').read_text().split()[1])      # time it was ready but the host ran something else
                except OSError: continue
                delay[k] = max(delay.get(k, 0), late - last.get(k, late)); last[k] = late
                if state == 'D': since.setdefault(k, now); longest[k] = max(longest.get(k, 0), now - since[k])
                else: since.pop(k, None)
            (out / 'stall.txt').write_text(''.join(f'{v * 1000:.0f} ms {k}\n' for k, v in sorted(longest.items(), key=lambda x: -x[1])))
            (out / 'delay.txt').write_text(''.join(f'{v / 1e6:.0f} ms {k}\n' for k, v in sorted(delay.items(), key=lambda x: -x[1]))); time.sleep(0.01)
    threading.Thread(target=watch, daemon=True).start()
t0 = time.time()
while not (out / 'qmp').exists(): time.sleep(0.1)
s = socket.socket(socket.AF_UNIX)
while s.connect_ex(f'{out}/qmp'): time.sleep(0.1)
f = s.makefile('rw')
def cmd(name, **args):
    f.write(json.dumps({'execute': name, 'arguments': args}) + '\n'); f.flush()
    while True:
        r = json.loads(f.readline())
        if 'return' in r or 'error' in r: return r
f.readline(); cmd('qmp_capabilities')
if ufs:
    t = socket.socket(socket.AF_UNIX); t.connect(f'{out}/qtest'); g = t.makefile('rw')
    for a, v in (0x4010008010, 0x10000000), (0x4010008004, 6):
        g.write(f'writel {a:#x} {v:#x}\n'); g.flush(); print('UFS:', g.readline().strip())
    cmd('cont')
until, looked = os.environ.get('UNTIL', '').encode(), t0
while time.time() - t0 < secs:
    time.sleep(0.2)
    if cmd('query-status')['return']['status'] in ('shutdown', 'paused'):
        print(f'THE KERNEL RESTARTED THE MACHINE after {time.time() - t0:.1f} s'); break
    if until and time.time() - looked > 1.5:      # UNTIL=TEXT: stop soon after the kernel log has it
        looked = time.time(); cmd('pmemsave', val=0x4811f000, size=int(os.environ.get('PSTORE_SIZE', '0x40000'), 0), filename=f'{out}/pstore.raw')
        if until in (out / 'pstore.raw').read_bytes(): time.sleep(1); break
cmd('stop')
(out / 'regs.txt').write_text(cmd('human-monitor-command', **{'command-line': 'info registers'})['return'])
# Symbolised registers and call chain, read through the guest's own translation.
import bisect, re
syms = []
for l in (Path('/syms').read_text() if Path('/syms').is_file() else
          subprocess.run(['llvm-nm', '-n', '--defined-only', '/kernel'], capture_output=True, text=True).stdout).splitlines():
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
if '_cs_native4k_touched' in addr and (n := mem(addr['_cs_native4k_touched_count'])[0] & 0xffffffff):      # cs-native4k-touched=1
    cmd('memsave', val=mem(addr['_cs_native4k_touched'])[0], size=8 * min(n, 65536), filename=f'{out}/touched.bin'); print('signed blocks used:', n)
log = (out / 'qemu.log').read_text()
for a in dict.fromkeys(re.findall(r'with ELR (0x[0-9a-f]+)', log)): print('exception at', a, name(int(a, 16)))
print(cmd('pmemsave', val=0xfce2c000, size=1600 * 2560 * 4, filename=f'{out}/fb.raw'))
cmd('pmemsave', val=0x4811f000, size=int(os.environ.get('PSTORE_SIZE', '0x40000'), 0), filename=f'{out}/pstore.raw')
if os.environ.get('SHOW'): print('physical memory:', hmp(f"xp/8wx {os.environ['SHOW']}"))
cmd('quit'); q.wait()
z = (out / 'pstore.raw').read_bytes(); n = int.from_bytes(z[8:12], 'little')
print('persistent log:', z[:4], n, 'bytes, ends', z[12:12 + n][-160:])
(out / 'log.txt').write_bytes(z[12:12 + n])
Image.frombytes('RGBA', (1600, 2560), (out / 'fb.raw').read_bytes(), 'raw', 'BGRA').convert('RGB').save(out / 'fb.png')
(out / 'fb.raw').unlink(); print((out / 'serial.txt').read_text()[-3000:])
