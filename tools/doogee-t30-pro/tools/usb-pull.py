#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# usb-pull.py REMOTE LOCAL  (the marks have a # because base64 text can contain the letters END)
#  copies a file from the tablet over its USB shell: gzip + base64 in pieces of 60 KB, each checked by MD5 and asked again if it does not fit
import sys, re, base64, gzip, hashlib, subprocess, os
here = os.path.dirname(os.path.abspath(__file__)); remote, local = sys.argv[1], sys.argv[2]; P = 60000
def sh(cmd, t):
    return subprocess.run([sys.executable, here + '/usb-shell.py', '-t', str(t), cmd], stdin=subprocess.DEVNULL, capture_output=True).stdout.decode('latin1').replace('\r', '')
q = "'" + remote.replace("'", "'\\''") + "'"; z = '/tmp/usb-pull.gz'
t = sh(f"gzip -9 < {q} > {z}; echo SIZE=$(stat -f %z {z})=; echo SUM=$(md5 -q {q})=", 60)
size = re.search(r'SIZE=(\d+)=', t); total = re.search(r'SUM=([0-9a-f]{32})=', t)
if not size or not total: sys.exit('cannot read ' + remote)
size = int(size[1]); out = b''
while len(out) < size:
    n = len(out) // P
    for attempt in range(4):
        t = sh(f"dd if={z} bs={P} skip={n} count=1 2>/dev/null > /tmp/usb-pull.p; echo SUM=$(md5 -q /tmp/usb-pull.p)=; echo '#BE''GIN#'; base64 < /tmp/usb-pull.p; echo '#EN''D#'", 40)
        m = re.search(r'SUM=([0-9a-f]{32})=.*?#BEGIN#\n(.*?)#END#', t, re.S)
        try: d = base64.b64decode(re.sub(r'\s', '', m[2]))
        except Exception: continue
        if hashlib.md5(d).hexdigest() == m[1]: out += d; break
    else: sys.exit(f'piece {n} did not arrive')
data = gzip.decompress(out)
if hashlib.md5(data).hexdigest() != total[1]: sys.exit('checksum differs')
open(local, 'wb').write(data); print(f'{local}: {len(data)} bytes, checksum right')
