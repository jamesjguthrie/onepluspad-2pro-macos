#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# clocks.sh DRIVERS   does any driver write a word that can switch the display PWM's clock off? infracfg 0x100010a4 (sets gate bits of 0x100010ac), topckgen 0x100000a0 (the selector itself) and
# 0x100000a4 (sets bits of it). It finds the ways of writing our drivers use (a block's name and an offset, a block's constant + offset, a whole address); an address put together otherwise it
# does not find. The clear addresses ...a8 only switch clocks on and are allowed.
f=$(grep -rnE --include='*.cpp' --include='*.h' --exclude-dir=tests '(top|topck|topckgen)[A-Za-z0-9_]*(\.|->)(write|update|set|put)\((0x)?0*a[04]\b|(infra|infracfg)[A-Za-z0-9_]*(\.|->)(write|update|set|put)\((0x)?0*a4\b|k(Top|Topck|Topckgen) \+ 0x0*a[04]\b|k(Infra|InfraAo|Infracfg) \+ 0x0*a4\b|0x100000a[04]\b|0x100010a4\b' "$1" | grep -vE '^[^:]*/T30Light(Driver)?\.h:')
if [ -n "$f" ]; then echo "$f" | cut -c1-240; echo "CLOCKS: these lines name a word that can switch the light's clock off: look at them"; exit 1; fi
echo "CLOCKS: no driver writes 0x100010a4, 0x100000a0 or 0x100000a4 in a way this search knows"
