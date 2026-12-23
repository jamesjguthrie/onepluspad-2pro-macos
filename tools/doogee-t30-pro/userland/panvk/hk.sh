#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Run a command in the x86_64 host-tools image with the Mesa tree. usage: hk.sh CMD...
cd ~/doogee-macos
exec docker run --rm --network none --user "$(id -u):$(id -g)" -v "$PWD/panvk:/panvk" -v "$PWD/inputs/MacOSX26.1.sdk:/sdk:ro" -e PATH=/panvk/host-install/bin:/usr/lib/llvm-21/bin:/usr/local/bin:/usr/bin:/bin -w /panvk -e HOME=/panvk panvk-host "$@"
