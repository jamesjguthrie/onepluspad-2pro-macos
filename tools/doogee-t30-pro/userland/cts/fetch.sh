#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# The Vulkan CTS as Mesa CI pins it (mesa-main .gitlab-ci/container/build-deqp.sh): vulkan-cts-1.4.7.1 + its 3 backports.
set -eu; cd ~/doogee-macos/cts
[ -d VK-GL-CTS ] || git clone -q --depth 1 --branch vulkan-cts-1.4.7.1 https://github.com/KhronosGroup/VK-GL-CTS.git
cd VK-GL-CTS
git config user.name t30; git config user.email t30@localhost
for c in 4be0860ba5adbdb6aa06a3921a33d3b89a527f09 4c48fad37aaae27bbe25d40ce987575991bc1223 124a7d9e4417da60f7134c097c151377580ed53e; do
  git log --format=%B | grep -q "$c" && continue
  curl -sfL https://github.com/KhronosGroup/VK-GL-CTS/commit/$c.patch | git am -q - && git commit -q --amend -m "$(git log -1 --format=%B)

(cherry picked from commit $c)"
done
python3 external/fetch_sources.py --insecure > ../fetch-sources.log 2>&1
git log --oneline -4 | cat
du -sh . | cut -f1
