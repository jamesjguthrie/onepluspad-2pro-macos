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
# KEYSTORE_ID: 32 random bytes in hex, made once per tablet and kept private: the key material of drivers/keystore. Another one makes what was
# stored with it (user.kb, keychain items) unreadable.
if os.environ.get('KEYSTORE_ID'):
    if len(bytes.fromhex(os.environ['KEYSTORE_ID'])) != 32: raise SystemExit('KEYSTORE_ID: 64 hex digits')
    config['adt']['chosen']['bytes']['t30-keystore-id'] = os.environ['KEYSTORE_ID']
# FULL=1: the full macOS system disk of upstream's image/ (tools/build volumes): the kernel mounts the System volume found by
# /chosen/root-matching (no rd=uuid), Preboot before launchd (owner-preboot-uuid), and boot-uuid is the System/Data volume group
# (= the Data volume, the kernel's XNU_OWNER_DATA_VOLUME_UUID). FULL_SYSTEM / FULL_PREBOOT: the volumes' UUIDs from its disk.json.
if os.environ.get('FULL') == '1':
    config['payload']['adt']['root_match_volume_uuid'] = os.environ.get('FULL_SYSTEM', '84581E99-85BE-4957-AC53-2947E887B3E4')
    config['adt']['chosen']['string']['owner-preboot-uuid'] = os.environ.get('FULL_PREBOOT', '0BAB6062-B9B4-4F63-BA6D-B774C1509568')
    config['adt']['chosen']['string']['boot-uuid'] = '8748FE31-7E7F-4BFA-A7E2-7A4F5E14D0F6'
    # Upstream's development boot policy (boards/erhai/board.toml): lp-sip0 = 2 turns SIP's filesystem protection off, without which
    # launchd ignores the disabled jobs of protected services (watchdogd, ...: "Ignoring enabled state due to rootless restrictions");
    # lp-sip1 = 1: the root volume is not authenticated. no-effaceable-storage: no SEP, apfs wraps keybags with its dummy key.
    # The asmb node is added below as a child of /chosen (/repo's generator takes no child nodes in the config).
    config['adt'].setdefault('defaults', {}).setdefault('u32', {}).update({'no-effaceable-storage': 1, 'sleep-disabled': 1})
    # As upstream's board.toml: the boot environment launchd and libignition read (osenvironment), the display scale, an empty
    # syscfg, a Mac model and product identity for MobileGestalt (udid-version 2: UniqueDeviceID from chip-id/unique-chip-id).
    chosen = config['adt']['chosen']
    chosen['string']['osenvironment'] = 'main'
    chosen['u32'].update({'kernel-ctrr-to-be-enabled': 0, 'display-scale': 2})
    chosen['bytes']['syscfg-v2-data'] = 'ff' * 24
    config['adt']['root'] = {'string': {'model': 'Mac17,11', 'target-type': 'K114c', 'target-sub-type': 'K114cAP'}}
    config['adt']['product'] = {'u32': {'udid-version': 2}, 'string': {'product-name': 'Doogee T30 Pro', 'product-soc-name': 'MediaTek Helio G99',
                                                                        'fdr-product-type': 'Mac17,11', 'sub-product-type': 'Mac17,11'}}
# GOP=1: /arm-io/gop-display, the nub of upstream's NativeGopDisplay (drivers/soc/display): a macOS display on the framebuffer the
# bootloader left running (SURVEY: 0xfce2c000, 1600x2560, stride 6400, 32-bit BGRA, reserved 0x30d4000). In QEMU it is plain memory.
extra = []
if os.environ.get('GOP') == '1':
    extra = [devicetree.platform_node('gop-display', {
        'string': {'compatible': 'paravirtualizedgraphics,gpu', 'framebuffer-format': 'x8r8g8b8'},
        'u32': {'native-gop-display': 1, 'framebuffer-width': 1600, 'framebuffer-height': 2560, 'framebuffer-stride': 6400,
                'panel-width-mm': 148, 'panel-height-mm': 237, 'refresh-hz': 60,
                'refresh-period-ns': 17035600},      # measured on the tablet: the panel runs at 58.70 Hz
        'u64': {'framebuffer-base': 0xfce2c000, 'framebuffer-size': 0x30d4000}})]
base_node = devicetree.node
extra_chosen = [devicetree.platform_node('asmb', {'u64': {'lp-sip0': 2}, 'u32': {'lp-sip1': 1}})] if os.environ.get('FULL') == '1' else []
devicetree.node = lambda name, props=(), children=(): base_node(name, props, [*children, *extra] if name == 'arm-io' else [*children, *extra_chosen] if name == 'chosen' else children)
out.write_bytes(devicetree.generate(dtb, config, unique_chip_id='0000000000000001', data='ramdisk' in sys.argv[4:], trust=len(sys.argv) > 4)); print(out, out.stat().st_size)
