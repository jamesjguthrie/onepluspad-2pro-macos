#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""A focused CTS case list for checking one fix: cases of a past run with given results, plus groups of the mustpass
(vk-default) taken whole or with a fixed stride (the same cases each time), in mustpass order, without duplicates.
usage: mkfocus.py OUT [--results FILE STATUS,STATUS...] [REGEX STRIDE]...
  e.g. mkfocus.py lists/layers.txt --results results/vkm4/r-t2-results.txt DeviceLost,Fail,Crash,Timeout 'multiview\\.' 1"""
import glob, re, sys

base = "VK-GL-CTS/external/vulkancts/mustpass/main/vk-default"
a = sys.argv[1:]
if not a:
    sys.exit(__doc__)
out, a = a[0], a[1:]
picked, seen = [], set()

def take(case):
    if case not in seen:
        seen.add(case)
        picked.append(case)

if a[:1] == ["--results"]:
    want = set(a[2].split(","))
    for line in open(a[1]):
        f = line.split()
        if len(f) == 2 and f[1] in want:
            take(f[0])
    a = a[3:]
groups = [(re.compile(a[i]), int(a[i + 1])) for i in range(0, len(a), 2)]
count = [0] * len(groups)
for f in sorted(glob.glob(base + "/*.txt") + glob.glob(base + "/*/*.txt")):
    for line in open(f):
        case = line.strip()
        if not case.startswith("dEQP-VK."):
            continue
        for n, (rx, stride) in enumerate(groups):
            if rx.search(case):
                if count[n] % stride == 0:
                    take(case)
                count[n] += 1
                break
with open(out, "w") as o:
    o.write("".join(c + "\n" for c in picked))
print(f"{out}: {len(picked)} cases; groups: " + ", ".join(f"{g.pattern} {c}/{s}" for (g, s), c in zip(groups, count)))
