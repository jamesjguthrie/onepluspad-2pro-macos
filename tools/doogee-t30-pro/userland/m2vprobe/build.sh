#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build the translator device probe on the build host (nas, ~/doogee-macos). usage: build.sh host|darwin
#   host:   x86_64 Linux probe + entry library in build/m2vprobe/host (for PanVK's Linux build on the drm-shim's fake G57)
#   darwin: arm64e macOS probe + entry library in build/m2vprobe/out (ad-hoc signed; their CDHashes go into the payload's trust cache)
# Needs: ~/doogee-macos/rust (rustup home with upstream's nightly + rust-src), ~/doogee-macos/m2v-t30 (metal2vulkan 46e7cc96 with
# upstream's userland/metal/patches applied), ~/doogee-macos/m2v-up/userland/metal/Cargo.lock (upstream's lock), the panvk-host image.
set -eu
cd ~/doogee-macos
MODE=${1:?host or darwin}
RUST=nightly-2026-09-05
B=build/m2vprobe
mkdir -p $B/host $B/out
ln -sfn ../../t30/userland/m2vprobe/src $B/src
ln -sfn ../../m2v-t30 $B/m2v
cat > $B/Cargo.toml <<'EOF'
[package]
name = "t30-m2v-probe"
version = "0.1.0"
edition = "2021"

[workspace]
exclude = ["m2v"]

[lib]
crate-type = ["staticlib", "rlib"]
path = "src/lib.rs"

[[bin]]
name = "m2vprobe"
path = "src/bin/m2vprobe.rs"

[dependencies]
metal2vulkan = { path = "m2v/crates/metal2vulkan", features = ["ash"] }
metal2vulkan-runtime = { path = "m2v/crates/metal2vulkan-runtime" }
ash = { version = "0.38", default-features = false, features = ["std", "loaded"] }

[profile.release]
panic = "unwind"
debug = 1
EOF
[ -f $B/Cargo.lock ] || cp m2v-up/userland/metal/Cargo.lock $B/Cargo.lock

if [ "$MODE" = host ]; then
  export RUSTUP_HOME=$PWD/rust/rustup CARGO_HOME=$PWD/rust/cargo PATH=$PWD/rust/cargo/bin:$PATH
  cargo +$RUST build --release --manifest-path $B/Cargo.toml --target-dir $B/target-host --bin m2vprobe 2>&1 | grep -E '^(error|warning: unused)|Finished|could not' | head -20
  cp $B/target-host/release/m2vprobe $B/host/m2vprobe
  gcc -O2 -Wall -shared -fPIC -o $B/host/libt30vkentry.so t30/userland/m2vprobe/vkentry.c -ldl
  ls -l $B/host
  exit 0
fi

# darwin: in the panvk-host image (LLVM 21, upstream's Apple toolchain layer, the SDK at /sdk), with network for crates and build-std.
docker run --rm --user "$(id -u):$(id -g)" -v "$PWD:/w" -v "$PWD/inputs/MacOSX26.1.sdk:/sdk:ro" -w /w -e HOME=/w/$B \
  -e RUSTUP_HOME=/w/rust/rustup -e CARGO_HOME=/w/rust/cargo -e PATH=/w/rust/cargo/bin:/usr/lib/llvm-21/bin:/usr/local/bin:/usr/bin:/bin \
  panvk-host bash -euc '
B='$B' RUST='$RUST'
# upstream tools/build-support/metal.py: arm64e-apple-darwin as a JSON target from aarch64-apple-darwin, pointer authentication as clang
rustc +$RUST -Z unstable-options --print target-spec-json --target aarch64-apple-darwin | python3 -c "
import json, sys
s = json.load(sys.stdin); s.pop(\"is-builtin\", None)
s[\"llvm-target\"] = \"arm64e-apple-macosx\"; s[\"abi\"] = \"pauthtest\"; s[\"llvm-abiname\"] = \"pauthtest\"
s[\"cpu\"] = \"cortex-a55\"; s[\"features\"] = \"+pauth\"   # the T30 ISA (A55/A76), not the spec default apple-m1 (SHA3, LRCPC2 ...)
s[\"metadata\"] = {\"description\": \"ARM64e Apple Darwin with clang arm64e pointer authentication\", \"host_tools\": True, \"std\": True, \"tier\": 3}
json.dump(s, open(\"$B/arm64e-apple-darwin.json\", \"w\"), indent=2)"
export RUSTFLAGS=-Zpointer-authentication=-init-fini MACOSX_DEPLOYMENT_TARGET=14.0 SDKROOT=/sdk CRATE_CC_NO_DEFAULTS=1 \
  CC_arm64e_apple_darwin=clang CXX_arm64e_apple_darwin=clang++ AR_arm64e_apple_darwin=llvm-ar \
  CFLAGS_arm64e_apple_darwin="-target arm64e-apple-macos14.0 -mcpu=cortex-a55+pauth -isysroot /sdk -O2" CXXFLAGS_arm64e_apple_darwin="-isysroot /sdk"
cargo +$RUST build --release -Zbuild-std=std,panic_unwind -Zjson-target-spec --manifest-path $B/Cargo.toml \
  --target $B/arm64e-apple-darwin.json --target-dir $B/target-darwin --lib 2>&1 | grep -E "^(error|warning: unused)|Finished|could not|note: native" | head -30
LIB=$B/target-darwin/arm64e-apple-darwin/release/libt30_m2v_probe.a
L="-target arm64e-apple-macos14.0 -mcpu=cortex-a55+pauth -isysroot /sdk --ld-path=/opt/apple-toolchain/bin/aarch64-apple-darwin-ld"
clang $L -O2 -o $B/out/t30-m2v-probe t30/userland/m2vprobe/main.c $LIB -lSystem -lc -lm -liconv -framework CoreFoundation -framework Security
clang $L -O2 -Wall -dynamiclib -install_name @rpath/libt30vkentry.dylib -o $B/out/libt30vkentry.dylib t30/userland/m2vprobe/vkentry.c
/opt/apple-toolchain/bin/aarch64-apple-darwin-strip -S $B/out/t30-m2v-probe   # debug info only: symbol names stay for backtraces
for f in $B/out/t30-m2v-probe $B/out/libt30vkentry.dylib; do
  /opt/apple-toolchain/bin/rcodesign sign --config-file /dev/null "$f" >/dev/null 2>&1 || /opt/apple-toolchain/bin/rcodesign sign "$f" >/dev/null
done
ls -l $B/out'
