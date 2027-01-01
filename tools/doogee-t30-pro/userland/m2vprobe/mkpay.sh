#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# mkpay.sh NAME [PANVK_STAGE]   the translator device probe as a boot payload (build host): build/m2vprobe/pay-NAME.tar (tar | xz, padded to
# 4 KiB, the boot image's RAM disk) + pay-NAME.tar.tc (build/ufs/full2.tc + the payload's CDHashes). The Data volume's org.t30.payload
# job runs its run.sh. PanVK is the dylib of panvk/PANVK_STAGE (default stage-vk14: Mesa b8a5c4e8309, the tablet's checked build).
# The probe runs against the version PanVK really reports (v9: Vulkan 1.0): no MESA_VK_VERSION_OVERRIDE, never a faked version.
# PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1 only lets Mesa load PanVK on v9 at all (not conformant); it changes no reported version.
set -eu; cd ~/doogee-macos/build/m2vprobe
N=$1 PV=${2:-stage-vk14}; S=stage-$N; rm -rf $S; mkdir -p $S/bin $S/lib
cp out/t30-m2v-probe $S/bin/; cp out/libt30vkentry.dylib ../../panvk/$PV/lib/libvulkan_panfrost.dylib $S/lib/
echo "$N $(date -u +%FT%TZ) panvk $(cat ../../panvk/$PV/NAME)" > $S/NAME
cat > $S/run.sh <<'R'
echo "T30PAY| translator device check ($(cat NAME)) on $(uname -v)"
export PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1 PANVK_DEBUG=startup T30DRM_DEBUG=0
probe() {
  n=$1; shift
  echo "T30PAY| m2v $n: $*"
  env "$@" ./bin/t30-m2v-probe "$PWD/lib/libt30vkentry.dylib" > m2v-$n.txt 2>&1 &
  p=$!; t=0
  while kill -0 $p 2>/dev/null; do sleep 5; t=$((t+5)); [ $t -ge 300 ] && { echo "T30PAY| m2v $n: still running after 300 s, killed"; kill -9 $p; }; done
  wait $p; echo "T30PAY| m2v $n exit $?"
  grep -E '^M2V\| (VERDICT|instance:|physical devices|device 0: [^0-9]|core features|recommended|profile (containment|workarounds)|FAMILIES|submit|M2VPROBE)|^M2V\|   detail' m2v-$n.txt | cut -c1-400
  grep -v '^M2V|' m2v-$n.txt | head -20 | sed 's/^/T30PAY| m2v '$n' other: /'
}
probe real
ls -l m2v-*.txt | sed 's/^/T30PAY| /'
echo "T30PAY| m2v done; full output in $PWD/m2v-*.txt"
R
T=pay-$N.tar
tar --format=ustar --owner=0 --group=0 -cf - -C $S NAME run.sh bin lib | xz -9e -T0 > $T     # bsdtar on the tablet finds the xz itself
truncate -s %4096 $T
python3 ../../panvk/mktc.py ../ufs/full2.tc $T.tc $S/bin/t30-m2v-probe $S/lib/libt30vkentry.dylib $S/lib/libvulkan_panfrost.dylib
ls -l $T $T.tc; sha256sum $T | cut -c1-16
