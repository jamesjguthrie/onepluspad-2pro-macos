#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""mutants.py HEADER TEST.cpp   one deliberate mistake at a time in a copy of T30PowerKey.h: test.cpp must notice each of them. Four at a time."""
import os, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
header, test = open(sys.argv[1]).read(), os.path.abspath(sys.argv[2])
M = [      # (what, text, instead)
 # what the first review found unnoticed
 ('just lit 2000 ms', 'kJustLitMs = 2800', 'kJustLitMs = 2000'), ('one failure slows down', 'kFailuresMax = 20', 'kFailuresMax = 1'), ('a failed reading forgets the change', 'said = Said::Failing; } return later; }', 'said = Said::Failing; } changing = 0; return later; }'), ('19 failures', 'kFailuresMax = 20', 'kFailuresMax = 19'), ('21 failures', 'kFailuresMax = 20', 'kFailuresMax = 21'),
 ('dark does not end a sleep request', 'if (display == Display::Off) sleepAsked = false;', ''),
 # decisions
 ('polarity', '? Level::Up : Level::Down', '? Level::Down : Level::Up'), ('wrong bit', 'kPressedMask = 1u << 1', 'kPressedMask = 1u << 2'), ('one reading is enough', 'kSame = 2', 'kSame = 1'), ('three readings', 'kSame = 2', 'kSame = 6'),
 ('short press 1300', 'kShortMs = 1500', 'kShortMs = 1300'), ('short press 1700', 'kShortMs = 1500', 'kShortMs = 1700'), ('going dark 2000', 'kGoingDarkMs = 3000', 'kGoingDarkMs = 2000'), ('going dark 4000', 'kGoingDarkMs = 3000', 'kGoingDarkMs = 4000'),
 ('just lit 3000', 'kJustLitMs = 2800', 'kJustLitMs = 3000'), ('no gap', 'ms - goodAt > kGapMs', 'false'), ('counts when still held from the start', 'bool armed = false, isDown = true', 'bool armed = true, isDown = true'),
 ('unknown display locks', 'if (display != Display::On) { wakes++', 'if (display == Display::Off) { wakes++'), ('wake press locks too', 'mayLock = false; said = Said::Pressed;', 'mayLock = true; said = Said::Pressed;'),
 ('long press locks', 'if (heldMs >= kShortMs)', 'if (false)'), ('locks though dark by itself', 'if (display != Display::On) { ignored++', 'if (false) { ignored++'), ('no second wake', 'wakesAgain++;\n    return Act::WakeAgain;', 'wakesAgain++;\n    return Act::None;'),
 ('second wake again and again', 'wakeAsked = false; wakesAgain++;', 'wakesAgain++;'), ('failures never cleared', '    failures = 0;\n    if (seen', '    if (seen'), ('reset keeps the button armed', 'disarm(); failures = 0; seen = false;', 'failures = 0; seen = false;'),
 # the second review
 ('just lit only after a quick wake by the button (as before)', 'if (display == Display::On && displayWas != Display::On && seen)', 'if (display == Display::On && wakeAsked)'), ('just lit again and again', 'displayWas != Display::On && seen', 'seen'), ('just lit at the first look', 'displayWas != Display::On && seen', 'displayWas != Display::On'),
 ('wake asked for ever', '    if (display == Display::On) wakeAsked = false;\n', ''), ('failures switch off for good (as before)', 'if (!play || !ready) return reg;', 'static unsigned lost; if (reg < 0 && ++lost >= 20) mode = 0;\n    if (reg >= 0) lost = 0;\n    if (!play || !ready) return reg;'), ('failing chip read as fast as ever', 'broken() ? kFailPauseMs :', ''), ('read every 20 s', 'kFailPauseMs = 2000', 'kFailPauseMs = 20000'),
 ('says every failure', '++failures == kFailuresMax', '++failures >= kFailuresMax'), ('does not say that it works again', 'if (broken() && said == Said::Nothing) said = Said::Working;', ''), ('wake waits only 2 s (as before)', 'kWakeStaleMs = 25000', 'kWakeStaleMs = 2000'), ('wake waits 30 s', 'kWakeStaleMs = 25000', 'kWakeStaleMs = 30000'),
 ('sleep waits as long as a wake', 'ask == kWakeDisplay ? kWakeStaleMs : kStaleMs', 'kWakeStaleMs'), ('old wake kept though lit', 'if (display == Display::On && ask == kWakeDisplay) ask = kNothing;', ''), ('sleep dropped though lit', 'if (display == Display::On && ask == kWakeDisplay)', 'if (display == Display::On)'), ('unknown drops the wake', 'if (display == Display::On && ask == kWakeDisplay)', 'if (display != Display::Off && ask == kWakeDisplay)'),
 # an older sleep request
 ('wake drops nothing', 'if (act == Act::Wake && ask == kSleepDisplay)', 'if (false)'), ('second sleep behind a busy helper', 'if (sleeping || (sleepAsked', 'if ((sleepAsked'), ('late sleep stays dark', 'if (guard && wentDark)', 'if (false)'),
 ('late sleep: guard not set', 'guard = sleeping;', ''), ('late sleep: guard for ever', 'if (!sleeping) guard = false;', ''), ('late sleep: not watched further', 'relit++; wakeAsked = true;', 'relit++;'), ('taken sleep not remembered', 'if (what == kSleepDisplay) { busy = true;', 'if (false) { busy = true;'),
 ('no settling', 'busy = false; settling = true;', 'busy = false;'), ('settling 1000', 'kSettleMs = 1500', 'kSettleMs = 1000'), ('busy for ever', 'ms < busyAt + kBusyMs', 'true'), ('busy: clocks cross', 'ms < busyAt + kBusyMs', 'ms - busyAt < kBusyMs'), ('waiting request is no sleep under way', '(ask == kSleepDisplay && ms <= askAt + kStaleMs) || ', ''),
 ('untaken request blocks for ever', '(ask == kSleepDisplay && ms <= askAt + kStaleMs)', 'ask == kSleepDisplay'),
 # Desk
 ('never stale', 'if (ask && ms > askAt + (', 'if (false && ms > askAt + ('), ('stale after 1 s', ' kStaleMs = 2000', ' kStaleMs = 1000'), ('stale after 3 s', ' kStaleMs = 2000', ' kStaleMs = 3000'), ('two waiters', 'if (waiting) return false;', ''), ('waiter never leaves', 'void leave() { waiting = false; }', 'void leave() {}'),
 ('request given twice', 'ask = kNothing; taken++;', 'taken++;'),
 ('logging acts', 'if (mode < 2) return false;', ''), ('set keeps the request', 'play = 0; ask = kNothing;\n    return true;', 'play = 0;\n    return true;'), ('set keeps the made-up press', 'mode = uint32_t(v); play = 0;', 'mode = uint32_t(v);'), ('made-up press while off', 'if (mode) play = kPlayed;', 'play = kPlayed;'),
 ('made-up press before ready', 'if (!play || !ready) return reg;', 'if (!play) return reg;'), ('made-up press hides a failure', 'return reg < 0 ? reg : reg &', 'return reg &'), ('made-up press one reading', 'kPlayed = 6', 'kPlayed = 1'), ('sleep and wake swapped', '? kSleepDisplay : kWakeDisplay', '? kWakeDisplay : kSleepDisplay'),
 # how often it reads
 ('fast while not ready', ': changing ?', ': changing || !armed ?'), ('never calmer', 'stuck ? kStuckPauseMs :', ''), ('calmer after 3 s', 'kStuckMs = 30000', 'kStuckMs = 3000'), ('says it again and again', 'else if (!stuck && ms', 'else if (ms'), ('stays calm', 'if (!d) holding = stuck = false;', 'if (!d) holding = false;'), ('hold time not started anew', 'if (!d) holding = stuck = false;', 'if (!d) stuck = false;'),
 ('calm pause makes a gap', 'kStuckPauseMs = 250', 'kStuckPauseMs = 600'), ('slow confirm', 'changing ? kEdgeMs :', ''),
]
def one(m):
    what, a, b = m
    if header.count(a) != 1: return what, f'the text is there {header.count(a)} times'
    with tempfile.TemporaryDirectory() as d:
        open(d + '/T30PowerKey.h', 'w').write(header.replace(a, b))
        c = subprocess.run(['clang++', '-std=c++20', '-w', '-O1', '-I' + d, test, '-o', d + '/t'], capture_output=True, text=True)
        if c.returncode: return what, 'does not compile: ' + c.stderr[:300]
        try: r = subprocess.run([d + '/t'], capture_output=True, text=True, timeout=60)
        except subprocess.TimeoutExpired: return what, None      # hangs: noticed
        return what, None if r.returncode else 'NOT NOTICED'      # a crash counts as noticed
with ThreadPoolExecutor(4) as p: bad = [(w, e) for w, e in p.map(one, M) if e]
for w, e in bad: print(f'{w}: {e}')
print(f'{len(M) - len(bad)} of {len(M)} deliberate mistakes noticed'); sys.exit(bool(bad))
