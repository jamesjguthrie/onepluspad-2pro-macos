#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Compile a driver on the build host. usage: build.sh NAME
set -eu; cd ~/doogee-macos
exec docker run --rm --network none --user "$(id -u):$(id -g)" -v "$PWD/build/kernel-t30:/build" -v "$PWD/onepluspad-2pro-macos:/project:ro" -v "$PWD/t30:/t30:ro" \
  -v "$PWD/inputs/MacOSX26.1.sdk:/sdk:ro" -v "$PWD/inputs/apple/26C5035r:/apple:ro" -w /build/builder -e HOME=/build -e PYTHONDONTWRITEBYTECODE=1 -e ZERO_AR_DATE=1 \
  "$(docker images --format '{{.Repository}}:{{.Tag}}' gunyahvm-macos-kit-build | head -1)" python3 /t30/drivers/build.py "$1"
