<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Kernel <-> service, the keyboard case (in the image metal101, 1 Jan 2027)
Status: the text is fixed unless a line below says CHANGED. In use on the tablet since 1 Jan 2027 (image metal101).

## kern.t30_dock_run (root, write; reading shows the long state line as before)
| Command | What | Refused (EPERM) when |
|---|---|---|
| `everyday N` (1-120 s) | keyboard mode without battery limits, no "during" lines. Returns when the order is accepted, NOT when the keyboard is found: then watch `port` and `last` | no case, no proof, no fresh reading, charger fault, cable side owed, 3 failures, cut; also while it runs already (use `renew`) |
| `renew N` (1-120 s) | new time limit from now on; no log line. Answer within about 20 ms | no everyday trial is on |
| `look N` (1-15 s) | the port goes to the cable, all keys let go, the HID devices stay. Answer after about 0.2-0.3 s (calculated; up to 2 s more if T30Battery is slow with the BC1.2 bit), the gadget is connected then | no everyday trial is on (so also a second `look`) |
| `stop` | as before; during a look it also ends the devices at once. Returns at once, always 0 | never |
| `passed-before` | as before | voltage was seen, or something is on |
Other errors: EINVAL unknown word or number out of range, EBUSY another command is being answered, ETIMEDOUT no answer in 4 s (then it will not come true later). While the keyboard is being looked for (up to 8 s) commands other than `stop` can end in ETIMEDOUT.

- **One look cannot be extended.** For "3 s, or 8 s after a bus reset without a request" send `look 10` at once and decide after 3 or 8 s: `everyday 60` (charger) or `stop` (computer; ends the devices, the cable keeps the port).
- A look ends its devices: after N s, at `stop`, when the case comes off, at any other trial (`keyboard`, `power`...), at a cut. An `everyday` accepted before that goes on with the same devices. If it fails (keyboard not found), they stay until N s are over, so one more try can still use them.
- An `everyday` after a look that fails while the look's time still runs gives `port=looking` again, not `cable`: for the service that is a failure.
- When the lease of `everyday` runs out: cable, devices end, `last=time`.
- 60 s of everyday use clear `fails`. Three failures in a row: refused until the case was off once (as before).

## kern.t30_dock_wait (root only, string, not in `sysctl -a`)
Argument: `"SEQ MS"`, decimal: the last seen sequence number and the longest wait (0-60000 ms). SEQ 0 = never seen any. Two ways:
1. One call, best for a C program: `sysctlbyname("kern.t30_dock_wait", line, &len, "17 20000", 8)`, old and new together. Waits until seq is not SEQ, or MS are over, then gives the line. `line`: 256 bytes are enough.
2. Shell: write, then read. The write is kept for the NEXT read only; a read without one answers at once. (`sysctl -w` reads by itself before and after, so its own output may already be the waited line.)
Errors: EPERM not root, EINVAL bad argument, EINTR a signal came while waiting.
CHANGED after the reviews: the watching of the cable (two registers of the charger chip once a second; a whole reading when its port controller does not answer) begins with the driver, not with the first use. It changes nothing, but a whole reading also writes 0x1a6, the choice of the channel to measure, as T30Battery does itself every round (same thread). Else a Mac pulled before the service began left its requests to the next cable.

Line: `v1 seq=N case=0/1 cable=0/1/unknown plug=N setups=N resets=N port=cable/case/looking left-ms=N quiet-ms=N proved=0/1 cut=0/1 last=WORD fails=N backfeed=0/1`
- `seq` goes up when case, cable, plug, port, proved, cut, last, fails or backfeed change, and when setups or resets go from 0 to more or back to 0. NOT when they only grow, and not for left-ms and quiet-ms. It starts at 1. Compare with "not equal".
- `cable`: 1 at once when CC shows an offer and the power-ready bit is set; 0 after 1 s without an offer (or, when the port controller does not answer, below 1000 mV for 1 s). In between the last answer stays. `unknown`: none yet, or no reading for 5 s.
- `plug`: insertions since the watching began. A cable that was in already at the first look is plug 1, and its setups and resets count from the start of the tablet.
- `setups`, `resets`: since this plug or since the last `look` began, whichever is later. They stay as they are after the cable is out.
- `port`: `case` from the moment `everyday`/`keyboard` is accepted; `looking` while a look keeps the devices; else `cable`. The 5 V trials `power`, `power-cable` leave the port with the cable.
- `left-ms`: of the lease, or of the look; 0 otherwise.
- `quiet-ms`: since the last input report of the case; the time since the start of the tablet if there was none.
- `last`: none time asked case-off not-found lost pin voltage blind fault battery detection cut no-timer look full.
  `full` is NEW after the reviews: macOS still has so many devices of earlier trials (64) that this keyboard or its trackpad could not be given to it. Everyday use ends then (5 V off, port to the cable) and it counts as no failure. macOS took no device for another reason: `not-found`, a failure.
  Taking the case off can show as `lost` instead of `case-off`: its USB devices are gone sooner than the pin has been steady for 52 ms. Look at `case`. The case coming off clears `fails`.
- `cut=1`: final until the next start. If the driver's thread hangs, the cut is seen only when the wait is over, not at once.
- `backfeed=1`: our own 5 V came back at USB-C (only looked for in everyday use). Final: cut=1, proved=0, last=voltage; `passed-before` is refused. Delete the stored proof. Two ways: a rise within the first second of our 5 V (two readings in a row, about 0.2 s), or, NEW after the reviews, more than 3000 mV for 3 minutes without a break while CC shows no cable. A port controller that does not answer counts as "no cable" in the first second; later as what it said last.

## Found when both sides ran together (drivers/tests/dock/joined, made-up time; no change to the text above)
- `everyday` right after a cable was pulled can be refused (EPERM, "the charger reports a fault") while charger state 8 passes. The service tries again after 2 s.
- A cable changed in less than about 1.1 s is never seen as out, from 2.0 s on always (readings once a second while the cable has the port). In between it depends on the moment.
- `backfeed=1` can be a false alarm.
