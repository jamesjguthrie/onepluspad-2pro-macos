#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# The helper with stand-ins for sysctl, pmset, caffeinate, timeout and sleep: right command for each answer, no tight loop on errors, a command that hangs and ignores the first signal is cut off, waits for a late switch, ends by itself on an older image
set -e; cd "$(dirname "$0")"; D=$(mktemp -d); trap 'rm -rf "$D"' EXIT; plutil -lint -s org.t30.powerkey.plist; bash -n t30powerkey.sh
for p in pmset caffeinate sleep; do printf '#!/bin/bash\necho "%s $*" >> %s/log\n' $p "$D" > "$D/$p"; done
printf '#!/bin/bash\ncase "$1 $2 $3 ${4##*/}" in "-k 2 20 pmset" | "-k 2 10 caffeinate") shift 3; exec "$@";; *) echo "no limit: $*" >> %s/log; exit 9;; esac\n' "$D" > "$D/timeout"
cat > "$D/sysctl" <<S
#!/bin/bash
case "\$*" in
  "-n kern.t30_powerkey") n=\$(cat $D/missing); [ \$n = 0 ] || { echo \$((n - 1)) > $D/missing; exit 1; }; echo 0;;
  "-w kern.t30_powerkey=2") [ ! -f $D/nowrite ] || exit 1; echo "mode 2" >> $D/log;;
  "-w machdep.t30_light=2") echo "light 2" >> $D/log; exit 1;;      # refused, as on an image without it: goes on
  "-n kern.t30_powerkey_wait") read -r a < $D/answers || { kill \$PPID; kill \$(cat $D/pid); exit 1; }; tail -n +2 $D/answers > $D/a2; mv $D/a2 $D/answers; [ "\$a" != bad ] || exit 1; echo "\$a";;
  *) echo "unexpected \$*" >> $D/log;;
esac
S
chmod +x "$D"/{pmset,caffeinate,sleep,sysctl,timeout}; bad() { echo "HELPER TEST: FAILED: $1"; exit 1; }
sed -e "s#/usr/sbin/sysctl#$D/sysctl#g; s#/usr/bin/pmset#$D/pmset#; s#/usr/bin/caffeinate#$D/caffeinate#; s#/usr/bin/timeout#$D/timeout#; s#/bin/sleep#$D/sleep#g" t30powerkey.sh > "$D/h.sh"
if grep -E '/(usr|bin|sbin)/' "$D/h.sh" | grep -v '^#' | grep -v "$D"; then bad "a command without a stand-in"; fi
helper() { rm -f "$D/log"; bash "$D/h.sh" 2> /dev/null & echo $! > "$D/pid"; rc=0; wait $! 2> /dev/null || rc=$?; }
echo 3 > "$D/missing"; printf '%s\n' 0 1 2 bad 0 1 7 > "$D/answers"; helper      # the switch is there at the fourth look
printf '%s\n' "sleep 5" "sleep 5" "sleep 5" "mode 2" "light 2" "pmset displaysleepnow" "caffeinate -u -t 2" "sleep 5" "pmset displaysleepnow" "sleep 5" > "$D/want"
diff "$D/want" "$D/log" || bad "wrong commands"
echo 999 > "$D/missing"; helper; [ $rc = 0 ] || bad "older image: exit $rc"; [ "$(sort "$D/log" | uniq -c | tr -s ' ')" = " 17 sleep 5" ] || bad "older image: $(cat "$D/log")"
echo 0 > "$D/missing"; touch "$D/nowrite"; helper; [ $rc = 1 ] || bad "refused write: exit $rc"; [ ! -e "$D/log" ] || bad "refused write: went on"
# the real timeout with short limits, and commands that ignore the first signal: the helper still comes to the next request, within a few seconds
grep -Eq '^ *1\) /usr/bin/timeout -k 2 20 /usr/bin/pmset displaysleepnow;;' t30powerkey.sh && grep -Eq '^ *2\) /usr/bin/timeout -k 2 10 /usr/bin/caffeinate -u -t 2;;' t30powerkey.sh || bad "a command without its limit"
rm "$D/nowrite"; for p in pmset caffeinate; do printf '#!/bin/bash\ntrap "" TERM; echo "%s $*" >> %s/log; while :; do /bin/sleep 0.1; done\n' $p "$D" > "$D/$p"; done
sed -i '' "s#$D/timeout -k 2 [12]0#/usr/bin/timeout -k 1 1#" "$D/h.sh"; printf '%s\n' 1 2 1 0 > "$D/answers"; t=$SECONDS; helper; [ $((SECONDS - t)) -lt 20 ] || bad "a hanging command holds the helper"
printf '%s\n' "mode 2" "light 2" "pmset displaysleepnow" "caffeinate -u -t 2" "pmset displaysleepnow" > "$D/want"; diff "$D/want" "$D/log" || bad "after hanging commands"
echo "HELPER TEST: PASSED"
