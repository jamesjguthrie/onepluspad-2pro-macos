#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# test-install.sh   install.sh with invented USB tools: no command reaches the tablet. The "tablet" is a folder; every absolute path of a command is put into it
set -e; cd "$(dirname "$0")"; S=$PWD; W=$(cd "$(mktemp -d)" && pwd -P); trap 'rm -rf "$W"' EXIT; bad=0; n=0
new() {      # WAIT-LINE   a fresh tablet
  rm -rf "$W/m"; I=$W/m/userland/t30case; T=$W/m/t; mkdir -p "$I/build" "$W/m/tools" "$T/bin" "$T"/private/var/{tmp,run,log} "$T/Library/LaunchDaemons"; cp "$S/install.sh" "$S/org.t30.case.plist" "$I/"
  printf 'printf "#!/bin/bash\\necho state=cable \\$1\\n" > "$(dirname "$0")/build/t30cased"\n' > "$I/build.sh"; echo "$1" > "$T/line"; : > "$T/log"
  cat > "$W/m/tools/usb-shell.py" <<'PY'
import os, re, subprocess, sys
t = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 't'); assert sys.argv[1] == '-t' and len(sys.argv) == 4 and len(sys.argv[3]) < 700
c = re.sub(r'(?<![\w./])/(private|Library|usr/local)/', lambda m: f'{t}/{m[1]}/', sys.argv[3])
sys.exit(subprocess.run(['/bin/bash', '-c', c], env={'PATH': t + '/bin:/usr/bin:/bin', 'T': t}).returncode)
PY
  printf 'import os, shutil, sys\nt = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "t")\nshutil.copy(sys.argv[1], t + sys.argv[2])\nif os.path.exists(t + "/spoil"): open(t + sys.argv[2], "a").write("x")\n' > "$W/m/tools/usb-push.py"
  printf '#!/bin/bash\ncat $T/line\n' > "$T/bin/sysctl"
  printf '#!/bin/bash\ncase $1 in print) [ -e $T/loaded ] || exit 1; echo "state = running";; bootout) [ -e $T/stuck ] || rm -f $T/loaded; echo bootout >> $T/log;; bootstrap) touch $T/loaded; echo "bootstrap $(cat $T/private/var/t30case/setting)" >> $T/log;; esac\n' > "$T/bin/launchctl"
  for x in codesign plutil chown sync sleep; do printf '#!/bin/sh\nexit 0\n' > "$T/bin/$x"; done; chmod 755 "$T"/bin/*
}
run() { PAUSE=0 bash "$I/install.sh" "$@" > "$W/out" 2>&1 && rc=0 || rc=$?; log=$(tr '\n' ',' < "$T/log"); }
is() { n=$((n+1)); [ "$2" = "$3" ] || { bad=1; echo "  WRONG (install.sh, $1): \"$2\", wanted \"$3\""; tail -4 "$W/out"; }; }
V="v1 seq=1 case=1"
new "$V"; run; is "first time" "$rc $log" "0 bootout,bootstrap cable installed,"; run check; is "check" "$rc" 0
echo auto > "$T/private/var/t30case/setting"; : > "$T/log"; run; is "again, was auto" "$rc $log" "0 bootout,bootstrap cable installed,"; is "says so" "$(grep -c 'was auto' "$W/out")" 1
echo "proved x" > "$T/private/var/t30case/proved"; echo x >> "$T/usr/local/t30/t30cased"; run check; is "check: another file" "$rc" 1
run remove; is "remove" "$rc" 0; is "what stays" "$(cd "$T"; find private usr Library -type f -o -type l)" "private/var/t30case/proved"; run check; is "check: nothing there" "$rc" 1; run remove; is "remove twice" "$rc" 0
new ""; run; is "an old image" "$rc $log" "1 "
new "$V"; touch "$T/spoil"; run; is "arrived wrong" "$rc $log" "1 "
new "$V"; touch "$T/loaded" "$T/stuck"; run; is "the old one does not end" "$rc $log" "1 bootout,"
new "$V"; run on; is "another word" "$rc $log" "1 "
[ $bad = 0 ] && echo "install: $n checks, 0 wrong"; exit $bad
