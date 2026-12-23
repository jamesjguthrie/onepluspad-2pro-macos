#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Count a CTS run's NotSupported cases: those the T30 can never run (expected-unsupported.txt) apart from the rest, which
is work for the driver or the port. Input: notsupported.txt from cts-run.sh ("case<TAB>reason" per NotSupported case).
usage: ctsns.py NOTSUPPORTED [EXPECTED] [-n TOP]   EXPECTED defaults to expected-unsupported.txt beside this script."""
import collections, os, re, sys

a = sys.argv[1:]
top = 40
if "-n" in a:
    i = a.index("-n"); top = int(a[i + 1]); del a[i:i + 2]
if not a:
    sys.exit(__doc__)
expected_file = a[1] if len(a) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "expected-unsupported.txt")
expected = []
for line in open(expected_file):
    if line.strip() and not line.startswith("#"):
        rx, why = line.rstrip("\n").split("\t", 1)
        expected.append((re.compile(rx), why))

cases = [l.rstrip("\n").split("\t", 1) for l in open(a[0]) if "\t" in l]
by_why, work, work_groups = collections.Counter(), collections.Counter(), collections.Counter()
for case, reason in cases:
    hit = next((why for rx, why in expected if rx.search(case + "\t" + reason)), None)
    if hit:
        by_why[hit] += 1
    else:
        work[reason] += 1
        work_groups[".".join(case.split(".")[:3])] += 1
n_exp = sum(by_why.values())
print(f"{len(cases)} NotSupported: {n_exp} the T30 cannot run, {len(cases) - n_exp} to work on")
print("\ncannot run (expected-unsupported.txt):")
for why, n in by_why.most_common():
    print(f"  {n:6d}  {why}")
print(f"\nto work on, by reason (top {top} of {len(work)}):")
for reason, n in work.most_common(top):
    print(f"  {n:6d}  {reason}")
print(f"\nto work on, by group (top {top} of {len(work_groups)}):")
for g, n in work_groups.most_common(top):
    print(f"  {n:6d}  {g}")
