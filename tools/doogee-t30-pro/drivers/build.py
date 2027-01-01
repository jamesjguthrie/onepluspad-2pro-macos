#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile a driver of this folder as plain arm64 with the T30 kernel's own compile recipe. usage (in the build container): build.py NAME
/build is the kernel's build directory, /project the repository, /sdk the macOS SDK, /t30 this port. Result: out/k27/drivers/NAME.json for link.py."""
import json, runpy, shutil, subprocess, sys
from pathlib import Path

name = sys.argv[1]; here = Path('/t30/drivers'); work = Path('/build/builder'); out = work / 'out/k27/drivers'
include = out / 'include/IOKit'; include.mkdir(parents=True, exist_ok=True)
headers = Path('/sdk/System/Library/Frameworks/Kernel.framework/Headers/IOKit')
for sub in ('storage', 'hid', 'hidsystem', 'graphics'):      # the families our drivers build on
    if not (include / sub).exists(): shutil.copytree(headers / sub, include / sub)
shutil.copy('/sdk/usr/include/TargetConditionals.h', include.parent / 'TargetConditionals.h')
if not (include / 'network').exists(): shutil.copytree('/project/drivers/common/network/include', include / 'network')      # upstream's IONetworkingFamily headers (as its drivers.py links them)
if not (include.parent / 'HIDDriverKit').exists(): shutil.copytree(headers.parent / 'HIDDriverKit', include.parent / 'HIDDriverKit')      # IOKit/hid/IOHIDDevice.h includes it
source = Path('/project/tools/build-support/drivers.py').read_text()
for old, new in (("out/x12377/build/xnu/native-obj/", 'out/x12377/build/xnu/t30-obj/'), ("OUTPUT = Path('/build/native-kexts')", f"OUTPUT = Path('{out}')")):
    if old not in source: sys.exit(f'drivers.py: no {old}')
    source = source.replace(old, new)
copy = out / 'drivers.py'; copy.write_text(source)
D = runpy.run_path(str(copy), run_name='drivers')
sources, includes, defines = [here / f'{name}.cpp'], [include.parent, here], ['U:TARGET_OS_OSX', 'TARGET_OS_OSX=1']
if name == 'NativeGopDisplay':      # upstream's display driver, kept in gop/ in upstream's layout (gop/FROM-UPSTREAM)
    abi = include.parent / 'IOMobileFramebufferABI.h'      # made from Apple's collection at each build, never kept in the repository
    if not abi.exists(): subprocess.run(['python3', str(here / 'gop/abi/gen-iomfb-abi.py'), '/apple/kc273.bin', str(abi)], check=True)
    sources, includes, defines = [here / 'gop/NativeGopDisplay/NativeGopDisplay.cpp'], [include.parent, here / 'gop/include', here / 'gop'], defines + ['NATIVE_GOP_IOMFB_ABI=2']
descriptor = here / f'{name}.json'
if name == 'SoftwareAES':      # upstream's software IOAESAccelerator: AppleImage4's start waits for one with no time limit, and until it
    crypto = Path('/project/drivers/common/crypto')      # starts, launchd's libignition waits in security.mac.img4.ignition_blob
    sources, includes, defines, descriptor = [crypto / 'NativeAES.cpp'], [include.parent, crypto], defines + ['NATIVE_AES_DARWIN26=1'], crypto / 'SoftwareAES.json'
if name == 'T30KeyStore': sources = [here / 'keystore/KeyStoreStandIn.cpp']      # upstream's software AppleKeyStore with its own key material (keystore/FROM-UPSTREAM)
if name == 'T30Audio': sources, defines = [here / 'T30Audio.cpp', here / 'T30AudioDevice.cpp'], defines + ['T30_AUDIO_REAL=1']      # the shell and macOS's audio device, with the sound hardware
D['_compile_objects'](name, [*sources, D['GLUE']], out / name, includes=includes, defines=defines)
objects = [o.replace(str(work / 'out/k27'), '/k') for o in json.loads((out / name / 'objects.json').read_text())]
(out / name / 'objects.json').write_text(json.dumps(objects))
spec = json.loads(descriptor.read_text()); spec['objects'] = f'/k/drivers/{name}/objects.json'
(out / f'{name}.json').write_text(json.dumps(spec, indent=1))
print(out / f'{name}.json')
