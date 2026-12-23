#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# deqp-vk for the T30 (arm64e Darwin), Vulkan-only (vulkan_headless target), in the panvk-host image:
#   docker ... -v ~/doogee-macos/cts:/cts ... bash /cts/build-darwin.sh
set -eu; cd /cts
if [ ! -f build-darwin/build.ninja ]; then
  cmake -S VK-GL-CTS -B build-darwin -G Ninja -DCMAKE_TOOLCHAIN_FILE=/cts/darwin-toolchain.cmake \
    -DDEQP_TARGET=vulkan_headless -DCMAKE_BUILD_TYPE=Release -DDEQP_DISABLE_VK_VIDEO_TESTS=ON \
    -DSELECTED_BUILD_TARGETS=deqp-vk -DDE_CPU=DE_CPU_ARM_64
fi
ninja -C build-darwin -j"${JOBS:-12}" deqp-vk
ls -l build-darwin/external/vulkancts/modules/vulkan/deqp-vk
