#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# The case has no Command and no Esc key. Home = left Command, End = right Command, the house key (top left) = Esc. LaunchDaemon org.t30.keys, as root, at each start and then once a minute:
# the setting lives in macOS's event system and is lost with it, so it is set again only when it is missing. It counts for every keyboard, not only for the case.
# The house key's code (consumer "AC Home", 0x223) was confirmed on the tablet on 1 Jan 2027.
# Off for good: launchctl disable system/org.t30.keys, then restart
M='{"UserKeyMapping":[{"HIDKeyboardModifierMappingSrc":0x70000004A,"HIDKeyboardModifierMappingDst":0x7000000E3},{"HIDKeyboardModifierMappingSrc":0x70000004D,"HIDKeyboardModifierMappingDst":0x7000000E7},{"HIDKeyboardModifierMappingSrc":0xC00000223,"HIDKeyboardModifierMappingDst":0x700000029}]}'
now=$(/usr/bin/timeout -k 2 10 /usr/bin/hidutil property --get UserKeyMapping 2> /dev/null) || exit 0      # the event system is not there yet: next minute
for n in $((0x70000004A)) $((0x70000004D)) $((0xC00000223)); do
  case $now in *"Src = $n"*) ;; *) /usr/bin/timeout -k 2 10 /usr/bin/hidutil property --set "$M" > /dev/null; exit;; esac
done
