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
  # Programs load the bundle while this runs (metal20's first boot: WallpaperAerials found half of it and aborted): copy beside it,
  # then put the complete copy in place by renaming.
  diff -r -q T30MaliMetal.bundle $D 2>&1 | head -5 | sed 's/^/T30PAY| metal: differs: /'
  rm -rf $D.new $D.old; mkdir -p /Library/GPUBundles && cp -R T30MaliMetal.bundle $D.new && chown -R root:wheel $D.new && chmod -R go-w $D.new &&
    { [ ! -e $D ] || mv $D $D.old; } && mv $D.new $D; r=$?; rm -rf $D.old; [ $r = 0 ]
  echo "T30PAY| metal: bundle installed in $D: $?"
else
  echo "T30PAY| metal: bundle in $D already the same"
fi
ls -lR $D | sed 's/^/T30PAY| metal: /' | head -20
ioreg -r -c AGXAccelerator -l 2>&1 | grep -E 'AGXAccelerator|MetalPlugin' | sed 's/^/T30PAY| metal: ioreg: /'
# 2. the Vulkan version (quick)
vk=$(./bin/vkver "$PWD/lib/libvulkan_panfrost.dylib" 2>&1 | grep -v '^MESA: info' | head -3 | tr '\n' ' ')
echo "T30PAY| vkver: $vk"
# 2b. gpubench (if the base payload has it): full-screen 2560x1600 fill, texture, ALU and a 16 MiB copy, before WindowServer's login load
[ -x ./bin/gpubench ] && timeout 120 ./bin/gpubench "$PWD/lib/libvulkan_panfrost.dylib" 2>&1 | grep GPUBENCH | sed 's/^/T30PAY| /'
# 2c. hostimport (if the base payload has it): VK_EXT_external_memory_host over T30Mali's imports, on its own, whatever the desktop's switch says
[ -x ./bin/hostimport ] && T30_HOST_IMPORT=1 timeout 120 ./bin/hostimport "$PWD/lib/libvulkan_panfrost.dylib" 2>&1 | grep HOSTIMPORT | sed 's/^/T30PAY| /'
# 3. WindowServer for ten minutes: its process (restarts show as a new pid) and its Metal and plugin log lines. Only when
#    /private/var/t30metal/watch exists: each log show costs ~half a core for seconds, every 10 s (2026-12-21: 46 % CPU, laggy desktop).
last=
[ -e /private/var/t30metal/watch ] || echo "T30PAY| metal: no WindowServer watch (touch /private/var/t30metal/watch for one)"
[ -e /private/var/t30metal/watch ] && for i in $(seq 1 60); do
  p=$(pgrep -x WindowServer | tr '\n' ' ')
  [ "$p" != "$last" ] && { echo "T30PAY| metal: +$((i*10)) s WindowServer pid(s): ${p:-none}"; last=$p; }
  timeout 30 log show --last 11s --style compact --predicate 'eventMessage CONTAINS[c] "metal" OR eventMessage CONTAINS "T30 Metal" OR eventMessage CONTAINS "T30MaliMetal" OR eventMessage CONTAINS "GPUBundles" OR eventMessage CONTAINS "accelerator"' 2>/dev/null \
    | grep -v '^Timestamp\|^Filtering' | cut -c1-260 | head -12 | sed 's/^/T30PAY| metal: log: /'
  sleep 10
done
echo "T30PAY| done; full output in $PWD"
R
T=build/panvk/pay-$N.tar
tar --format=ustar --owner=0 --group=0 -cf - -C $S NAME run.sh bin lib T30MaliMetal.bundle | xz -9e -T0 > $T
truncate -s %4096 $T
( cd panvk && python3 mktc.py ../build/ufs/full2.tc ../$T.tc ../$S/bin/t30vk ../$S/bin/vkver ../$S/bin/t30-m2v-probe \
    ../$S/lib/libvulkan_panfrost.dylib ../$S/lib/libt30vkentry.dylib $([ -f ../$S/bin/t30-cpufreq ] && echo ../$S/bin/t30-cpufreq) $([ -f ../$S/bin/gpubench ] && echo ../$S/bin/gpubench) $([ -f ../$S/bin/hostimport ] && echo ../$S/bin/hostimport) $([ -f ../$S/bin/cleantile ] && echo ../$S/bin/cleantile) $([ -f ../$S/bin/halfload ] && echo ../$S/bin/halfload) $([ -f ../$S/bin/copybench ] && echo ../$S/bin/copybench) \
    ../$S/T30MaliMetal.bundle/Contents/MacOS/T30MaliMetal ../$S/T30MaliMetal.bundle/Contents/MacOS/libvulkan_panfrost.dylib \
    ../$S/T30MaliMetal.bundle/Contents/MacOS/libt30vkentry.dylib ${TCEXTRA:-} )   # TCEXTRA: more signed files to trust, relative to panvk/ (../cts/out/deqp-vk)
ls -l $T $T.tc; sha256sum $T | cut -c1-16
