SPDX-License-Identifier: BSD-2-Clause-Patent
t30case: with the keyboard case on, its keyboard and trackpad work, unless a computer answers on the cable (1 Jan 2027). Kernel side: INTERFACE.md
In use on the tablet since 1 Jan 2027 (image metal101); an evening's use is still to come. The tests here are against an invented kernel; drivers/tests/dock/joined runs the rules and command()/ask() with the real kernel headers in made-up time.

t30case.h            every decision, no system call (state machine; one call = at most one command to the kernel)
t30case.c            the system's side: the two sysctls, files, log, battery; also the command t30case
org.t30.case.plist   launchd job (root, KeepAlive)
build.sh             the tablet's binary in build/. build.sh test = all tests on this Mac (DAYS=N invented days for each of 3 processes); build.sh mutants = deliberate mistakes
install.sh [check | remove]   to the tablet and away again, over the USB command line. SWITCHES NOTHING ON: the setting is "cable" afterwards, also after an update
test.cpp, test-live.sh, test-install.sh, mutants.py   the tests

USE (on the tablet)
  sudo t30case auto       case on: keyboard. Charger: a pause of about 4 s once, then keyboard and charging. Computer: the cable, until it is pulled out
  sudo t30case keyboard   the same without the question: the keyboard also beside a computer (no log, no shell over USB). Until the next start, then auto
  sudo t30case cable      the case stays off, also after a restart
  t30case status          for everybody; lines with "->" say what to do
  Taking the case off always gives the port to the cable.

BEFORE auto WORKS the 5 V proof must be stored, once, by hand (one line that begins with "proved "):
  echo "proved DATE IMAGE what was measured" > /private/var/t30case/proved

FILES  /private/var/t30case/setting   auto | keyboard START | cable [why]. None or not readable: cable
                            proved    the 5 V proof. Deleted when our own 5 V comes back at USB-C (backfeed=1); the setting is then cable
                            trying    the guard: "the keyboard is on in this start of macOS"; trying: less than 60 s of good use, good: more, low: good and the battery at 5 % or less, low-trying: 5 % or less and not yet 60 s
                            crashes   hard ends: in a row in the first minute, and the last ones later than that
       /private/var/run/t30case.status, /private/var/log/t30case.log (and .1, at most 256 KB each). Neither says when somebody typed: while a look waits for a pause in the typing (at most 10 s), not even the new cable is told

RULES IN SHORT
- No command in the first 60 s after the start of macOS. One question for each plug, asked by giving the port to the cable: a request within 3 s (8 s after a bus reset) = computer, else charger.
- "everyday 60", renewed every 20 s. Service dead: the cable has the port back within 60 s. The kernel's line not readable: no command, the same way back.
- Failure: again after 2 s, then 10 s, after the third not before the case was off once (or the setting was written anew, as far as the kernel allows it). 60 s of use clear the count.
  A command that is refused switched nothing: again after 2, 10, then every 60 s.
- Hard end in the keyboard's first minute: the next start stays with the cable; the second in a row: setting cable. Three later ones within a day: setting cable. `t30case auto` or `keyboard` forgets them.
- Down in that first minute with 5 % or less: the next start stays with the cable too, but it is never counted and never changes the setting. So at most every second start switches on.
- macOS still has 64 devices of earlier keyboard uses (why=too-many-old-devices): blocked, the port is the cable's; taking the case off gives one more try, a restart helps.
- A cut is final until the next start; the status says so.
- No battery limit, no switch-off in the dark, no lid, nothing about the display.

WHERE IT GOES BEYOND THE DESIGN
- The battery's percentage is read for one thing only: at 5 % and below, after the first good minute, the guard says "low", and a hard end is then not counted as a crash. Otherwise "until the battery dies" would end in setting cable.
- The case must be on for 0.5 s more than the kernel's 0.3 s: its contact bounced when it was put on.
- The guard file stays for 10 s after the keyboard: switching back can go wrong too.
- A keyboard trial by hand is left alone. It is told from ours by "renew", which the kernel takes only for everyday use (one "dock: refused" line in the log).
- If "look" fails three times, the service says "stop" and asks on the cable's port; macOS then sees the keyboard as a new one.

KNOWN GAPS
- A computer that sends its first request later than 3 s without a bus reset, or later than 8 s with one, or that sleeps, counts as a charger: replug it awake, or t30case cable.
- The Mac's cable changed for a charger's (or the other way) in less than about 2 s: taken for the same cable, the old answer stays. Pull it out and wait 2 s.
- A charger that only touches the port in the first second after the keyboard came on can look like our own 5 V: cut, proof deleted, setting cable.
- A charger or cable that gives 5 V and no offer on CC (against the USB-C rules) is not seen as a cable; after 3 minutes beside the keyboard it is taken for our own 5 V coming back: cut, proof deleted, setting cable. The user's charger offers 3.0 A.
- macOS's on-screen keyboard keeps one device of every ended keyboard use: after about 63 times case off or Mac in, a restart is needed. The status says so.
- The service restarts while a charger is in: it asks again, one more pause of 4 s.
- The service is killed hard and macOS is restarted in order before launchd starts it again: counted as a hard end. Holding the power button (forced restart) while the keyboard is on counts as well.
- No notification on the screen for a cut; only status and log.
