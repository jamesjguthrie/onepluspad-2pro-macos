#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# mkpay-main.sh NAME   tablet payload for PanVK built from mesa-main (branch t30-panvk-main, out-main/): vkver (the version and
# the core features Mesa reports), t30vk (22 compute/graphics checks) and the translator device check, all on that one dylib.
# -> build/panvk/pay-NAME.tar (tar | xz, padded to 4 KiB: the boot image RAM disk) + .tar.tc (build/ufs/full2.tc + its CDHashes).
# No MESA_VK_VERSION_OVERRIDE: the version is Mesa's own rule. PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1 only lets PanVK load on v9
# (upstream gates v6/v7/v9/v11/v14 so); it changes nothing reported.
set -eu; cd ~/doogee-macos/panvk
N=$1; S=stage-$N; M=../build/m2vprobe/out; rm -rf $S; mkdir -p $S/bin $S/lib ../build/panvk
cp out-main/t30vk out-main/vkver $M/t30-m2v-probe $S/bin/; [ -f out-main/t30-cpufreq ] && cp out-main/t30-cpufreq $S/bin/; [ -f out-main/gpubench ] && cp out-main/gpubench $S/bin/; [ -f out-main/hostimport ] && cp out-main/hostimport $S/bin/; [ -f out-main/cleantile ] && cp out-main/cleantile $S/bin/; [ -f out-main/halfload ] && cp out-main/halfload $S/bin/; [ -f out-main/copybench ] && cp out-main/copybench $S/bin/; cp out-main/libvulkan_panfrost.dylib $M/libt30vkentry.dylib $S/lib/
echo "$N $(date -u +%FT%TZ) mesa-main $(git -C mesa-main rev-parse --short HEAD)+$(git -C mesa-main status --short --untracked-files=no | wc -l)" > $S/NAME
cat > $S/run.sh <<'R'
echo "T30PAY| $(cat NAME) on $(uname -v)"
export PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1 T30DRM_DEBUG=0
run() {   # run NAME SECONDS CMD...: output to NAME.txt, killed after SECONDS
  n=$1 lim=$2; shift 2
  echo "T30PAY| $n: $*"
  "$@" > $n.txt 2>&1 &
  p=$!; t=0
  while kill -0 $p 2>/dev/null; do sleep 5; t=$((t+5)); [ $t -ge $lim ] && { echo "T30PAY| $n: still running after $lim s, killed"; kill -9 $p; }; done
  wait $p; echo "T30PAY| $n exit $?"
}
run vkver 120 ./bin/vkver "$PWD/lib/libvulkan_panfrost.dylib"
grep -v '^MESA: info' vkver.txt | sed 's/^/T30PAY| vkver: /'
run t30vk 600 env PANVK_DEBUG=startup ./bin/t30vk "$PWD/lib/libvulkan_panfrost.dylib"
grep -v '^MESA: info' t30vk.txt | tail -40 | sed 's/^/T30PAY| t30vk: /'
run m2v 300 env PANVK_DEBUG=startup ./bin/t30-m2v-probe "$PWD/lib/libt30vkentry.dylib"
grep -E '^M2V\| (VERDICT|instance:|physical devices|device 0: [^0-9]|core features|recommended|profile (containment|workarounds)|FAMILIES|submit|M2VPROBE)|^M2V\|   detail' m2v.txt | cut -c1-300 | sed 's/^/T30PAY| /'
[ -x ./bin/gpubench ] && { run gpubench 300 ./bin/gpubench "$PWD/lib/libvulkan_panfrost.dylib"; grep GPUBENCH gpubench.txt | sed "s/^/T30PAY| /"; }
[ -x ./bin/t30-cpufreq ] && { run cpufreq 120 ./bin/t30-cpufreq; grep CPUFREQ cpufreq.txt | sed 's/^/T30PAY| /'; }
ls -l ./*.txt | sed 's/^/T30PAY| /'
echo "T30PAY| done; full output in $PWD/*.txt"
R
T=../build/panvk/pay-$N.tar
tar --format=ustar --owner=0 --group=0 -cf - -C $S NAME run.sh bin lib | xz -9e -T0 > $T     # bsdtar on the tablet finds the xz itself
truncate -s %4096 $T
python3 mktc.py ../build/ufs/full2.tc $T.tc $S/bin/t30vk $S/bin/vkver $S/bin/t30-m2v-probe $S/lib/libvulkan_panfrost.dylib $S/lib/libt30vkentry.dylib $([ -f $S/bin/t30-cpufreq ] && echo $S/bin/t30-cpufreq) $([ -f $S/bin/gpubench ] && echo $S/bin/gpubench) $([ -f $S/bin/hostimport ] && echo $S/bin/hostimport) $([ -f $S/bin/cleantile ] && echo $S/bin/cleantile) $([ -f $S/bin/halfload ] && echo $S/bin/halfload) $([ -f $S/bin/copybench ] && echo $S/bin/copybench) ${TCEXTRA:-}   # TCEXTRA: more signed files to trust that the payload does not carry (deqp-vk goes over USB)
ls -l $T $T.tc; sha256sum $T | cut -c1-16
