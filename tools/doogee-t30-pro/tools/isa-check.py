#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""isa-check.py [-a REGEX] FILE...   instructions in arm64 Mach-O / ELF code that the T30's CPUs cannot run.

The Cortex-A55 and A76 implement Armv8.2 with FP16, DotProd, RDM, LRCPC, DPB, LSE, CRC32, AES/PMULL, SHA1 and SHA256
(SURVEY.md); they lack pointer authentication, SHA3, SHA512, SM3/SM4, JSCVT, FCMA, FlagM, LRCPC2, FRINTTS, FHM, BF16,
I8MM, SB and everything newer. Clang's default CPU for arm64(e)-apple-macos is apple-m1, which has most of those, so a
binary built without -mcpu=cortex-a55+pauth can hold them (deqp-vk had BCAX: SIGILL on the tablet).

Pointer-authentication instructions are counted but not failed: the kernel's arm64e-compat replaces them on first use.
EOR3 is emulated by kernel patch 0017 (one trap per use) and is failed too: slow in a loop.
System-register reads that trap at EL0 under XNU (CTR_EL0, ID registers, anything _EL1 and up) are failed.
-a REGEX: symbols whose code runs only after a runtime CPU check (e.g. Rust sha2's aarch64_sha3, chosen through
hw.optional.armv8_2_sha3, which the T30 reports as 0) are listed as dispatched and do not fail the check.
Exit status: 0 = nothing the tablet lacks, 1 = found some, 2 = usage or objdump error.
OBJDUMP= the disassembler (default llvm-objdump; Apple's objdump works too)."""
import collections, os, re, subprocess, sys

LACKING = {
    'SHA3': 'eor3 bcax rax1 xar',
    'SHA512': 'sha512h sha512h2 sha512su0 sha512su1',
    'SM3/SM4': 'sm3ss1 sm3tt1a sm3tt1b sm3tt2a sm3tt2b sm3partw1 sm3partw2 sm4e sm4ekey',
    'JSCVT': 'fjcvtzs',
    'FCMA': 'fcmla fcadd',
    'FlagM': 'cfinv rmif setf8 setf16 axflag xaflag',
    'LRCPC2': 'ldapur ldapurb ldapurh ldapursb ldapursh ldapursw stlur stlurb stlurh',
    'LRCPC3': 'ldiapp stilp ldap1 stl1',
    'FRINTTS': 'frint32x frint32z frint64x frint64z',
    'FHM': 'fmlal fmlal2 fmlsl fmlsl2',
    'BF16': 'bfcvt bfcvtn bfcvtn2 bfdot bfmlalb bfmlalt bfmmla',
    'I8MM': 'smmla ummla usmmla usdot sudot',
    'SB': 'sb',
    'MTE': 'irg gmi addg subg subp subps stg stzg st2g stz2g stgp ldg stgm stzgm ldgm',
    'LS64': 'ld64b st64b st64bv st64bv0',
    'MOPS': 'cpyfp cpyfm cpyfe cpyp cpym cpye setp setm sete setgp setgm setge',
    'WFxT': 'wfet wfit',
    'CSSC': 'ctz',
    'LSE128': 'ldclrp ldsetp swpp',
}
PAUTH = re.compile(r'^(pac\w*|aut\w*|xpac\w*|reta[ab]|retaa|retab|bra[ab]z?|blra[ab]z?|eretaa|eretab|ldra[ab])$')
SVE = re.compile(r'\b[zp]([0-9]|[12][0-9]|3[01])(\.[bhsdq]|/[zm])?\b')
OK_SYSREG = {'tpidrro_el0', 'tpidr_el0', 'tpidr2_el0', 'nzcv', 'fpcr', 'fpsr', 'dczid_el0', 'cntvct_el0', 'cntfrq_el0',
             'cntpct_el0', 'dit', 'ssbs', 'tco', 'daif', 'svcr'}
MNEMONIC = {m: f for f, ms in LACKING.items() for m in ms.split()}

def check(path, objdump, allow):
    p = subprocess.run([objdump, '-d', '--no-show-raw-insn', '--mattr=+all', path], capture_output=True, text=True)
    if p.returncode != 0:
        print(f'{path}: {objdump} failed: {p.stderr.strip()[:300]}'); return 2
    found = collections.defaultdict(list); dispatched = collections.Counter(); pauth = 0; sysregs = collections.Counter(); sym = '?'; n = 0
    for line in p.stdout.splitlines():
        if line.endswith(':') and '<' in line:
            sym = line[line.index('<') + 1:line.rindex('>')]; continue
        m = re.match(r'\s*([0-9a-f]+):\s+(\S+)\s*(.*)', line)
        if not m: continue
        n += 1; addr, mn, ops = m[1], m[2].lower(), m[3].lower()
        base = mn.split('.')[0]
        if base in MNEMONIC and not (base == 'ctz' and not re.match(r'[wx]\d', ops)):
            if allow and allow.search(sym): dispatched[MNEMONIC[base]] += 1
            else: found[MNEMONIC[base]].append((addr, sym, f'{mn} {ops}'.strip()))
        elif PAUTH.match(base):
            pauth += 1
        elif base in ('mrs', 'msr'):
            reg = (ops.split(',')[1] if base == 'mrs' else ops.split(',')[0]).strip()
            sysregs[f'{base} {reg}'] += 1
            if reg not in OK_SYSREG:
                found['system register'].append((addr, sym, f'{mn} {ops}'))
        elif base == 'dc' and ops.startswith('cvadp'):
            found['DPB2'].append((addr, sym, f'{mn} {ops}'))
        elif SVE.search(re.sub(r'<.*?>', '', ops)):
            found['SVE/SME'].append((addr, sym, f'{mn} {ops}'))
    bad = sum(len(v) for v in found.values())
    print(f'{path}: {n} instructions, {pauth} pointer-auth (kernel replaces), {bad} the T30 lacks')
    for f, hits in sorted(found.items()):
        print(f'  {f}: {len(hits)}')
        for addr, s, text in hits[:5]:
            print(f'    0x{addr} <{s}> {text}')
        if len(hits) > 5: print(f'    ... {len(hits) - 5} more')
    if dispatched: print('  behind a runtime check (-a): ' + ', '.join(f'{k} x{v}' for k, v in sorted(dispatched.items())))
    if sysregs: print('  system registers: ' + ', '.join(f'{k} x{v}' for k, v in sorted(sysregs.items())))
    return 1 if bad else 0

a = sys.argv[1:]; allow = None
if a[:1] == ['-a']: allow = re.compile(a[1]); a = a[2:]
if not a: sys.exit(__doc__)
objdump = os.environ.get('OBJDUMP', 'llvm-objdump')
sys.exit(max(check(f, objdump, allow) for f in a))
