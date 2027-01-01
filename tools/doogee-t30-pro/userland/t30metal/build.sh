#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build T30MaliMetal.bundle (the Metal plugin of T30Mali's AGXAccelerator) on the build host (~/doogee-macos).
# usage: build.sh PANVK_PAYLOAD_TAR   (e.g. build/panvk/pay-vkm23.tar: PanVK + libt30vkentry, already signed and trusted). No default: THIS copy of PanVK is
# the one the desktop runs, so after every new PanVK the bundle has to be built again (metal17 to metal41 carried an old one unnoticed).
#   -> build/t30metal/out/T30MaliMetal.bundle and build/t30metal/out/cdhash-files.txt (the Mach-O files the trust cache needs)
# Upstream 0.14.1's recipe (tools/build-support/metal.py, graphics.py): NativeMetal's frontend + abort reporter (MIT, compiled from
# up14/userland/metal/NativeMetal with frontend-patches/) and its Rust bridge over metal2vulkan (m2v-t30: the 46e7cc96 pin with upstream's
# userland/metal/patches and our m2v-patches applied), our plugin (T30MaliMetalPlugin.mm), linked as a bundle against a stub IOGPU.
# Differences from upstream: -mcpu=cortex-a55+pauth everywhere (the T30's ISA; clang's arm64e default apple-m1 has SHA3/LRCPC2), PanVK
# through libt30vkentry.dylib instead of Turnip, one ad-hoc signature (rcodesign) whose CDHashes go into the boot image's trust cache.
set -eu
cd ~/doogee-macos
PAY=${1:?PanVK payload}
RUST=nightly-2026-09-05
# A variant beside the normal build: B=build/t30metal-NAME (same depth) OPT=s|2|3 RF='more rustc flags' LX='more linker input' build.sh PAYLOAD
B=${B:-build/t30metal}
OPT=${OPT:-3}; case $OPT in s|z) OPT="\"$OPT\"";; esac
UP=up14/userland/metal
rm -rf $B/obj $B/out $B/stage
mkdir -p $B/obj $B/out $B/stage $B/bridge/src $B/frameworks/IOGPU.framework
ln -sfn ../../../../$UP/NativeMetal $B/bridge/src/NativeMetal
ln -sfn ../../../../m2v-t30 $B/bridge/src/metal2vulkan
cp $UP/Cargo.lock $B/bridge/Cargo.lock
tar xf $PAY -C $B/stage lib/libvulkan_panfrost.dylib lib/libt30vkentry.dylib NAME
cat > $B/frameworks/IOGPU.framework/IOGPU.tbd <<'EOF'
--- !tapi-tbd
tbd-version:     4
targets:         [ arm64e-macos ]
install-name:    '/System/Library/PrivateFrameworks/IOGPU.framework/Versions/A/IOGPU'
current-version: 162.11
exports:
  - targets:         [ arm64e-macos ]
    objc-classes:    [ IOGPUMetalDevice ]
...
EOF
cat > $B/bridge/Cargo.toml <<'EOF'
cargo-features = ["trim-paths"]
[package]
name = "native-metal-bridge"
version = "0.1.0"
edition = "2024"
[workspace]
exclude = ["src"]
[lib]
crate-type = ["staticlib"]
path = "src/NativeMetal/bridge/NativeMetalBridge.rs"
[dependencies]
metal2vulkan = { path = "src/metal2vulkan/crates/metal2vulkan", features = ["ash"] }
metal2vulkan-runtime = { path = "src/metal2vulkan/crates/metal2vulkan-runtime" }
libc = "0.2"
[profile.release]
panic = "unwind"
opt-level = OPTLEVEL
debug = 1
lto = "fat"
codegen-units = 1
trim-paths = "all"
EOF
sed -i "s/^opt-level = OPTLEVEL$/opt-level = $OPT/" $B/bridge/Cargo.toml
# In the panvk-host image (LLVM 21, Apple ld and rcodesign in /opt/apple-toolchain, the SDK at /sdk), with network for build-std.
docker run --rm ${CPUS:+--cpus $CPUS} --user "$(id -u):$(id -g)" -e RF="${RF:-}" -e LX="${LX:-}" -v "$PWD:/w" -v "$PWD/inputs/MacOSX26.1.sdk:/sdk:ro" -w /w -e HOME=/w/$B \
  -e RUSTUP_HOME=/w/rust/rustup -e CARGO_HOME=/w/rust/cargo -e PATH=/w/rust/cargo/bin:/usr/lib/llvm-21/bin:/usr/local/bin:/usr/bin:/bin \
  panvk-host bash -euc '
B='$B' RUST='$RUST' UP='$UP'
T=/opt/apple-toolchain/bin
CPU="-target arm64e-apple-macos14.0 -mcpu=cortex-a55+pauth -isysroot /sdk"
# 1. the ObjC++ units (upstream metal.py _compile_objc, plus the T30 CPU)
for u in "plugin t30/userland/t30metal/T30MaliMetalPlugin.mm" "frontend $UP/NativeMetal/NativeBridgeMetalFrontend.mm" \
         "reporter $UP/NativeMetal/abort_reporter.mm"; do
  set -- $u
  clang++ $CPU -fobjc-arc -O2 -std=c++17 -Wno-deprecated-declarations -c -x objective-c++ -I $UP/NativeMetal -I t30/userland/t30metal \
    "$2" -o $B/obj/$1.o 2>&1 | grep -E "error|warning: (unused|implicit)" | head -20 || true
  [ -f $B/obj/$1.o ] || { echo "NOT BUILT: $1"; exit 1; }
