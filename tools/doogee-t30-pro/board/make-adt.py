#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Apple device tree for the T30 Pro kernel: make-adt.py REPO tablet|qemu OUT.adt [ramdisk|trustcache]   (needs clang and dtc)"""
import os, subprocess, sys
from pathlib import Path
repo, target, out = Path(sys.argv[1]), sys.argv[2], Path(sys.argv[3])
sys.path.insert(0, str(repo / 'boot/adt'))
from unixnu import devicetree  # noqa: E402
src = Path(__file__).resolve().parent / 't30pro.dtsi'
# CPUS=N with the boot argument sheng-smp=1. KINDS: one letter per CPU, E or P. The tablet's are EEEEEEPP.
cpus = int(os.environ.get('CPUS') or 1)
kinds = os.environ.get('KINDS') or 'P' * cpus
if not 1 <= cpus <= 8 or len(kinds) != cpus or set(kinds) - set('EP') or 'P' not in kinds:
    sys.exit(f'CPUS={cpus} KINDS={kinds}: 1 to 8 CPUs, one letter (E or P) for each, at least one P')
nodes = []
for i, kind in enumerate(kinds):
    reg = i if target == 'qemu' else i << 8
    core = 'a55' if target == 'qemu' or i < 6 else 'a76'
    nodes.append(f'cpu@{reg:x} {{ device_type = "cpu"; compatible = "arm,cortex-{core}", "ARM,v8"; reg = <{reg:#x}>; unixnu,cluster-type = "{kind}"; }};')
flags = [f'-DCPU_NODES={" ".join(nodes)}', *(['-DQEMU_VIRT'] if target == 'qemu' else [])]
text = subprocess.run(['clang', '-E', '-nostdinc', '-undef', '-P', '-x', 'assembler-with-cpp', *flags, str(src)], check=True, capture_output=True).stdout
dtb = out.with_suffix('.dtb')
subprocess.run(['dtc', '-q', '-I', 'dts', '-O', 'dtb', '-o', str(dtb), '-'], input=text, check=True)
# AppleImage4 needs the boot manifest's hash method and a hash. There is no Apple boot manifest here, so the hash is zero.
config = {'adt': {'chosen': {'u32': {'debug-enabled': 1, 'board-id': 4, 'security-domain': 1},
                             'string': {'firmware-version': 't30pro-loader', 'crypto-hash-method': 'sha2-384'},
                             'bytes': {'boot-manifest-hash': '00' * 48,
                                       # free memory below the kernel's range (loader/loader.c fills it: 64 pairs of base, size)
                                       'darwinboot-memory-outside': '00' * 16 * 64}}}}
if target == 'qemu':
    # XNU finds its serial port by Apple's phandle property, named in /defaults.
    plain = devicetree.node
    # The generator names the PSCI call only for several CPUs; XNU would then use smc, which QEMU does not answer.
    psci = [plain('psci', [('method', b'hvc\0')])] if cpus == 1 else []
    devicetree.node = lambda name, props=(), children=(): plain(name, [*props, ('AAPL,phandle', b'\0\1\0\0')] if name == 'uart0' else props,
                                                                [*children, *psci] if name == 'device-tree' else children)
    config['adt']['defaults'] = {'u32': {'serial-device': 0x100}}
# XNU makes the hardware UUID from these two. Without it gethostuuid() waits for ever, and with it every lookup of a user or group
# through opendirectoryd. A placeholder, the same for every tablet: a loader for daily use must put the tablet's own number here.
config['payload'] = {'adt': {'chip_id': '6789'}}
out.write_bytes(devicetree.generate(dtb, config, unique_chip_id='0000000000000001', data='ramdisk' in sys.argv[4:], trust=len(sys.argv) > 4)); print(out, out.stat().st_size)
