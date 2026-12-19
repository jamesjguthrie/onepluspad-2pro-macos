#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Link the plain arm64 kernel and kexts from Apple's collection into one for cores without pointer authentication.

usage: link.py REPO KC KERNEL OUT --keep BUNDLE_ID ...
KERNEL comes from build-t30.py --collection. The work is done by the project's kc-build.py; added here:
  * the kexts' code is rewritten by armv82.py before corecrypto's hash of its own code is sealed, so its self-test runs unchanged;
  * every chained pointer becomes an unsigned one: XNU without pointer authentication stops relocating at the first signed one;
  * the CPU subtype becomes plain arm64."""
import os, argparse, collections, importlib.util, plistlib, struct, subprocess, sys, tomllib
from pathlib import Path
import armv82

ap = argparse.ArgumentParser()
ap.add_argument('repo', type=Path); ap.add_argument('kc'); ap.add_argument('kernel'); ap.add_argument('out', type=Path)
ap.add_argument('--keep', nargs='+', required=True); ap.add_argument('--native', nargs='*', default=[])
a = ap.parse_args()
support = a.repo / 'tools/build-support'
sys.path.insert(0, str(support / 'kc'))
spec = importlib.util.spec_from_file_location('kc_build', support / 'kc/kc-build.py')
K = importlib.util.module_from_spec(spec); spec.loader.exec_module(K)
pin = tomllib.loads((a.repo / 'pins/kernel-build.lock.toml').read_text())      # 26C5035r: the kernelcache we link against (link.sh)
seg = pin['mac17j_segments'] if pin['desktop_collection']['build'] == '26C5035r' else \
    tomllib.loads((Path(__file__).resolve().parent.parent / 'kernel/mac17j-26C5035r.toml').read_text())['mac17j_segments']
K.DATA_CONST_START, K.DATA_START = seg['__DATA_CONST'], seg['__KLDDATA']

done = collections.Counter(); checks = K.kc_reloc.patch_stack_checks


def patch(words):       # kc-build calls this for each kept kext's __TEXT_EXEC, after the branches and before the hash
    changes = checks(words)
    for i, w in enumerate(words):
        if r := armv82.translate(w):
            changes[i] = r[0]; done[r[1]] += 1
    return changes


K.kc_reloc.patch_stack_checks = patch
chains = K.read_threaded_chains
# A plain arm64 kernel records no relocations: its pointers are final addresses, right as long as the loader applies no slide (it does not).
K.read_threaded_chains = lambda kernel, *rest: chains(kernel, *rest) if kernel.section('__TEXT', '__thread_starts')['size'] else []
AMFI, SANDBOX = 'com.apple.driver.AppleMobileFileIntegrity', 'com.apple.security.sandbox'
src = K.fileset_kc.Kernelcache(Path(a.kc).read_bytes()); section = next(s for s in src.segments if s['name'] == '__PRELINK_INFO')['sections'][0]
info = plistlib.loads(src.data[section['fileoff']:section['fileoff'] + section['size']].split(b'\0')[0])['_PrelinkInfoDictionary']
kept = K.dependency_closure(info, a.keep) & set(src.entries)
old = {v: n for n, t, _, _, v in src.symbols(src.macho('com.apple.kernel')) if t & 0x0e == 0x0e and not t & 0xe0}
# The two pointers the project binds to kernel symbols of its own (kc-build273.py, collection.py), when their kext is kept.
for bundle, symbol, new in ((AMFI, '_PAGE_SHIFT_CONST', '_k27_amfi_page_shift'), (SANDBOX, '_sysctlbyname', '_k27_sandbox_sysctlbyname')):
    if bundle not in kept: continue
    spans = [(s['va'], s['va'] + s['size']) for s in src.macho(bundle)['segments'] if s['size'] and s['name'] != '__LINKEDIT']
    at = [va for va, _, target, *_ in src.chained_sites() if old.get(target, '').replace('_kernel_sys', '_sys') == symbol and any(x <= va < y for x, y in spans)]
    if len(at) != 1: sys.exit(f'{bundle}: {len(at)} pointers to {symbol}, expected one')
    K.KEPT_POINTER_REBINDS.append((at[0], new))
raw = a.out.with_suffix('.raw')
K.build(argparse.Namespace(kc=a.kc, kernel=a.kernel, output=str(raw), keep=a.keep, native=a.native))
print('rewritten instructions:', dict(done))

data = bytearray(raw.read_bytes()); kc = K.fileset_kc.Kernelcache(bytes(data)); n = 0
for va, value, target, auth, *_ in kc.chained_sites():
    if auth:
        struct.pack_into('<Q', data, va - kc.base, value & ~(1 << 63 | 0x7ffff << 32)); n += 1
for at in [0] + [e['fileoff'] for e in kc.entries.values()]:
    if struct.unpack_from('<II', data, at) != (0xfeedfacf, 0x100000c): sys.exit(f'no arm64 header at {at:#x}')
    struct.pack_into('<I', data, at + 8, 0)


# corecrypto chooses its SHA-3 code by the CPU's ID registers, and the hash of its code is sealed before this step: leave its EOR3 alone.
EOR3_STAYS = {'com.apple.kernel', 'com.apple.kec.corecrypto'}
if os.environ.get('EOR3_NATIVE'):      # for a test on a CPU that has SHA-3 (QEMU neoverse-v1): every kext keeps its EOR3
    EOR3_STAYS = set(kc.entries)


def eor3_stubs():
    """SHA-3's EOR3 (FairPlayIOKit) has no one-instruction equivalent: each run of them moves into a stub of EORs (armv82.eor3_words) in a
    free part of the collection's __TEXT_EXEC, the part kc-build would give a native kext. Each EOR3 becomes a branch to its place in the
    stub, and the stub branches back after the run, so a jump into the middle of a run also works."""
    top = next(s for s in kc.segments if s['name'] == '__TEXT_EXEC'); low = top['va']
    high = next(s for s in kc.macho('com.apple.kernel')['segments'] if s['name'] == '__TEXT_EXEC')['va']
    taken = sorted((s['va'], s['va'] + s['size']) for e in kc.entries for s in kc.macho(e)['segments'] if s['size'] and s['name'] != '__LINKEDIT')
    gaps, at = [], low
    for x, y in taken + [(high, high)]:
        if min(x, high) > at: gaps.append([at, min(x, high)])
        at = max(at, y)
    runs = []                                                  # (first address, EOR3 words) of each run
    for name in kc.entries:
        if name in EOR3_STAYS: continue
        for s in kc.macho(name)['segments']:
            if s['name'] != '__TEXT_EXEC' or not s['size']: continue
            words = struct.unpack_from(f'<{s["size"] // 4}I', data, s['va'] - kc.base)
            for i, w in enumerate(words):
                if not armv82.is_eor3(w): continue
                if runs and runs[-1][0] + 4 * len(runs[-1][1]) == s['va'] + 4 * i: runs[-1][1].append(w)
                else: runs.append((s['va'] + 4 * i, [w]))
                done['eor3 ' + name.split('.')[-1]] += 1
    for first, ws in runs:
        stub = [armv82.eor3_words(w) for w in ws]; size = 4 * (sum(map(len, stub)) + 1)
        near = sorted((g for g in gaps if g[1] - g[0] >= size + 16), key=lambda g: min(abs(g[0] - first), abs(g[1] - first)))
        if not near: sys.exit('no room for an EOR3 stub')
        g = near[0]; at = g[0] = (g[0] + 15) & -16; g[0] += size
        for k, (w, pair) in enumerate(zip(ws, stub)):
            struct.pack_into('<I', data, first + 4 * k - kc.base, armv82.branch(first + 4 * k, at))
            for x in pair: struct.pack_into('<I', data, at - kc.base, x); at += 4
        struct.pack_into('<I', data, at - kc.base, armv82.branch(at, first + 4 * len(ws)))
    return len(runs)


if r := eor3_stubs(): print(f'EOR3: {r} runs moved into stubs:', {k: v for k, v in done.items() if k.startswith('eor3')})
raw.write_bytes(data)
subprocess.run([sys.executable, '-B', str(support / 'compact-kc-linkedit.py'), str(raw), str(a.out)], check=True); raw.unlink()

kc = K.fileset_kc.Kernelcache(a.out.read_bytes()); sites = list(kc.chained_sites())
assert not any(s[3] for s in sites)
for name in kc.entries:
    if name == 'com.apple.kernel': continue
    for s in kc.macho(name)['segments']:
        if s['name'] == '__TEXT_EXEC':
            left = [i for i, w in enumerate(struct.unpack_from(f'<{s["size"] // 4}I', kc.data, s['va'] - kc.base)) if armv82.translate(w) or armv82.is_eor3(w) and name not in EOR3_STAYS]
            assert not left, (name, left[:4])
lines = sorted((v, n) for e in kc.entries for n, t, _, _, v in kc.symbols(kc.macho(e)) if v and t & 0x0e == 0x0e and not t & 0xe0)
a.out.with_suffix('.syms').write_text(''.join(f'{v:016x} t {n}\n' for v, n in lines))
print(f'{a.out}: {len(kc.data):#x} bytes, {len(sites)} plain chained pointers ({n} were signed), {len(kc.entries) - 1} kexts')
