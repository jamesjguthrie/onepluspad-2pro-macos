#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# mkpay.sh NAME [BASE_PAYLOAD]   tablet payload that installs T30MaliMetal.bundle (build.sh's) into /Library/GPUBundles and reports
# what Metal and WindowServer do with it. The base payload (default build/panvk/pay-vkm10.tar: PanVK, vkver, t30vk, the translator
# probe) is kept whole; only vkver runs, so the GPU is free for WindowServer.
# -> build/panvk/pay-NAME.tar (tar | xz, padded to 4 KiB) + .tar.tc (build/ufs/full2.tc + the CDHashes of the base payload's
#    files and the bundle's three Mach-O files as signed by build.sh). Needs the image's boot arguments t30-gpu=6 t30-metal=1.
set -eu; cd ~/doogee-macos
N=$1; BASE=${2:-build/panvk/pay-vkm10.tar}
S=build/t30metal/stage-$N; rm -rf $S; mkdir -p $S
tar xf $BASE -C $S
rm -f $S/run.sh
cp -R build/t30metal/out/T30MaliMetal.bundle $S/
echo "$N $(date -u +%FT%TZ) t30metal; base $(cat $S/NAME)" > $S/NAME
cat > $S/run.sh <<'R'
echo "T30PAY| $(cat NAME) on $(uname -v)"
export PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1 T30DRM_DEBUG=0
# 1. the bundle, where IOGPU looks for <MetalPluginName>.bundle (only replaced when it differs; owner root, nothing group/other-writable)
D=/Library/GPUBundles/T30MaliMetal.bundle
if ! diff -r -q T30MaliMetal.bundle $D > /dev/null 2>&1; then
  mkdir -p /Library/GPUBundles && rm -rf $D && cp -R T30MaliMetal.bundle $D && chown -R root:wheel $D && chmod -R go-w $D
  echo "T30PAY| metal: bundle installed in $D: $?"
else
  echo "T30PAY| metal: bundle in $D already the same"
fi
ls -lR $D | sed 's/^/T30PAY| metal: /' | head -20
ioreg -r -c AGXAccelerator -l 2>&1 | grep -E 'AGXAccelerator|MetalPlugin' | sed 's/^/T30PAY| metal: ioreg: /'
# 2. the Vulkan version (quick)
vk=$(./bin/vkver "$PWD/lib/libvulkan_panfrost.dylib" 2>&1 | grep -v '^MESA: info' | head -3 | tr '\n' ' ')
echo "T30PAY| vkver: $vk"
# 3. WindowServer for ten minutes: its process (restarts show as a new pid) and its Metal and plugin log lines
last=
for i in $(seq 1 60); do
  p=$(pgrep -x WindowServer | tr '\n' ' ')
  [ "$p" != "$last" ] && { echo "T30PAY| metal: +$((i*10)) s WindowServer pid(s): ${p:-none}"; last=$p; }
  log show --last 11s --style compact --predicate 'eventMessage CONTAINS[c] "metal" OR eventMessage CONTAINS "T30 Metal" OR eventMessage CONTAINS "T30MaliMetal" OR eventMessage CONTAINS "GPUBundles" OR eventMessage CONTAINS "accelerator"' 2>/dev/null \
    | grep -v '^Timestamp\|^Filtering' | cut -c1-260 | head -12 | sed 's/^/T30PAY| metal: log: /'
  sleep 10
done
echo "T30PAY| done; full output in $PWD"
R
T=build/panvk/pay-$N.tar
tar --format=ustar --owner=0 --group=0 -cf - -C $S NAME run.sh bin lib T30MaliMetal.bundle | xz -9e -T0 > $T
truncate -s %4096 $T
( cd panvk && python3 mktc.py ../build/ufs/full2.tc ../$T.tc ../$S/bin/t30vk ../$S/bin/vkver ../$S/bin/t30-m2v-probe \
    ../$S/lib/libvulkan_panfrost.dylib ../$S/lib/libt30vkentry.dylib $([ -f ../$S/bin/t30-cpufreq ] && echo ../$S/bin/t30-cpufreq) \
    ../$S/T30MaliMetal.bundle/Contents/MacOS/T30MaliMetal ../$S/T30MaliMetal.bundle/Contents/MacOS/libvulkan_panfrost.dylib \
    ../$S/T30MaliMetal.bundle/Contents/MacOS/libt30vkentry.dylib )
ls -l $T $T.tc; sha256sum $T | cut -c1-16
