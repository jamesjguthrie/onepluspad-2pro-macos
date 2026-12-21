#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# cts-run.sh LIST OUT [STALL]   on the tablet: deqp-vk (beside this script) over the case list LIST, into the folder OUT.
#   A crash or a hang ends one deqp-vk run, not the list: the next run takes the cases not yet done. A run whose output
#   has not grown for STALL seconds (default 300) is killed; its last case counts as Timeout, a crash's last case as Crash.
#   OUT/results.txt: "<case> <status>" (Pass, Fail, NotSupported, QualityWarning, CompatibilityWarning, InternalError,
#   ResourceError, DeviceLost, Crash, Timeout ...); OUT/run-N.txt: each run's output; OUT/summary.txt: counts, written at the end;
#   OUT/notsupported.txt: "<case><TAB><reason>" for each NotSupported case (the reason without " at file:line"), for ctsns.py.
# The driver: libt30vkentry.dylib (vkGetInstanceProcAddr in front of PanVK) in $T30_VK_LIB, by default /private/var/t30pay/lib.
# No version override: PAN_I_WANT_A_BROKEN_VULKAN_DRIVER only lets PanVK load on v9.
set -u
LIST=$1 OUT=$2 STALL=${3:-300}
HERE=$(cd "$(dirname "$0")" && pwd)
LIB=${T30_VK_LIB:-/private/var/t30pay/lib}/libt30vkentry.dylib
export PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1 T30DRM_DEBUG=0 MESA_SHADER_CACHE_DISABLE=true
mkdir -p "$OUT"; : >> "$OUT/results.txt"
cut -d' ' -f1 "$OUT/results.txt" > "$OUT/done.txt"
awk 'FILENAME == ARGV[1] { done[$1]; next } !($0 in done)' "$OUT/done.txt" "$LIST" > "$OUT/left.txt"   # grep -vxF -f took minutes
n=$(ls "$OUT"/run-*.txt 2>/dev/null | wc -l | tr -d ' ')
echo "cts-run: $(wc -l < "$OUT/left.txt" | tr -d ' ') of $(wc -l < "$LIST" | tr -d ' ') cases to run, $(date)" >> "$OUT/log.txt"
while [ -s "$OUT/left.txt" ]; do
  n=$((n + 1)); R="$OUT/run-$n.txt"
  "$HERE/deqp-vk" --deqp-caselist-file="$OUT/left.txt" --deqp-vk-library-path="$LIB" --deqp-archive-dir="$HERE" \
    --deqp-log-filename="$OUT/run-$n.qpa" --deqp-log-images=disable --deqp-log-shader-sources=disable \
    --deqp-log-flush=enable --deqp-shadercache=disable > "$R" 2>&1 &
  p=$!; last=-1; still=0; why=Crash
  while kill -0 $p 2>/dev/null; do
    sleep 5; size=$(stat -f %z "$R")
    if [ "$size" = "$last" ]; then still=$((still + 5)); else still=0; last=$size; fi
    if [ $still -ge "$STALL" ]; then why=Timeout; kill -9 $p 2>/dev/null; break; fi
  done
  wait $p 2>/dev/null; code=$?
  # "Test case 'X'.." then "  Status (detail)"; a case with no status line is the one the run ended in
  awk -v why=$why '
    /^Test case \047/ { if (c != "") print c, why; c = $3; sub(/^\047/, "", c); sub(/\047\.\.$/, "", c); next }
    c != "" && /^  (Pass|Fail|NotSupported|QualityWarning|CompatibilityWarning|CapabilityWarning|InternalError|ResourceError|Crash|Timeout|Waiver|DeviceLost|Enforce[A-Za-z]*) / { print c, $1; c = "" }
    END { if (c != "") print c, why }' "$R" > "$OUT/new.txt"
  got=$(wc -l < "$OUT/new.txt" | tr -d ' ')
  cat "$OUT/new.txt" >> "$OUT/results.txt"
  echo "cts-run: run $n exit $code, $got cases, $(date)" >> "$OUT/log.txt"
  if [ "$got" = 0 ]; then echo "cts-run: run $n ran no case, stopping" >> "$OUT/log.txt"; break; fi
  cut -d' ' -f1 "$OUT/new.txt" > "$OUT/done.txt"
  awk 'FILENAME == ARGV[1] { done[$1]; next } !($0 in done)' "$OUT/done.txt" "$OUT/left.txt" > "$OUT/left2.txt"; mv "$OUT/left2.txt" "$OUT/left.txt"
done
cut -d' ' -f2 "$OUT/results.txt" | sort | uniq -c | sort -rn > "$OUT/summary.txt"
awk '/^Test case \047/ { c = $3; sub(/^\047/, "", c); sub(/\047\.\.$/, "", c); next }
  c != "" && /^  NotSupported / { r = $0; sub(/^  NotSupported \(/, "", r); sub(/\)$/, "", r); sub(/ at [^ ]+:[0-9]+$/, "", r); print c "\t" r; c = ""; next }
  /^  [A-Z][A-Za-z]* \(/ { c = "" }' "$OUT"/run-*.txt > "$OUT/notsupported.txt"
echo "cts-run: finished, $(date)" >> "$OUT/log.txt"
