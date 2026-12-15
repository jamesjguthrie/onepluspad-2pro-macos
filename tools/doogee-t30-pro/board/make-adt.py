#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Apple device tree for the T30 Pro kernel: make-adt.py REPO tablet|qemu OUT.adt   (needs clang and dtc)"""
import subprocess, sys
from pathlib import Path
repo, target, out = Path(sys.argv[1]), sys.argv[2], Path(sys.argv[3])
sys.path.insert(0, str(repo / 'boot/adt'))
from unixnu import devicetree  # noqa: E402
src = Path(__file__).resolve().parent / 't30pro.dtsi'
flags = ['-DQEMU_VIRT'] if target == 'qemu' else []
text = subprocess.run(['clang', '-E', '-nostdinc', '-undef', '-P', '-x', 'assembler-with-cpp', *flags, str(src)], check=True, capture_output=True).stdout
dtb = out.with_suffix('.dtb')
subprocess.run(['dtc', '-q', '-I', 'dts', '-O', 'dtb', '-o', str(dtb), '-'], input=text, check=True)
config = {'adt': {'chosen': {'u32': {'debug-enabled': 1}, 'string': {'firmware-version': 't30pro-loader'}}}}
if target == 'qemu':
    # XNU finds its serial port by Apple's phandle property, named in /defaults.
    plain = devicetree.node
    devicetree.node = lambda name, props=(), children=(): plain(name, [*props, ('AAPL,phandle', b'\0\1\0\0')] if name == 'uart0' else props, children)
    config['adt']['defaults'] = {'u32': {'serial-device': 0x100}}
out.write_bytes(devicetree.generate(dtb, config)); print(out, out.stat().st_size)
