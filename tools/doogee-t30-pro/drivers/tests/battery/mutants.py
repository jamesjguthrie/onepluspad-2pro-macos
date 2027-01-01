#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# mistakes put into T30BatteryCharge.h one at a time: charge.cpp must notice each
import subprocess, tempfile, shutil, os, concurrent.futures as cf
H=os.path.dirname(os.path.abspath(__file__)); D=os.path.join(H,'../../../drivers'); S=open(f'{D}/T30BatteryCharge.h').read()
M=[('mv - int32_t(ua','mv + int32_t(ua'),('/ 10000000);','/ 20000000);'),('/ 10000000);','/ 5000000);'),('r.uah - counter','counter - r.uah'),('left + moved','left'),('left += (byVoltage - left)','left -= (byVoltage - left)'),
 ('left += (byVoltage - left) * within(us, 0, pull) / pull;',''),('kPullUs = 900000000','kPullUs = 30000000'),('kPullUs = 900000000','kPullUs = 90000000000'),('kPullLowUs = 60000000','kPullLowUs = 900000000'),
 ('kFullUah / 25 ?','kFullUah / 4 ?'),('byVoltage < left &&',''),(' + kPullUs * (i * i / kRestUa) / kRestUa',''),('moved > most ||','false ||'),('|| moved < -most','|| false'),('jumps++;',''),
 ('moved = within(r.ua, -kMostUa, kMostUa) * us / 3600000000;','moved = 0;'),('moved = within(r.ua','moved = -within(r.ua'),('++without <= kHold','++without < kHold'),('++without <= kHold','++without <= kHold + 1'),
 ('at = r.at; without = 0;','at = r.at;'),('{ counter = r.uah; at','{ at'),('at = r.at; ',''),('if (r.full) left = kFullUah;\n    any','any'),('if (r.full) left = kFullUah; return;','return;'),('carried = false; }','}'),
 ('(left * 3 + byVoltage) / 4','byVoltage'),('any = true;',''),('left = byVoltage; carried = true;','carried = true;'),('left + moved, 0, kFullUah','left + moved, 0, 2 * kFullUah'),('within(left + moved, 0,','within(left + moved, -kFullUah,'),
 ('(int64_t(a.dod) * 100 + int64_t(b.dod','(int64_t(b.dod) * 100 + int64_t(b.dod'),('left * 100 + kFullUah / 2','left * 100 + kFullUah')]
def one(k):
    a,b=M[k]
    if S.count(a)!=1: return k,'TEXT NOT FOUND ONCE (%d)'%S.count(a)
    t=tempfile.mkdtemp()
    try:
        for f in ('T30BatteryOcv.h',): shutil.copy(f'{D}/{f}',t)
        open(f'{t}/T30BatteryCharge.h','w').write(S.replace(a,b))
        c=subprocess.run(['clang++','-std=c++20','-O1','-fsanitize=undefined','-fno-sanitize-recover=all','-I',t,'-I',H,'-o',f'{t}/c',f'{H}/charge.cpp'],capture_output=True)
        if c.returncode: return k,'DOES NOT COMPILE '+c.stderr.decode()[:200]
        r=subprocess.run([f'{t}/c'],capture_output=True,timeout=60); return k,'noticed' if r.returncode else 'NOT NOTICED'
    finally: shutil.rmtree(t)
with cf.ThreadPoolExecutor(4) as x: R=list(x.map(one,range(len(M))))
for k,w in R:
    if w!='noticed': print(w,M[k])
print(sum(w=='noticed' for _,w in R),'of',len(M),'noticed')
