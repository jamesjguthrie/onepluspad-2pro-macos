#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Add our own signed Mach-O files to a trust cache (loader format: module table). usage: mktc.py BASE.tc OUT.tc FILE..."""
import runpy, sys
from pathlib import Path
tc = runpy.run_path(str(Path.home() / 'doogee-macos/up13/tools/build-support/trustcache.py'))
hashes = [tc['cdhash'](Path(f)) for f in sys.argv[3:]]
for f, h in zip(sys.argv[3:], hashes): print(h.hex(), f)
Path(sys.argv[2]).write_bytes(tc['trust_bundle'](hashes, Path(sys.argv[1]).read_bytes(), namespace='org.t30.trustcache'))
