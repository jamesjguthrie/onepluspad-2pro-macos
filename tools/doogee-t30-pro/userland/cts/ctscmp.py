#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""ctscmp.py RESULTS   tablet CTS results ("<case> <status>" lines) against Mesa CI's PanVK expectations: every case that
did not pass or skip is "known" (in panfrost-g52/g610/g925-fails.txt or a flakes list, with any status) or "new";
new ones are grouped by their first four name parts."""
import collections, re, sys
import os
CI = os.environ.get("MESA_CI", os.path.expanduser("~/doogee-macos/panvk/mesa-main/src/panfrost/ci")) + "/"   # Mesa's src/panfrost/ci
known = {}
for f in ("panfrost-g52-fails.txt", "panfrost-g610-fails.txt", "panfrost-g925-fails.txt"):
    for l in open(CI + f):
        if l.startswith("dEQP-VK") and "," in l:
            t, st = l.strip().split(",", 1); known.setdefault(t, f"{f.split('-')[1]}:{st}")
flakes = [re.compile(l.strip()) for f in ("panvk-flakes.txt", "panfrost-g52-flakes.txt") for l in open(CI + f)
          if l.strip().startswith("dEQP-VK")]
count = collections.Counter(); new = collections.defaultdict(list); old = []
for l in open(sys.argv[1]):
    if " " not in l.strip(): continue
    t, st = l.split(); count[st] += 1
    if st in ("Pass", "NotSupported", "QualityWarning", "CompatibilityWarning", "CapabilityWarning"): continue
    if t in known or any(r.match(t) for r in flakes): old.append((t, st, known.get(t, "flake")))
    else: new[".".join(t.split(".")[:4])].append((t, st))
print("statuses:", ", ".join(f"{k} {v}" for k, v in count.most_common()))
print(f"not passing but known in Mesa CI: {len(old)}")
for t, st, k in old[:40]: print(f"  {st:14s} {t}  ({k})")
print(f"not passing and new: {sum(len(v) for v in new.values())} in {len(new)} groups")
for g, v in sorted(new.items(), key=lambda x: -len(x[1])):
    print(f"  {len(v):5d} {g}: " + ", ".join(sorted(collections.Counter(s for _, s in v))))
    for t, st in v[:3]: print(f"          {st:12s} {t}")