done
# 2. the bridge (upstream metal.py _bridge): AIR fixtures, then cargo with build-std through an arm64e JSON target
F=$B/bridge/src/metal2vulkan/crates/metal2vulkan-validation/fixtures/public
( cd $F && llvm-as -o /w/$B/obj/runtime_examples.air examples/runtime_examples.ll && llvm-as -o /w/$B/obj/function_constant.air kernel_function_constant_gate_fold.ll )
( cd $UP/NativeMetal && llvm-as -o /w/$B/obj/scanout_convert.air shaders/scanout_convert.ll )
rustc +$RUST -Z unstable-options --print target-spec-json --target aarch64-apple-darwin | python3 -c "
import json, sys
s = json.load(sys.stdin); s.pop(\"is-builtin\", None)
s[\"llvm-target\"] = \"arm64e-apple-macosx\"; s[\"abi\"] = \"pauthtest\"; s[\"llvm-abiname\"] = \"pauthtest\"
s[\"cpu\"] = \"cortex-a55\"; s[\"features\"] = \"+pauth\"
s[\"metadata\"] = {\"description\": \"ARM64e Apple Darwin with clang arm64e pointer authentication\", \"host_tools\": True, \"std\": True, \"tier\": 3}
json.dump(s, open(\"$B/bridge/arm64e-apple-darwin.json\", \"w\"), indent=2)"
export NMB_RUNTIME_ID=upstream-rate-map-20261113 RUSTFLAGS="-Zpointer-authentication=-init-fini $RF" MACOSX_DEPLOYMENT_TARGET=14.0 SDKROOT=/sdk \
  NMB_FIXTURE_AIR=/w/$B/obj/runtime_examples.air NMB_FC_AIR=/w/$B/obj/function_constant.air NMB_SCANOUT_AIR=/w/$B/obj/scanout_convert.air \
  CRATE_CC_NO_DEFAULTS=1 CC_arm64e_apple_darwin=clang CXX_arm64e_apple_darwin=clang++ AR_arm64e_apple_darwin=llvm-ar \
  CFLAGS_arm64e_apple_darwin="$CPU -O2" CXXFLAGS_arm64e_apple_darwin="-isysroot /sdk -mcpu=cortex-a55+pauth"
cargo +$RUST build --release --locked -Zbuild-std=std,panic_unwind -Zjson-target-spec --manifest-path $B/bridge/Cargo.toml \
  --target $B/bridge/arm64e-apple-darwin.json --target-dir $B/bridge/target > $B/bridge/build.log 2>&1 || { tail -40 $B/bridge/build.log; exit 1; }
cp $B/bridge/target/arm64e-apple-darwin/release/libnative_metal_bridge.a $B/obj/
# 3. the bundle (upstream graphics.py): plugin + frontend + reporter + bridge, the IOGPU stub for IOGPUMetalDevice
O=$B/out/T30MaliMetal.bundle/Contents
mkdir -p $O/MacOS
$T/aarch64-apple-darwin-ld -arch arm64e -platform_version macos 14.0 26.1 -syslibroot /sdk -F $B/frameworks -F /sdk/System/Library/PrivateFrameworks -bundle -dead_strip -S \
  -o $O/MacOS/T30MaliMetal $B/obj/plugin.o $B/obj/frontend.o $B/obj/reporter.o $B/obj/libnative_metal_bridge.a $LX \
  -framework Foundation -framework Metal -framework IOSurface -framework IOKit -framework CoreFoundation -framework IOGPU \
  -weak_framework FramePacing \
  -lobjc -lc++ -lSystem -liconv
cp $B/stage/lib/libvulkan_panfrost.dylib $B/stage/lib/libt30vkentry.dylib $O/MacOS/
python3 - "$O/Info.plist" <<EOF
import plistlib, sys
plistlib.dump(dict(CFBundleIdentifier="org.t30.T30MaliMetal", CFBundleExecutable="T30MaliMetal", CFBundlePackageType="BNDL",
                   CFBundleVersion="1", CFBundleShortVersionString="1", NSPrincipalClass="T30MaliMetalDevice",
                   CFBundleSupportedPlatforms=["MacOSX"], LSMinimumSystemVersion="14.0"), open(sys.argv[1], "wb"))
EOF
# One ad-hoc signature over the bundle (upstream prepare-bundle.py): the plugin, the libraries beside it (signed again, so their
# CDHashes change) and the resource seal. The trust cache takes the CDHashes of the files as signed here (cdhash-files.txt).
$T/rcodesign sign --config-file /dev/null $B/out/T30MaliMetal.bundle > $B/obj/seal.log 2>&1 || { tail -5 $B/obj/seal.log; exit 1; }
ls -l $O/MacOS
'
printf '%s\n' $B/out/T30MaliMetal.bundle/Contents/MacOS/T30MaliMetal $B/out/T30MaliMetal.bundle/Contents/MacOS/libvulkan_panfrost.dylib \
  $B/out/T30MaliMetal.bundle/Contents/MacOS/libt30vkentry.dylib > $B/out/cdhash-files.txt
echo "PanVK from $PAY: $(cat $B/stage/NAME)"
