# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Write the chosen shared cache pages as files with holes. usage: unpack-cache.py PACK FOLDER"""
import json, os, stat, struct, sys
d = open(sys.argv[1], 'rb'); n, = struct.unpack('<Q', d.read(8)); index = json.loads(d.read(n)); os.makedirs(sys.argv[2], exist_ok=True)
for name, size, runs in index:
    with open(os.path.join(sys.argv[2], name), 'wb') as f:
        f.truncate(size)
        for off, length in runs: f.seek(off); f.write(d.read(length))
    os.chmod(f.name, 0o755)
    os.chflags(f.name, stat.UF_NODUMP)     # root-owner.py turns this into the restricted flag
