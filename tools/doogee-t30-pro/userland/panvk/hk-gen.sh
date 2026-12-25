#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# hk-gen.sh CMD...   hk.sh plus clang's profile runtime for arm64e at the place clang looks for it
cd ~/doogee-macos
exec docker run --rm --network none --user "$(id -u):$(id -g)" -v "$PWD/panvk:/panvk" -v "$PWD/panvk/libprofile_arm64e.a:/usr/lib/llvm-21/lib/clang/21/lib/darwin/libclang_rt.profile_osx.a:ro" -v "$PWD/inputs/MacOSX26.1.sdk:/sdk:ro" -e PATH=/panvk/host-install/bin:/usr/lib/llvm-21/bin:/usr/local/bin:/usr/bin:/bin -w /panvk -e HOME=/panvk panvk-host "$@"
