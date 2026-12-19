#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Add signed programs to a trust cache that trustcache.py or userland/trust.py made (macOS only). usage: trustcache-add.py IN.tc OUT.tc PROGRAM...

The entries stay sorted (XNU searches them by halves); a program already listed is not added twice."""
import hashlib, re, struct, subprocess, sys, uuid
d = open(sys.argv[1], 'rb').read()
count, at = struct.unpack_from('<II', d); assert (count, at) == (1, 8), 'one module expected'
version, _, n = struct.unpack_from('<I16sI', d, at); assert version == 2 and len(d) == at + 24 + 24 * n, 'not a version 2 trust cache'
entries = {d[at + 24 + 24 * i:at + 44 + 24 * i]: d[at + 44 + 24 * i:at + 48 + 24 * i] for i in range(n)}
for p in sys.argv[3:]:
    t = subprocess.run(['codesign', '-dvvv', p], capture_output=True, text=True).stderr
    h = re.search(r'^CDHash=([0-9a-f]{40})$', t, re.M)
    if not h or 'Hash type=sha256' not in t: sys.exit(f'{p}: no SHA-256 signature')
    print(p, h[1], 'already listed' if bytes.fromhex(h[1]) in entries else 'added')
    entries.setdefault(bytes.fromhex(h[1]), bytes([2, 0, 0, 0]))
raw = b''.join(h + entries[h] for h in sorted(entries))
own = struct.pack('<I16sI', 2, uuid.uuid5(uuid.NAMESPACE_URL, 't30pro:' + hashlib.sha256(raw).hexdigest()).bytes, len(entries)) + raw
open(sys.argv[2], 'wb').write(struct.pack('<II', 1, 8) + own); print(sys.argv[2], n, '->', len(entries), 'programs')
