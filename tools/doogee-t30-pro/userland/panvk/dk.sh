#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Run a command in the Darwin cross build image with the Mesa tree. usage: dk.sh CMD...
cd ~/doogee-macos
exec docker run --rm --network none --user "$(id -u):$(id -g)" -v "$PWD/panvk:/panvk" -v "$PWD/inputs/MacOSX26.1.sdk:/sdk:ro" -w /panvk -e HOME=/panvk \
  "$(docker images --format "{{.Repository}}:{{.Tag}}" gunyahvm-macos-kit-build | head -1)" "$@"
