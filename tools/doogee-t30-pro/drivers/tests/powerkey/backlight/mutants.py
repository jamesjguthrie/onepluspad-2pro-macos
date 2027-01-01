#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""mutants.py DIR   one deliberate mistake at a time in a copy of DIR's T30Light.h (test.cpp must notice it) or T30LightDriver.h (test-driver.cpp must). Four at a time."""
import os, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
here, tree = os.path.dirname(os.path.abspath(__file__)), sys.argv[1]
CORE = [      # (what, text, instead)
 ('settle 10 ms', 'kSettle = 40', 'kSettle = 10'), ('3 s without a picture', 'kLatest = 2000', 'kLatest = 3000'), ('an old picture counts', 'began != epoch()', 'false'), ('no 2 s limit', ' || now >= onAt + kLatest)) {', ')) {'),
 ('selector not looked at', 'return !(words.mux & kMuxOff) && ', 'return '), ('gate not looked at', ' && !(words.gate & kGateOff)', ''), ('lights without the clock', 'if (!clock()) return false;', 'clock();'),
 ('puts back what is there', 'back = lower ? words.duty : found;', 'back = words.duty;'), ('forgets a lower one', 'back = lower ? words.duty : found;', 'back = found;'), ('one step brighter', 'put(back, true);\n    if', 'put(back | 1u << 16, true);\n    if'),
 ('duty not written', ' io.write(kDuty, duty);', ''), ('not taken over', 'io.write(kCommit, 1); ', ''), ('dark after the shutdown', 'return !stopped && (blinkEnd', 'return (blinkEnd'),
 ('half dark stays', '        if (block.dark()) light(now);\n', ''), ('no second look', 'checkAt = now + kLatest; return true;', 'return true;'), ('panic without a clock', 'if (dark() && back && clock())', 'if (back && !clock())'),
 ('the same event again', 'if (on == display) return;', ''), ('trial without end', 'if (blinkEnd && now >= blinkEnd) blinkEnd = 0;', ''), ('on bit not looked at', 'if (!(words.on & 1) || !bright(words.duty))', 'if (!bright(words.duty))'), ('again after 5 s', 'againAt = now + kAgain;\n    return false;', 'againAt = now + 50 * kAgain;\n    return false;'),
 # the second review
 ('marked dark only after the writes', '    __atomic_store_n(&isDark, true, __ATOMIC_RELEASE);      // before the first write: a panic from here on lights again\n    put(back & ~kBright, false);\n', '    put(back & ~kBright, false);\n    __atomic_store_n(&isDark, true, __ATOMIC_RELEASE);\n'),
 ('shutdown lights only once', 'if (block.dark() && !wantDark()) at(', 'if (block.dark() && !wantDark() && !stopped) at('), ('one miss gives up (as before)', 'kTries = 3', 'kTries = 1'), ('two misses give up', 'kTries = 3', 'kTries = 2'), ('four misses', 'kTries = 3', 'kTries = 4'),
 ('misses add up for ever', 'inRow = 0; *say = Say::Darkened;', '*say = Say::Darkened;'), ('own 2 does not start anew', 'leaveLit = false; inRow = 0;', 'leaveLit = false;'), ('a miss is tried again at once', 'leaveLit = true; *say', '*say'), ('a miss lasts for ever', 'pressEnd = answerAt = 0; leaveLit = false;\n    __atomic', 'pressEnd = answerAt = 0;\n    __atomic'),
 ('a failed trial changes the mode', 'if (mode == 2 && ++inRow >= kTries)', 'if (++inRow >= 1 && mode != 2)'),
 # the button
 ('the button does nothing (as before)', '    presses++; pressEnd = now + kPressLit;', '    presses++;'), ('lit by the button for ever', 'if (pressEnd && now >= pressEnd) { pressEnd = 0; againAt = 0; }', ''), ('lit 9 s', 'kPressLit = 10000', 'kPressLit = 9000'), ('lit 11 s', 'kPressLit = 10000', 'kPressLit = 11000'), ('told after 1 s', 'kAnswer = 2000', 'kAnswer = 1000'),
 ('the button with the switch at 1', 'if (mode != 2 || display', 'if (!mode || display'), ('the button with the switch at 0', 'if (mode != 2 || display', 'if (display'), ('the button with the display on', 'if (mode != 2 || display || stopped', 'if (mode != 2 || stopped'), ('the button after the shutdown', 'display || stopped ||', 'display ||'),
 ('second press ignored', '!(block.dark() || pressEnd)', '!block.dark()'), ('display on does not end it', 'onAt = now; pressEnd = answerAt = 0;', 'onAt = now;'), ('the same mode ends it', 'if (want != mode) pressEnd', 'pressEnd'), ('another mode does not end it', 'if (want != mode) pressEnd = answerAt = 0;', ''),
 ('no timer for its end', 'at(answerAt); at(pressEnd);', 'at(answerAt);'), ('no timer for the 2 s', 'at(answerAt); at(pressEnd);', 'at(pressEnd);'), ('waits for the clock without saying so', 'pressEnd = 0; againAt = 0;', 'pressEnd = 0;'),
]
DRIVER = [
 ('shutdown: no go()', '    light.stop();\n    go();\n    IOLockLock(lock);\n', '    light.stop();\n'), ('shutdown: no stop()', '    light.stop();\n', ''), ('shutdown: not passed on', '    IOService::systemWillShutdown(specifier);\n', ''), ('no PMinit', '    PMinit();\n', ''), ('no joinPMtree', 'root->joinPMtree(this);', '(void)root;'),
 ('no registerPowerDriver', 'if (registerPowerDriver(this, states, 2) != kIOReturnSuccess)', 'if (false)'), ('not on the panic list', 'setProperty("IOPlatformPanicAction", priority);', ''), ('no registerService', '    registerService();\n', ''), ('panic: other word', 'isEqualTo("IOPlatformPanicAction")', 'isEqualTo("IOPlatformPanic")'),
 ('panic takes the lock', '{ light.block.last();', '{ IOLockLock(lock); light.block.last(); IOLockUnlock(lock);'), ('no timer', '        thread_call_enter_delayed(timer, mach_absolute_time() + wait);\n', ''), ('wrong page', 'a >= t30light::kPwm ? 2 :', 'a >= t30light::kPwm ? 1 :'), ('wrong word', '(a & 0xfff) / 4', '(a & 0xff0) / 4'),
 ('picture() does nothing', 'if (light.picture(began, now())) go(); else', ''), ('display() does nothing', 'light.setDisplay(on, now()); go();', 'IOLockUnlock(lock);'), ('the button: other word', 'kT30LightPress = "t30-light-press"', 'kT30LightPress = "t30-light"'), ('the button: no go()', 'if (light.press(now())) { go(); return', 'if (light.press(now())) { IOLockUnlock(lock); return'),
 ('the button: lock kept', '        IOLockUnlock(lock);\n        return kIOReturnNotReady;', '        return kIOReturnNotReady;'), ('switch: mapped at the start', '    if (!lock || !timer) return false;\n', '    if (!lock || !timer || !light.block.io.open()) return false;\n'),
]
def run(cmd, seconds):
    try: return subprocess.run(cmd, capture_output=True, text=True, timeout=seconds).returncode != 0
    except subprocess.TimeoutExpired: return True      # hangs: noticed
