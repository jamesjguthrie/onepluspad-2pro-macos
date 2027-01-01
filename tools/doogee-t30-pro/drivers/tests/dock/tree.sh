#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# tree.sh DIR [patch]   puts the drivers under test into DIR/drivers: the live drivers, or with a patch the live ones with that patch (so kernel.patch itself can be tested)
set -e; here=$(cd "$(dirname "$0")" && pwd); mkdir -p "$1"
if [ -z "${2:-}" ]; then cp -R "$here/../.." "$1/drivers"; exit; fi
p=$(cd "$(dirname "$2")" && pwd)/$(basename "$2"); cp -R "$here/../.." "$1/drivers"; cd "$1"
patch -p1 -F0 -s -f --dry-run -i "$p" > /dev/null 2>&1 || { echo "tree.sh: the patch does not apply"; exit 1; }; patch -p1 -F0 -s -i "$p"
