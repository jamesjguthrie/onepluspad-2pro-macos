#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# run.sh   the host tests of the power button (T30PowerKey.h), of the panel's light (T30Light.h, T30LightDriver.h) and of both drivers together, then deliberate mistakes that they must notice
set -euo pipefail; cd "$(dirname "$0")"; W=$(mktemp -d); trap 'rm -rf "$W"' EXIT; G=../../gop/NativeGopDisplay
cc() { local out=$1 src=$2; shift 2; clang++ -std=c++20 -Wall -Wextra -Werror -Wno-missing-field-initializers -Wno-unused-parameter -Wno-unused-function -g -O1 -fno-sanitize-recover=all -I"$W" -I$G -I../.. "$@" "$src" -o "$W/$out"; }
bash backlight/clocks.sh ../..; bash backlight/cut.sh $G/T30LightDriver.h > "$W/light.inc"; bash link/cut.sh ../../T30Battery.cpp > "$W/powerkey.inc"
A=-fsanitize=address,undefined T=-fsanitize=thread
cc key test.cpp $A; cc light backlight/test.cpp $A; cc driverT backlight/test-driver.cpp $T; cc driverA backlight/test-driver.cpp $A; cc linkT link/test.cpp $T; cc linkA link/test.cpp $A
"$W/key"; "$W/light"
for how in 150 shutdown untouched panic; do for s in T A; do "$W/driver$s" $how | tail -1; done; done
for how in late early none; do for s in T A; do "$W/link$s" $how | tail -1; done; done
python3 mutants.py ../../T30PowerKey.h test.cpp; python3 backlight/mutants.py $G
echo "POWER BUTTON AND LIGHT: ALL PASSED"
