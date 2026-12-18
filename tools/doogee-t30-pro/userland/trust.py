#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""One trust cache from Apple's lists and our own. usage: trust.py REPO OUT OWN.tc APPLE.trustcache ..."""
import hashlib, struct, sys, uuid
from pathlib import Path
sys.path.insert(0, str(Path(sys.argv[1]) / 'image'))
import apple_trust, trust_gate
entries = {}
def module(d):
    version, _, n = struct.unpack_from('<I16sI', d); assert version == 2 and len(d) == 24 + 24 * n
    for i in range(n): entries.setdefault(d[24 + 24 * i:44 + 24 * i], d[44 + 24 * i:48 + 24 * i])
for m in trust_gate.modules(Path(sys.argv[3]).read_bytes()): module(m)
for f in sys.argv[4:]:
    seq, _ = apple_trust.field(Path(f).read_bytes(), 0, 0x30); at = 0
    for _ in range(3): _, at = apple_trust.field(seq, at, 0x16)
    module(apple_trust.field(seq, at, 4)[0])
raw = b''.join(h + entries[h] for h in sorted(entries))
own = struct.pack('<I16sI', 2, uuid.uuid5(uuid.NAMESPACE_URL, 't30pro:' + hashlib.sha256(raw).hexdigest()).bytes, len(entries)) + raw
Path(sys.argv[2]).write_bytes(struct.pack('<II', 1, 8) + own); print(sys.argv[2], len(entries), 'programs')
