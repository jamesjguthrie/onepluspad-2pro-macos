#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# run.sh [DRIVERS]   host tests of the battery's percentage
cd "$(dirname "$0")"; D=${1:-../../../drivers}; O=$(mktemp -d); trap 'rm -rf "$O"' EXIT
grep -q "const bool live = gauge.ok && gaugeLevel >= 2;" "$D/T30Battery.cpp" && grep -q "r.gauge = live;" "$D/T30Battery.cpp" && grep -q "if (live) { r.mv" "$D/T30Battery.cpp" || { echo "FAILED: a gauge that only reads must not count"; exit 1; }
clang++ -std=c++20 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra -Werror -I"$D" -I. -o "$O/c" charge.cpp && "$O/c"