def one(job):
    driver, (what, a, b) = job; name = 'T30LightDriver.h' if driver else 'T30Light.h'; text = open(f'{tree}/{name}').read()
    if text.count(a) != 1: return what, f'the text is there {text.count(a)} times'
    with tempfile.TemporaryDirectory() as d:
        for f in ('T30Light.h', 'T30LightDriver.h'): shutil.copy(f'{tree}/{f}', d)
        open(f'{d}/{name}', 'w').write(text.replace(a, b))
        if driver: open(d + '/light.inc', 'w').write(subprocess.run(['bash', here + '/cut.sh', d + '/T30LightDriver.h'], capture_output=True, text=True).stdout)
        c = subprocess.run(['clang++', '-std=c++20', '-w', '-O1', '-I' + d, f'{here}/test-driver.cpp' if driver else f'{here}/test.cpp', '-o', d + '/t'], capture_output=True, text=True)
        if c.returncode: return what, 'does not compile: ' + c.stderr[:300]
        runs = [['untouched'], ['shutdown'], ['panic'], ['20']] if driver else [['300']]
        return what, None if any(run([d + '/t'] + r, 60) for r in runs) else 'NOT NOTICED'
jobs = [(False, m) for m in CORE] + [(True, m) for m in DRIVER]
with ThreadPoolExecutor(4) as p: bad = [(w, e) for w, e in p.map(one, jobs) if e]
for w, e in bad: print(f'{w}: {e}')
print(f'{len(jobs) - len(bad)} of {len(jobs)} deliberate mistakes noticed ({len(CORE)} in T30Light.h, {len(DRIVER)} in T30LightDriver.h)'); sys.exit(bool(bad))
