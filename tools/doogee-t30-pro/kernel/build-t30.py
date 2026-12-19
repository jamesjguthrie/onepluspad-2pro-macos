#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the project's XNU as plain arm64 (no pointer authentication) for Cortex-A55/A76.

Runs inside the project's build container, in a copy of a finished reference build:
/build is the copied build directory and /project the repository. Its XNU tree (out/k27/xnu) needs patches/*.patch on top.
"""
import os, runpy, shutil, subprocess, sys, tomllib
from pathlib import Path

PROJECT = Path('/project')
WORK = Path.cwd()
X = WORK / 'out/x12377'
K = runpy.run_path(str(PROJECT / 'tools/build-support/kernel.py'), run_name='kernel')
OBJ = 't30'
COLLECTION = '--collection' in sys.argv
obj = X / f'build/xnu/{OBJ}-obj'
board = obj / 'DEVELOPMENT_ARM64_BCM2837'

firehose = X / 'fakeroot/usr/local/lib/kernel-arm64'
if not (firehose / 'libfirehose_kernel.a').is_file():
    s = (WORK / 'k27/x12377/build-firehose.sh').read_text()
    s = s.replace('-D__PTRAUTH_INTRINSICS__=1 -fptrauth-function-pointer-type-discrimination', '')
    t = WORK / 'k27/x12377/build-firehose-t30.sh'
    t.write_text(s)
    subprocess.run(['bash', str(t)], check=True, env=dict(os.environ, XNU_ARCH='arm64'))
if not obj.is_dir():
    shutil.copytree(WORK / 'k27/iig', obj, copy_function=shutil.copy)

# Our collection links against 26C5035r (collection/link.sh): take its offsets, also when upstream's pin moved on (0.13.0: 26C62)
offsets = K['PIN']['mac17j_segments'] if K['PIN']['desktop_collection']['build'] == '26C5035r' else \
    tomllib.loads(Path('/t30/mac17j-26C5035r.toml').read_text())['mac17j_segments']
layout = ' '.join(f'-Wl,-segaddr,{n},{0xfffffff007004000 + o:#x}' for n, o in offsets.items())
cflags = ('-DXNU_NATIVE_CS_HASH_CACHE=1 -DXNU_VM_GUEST=0 -DXNU_OWNER_DATA_MOUNT=1 -DXNU_NATIVE_RAM_BLOCK=1 '
          '-DXNU_OWNER_CACHE_MOUNT=1 -DXNU_OWNER_BOOT_MANIFEST=1 -DSM8750_SLEEP_SDAM_OFFSET=0x70 '
          '-ffile-prefix-map=/build/builder/=')
if '--trace' in sys.argv:  # draw every start-up step on the framebuffer
    cflags += ' -DXNU_SCREEN_TRACE=1'
linker = (f'-Wl,-no_fixup_chains -Wl,-oso_prefix,{WORK}/ -L{firehose} -lfirehose_kernel')
env = dict(os.environ, KERNEL_BUILDER='local', KERNEL_BUILD_OBJROOT='t30/xnu-12377.121.6',
           XNU_ARCH='arm64', XNU_OBJ=OBJ, XNU_ARM_DT_PLATFORM='1', XNU_ARMCPU='1', XNU_TREE='../k27/xnu', KDK='kdk',
           XNU_SOURCE_CORECRYPTO14='0',
           CCC_OVERRIDE_OPTIONS='+-Wno-error=missing-designated-field-initializers',
           XNU_DEPLOYMENT_TARGET_FLAGS='-miphoneos-version-min=26.0 -DXNU_TARGET_OS_OSX',
           XNU_EXTRA_CFLAGS=cflags, XNU_LD_ARCHIVES=linker,
           # A kernel booted on its own needs contiguous segments; only a kernel collection needs the sparse layout.
           XNU_KC_SEGADDRS=f'-Wl,-rename_section,__TEXT,__cstring,__TEXT_EXEC,__cstring {layout}' if COLLECTION else '')
log = WORK / 'out/k27/t30.log'
out = board / 'mach.development.bcm2837.unstripped.noctf'


def make():
    (board / 'version.c').unlink(missing_ok=True)
    with log.open('w') as f:
        return subprocess.run(['bash', str(WORK / 'k27/x12377/build-kernel.sh')], env=env, stdout=f,
                              stderr=subprocess.STDOUT).returncode


# The platform and CPU drivers use the kernel's own compile recipe, so the objects must exist first.
if not (board / 'iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').is_file():
    make()
platform = X / 'un/build/platform-12377-arm64'
archives = []
for name, script in (('ArmDTPlatform', 'rtc'), ('ArmCpu', 'cpu')):
    (platform / name).mkdir(parents=True, exist_ok=True)
    recipe = (WORK / f'k27/build-platform-{script}.sh').read_text()
    for old, new in (('--obj k27-obj', f'--obj {OBJ}-obj'), ('platform-12377-arm64e', 'platform-12377-arm64'),
                     ('python3 scripts/build-native-kext.py',
                      'python3 /project/tools/build-support/kernel.py --platform-compile')):
        if old not in recipe:
            sys.exit(f'{script}: recipe no longer contains {old}')
        recipe = recipe.replace(old, new)
    if name == 'ArmCpu' and 'ArmCpu-flexible-smp' not in recipe:
        # Droid-VM's fix for other cores that hang at start: they begin with their caches off, so the page tables must be in memory.
        # /project's copy of their recipe is older than that fix.
        end = 'ArmCpu-spi-attach-startup; do'
        if f'{end}\n' not in recipe or recipe.count('\ndone\n') != 1:
            sys.exit('cpu: recipe has changed, adapt the flexible-smp step')
        assym = board / 'osfmk/DEVELOPMENT/assym.s'
        size = next(l.split()[2] for l in assym.read_text().splitlines() if l.startswith('#define BOOTSTRAP_TABLE_BYTES '))
        # The size goes into the source: --platform-compile ignores -D. Their default (64 KiB) is less than this kernel's tables.
        recipe = recipe.replace('\ndone\n', '\ndone\ngit apply --directory="$platform" /t30/driver-patches/ArmCpu-flexible-smp.patch\n'
                                f'sed -i "1i #define ARMCPU_BOOTSTRAP_TABLE_SIZE {size}U" "$platform/ArmCpu.cpp"\n')
    if name == 'ArmDTPlatform':
        power = (WORK / 'patches/drivers/ArmDTPlatform-power-hierarchy.patch').read_text()
        adjusted = WORK / 'k27/ArmDTPlatform-power-hierarchy.patch'
        adjusted.write_text(power.replace('  return "()";', '  return "(\'options\')";'))
        recipe = recipe.replace('patches/drivers/ArmDTPlatform-power-hierarchy.patch', str(adjusted))
    t = WORK / f'k27/build-t30-{script}.sh'
    t.write_text(recipe)
    subprocess.run(['bash', str(t)], check=True)
    archives.append(platform / name / f'lib{name}.a')
env.update(XNU_LD_ARCHIVES=linker + ''.join(f' -Wl,-force_load,{a}' for a in archives),
           XNU_ARCHIVE_DEPS=' '.join(map(str, archives)))
out.unlink(missing_ok=True)
code = make()
print('make', code, 'kernel', out.is_file())
if code or not out.is_file():
    sys.exit(1)
shutil.copyfile(out, WORK / f'out/k27/kernel-t30{"-collection" if COLLECTION else ""}{"-trace" if "--trace" in sys.argv else ""}.macho')
