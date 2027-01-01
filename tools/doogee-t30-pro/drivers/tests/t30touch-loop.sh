#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# t30touch-loop.sh [T30Touch.cpp]   (its headers beside it)  the touch driver's own loop, held moves and reports under simulated time: 3000 random runs each with ordinary readings, odd
# readings (repeated downs, ghosts, double ids) and polling; one read in 200 fails. No down, up or change lost or out of order, no finger left down, the last place before each change sent.
# Then, if the driver can, the same with two fingers scrolling (t30-touch-scroll=1): see t30touch-loop-host.cpp. `sum` = every report with its time: with
# t30-touch-scroll=0 it must be the sum of the driver before it could scroll. "disturbed": one read in 40 gives nonsense, 11 to 15 fingers; none of it may become a touch (before 2026-12-28
# it did: a press in the top right corner).
set -e; cd "$(dirname "$0")"; S=${1:-../T30Touch.cpp}; D=$(mktemp -d); trap 'rm -rf "$D"' EXIT; H=$(cd "$(dirname "$S")" && pwd); cp t30touch-loop-host.cpp "$D/t.cpp"; F=; [ -f "$H/T30TouchScroll.h" ] && F=-DSCROLL
python3 - "$S" "$D" <<'EOP'
import sys,re
s=open(sys.argv[1]).read(); D=sys.argv[2]
def fn(head):
    i=s.index(head); e=s.index('\n',i); j=s.index('\n}\n',i)+3 if s[e+1]=='{' else e+1
    return s[i:j]
body=[fn('uint64_t T30Touch::moveDue()'),fn('void T30Touch::sendHeld()'),fn('void T30Touch::pass(const uint8_t *b, unsigned count)'),fn('void T30Touch::sendHID(const uint8_t *b, unsigned count)').replace('T30Touch::sendHID','T30Touch::sendHID_')]
heads=['bool T30Touch::choose()','t30touch::Refresh T30Touch::panel() const','void T30Touch::gestureTick()','uint64_t T30Touch::gestureNext() const','void T30Touch::understand(const uint8_t *b, unsigned count)','void T30Touch::Out::pointer(uint8_t buttons, uint32_t x, uint32_t y)','void T30Touch::Out::scroll(int32_t wheel, int32_t pan)']
if heads[0] in s: body+=[fn(h) for h in heads]
open(D+'/t30touch-body.inc','w').write('\n'.join(body))
w=fn('void T30Touch::watch()'); i=w.index('  for (;;) {'); open(D+'/t30touch-loop.inc','w').write(w[i:w.rindex('}')])
EOP
c++ -std=c++20 -O2 -Wall -Wno-unused $F -I"$H" -o "$D/t" "$D/t.cpp"; "$D/t" 0 1 > "$D/0" & "$D/t" 1 1 > "$D/1" & "$D/t" 0 1 1 > "$D/2" & "$D/t" 0 1 0 0 1 > "$D/3" & wait; cat "$D"/[0123]
if [ -n "$F" ]; then for k in 0 1 2 3; do "$D/t" $k 1 0 1 > "$D/s$k" & done; for k in 0 2 3; do "$D/t" $k 1 1 1 > "$D/p$k" & "$D/t" $k 1 0 1 1 > "$D/s$k$k" & done; wait; cat "$D"/[sp][0-3] "$D"/s[0-3][0-3]; else : > "$D/s0"; : > "$D/s00"; : > "$D/p0"; fi
cd "$D"; A=$(ls [0-3] [sp][0-3] s[0-3][0-3] 2>/dev/null || true); B=$(echo "$A" | grep -vx 2)      # 2: the old way, polling, can miss a lift, as it always could
! grep -hE "[1-9][0-9]* BAD" $A && ! grep -hE "button down at the end [1-9]" $B && [ $(cat $A | grep -c "^kind.* BAD$") = $([ -n "$F" ] && echo 14 || echo 4) ] && echo "ALL GOOD"
