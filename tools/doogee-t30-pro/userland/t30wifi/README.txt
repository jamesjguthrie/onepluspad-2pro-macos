SPDX-License-Identifier: BSD-2-Clause-Patent
t30wifi: the service that keeps the tablet's Wi-Fi connected without a Mac (29 Dec 2026).

t30wifid.h            every decision, no system call (state machine, one call = at most one command to the driver)
t30wifid.c            the system's side: sysctl, files, supplicant, ping, temperature, log; also `t30wifi on | off | status`
org.t30.wifi.plist    launchd job (root, KeepAlive)
build.sh              the tablet's binary; `build.sh test` = all tests on this Mac (about 2 minutes; DAYS=N invented days for each of 10 processes)
install.sh [adopt | remove]   to the tablet and away again, over the USB command line; does not switch Wi-Fi on. If Wi-Fi runs already by hand it stops and says so;
                      adopt: the service takes that connection over (the same as `t30wifi on`)
test.cpp, test-live.h, test-trace.h, test-install.sh   the tests

USE (on the tablet)   sudo t30wifi on | sudo t30wifi off | t30wifi status. While the service runs, "off" means the radio is OFF
                      (it switches the radio off within 2 s). For work by hand: launchctl bootout system/org.t30.wifi.

FILES  /private/var/t30wifi/on          wanted
                            trying      the freeze guard: "a start-up is under way in this start of macOS"
                            starts      what must outlive the service but not macOS: last start-ups, memory test passed, wrong password, password was right once, too hot (no names)
       /private/var/run/t30wifi.status  key=value, readable by everybody; since, next, updated: seconds since 1970 (next 0: nothing planned); why: one fixed word or "-"
       /private/var/log/t30wifi.log     and one old copy .1, at most 256 KB each

WHERE IT GOES BEYOND THE CONTRACT, OR READS IT IN ONE WAY
- A new start of macOS is told by kern.bootsessionuuid and the uptime; kern.boottime (also in the file) decides only if there is no uuid. kern.boottime moves when the clock is set,
  which happens just after Wi-Fi comes up: alone it would have locked Wi-Fi after a restart of the service.
- `t30wifi on` removes an earlier start's guard; the service does not. "off" keeps it. While it stands, no command at all is sent, not even 0.
- The guard stands from the first command until a connection has HELD FOR 60 S (contract: until connected): a panic in the first traffic would otherwise come at every start.
  It is taken away while the radio only waits for a network after a try that ended well, and set again before each further try: an empty battery away from home does not block Wi-Fi.
- Reason 15 three times in a row stops only a password that never worked. One that was connected once is tried on every 300 s (state "lost", why "keys"): 15 also comes when messages
  get lost at the edge of the range. A 6 that ends with not heard, refused or not supported breaks the row. After the password was changed in the access point: store the network anew.
- Another network stored while connected: 7 at once, then the join takes the new one. `on` alone while connected changes nothing.
- Too hot: remembered over a restart of the service, not over a restart of macOS.
- The service is ended (SIGTERM) while a command is at work: the guard file gets the line "ended". The next service tries again and says so in the log; it does not block.
- `on`, or a network stored anew, makes the next start-up free of the "3 in 30 minutes" (a person asked), and ends "password".
- After a failed 6 the driver's own timer (5 minutes) is as long as our longest pause: the join then comes about 20 s before the timer, so after about 280 s.
- Associated but not connected after 20 s: 7 and the next pause. After any failed start-up command: one 0.
- Too hot and then not readable: still "hot" for 10 minutes, only then "fine".
- No network stored: the radio stays off, state "trouble", why "no-network-stored". No kern.t30_wifi_link: "trouble", "no-kernel-part", no command.
- A command that is at work can not be broken off (11 up to 20 s): "off" then follows after it.
- kern.t30_wifi_minutes stays at 20 afterwards (on.sh's joins then last 20 minutes, not 120, until a restart).

KNOWN GAPS
- The service is killed hard in a start-up AND macOS is restarted cleanly within the 10 s before launchd starts it again: the guard stays and Wi-Fi waits for `t30wifi on`.
  The same if the power goes away hard in the first 60 s of the first connection.
- A freeze after a connection has held for 60 s (also in a later join) is not remembered. Nor one in the first 60 s if the service was ended in order (install.sh) in them.

MACOS'S OWN WI-FI MENU (in use on the tablet since 30 Dec 2026)
  t30wifi menu 0 | 1 | 2      0 en1 is an Ethernet interface (default), 1 a Wi-Fi interface to look at, 2 macOS decides about on/off, joining and leaving. From 0 and to 0: next start
- Files in /private/var/t30wifi: menu (the wish), menu-trying (macOS went down hard while the interface was new: stays with 0 until `t30wifi menu N`; if "trying" is of the same start, the radio gets one more try), menu-off, menu-owner.
