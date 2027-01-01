#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# t30sound   switches the speakers on after a start (launchd job org.t30.sound): kern.t30_audio=70, a silent check of about 3 s, then macOS has its sound.
#   t30sound run      what launchd starts          t30sound on | off     from now on, also after the next start
#   t30sound status
# The first access to the sound hardware froze tablets in theory (work/audio/STUDY.md): the file "trying" exists while it runs. If a start finds one, the last try never
# came back: no sound then, until somebody says `t30sound on`.
K=${T30SOUND:-/private/var/t30sound}; S=${SYSCTL:-/usr/sbin/sysctl}; W=${PAUSE:-5}
say() { echo "$(date '+%F %T') $*" >> "$K/log"; }
# macOS refuses to lock memory (mlock) once ALL locked memory is above vm.global_user_wire_limit, 3.4 GB here. The GPU's buffers alone reach 3 GB: then coreaudiod can not
# start the output, and a video with sound stands still (30 Dec 2026). Only ever raised, never lowered; the kernel's value comes back with each start.
LIMIT=5200000000
limit() {
  local v; v=$("$S" -n vm.global_user_wire_limit 2> /dev/null); case "$v" in ''|*[!0-9]*) say "locked memory: no limit to read"; return;; esac
  [ "$v" -ge "$LIMIT" ] && return
  "$S" -w vm.global_user_wire_limit=$LIMIT > /dev/null 2>&1; say "locked memory: limit $v -> $("$S" -n vm.global_user_wire_limit 2> /dev/null)"
}
go() {
  : > "$K/trying" && sync || { say "can not write $K/trying: no sound"; return 1; }
  local n
  for n in 1 2 3; do
    "$S" -w kern.t30_audio=70 > /dev/null 2>&1; local r; r=$("$S" -n kern.t30_audio 2> /dev/null)
    say "try $n: $("$S" -n kern.t30_audio_state 2> /dev/null | head -1)"
    [ "$r" = 1 ] && { rm -f "$K/trying"; sync; return 0; }
    sleep "$W"
  done
  rm -f "$K/trying"; sync; return 1
}
case "${1:-status}" in
  run)
    limit                    # before anything can end this
    [ -e "$K/off" ] && exit 0
    "$S" -n kern.t30_audio_state > /dev/null 2>&1 || { say "this image has no speaker driver"; exit 0; }
    [ -e "$K/trying" ] && { say "the last try never came back: no sound. t30sound on tries again"; exit 0; }
    [ -f "$K/log" ] && [ "$(wc -c < "$K/log")" -gt 100000 ] && mv -f "$K/log" "$K/log.1"
    sleep "${WAIT:-20}"      # the rest of the start first
    go; exit 0;;
  on) rm -f "$K/off" "$K/trying"; go; r=$?; tail -1 "$K/log"; exit $r;;
  off) : > "$K/off"; sync; "$S" -w kern.t30_audio=0 > /dev/null; "$S" -n kern.t30_audio_state | head -1;;
  status) [ -e "$K/off" ] && echo "switched off by hand"; [ -e "$K/trying" ] && echo "a try is under way, or never came back"; "$S" -n kern.t30_audio_state | head -2; tail -1 "$K/log" 2> /dev/null; true;;
  *) echo "usage: t30sound run | on | off | status"; exit 64;;
esac
