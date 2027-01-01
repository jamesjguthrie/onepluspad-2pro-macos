#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# mutants.py   does joined.cpp notice when the two sides do not fit? One mistake at a time in a copy of the drivers or of the service; 4 at once
import concurrent.futures, pathlib, re, shutil, subprocess, sys, tempfile
here = pathlib.Path(__file__).resolve().parent; G, D, P, U, R, C, K = 'DockGlue.h', 'PogoDock.h', 'DockPlug.h', 'T30Usb.cpp', 't30case.h', 't30case.c', 'DockKeys.h'
M = [(D, 'void cableOut() { offer = 0; }', 'void cableOut() {}'), (G, 'if (plug.see(Line::of(w), s, r)) dock.cableOut();', 'plug.see(Line::of(w), s, r);'), (P, 'const bool was = in; in = false; known = true; return was;', 'in = false; known = true; return false;'), (G, '"everyday", Do::Everyday', '"daily", Do::Everyday'), (G, '{"cable", "case", "looking", "?"}', '{"cable", "case", "look", "?"}'), (G, 'quiet-ms=%llu', 'quiet=%llu'), (G, 'kMostLook = 15', 'kMostLook = 8'), (G, '(away ? 1u : lookUntil ? 2u : 0u)', '(away ? 1u : 0u)'), (G, 'left / 1000', 'left'),
 (G, 'plug.from(s, r); setLook', 'setLook'), (G, 'keeping = keys && opened;', 'keeping = false;'), (G, '__atomic_store_n(&shown, k, __ATOMIC_RELEASE); __atomic_add_fetch(&seq, 1, __ATOMIC_ACQ_REL);', '__atomic_store_n(&shown, k, __ATOMIC_RELEASE);'), (G, "*t != (k ? 0 : ' ')", "*t != (k ? 0 : ',')"),
 (G, '|| (!next && p.now() >= lookUntil)', ''), (D, 't != Trial::Everyday && s.battery < kBatteryStart', 's.battery < kBatteryStart'), (D, 't != Trial::Everyday && s.battery < kBatteryStop', 's.battery < kBatteryStop'), (D, 'if (!there) failures = 0;', ''), (D, 'else if (now >= until) off(End::Time);', ''), (D, '"case-off", ', '"case off", '),
 (D, '(comesBack(s) || stayed)', 'comesBack(s)'), (D, '"look", "full"}', '"look", "too-many"}'), (G, 'End::Full : End::NothingFound', 'End::NothingFound : End::NothingFound'), (R, '!strcmp(l->last, "full")', 'false'), (R, 'c, !full && l->there', 'c, l->port == T30C_P_CABLE && !full && l->there'),
 (P, 'count++;', ''), (P, 'kOutUs = 1000000', 'kOutUs = 30000000'), (P, 'from(lastS, lastR);', ''), (U, 'g == Given::Refused ? EPERM', 'g == Given::Refused ? EINVAL'), (U, 'if (!req->newptr && kept)', 'if (kept)'), (U, 'ms && u->dock->sequence() == seq', 'ms'), (K, 'if (pausing) { letGo();', 'if (pausing) {'),
 (R, 'T30C_LOOK_MOST = 10', 'T30C_LOOK_MOST = 16'), (R, 'T30C_LOOK_MOST = 10', 'T30C_LOOK_MOST = 4'), (R, '"renew %d", T30C_LEASE);\n    const int e', '"everyday %d", T30C_LEASE);\n    const int e'), (R, '"look %d"', '"look for %d"'), (R, 'T30C_LEASE = 60', 'T30C_LEASE = 180'), (R, 'T30C_RENEW = 20000', 'T30C_RENEW = 70000'), (R, '{ c->stopAt = now; t30c_say(c, "stop"); return 50; }', '{ c->stopAt = now; return 50; }'),
 (R, 'l->setups) c->answer', 'l->resets) c->answer'), (R, '!l->proved', 'false'), (R, 'l.cut ? "cut-until-the-next-start" :', ''), (R, 'if (c->mine || c->beginAt || c->l.port == T30C_P_LOOKING)', 'if (false)'), (C, '"%llu %u"', '"%llu,%u"'), (C, 'strlen(text) + 1) ? errno', 'strlen(text) + 1) ? 0'), (C, '(unsigned long long)seq, most)', '0ull, most)')]
def run(work, i):
    f, a, b = M[i]; d = work / str(i); shutil.copytree(here / '../../..', d / 'drivers'); (d / 't30case').mkdir()
    for x in ('t30case.h', 't30case.c'): shutil.copy(here / '../../../../userland/t30case' / x, d / 't30case')
    p = d / ('t30case' if f in (R, C) else 'drivers') / f; s = p.read_text()
    if s.count(a) < 1: return f'{i} TEXT NOT FOUND: {f}: {a}'
    p.write_text(s.replace(a, b, 1)); t = d / 's/tests'; t.mkdir(parents=True)
    for x in (d / 'drivers').glob('*.h'): shutil.copy(x, d / 's')
    for x in ('bench.h', 'musb-model.h', 'mac-model.h'): shutil.copy(here / '..' / x, t)
    for x in ('clock.h', 'joined.cpp', 'user.c'): shutil.copy(here / x, t)
    u = (d / 'drivers/T30Usb.cpp').read_text(); (t / 'sysctls.inc').write_text(''.join(re.search(r'^int ' + n + r'\(.*?^\}\n', u, re.S | re.M).group(0) for n in ('dockRun', 'dockWait')))
    for c in (['clang', '-fexceptions', '-O1', '-w', f'-I{d}/t30case', '-c', 'user.c', '-o', 'user.o'], ['clang++', '-std=c++20', '-O1', '-w', f'-I{d}/drivers', f'-I{d}/t30case', 'joined.cpp', 'user.o', '-framework', 'CoreFoundation', '-framework', 'IOKit', '-o', 'joined']):
        r = subprocess.run(c, cwd=t, capture_output=True, text=True)
        if r.returncode: return f'{i} DOES NOT COMPILE: {f}: {a}: {r.stderr[:300]}'
    n = int(subprocess.run([t / 'joined'], capture_output=True, text=True).stdout)
    for k in [*([str(j)] for j in range(n)), ['days', '9', '1']]:
        try:
            if subprocess.run([t / 'joined', *k], capture_output=True, timeout=200).returncode: return None
        except subprocess.TimeoutExpired: return None
    return f'{i} NOT NOTICED: {f}: {a} -> {b}'
with tempfile.TemporaryDirectory() as w, concurrent.futures.ThreadPoolExecutor(4) as e: bad = [x for x in e.map(lambda i: run(pathlib.Path(w), i), [int(a) for a in sys.argv[1:]] or range(len(M))) if x]
print(*bad, sep='\n'); print(f'{len(sys.argv) - 1 or len(M)} mistakes put in, {len(bad)} not noticed'); raise SystemExit(bool(bad))
