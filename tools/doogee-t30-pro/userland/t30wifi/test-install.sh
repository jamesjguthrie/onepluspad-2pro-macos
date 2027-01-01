#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# test-install.sh   install.sh in a copy of the folders it uses, with invented USB tools: no command reaches the tablet. The "tablet" is a folder; every absolute path of a command is put into it.
set -e; cd "$(dirname "$0")"; I=$PWD/${INSTALL:-install.sh}; P=$PWD/org.t30.wifi.plist; W=$(cd "$(mktemp -d)" && pwd -P); trap 'rm -rf "$W"' EXIT; bad=0
new() {      # LINKS...   a tablet whose kern.t30_wifi_link gives these lines one after the other, the last one for ever
  rm -rf "$W/m"; mkdir -p "$W/m/tools" "$W/m/build/t30wifi" "$W/m/userland/t30wifi" "$W/m/t/bin"; T=$W/m/t; mkdir -p "$T"/private/var/{t30wifi,tmp,run,log} "$T/Library/LaunchDaemons"; cp "$I" "$W/m/userland/t30wifi/install.sh"; cp "$P" "$W/m/userland/t30wifi/"
  echo 'printf "#!/bin/bash\necho state=off\n" > build/t30wifi/t30wifid' > "$W/m/userland/t30wifi/build.sh"; touch "$T/private/var/t30wifi/t30supplicant"; printf '%s\n' "$@" > "$T/links"; : > "$T/log"
  cat > "$W/m/tools/usb-shell.py" <<'PY'
import os, re, subprocess, sys
t = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 't'); assert sys.argv[1] == '-t' and len(sys.argv) == 4
c = re.sub(r'(?<![\w./])/(private|Library|usr/local)/', lambda m: f'{t}/{m[1]}/', sys.argv[3]); assert len(sys.argv[3]) < 700
sys.exit(subprocess.run(['/bin/bash', '-c', c], env={'PATH': t + '/bin:/usr/bin:/bin', 'T': t}).returncode)
PY
  printf 'import os, shutil, sys\nt = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "t")\nshutil.copy(sys.argv[1], t + sys.argv[2]); open(t + "/log", "a").write("push\\n")\n' > "$W/m/tools/usb-push.py"
  cat > "$T/bin/sysctl" <<'SH'
#!/bin/bash
[ "$1" = -w ] && { echo "sysctl $2" >> $T/log; echo "$2"; exit; }
head -1 $T/links; [ "$(wc -l < $T/links)" -gt 1 ] && sed -i '' 1d $T/links; exit 0
SH
  cat > "$T/bin/launchctl" <<'SH'
#!/bin/bash
case $1 in print) [ -e $T/loaded ]; exit;; esac; [ $1 = bootout ] && rm -f $T/loaded
case $1 in bootout | bootstrap) echo "$1 on=$(ls $T/private/var/t30wifi/on 2> /dev/null | wc -l | tr -d ' ') $(head -1 $T/links | cut -d' ' -f2) $(head -1 $T/links | grep -o 'busy=.')" >> $T/log;; esac
SH
  for x in codesign plutil chown pkill sync; do printf '#!/bin/sh\nexit 0\n' > "$T/bin/$x"; done; chmod 755 "$T"/bin/*
}
run() { PAUSE=0 bash "$W/m/userland/t30wifi/install.sh" "$@" > "$W/out" 2>&1 && rc=0 || rc=$?; log=$(tr '\n' ',' < "$T/log"); }
is() { [ "$2" = "$3" ] || { bad=1; echo "  WRONG (install.sh, $1): \"$2\", wanted \"$3\""; tail -4 "$W/out"; }; }
wanted() { echo on > "$T/private/var/t30wifi/on"; }
OFF="v1 off gen=0 left=0 busy=0" CON="v1 connected gen=1 left=1000 busy=0"

new "$OFF"; run; is "radio off" "$rc $log" "0 push,push,bootout on=0 off busy=0,bootstrap on=0 off busy=0,"; is "installed" "$(ls "$T/usr/local/t30")" t30wifid
new "$CON"; run; is "by hand" "$rc $log" "1 "; grep -q 'install.sh adopt' "$W/out" || is "by hand: says why" no yes
new "$CON"; run adopt; is "by hand, adopt" "$rc $log" "0 push,push,bootout on=0 connected busy=0,bootstrap on=1 connected busy=0,"
new "$CON"; wanted; run; is "wanted" "$rc $log" "0 push,push,bootout on=1 connected busy=0,bootstrap on=1 connected busy=0,"
new "$OFF" "$OFF" "$CON"; run; is "joined by hand meanwhile" "$rc $log" "1 push,push,"
new "$CON" "$CON" "v1 off gen=0 busy=1" "v1 radio gen=0 busy=0" "v1 radio gen=0 busy=1" "v1 firmware gen=0 busy=0" "v1 ready gen=0 busy=1" "$CON"; wanted; run; is "a start-up under way" "$rc $log" "0 push,push,bootout on=1 connected busy=0,bootstrap on=1 connected busy=0,"
new "$OFF"; wanted; echo state=starting > "$T/private/var/run/t30wifi.status"; touch "$T/loaded"; run; is "between two commands of a start-up" "$rc $log" "1 push,push,"
rm "$T/loaded"; : > "$T/log"; run; is "an old status file, no service" "$rc $log" "0 push,push,bootout on=1 off busy=0,bootstrap on=1 off busy=0,"
new "v1 firmware gen=0 busy=0"; wanted; run; is "a start-up that does not end" "$rc $log" "1 push,push,"
new "$OFF"; wanted; run remove; is "remove" "$rc $log" "0 bootout on=1 off busy=0,sysctl kern.t30_wifi=0,"; is "remove: files" "$(ls "$T/private/var/t30wifi")" t30supplicant
new "$OFF"; run maybe; is "another word" "$rc $log" "1 "
[ $bad = 0 ] && echo "install: 11 cases, 0 wrong"; exit $bad
