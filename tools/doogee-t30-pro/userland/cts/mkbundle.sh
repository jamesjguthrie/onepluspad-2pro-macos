#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# mkbundle.sh [BUILD]   deqp-vk of cts/BUILD (default build-darwin) stripped + ad-hoc signed into cts/out, then cts/cts-bundle.tar.xz:
# deqp-vk, vulkan/ data, cts-run.sh (from the project copy t30/tools/cts-run.sh), lists/, NAME -> tablet /private/var/t30cts
# (tools/usb-push.py). The unstripped binary stays in BUILD for symbolizing crash addresses (strip keeps the layout).
# deqp-vk must be in the boot image trust cache: TCEXTRA=../cts/out/deqp-vk bash panvk/mkpay-main.sh NAME.
set -eu; cd ~/doogee-macos/cts
B=${1:-build-darwin}; X=$B/external/vulkancts/modules/vulkan/deqp-vk
T=/opt/apple-toolchain/bin
docker run --rm --network none --user "$(id -u):$(id -g)" -v "$PWD:/cts" -w /cts panvk-host bash -euc "
  cp $X out/deqp-vk.tmp && $T/aarch64-apple-darwin-strip out/deqp-vk.tmp
  $T/rcodesign sign --config-file /dev/null out/deqp-vk.tmp >/dev/null 2>&1 || $T/rcodesign sign out/deqp-vk.tmp >/dev/null
  mv out/deqp-vk.tmp out/deqp-vk"
CD=$(python3 -c "import runpy,pathlib;tc=runpy.run_path(str(pathlib.Path.home()/\"doogee-macos/up13/tools/build-support/trustcache.py\"));print(tc[\"cdhash\"](pathlib.Path(\"out/deqp-vk\")).hex()[:16])")
rm -rf bundle; mkdir -p bundle/lists
cp out/deqp-vk bundle/; cp -r $B/external/vulkancts/modules/vulkan/vulkan bundle/
cp ../t30/tools/cts-run.sh bundle/; cp lists/t1.txt lists/t2.txt bundle/lists/
echo "cts $(git -C VK-GL-CTS describe --tags --always) deqp-vk $(git -C VK-GL-CTS rev-parse --short HEAD) cdhash $CD, lists $(cat lists/t1.txt lists/t2.txt | sha256sum | cut -c1-12), $(date -u +%FT%TZ)" > bundle/NAME
tar --format=ustar --owner=0 --group=0 -cf - -C bundle NAME cts-run.sh deqp-vk lists vulkan | xz -9 -T0 > cts-bundle.tar.xz
cat bundle/NAME; ls -l out/deqp-vk cts-bundle.tar.xz; sha256sum cts-bundle.tar.xz | cut -c1-16
