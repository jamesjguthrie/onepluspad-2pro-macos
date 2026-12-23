#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# mkpay.sh NAME   the PanVK test payload for a boot image: build/panvk/pay-NAME.tar (a tar padded to 4 KiB, the boot image's RAM disk)
# and pay-NAME.tar.tc (build/ufs/full2.tc + the payload's programs). The Data volume's org.t30.payload job runs its run.sh.
set -eu; cd ~/doogee-macos/panvk
N=$1; S=stage-$N; rm -rf $S; mkdir -p $S/bin $S/lib ../build/panvk
cp out/t30vk $S/bin/; cp out/libvulkan_panfrost.dylib $S/lib/
echo "$N $(date -u +%FT%TZ) $(git -C mesa rev-parse --short HEAD)+$(git -C mesa status --short | wc -l)" > $S/NAME
cat > $S/run.sh <<'R'
echo "T30PAY| t30vk on $(uname -v)"
T30DRM_DEBUG=${T30DRM_DEBUG:-0} PANVK_DEBUG=startup ./bin/t30vk "$PWD/lib/libvulkan_panfrost.dylib" &
P=$!
while kill -0 $P 2>/dev/null; do sleep 20; kill -0 $P 2>/dev/null && echo "T30PAY| t30vk still running: $(ps -o stat=,time=,rss= -p $P)"; done
wait $P; echo "T30PAY| t30vk exit $?"
R
T=../build/panvk/pay-$N.tar
tar --format=ustar --owner=0 --group=0 -cf - -C $S NAME run.sh bin lib | xz -9e -T0 > $T     # bsdtar on the tablet finds the xz itself
truncate -s %4096 $T
python3 mktc.py ../build/ufs/full2.tc $T.tc $S/bin/t30vk $S/lib/libvulkan_panfrost.dylib
ls -l $T $T.tc; sha256sum $T | cut -c1-16
