#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Run build-t30.py in the project's build container. Usage: run-t30.sh BUILD_DIR REPO [args]
set -eu
B=$1 R=$2; shift 2
exec docker run --rm --network none --user "$(id -u):$(id -g)" --memory 24g --cpus 14 \
  -v "$B:/build" -v "$R:/project:ro" -v "$(cd "$(dirname "$0")" && pwd):/t30:ro" -w /build/builder \
  -e HOME=/build -e PYTHONDONTWRITEBYTECODE=1 -e SOURCE_DATE_EPOCH=1794009600 -e ZERO_AR_DATE=1 -e JOBS=14 \
  "$(docker images --format '{{.Repository}}:{{.Tag}}' gunyahvm-macos-kit-build | head -1)" python3 /t30/build-t30.py "$@"
