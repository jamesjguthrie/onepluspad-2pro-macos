#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""List signed programs as platform binaries for XNU (macOS only). usage: trustcache.py OUT PROGRAM...

One version 2 module behind XNU's trust_cache_offsets_t header, the layout the project's image/trust_gate.py writes."""
import hashlib, re, struct, subprocess, sys, uuid
entries = set()
for p in sys.argv[2:]:
    t = subprocess.run(['codesign', '-dvvv', p], capture_output=True, text=True).stderr
    h = re.search(r'^CDHash=([0-9a-f]{40})$', t, re.M)
    if not h or 'Hash type=sha256' not in t: sys.exit(f'{p}: no SHA-256 signature')
    entries.add(h[1])
raw = b''.join(bytes.fromhex(h) + bytes([2, 0, 0, 0]) for h in sorted(entries))
own = struct.pack('<I16sI', 2, uuid.uuid5(uuid.NAMESPACE_URL, 't30pro:' + hashlib.sha256(raw).hexdigest()).bytes, len(entries)) + raw
open(sys.argv[1], 'wb').write(struct.pack('<II', 1, 8) + own); print(sys.argv[1], len(entries), 'programs', sorted(entries))
