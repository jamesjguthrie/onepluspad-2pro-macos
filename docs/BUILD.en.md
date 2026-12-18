<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Building

[中文](BUILD.md)

This page is for developers: what a build needs and takes as input, the build targets and what they produce. To install on a tablet, [Installation, upgrades and recovery](INSTALL.en.md) is all you need; it also lists the messages a failing build prints. Why the parts are designed the way they are is in [Architecture](ARCHITECTURE.en.md).

`tools/build` runs only on x86_64 Linux, from the source directory. `--inputs` and `--output` must both be outside the source directory: build products contain Apple and stock files that must not enter the repository.

## Two ways to build

| | Prebuilt mode (`--prebuilt auto`) | Source build (no `--prebuilt`, or `--from-source`) |
| --- | --- | --- |
| Local compilation | None. Boot firmware, kernel, driver objects, userland components and APFS tools come from the Release's prebuilt archives | Every component is compiled locally |
| Still done locally | Downloading Apple's system files, linking the kernel collection, assembling the system disk, scanning for the trust cache, packing the boot payload and the bundle | As on the left |
| Needs | See [Build computer](INSTALL.en.md#build-computer) | In addition Docker, the Xcode SDKs, the KDK and compilers; see [Source build](#source-build) |
| Output directory space | 35 GiB | 75 GiB, plus 8 GiB on Docker's file system |

Only the `bundle` target accepts `--prebuilt` and `--from-source`; every other target builds from source.

## Building the bundle

```sh
tools/build bundle --prebuilt auto --layout linux-macos \
  --inputs /path/to/inputs --output /path/to/build
```

`bundle` runs, in order: the check → fetching the prebuilt archives (prebuilt mode only) → the XNU kernel → the RAM installer environment → the desktop (kernel collection, graphics, system disk, `BOOT.BIN`) → Stage 0 → packing. Each step prints a `==>` line; the build ends with `Bundle: <path>` and a command that previews the installation. The bundle is written to `bundle-<layout>` under `--output`.

Before the first step, `bundle` checks host programs and libraries, `/dev/kvm`, free space for the output directory and the inputs the mode needs (a source build also checks Docker and the space on its file system), lists every problem and exits without building anything. The complete list of checks is in [`tools/build-support/preflight.py`](../tools/build-support/preflight.py).

When an output directory already holds a `desktop` build, the kernel, drivers, firmware, graphics and system disk are reused once their inputs check out, and the system disk is rebuilt when its size or layout differs; the RAM installer environment, boot images and the bundle are regenerated every time. Build products are also cached by content hash under `products/` in `--inputs`, shared by all output directories, keeping the latest two of each kind; with `--inputs` and `--output` on the same file system, the system disk is cached as a hard link and takes no extra space.

| Option | Meaning |
| --- | --- |
| `--layout` | Required. `macos`, `android-macos`, `linux-macos` or `android-linux-macos`; sets the system disk size and the boot files in the bundle |
| `--disk-gib`, `--disk-sectors`, `--android-gib`, `--linux-gib` | The target tablet's capacity and partition sizes; see [Capacity and partitions](#capacity-and-partitions) |
| `--prebuilt auto\|DIR\|URL`, `--from-source` | How to build; see [Prebuilt archives](#prebuilt-archives) |
| `--recipe` | Account settings and extra files; see [Custom account and files](#custom-account-and-files) |
| `--update-only` | Packs only what `tools/install update` uses, as `update-<layout>`, without the system disk and the whole-ESP image |
| `--esp-files` | A directory of ESP files, by relative path, that are the same on every tablet. The installer generates the sensor calibration pack and the identity file per tablet: do not put them here, or every tablet would use one tablet's calibration |
| `--cryptex-in-system` | Lays the OS cryptex over the System volume instead of into Preboot; this changes Apple's System volume and is off by default |
| `--development` | A development build; see [Development builds](#development-builds). Cannot be combined with `--prebuilt` |
| `--dry-run` | After the check, only lists the commands it would run and whether the system disk would be reused or rebuilt |

A bundle can be large and contains Apple files and the account data of the build; keep it local.

### Capacity and partitions

The system disk's size follows from the layout and the target tablet's partitions, so the build needs to know the tablet's capacity:

- `--disk-gib 256` or `512` (default 512) picks a standard capacity; for a non-standard one, `--disk-sectors` gives the total sector count of the tablet's GPT (4096-byte sectors) and takes precedence over `--disk-gib`;
- `--android-gib`: the size of Android's `userdata`, at least 16, default 16;
- `--linux-gib`: the total size of the two Linux partitions, at least 68, of which `linux_rootfs` takes a fixed 60; by default the space after `userdata` is split evenly between Linux and macOS (within 8 MiB).

The installer reads the actual capacity from the tablet and accepts neither `--disk-gib` nor `--disk-sectors`; `--android-gib` and `--linux-gib`, when used, must be passed to it with the same values. The partition sizes of each layout are listed in [Building the bundle](INSTALL.en.md#building-the-bundle).

The `macos` partition holds the system disk's store: a header block, a bitmap with one bit per page, then the pages (format in [Architecture](ARCHITECTURE.en.md#system-disk)). For a system disk of `N = ceil(disk bytes / 4096)` pages, the `macos` partition needs at least `4096 × (1 + ceil(N / 32768) + N)` bytes; the build takes the largest system disk the partition holds, rounded down to a whole MiB. On 512 GB the system disk is 453578 MiB for `macos` and `android-macos`, and 226273 MiB for `linux-macos` and `android-linux-macos`. To query it without the tablet:

```sh
python3 tools/installer-pack --print-disk-size-mib --layout linux-macos
```

### Custom account and files

`--recipe /path/to/recipe.toml` names a TOML file; `bundle`, `desktop` and `volumes` accept it. **A recipe replaces the default account settings as a whole**: keys missing from its `[settings]` are not filled in from the defaults, and a recipe with only `[[file]]` entries produces a system with no account that goes through Setup Assistant.

The defaults amount to:

```toml
[settings]
user = "erhai"
password = "yzddmr6"
auto_login = true
accessibility_keyboard = true
skip_setup = true
```

| `[settings]` key | Meaning |
| --- | --- |
| `user`, `password` | Short name (starts with a lowercase letter; lowercase letters, digits and underscores only) and password of the local administrator account, UID 501 |
| `auto_login` | Log in to this account automatically at startup |
| `accessibility_keyboard` | Turn on the Accessibility Keyboard, for typing on the screen with the keyboard cover detached |
| `skip_setup` | Skip Setup Assistant; defaults to true when `user` is set |
| `language`, `locale` | System language and region, default `zh-Hans` and `zh_CN`; with `language = "en"` the region defaults to `en_US`, other languages need `locale` too |
| `time_zone` | Time zone, such as `Europe/Berlin`; defaults to `Asia/Shanghai` when the region is `CN` and is otherwise left unset |

**The Wi‑Fi country follows `locale`**: the build takes the region part of `locale` as the Wi‑Fi regulatory country (default `CN`) and writes it into the boot argument `sm8750-wifi-country`. Changing the region in System Settings later does not affect it. To use the tablet in another country, set the matching `locale` in the recipe.

Each `[[file]]` puts a local file into the system disk or the project image:

| Key | Meaning |
| --- | --- |
| `source` | The local file; a relative path is taken from the recipe's directory |
| `path` | Where it goes, without a leading `/` |
| `volume` | `Data` (the system disk's data volume, the usual choice) or `Project` (the read-only project image; the path must be in one of the [project image](ARCHITECTURE.en.md#project-image)'s directories) |
| `mode` | Permissions such as `0o755`; the source file's permissions when omitted |
| `uid`, `gid` | Owner, default 0 |

An example in English with a German time zone:

```toml
[settings]
user = "alice"
password = "change-me"
auto_login = true
accessibility_keyboard = true
language = "en"
locale = "en_DE"
time_zone = "Europe/Berlin"

[[file]]
source = "files/motd"
path = "private/etc/motd"
volume = "Data"
mode = 0o644
```

The recipe and the build output contain the password and other account data; keep them on your own computer.

### Prebuilt archives

Values of `--prebuilt`:

- `auto`: downloads from `https://github.com/yzddmr6/onepluspad-2pro-macos/releases/download/v<VERSION>/`, where `<VERSION>` is the content of `VERSION` at the source root. The environment variable `ERHAI_PREBUILT_URL` replaces this address (with a mirror, for example); the file names stay the same;
- a URL: downloads the same files from that address;
- a local directory: uses the files in it.

The prebuilt archives are six files, all attached to the Release:

| File | Content |
| --- | --- |
| `erhai-prebuilt-boot.tar.zst` | Stage 0, the board UEFI, the UniXNU boot menu, `Ext4Dxe.efi`, the RAM installer environment and the device tree for the boot image |
| `erhai-prebuilt-userland.tar.zst` | The graphics driver, command-line tools, Wi‑Fi services, automatic rotation and other userland components (no stock firmware) |
| `erhai-prebuilt-kernel.tar.zst` | The self-built XNU kernel and the unlinked object files of this project's drivers |
| `erhai-prebuilt-host-tools.tar.zst` | Statically linked APFS tools and the APFS kernel module for the helper virtual machine that assembles the system disk |
| `prebuilt-manifest.json` | The version, the build container and each component's version identifier |
| `PREBUILT-SHA256SUMS` | The SHA-256 of the five files above |

If GitHub is slow, download these six files into a directory by hand and use `--prebuilt /path/to/dir`. Files downloaded by `auto` or a URL are cached in `prebuilt/v<version>/` under `--inputs` and are not downloaded again.

Checks before use:

1. `PREBUILT-SHA256SUMS` must list exactly the other five files, and every SHA-256 must match;
2. a compliance check: the archives must contain no Apple files, no linked kernel collection, `BOOT.BIN` or system disk, no stock firmware, no development probes and no device calibration, and the kernel no trace of Apple's compiler runtime;
3. the version in `prebuilt-manifest.json` must equal the local `VERSION`, and the build container and every component's version identifier must equal those computed from the local source. Any difference stops the build with `Prebuilt release does not match this repository checkout`.

These checks catch damaged files, a wrong version and modified source, but they do not prove who made the files: the checksums come from the same Release as the archives, with no separate signature. Trusting the prebuilt archives means trusting this repository's Releases. If you do not, build from source.

Apple's files are always handled locally: the build downloads the system files from Apple's servers and checks them against the SHA-256 in the lock file; linking the kernel collection, assembling the system disk, generating the trust cache and packing the bundle all happen locally.

Maintainers make the prebuilt archives from the output directory of a source build:

```sh
tools/build prebuilt --inputs /path/to/inputs --output /path/to/build --dist /path/to/dist
```

It completes any missing products, writes the six files above and finally runs the same compliance check.

## Source build

### Host requirements

On top of the [build computer](INSTALL.en.md#build-computer) requirements:

- Docker, usable by the current user (in the `docker` group). Every compiler runs in the build container `erhai-macos-build`, an ordinary unprivileged container whose CPU limit follows the host's available CPUs; with `ERHAI_PULL_IMAGE=1` the pinned image is pulled from GHCR, otherwise it is built locally from `tools/build-support/Dockerfile`;
- compilers and tools: on Ubuntu 24.04, `sudo apt install git patch tar cpio dpkg zstd file make gcc libc6-dev gcc-13 busybox-static qemu-system-x86 mtools libelf1t64 python3-cryptography liblzfse1 docker.io`;
- space: 75 GiB for the output directory and 8 GiB on Docker's file system, plus the SDKs and KDK in `--inputs`.

Parallelism defaults to the host's available CPUs; the environment variable `ERHAI_BUILD_JOBS` changes it.

### Inputs

The stock firmware shipped with the repository is in `firmware/vendor/erhai/`: the C.34 UEFI configuration, four Adreno firmware files, six WCN7860 files, the NT36536 touch firmware and the Iris VPU video firmware. The build reads and checks them directly. Their stock partitions, member paths and SHA-256 are in the [firmware manifest](../pins/vendor-firmware.lock.toml). Other firmware is not packed but read by the drivers from the tablet's stock partitions: the ADSP firmware from `modem_a` (`modem_b` if that fails) and the Bluetooth firmware from `bluetooth_a`; the installer reads the sensor calibration from `persist` and generates a pack per tablet.

Every other input goes into the directory given by `--inputs`; the build downloads missing pinned dependencies as needed. Versions, URLs, file names and SHA-256 are in `pins/kernel-build.lock.toml`, `pins/apple.lock.toml` and `pins/firmware.lock.toml`.

| Path in `--inputs` | Source and use |
| --- | --- |
| `iPhoneOS26.5.sdk/` | Source build only. The iPhoneOS SDK of Xcode 26.5, for XNU. Extract it from the `.xip` with `tools/apple-sdk` (see [below](#apple-sdks-on-linux)) |
| `MacOSX26.1.sdk/` | Source build only. The macOS SDK of Xcode 26.1, for kernel extensions and desktop programs. Extract it with `tools/apple-sdk`; when copying from a Mac, copy the SDK directory's contents and keep its symbolic links |
| `Kernel_Debug_Kit_26.5.2_build_25F84.dmg` | Source build only. The matching KDK from Apple Developer Downloads (sign-in required), as the unchanged `.dmg`; the build reads it directly and checks its SHA-256 |
| `apple/<build>/<file name>` | Optional members extracted from the IPSW named in the lock file. The kernel collection uses `26C62/kernelcache.release.mac17j`. If Apple's download address stops working, put 26C62's three system images (plain names in the lock file), the static trust cache and the System and App trust caches here |
| `ubuntu-pad2pro-v1.0.1-setup-boot.img` | Optional: the pinned setup boot image of the OnePlus Ubuntu release. The RAM installer environment uses its Linux kernel and device tree, the boot image its device tree; both are checked by SHA-256 |

For an SDK, only `SDKSettings.json` is checked, against `settings_sha256` in the lock file, not the whole SDK.

For an offline build, put the other pinned files into the input directory under their `filename`. Optional Git caches go under `git/`, named `builder`, `xnu`, `refer-libdispatch`, `refer-libplatform`, `refer-AvailabilityVersions`, `ArmCpu`, `ArmDTPlatform`, `mesa` and `metal2vulkan`; `git/uefi/` holds the UEFI source with its submodules checked out at the paths of the firmware lock file. The helper virtual machine's three Ubuntu packages (`guest.debs` in `pins/image-tools.lock.toml`) and the APFS tool sources (`apfsprogs-1bd1c1c2.tar.gz`, `linux-apfs-rw-03187127.tar.gz`) can also be placed in the input directory under their original names.

### Apple SDKs on Linux

Download the `.xip` of Xcode 26.5 and Xcode 26.1 from Apple Developer Downloads (links in `pins/kernel-build.lock.toml`, sign-in required) and extract them with one command:

```sh
tools/apple-sdk --inputs /path/to/inputs Xcode_26.5_Apple_silicon.xip Xcode_26.1_Apple_silicon.xip
```

The tool decompresses the `.xip`'s pbzx stream in parallel, reads the cpio archive in it directly and keeps only `iPhoneOS*.sdk` and `MacOSX*.sdk`, placing them in the input directory only when the SHA-256 of `SDKSettings.json` matches the lock file; SDKs of other versions are reported and dropped, and SDKs already in place are skipped. The Xcode archives are not needed afterwards. A Command Line Tools `.pkg` has the same structure and can be read the same way.

### Reuse encrypted Apple images

Put the `.dmg.aea` files named in the lock file in `inputs/apple/<build>/`. If you have the matching Apple FCS PEM, put it at `inputs/apple/<build>/keys/<full .aea file name>.fcs.pem`. The build checks the ciphertext and key digests and decrypts in the output directory; without a local key it fetches the key from Apple. Decrypted images can also be placed in the same directory under the plain names in the lock file. [Apple members and digests](../pins/apple.lock.toml)

### Reproduce the bundled stock firmware

A normal build does not need this. The command below reproduces the bundled C.34 UEFI configuration and the four Adreno firmware files from the tablet's Ubuntu into a separate input directory, for comparison or maintenance:

```sh
python3 tools/stock-inputs.py --ssh user@tablet --inputs /path/to/inputs
```

The tablet needs Python 3, `lsblk` and SSH access; compressed firmware is unpacked with the tablet's `zstd`. The SSH account must be able to read the active UEFI partition; without direct read access the tool tries `sudo -n cat`, and if needed it queries partition attributes with a read-only `sudo -n blkid -p`; all output stays on the build host. The tool checks the active slot from the kernel command line, bootconfig and device tree; when the bootloader omits the slot, it identifies the slot from the GPT active and unbootable bits of the two boot partitions, then extracts `SecParti.cfg` from the matching `uefi_a` or `uefi_b`. GPU firmware is read from `/usr/lib/firmware/qcom`, including the model-signed ZAP under `sm8750/erhai`; generic Linux firmware may differ from C.34 even under the same name.

## Developer targets

`tools/build <target> --inputs /path/to/inputs --output /path/to/build`. `bundle` calls the targets below in turn; run one by hand to change or debug that step alone.

| Target | Products |
| --- | --- |
| `kernel` | The patched arm64e XNU: `builder/out/k27/kernel.macho` |
| `kernel-update` | When only implementation changes were appended to the XNU patches: fast-forwards the derived tree and recompiles the changed kernel objects |
| `collection` | The kernel collection `kernelcollection.bin` (`kernelcollection-persistent.bin` with `--persistent-data`) |
| `firmware` | The board UEFI with DarwinBoot, `erhai.fd`; with `--esp`, `erhai-esp.fd`, which starts the boot menu from the ESP, together with `UniXNU.efi` and `Ext4Dxe.efi` |
| `stage0` | `stage0.bin` |
| `boot` | A boot image; without a system disk, a diagnostic kernel boot |
| `volumes` | The system disk and the project image |
| `desktop` | The complete desktop: graphics, tools, system disk, kernel collection and boot payload |
| `metal`, `turnip-source`, `turnip`, `graphics` | Graphics userland |
| `utilities`, `wifi`, `rotate`, `torch`, `dp`, `camera` | Single userland components or driver groups, for debugging |
| `prebuilt` | The prebuilt archives; see [Prebuilt archives](#prebuilt-archives) |

Use a new output directory after changing the toolchain, the kernel headers, the graphics sources or the recipe.

### Complete desktop

```sh
tools/build desktop --inputs /path/to/inputs --output /path/to/build --esp --persistent-data \
  --reset-after 0 --layout linux-macos
```

`desktop` requires `--persistent-data`: the system disk is read from and written to the store on the `macos` partition. `--esp` makes the boot image read `BOOT.BIN` from the ESP; `--reset-after 0` turns the timed reset off and the boot guard on, which is how the system in a bundle is built (without it the system resets after 300 seconds, for experiments). `--layout` sizes the system disk for a layout; instead of a layout, `--disk-size-mib` (default 102400) can be given.

Products:

- `BOOT.BIN`: the kernel collection, the Apple device tree, the system disk's empty seed, the project image and the trust cache;
- `boot-esp-persistent.img`: the boot image that loads `BOOT.BIN` from the ESP (BootShim, board UEFI and device tree);
- `desktop/volumes/disk.img`: the system disk, written to the `macos` partition as a store;
- `desktop/volumes/scratch-disk.img`: an empty seed of the same size, which only states the system disk's size; the content is all in the store;
- `desktop/volumes/scratch-project.img`: the project image.

The desktop build first completes bundle metadata, signing and the recipe's files, then assembles the system disk, and finally scans every Mach-O in the system disk's System, Preboot and Data volumes and in the project image, read-only, to generate the trust cache. Packing checks every entry of the trust cache in the boot payload; missing entries are listed and fail the build, and so does any unsigned arm64 user program. `inventory.json` keeps the scan's list; `non-user-executable.json` lists separately the GPU shaders, kernels and unselected x86 slices without a user-space CodeDirectory. If programs are replaced on the system disk afterwards, the trust cache must be generated again from the new content.

### Kernel, firmware and boot image

```sh
tools/build boot --inputs /path/to/inputs --output /path/to/build
```

It builds XNU, links ArmCpu and ArmDTPlatform, compiles the native drivers, generates the kernel collection with the linker in `tools/build-support/kc/` and builds it into the board UEFI with DarwinBoot; the product `boot.img` is an Android v2 image for temporary boots. To pack an existing desktop, add `--persistent-data --data-seed /path/to/scratch-disk.img --project-image /path/to/scratch-project.img --trust-cache /path/to/graphics.trustcache --root-image /path/to/disk.img`; these must match each other, and `desktop` generates a matching set by itself.

The default boot arguments are in [`tools/build`](../tools/build). When the command line exceeds 896 bytes, `tools/boot-build-kc.py` writes the arguments that do not fit into `/chosen/erhai-boot-args` of the Apple device tree, which XNU merges into its 4096-byte argument buffer.

### Temporary boot of a build

To try a build on an installed tablet without changing the ESP, put `BOOT.BIN` and the `UniXNU.efi` that boots it into an image for `fastboot boot` only (no AVB footer, at most 240 MiB). Such a boot reads only the tablet's identity and menu from the ESP, and a reset returns the tablet to the installed system.

```sh
python3 tools/boot-hook.py --no-android --stage0 /path/to/build/stage0.bin \
  --uefi /path/to/build/boot-esp-persistent.img \
  --bundle /path/to/build/BOOT.BIN --boot-manager /path/to/build/UniXNU.efi -o /path/to/ram.img
```

```sh
fastboot -s SERIAL boot /path/to/ram.img
```

### APFS system volumes

```sh
tools/build volumes --inputs /path/to/inputs --output /path/to/build --layout linux-macos
```

The host cannot write APFS itself, so files inside the volumes are written in a disposable Linux helper virtual machine: the build takes the helper's kernel and headers from a pinned Ubuntu snapshot (three packages, about 31.5 MiB), compiles the APFS module (prebuilt mode uses the module from the prebuilt archives) and starts it with QEMU/KVM. Container layout, growing, adding volumes and joining the volume group are done by `image/system_disk.py` directly on the image file; writing files inside a volume goes only through `volume_job` in `image/apfs_vm.py`.

Products: `volumes/disk.img` (the system disk), `volumes/disk.json` (where the two containers and their volumes are), `volumes/scratch-disk.img` (the empty seed), `volumes/scratch-project.img` (the project image) and `volumes/apple.trustcache` (Apple's trust cache).

### Graphics userland

```sh
tools/build graphics --inputs /path/to/inputs --output /path/to/build
```

`metal` compiles the in-tree Metal front end and bridge sources (`userland/metal/NativeMetal`) and the plug-in entry (`userland/metal/macOS-DroidVM`), patches the pinned metal2vulkan with `userland/metal/patches/series`, and produces the front end, the plug-in entry, the error-report module and the arm64e Rust static bridge library. An online build takes a fixed-date nightly from the official Rust sources and fetches crates by Cargo.lock; offline, provide `git/metal2vulkan` and standard `rustup/` and `cargo/` caches.

`turnip-source` takes the pinned upstream Mesa (`[mesa]` in `pins/kernel-build.lock.toml`), applies `userland/turnip/patches/series` in order and prepares the native driver's ABI headers, writing `turnip/mesa` and `turnip/abi`; `git/mesa` can serve as a local mirror. `turnip`, `graphics`, `utilities` and `rotate` all link arm64e Mach-O in the build container with `ld64` and `apple-libtapi` and sign it with `rcodesign`.

#### Export an A830 builtin shader pack

Run the commands below on the build host. The tablet must be in macOS with a Python 3 that can load arm64e drivers. Build `turnip` first for the source identifier, then take the signed dynamic library from `graphics`; these two steps and the final rebuild use the same source, inputs and build image.

```sh
unset TU_BUILTIN_PACK
out=/path/to/build
inputs=/path/to/inputs
tools/build turnip --inputs "$inputs" --output "$out"
tools/build graphics --inputs "$inputs" --output "$out"
ssh user@tablet 'mkdir -p turnip-export'
scp tools/erhai-turnip-export "$out/turnip/tu-builtin-source-id" \
    "$out/graphics/NativeAdrenoMetal.bundle/Contents/MacOS/libvulkan_freedreno.dylib" \
    user@tablet:turnip-export/
ssh user@tablet 'cd turnip-export && python3 erhai-turnip-export ./libvulkan_freedreno.dylib builtins.pack'
scp user@tablet:turnip-export/builtins.pack "$out/builtins.pack"
TU_BUILTIN_PACK="$out/builtins.pack" tools/build graphics --inputs "$inputs" --output "$out"
```

The export tool creates a Vulkan device with the given driver, has the driver export and verify the shader pack, then compares the source identifier in the pack with the `tu-builtin-source-id` beside the library, and writes the file only if they match. Exit codes: 0 on success, 2 for argument errors, 1 for other failures. `TU_BUILTIN_PACK` cannot be combined with prebuilt mode.

### Kernel source

```sh
python3 tools/xnu-tree sync /path/to/xnu
```

The kernel lock file fixes Apple's commit; patches are named by topic and their order is only that of `series`. With an existing XNU checkout, add `--reference /path/to/xnu-git` to reuse it. After changing and committing in the generated tree, run `python3 tools/xnu-tree export /path/to/xnu` to export the patches by commit subject and update `series`. When only implementation changes were appended, run `tools/build kernel-update` to recompile incrementally, then `boot` or `desktop` to relink the kernel collection.

### Packing step by step

The RAM installer environment:

```sh
python3 tools/installer-build --inputs /path/to/inputs --output /path/to/ram-installer
```

It writes `installer.img`, `initramfs.cpio.gz`, `initramfs.list`, `root/init` and `build.json`. It uses the Linux kernel and device tree of the pinned OnePlus Ubuntu release with the pinned BusyBox and distribution `sgdisk` (see `pins/installer.lock.toml`); `boot/installer/socinfo.ko` is a module of the same release and changes with the kernel. `--session-seconds` changes the idle exit time (default 900 seconds).

The bundle:

```sh
python3 tools/installer-pack \
  --installer-image /path/to/ram-installer/installer.img \
  --disk /path/to/build/desktop/volumes/disk.img --payload /path/to/build/BOOT.BIN \
  --stage0 /path/to/build/stage0.bin --uefi-esp /path/to/build/boot-esp-persistent.img \
  --esp-files /path/to/esp-files \
  --layout linux-macos --version "$(cat VERSION)" --output /path/to/bundle
```

`--esp-files` must contain `EFI/UniXNU/UniXNU.efi` (and `Ext4Dxe.efi` for layouts with Linux). The size of `disk.img` and of the empty seed in `BOOT.BIN` must both equal the system disk size of the layout, which the packer checks; the capacity options are those of `tools/build`. The bundle holds:

- `disk.sparse`: an Android sparse image covering the whole `macos` partition, with the header block zeroed, the bitmap and every page that holds data;
- `disk-header.sparse`: only the header block, which the installer flashes last;
- `esp.fat`: a 1 GiB FAT ESP, adjusted to its actual position and converted to sparse at installation;
- `BOOT.BIN`, `VERSION`, `stage0.bin`, `uefi-esp.img`, `UniXNU.efi`, `unixnu.toml` (and `Ext4Dxe.efi` with Linux), `installer.img`;
- `install.json`: format version 2, with each file's size and SHA-256.

`VERSION` records the version, the system disk size, the system's program identity (`root_code_sha256`) and input identity (`root_inputs_sha256`), from which `update` decides whether an upgrade is possible.

### Transfer files to the tablet over USB NCM

The default boot argument `sm8750-usb-net=1` enables a USB network interface: MAC `02:50:49:41:4e:02` on the tablet's side and `02:50:49:41:4e:03` on the computer's. On a Linux computer, give that interface a temporary IPv6 link-local address and serve files on it:

```sh
ncm=$(ip -o link | awk '/link\/ether 02:50:49:41:4e:03 / {gsub(/:$/, "", $2); print $2; exit}')
test -n "$ncm" || exit 1
managed=$(LC_ALL=C nmcli -g GENERAL.NM-MANAGED device show "$ncm" 2>/dev/null) || managed=no
if [ "$managed" = yes ]; then sudo nmcli device set "$ncm" managed no || exit 1; fi
sudo ip link set "$ncm" up && sudo ip -6 addr add fe80::1/64 dev "$ncm" nodad || exit 1
python3 -m http.server 8765 --bind "fe80::1%$ncm" --directory /path/to/files
```

macOS configures a link-local address by itself. On the tablet, find the interface by MAC address and download:

```sh
ncm=$(/sbin/ifconfig -a | awk '/^[^[:space:]]/ {n=$1; sub(/:$/, "", n)} /ether 02:50:49:41:4e:02/ {print n; exit}')
test -n "$ncm" || exit 1
/usr/bin/curl --noproxy '*' --interface "$ncm" -fS "http://[fe80::1%25${ncm}]:8765/file.tar" -o /private/tmp/file.tar
```

When done, press Ctrl-C on the Linux computer to stop the server, then, in the same terminal, remove the temporary address and restore NetworkManager's previous management state:

```sh
sudo ip -6 addr del fe80::1/64 dev "$ncm"
if [ "$managed" = yes ]; then sudo nmcli device set "$ncm" managed yes; fi
```

### Development builds

`--development` applies only to source builds of `boot`, `desktop` and `bundle`. It additionally opens the unauthenticated USB root shell and remote HID, touch and keyboard injection, and stages `erhai-bt-probe`; it is for debugging test devices only. Leave it off on tablets in daily use; the boundaries are in [Security](../SECURITY.en.md).

A development `boot` or `desktop` build also accepts `--boot-arg NAME[=VALUE]` (repeatable), which adds a kernel boot argument or replaces the default of the same name. For example, `--boot-arg sm8750-video-vt=0` returns video to software decoding.

### Version identity

The project version is read only from `VERSION` at the source root; the commit is read from Git HEAD at build time, and a source archive without `.git` builds as well. XNU, the kernel collection, the camera app and the system disk share this source; how to see it on the tablet is in [How to check the version](FAQ.en.md#how-to-check-the-version).

The `copyright` field of each driver's JSON description is mandatory and gives the bundle's copyright; the camera uses the field of the same name in `APP_CONFIG`. Purely original components set an empty string, to which the build appends the project copyright; a missing or non-string field fails the build.

## Checks

`tools/pr-check` is the one gate for a change: contributors, CI and the release run the same command (see [Contributing](../CONTRIBUTING.en.md#self-review-before-opening-a-pull-request)). The host tests it runs need the tools named at the top of `tests/host-tests.toml` (`sudo apt install rustup llvm mesa-vulkan-drivers libssl-dev libfdt-dev gcc-aarch64-linux-gnu meson ninja-build bison flex python3-mako python3-yaml python3-packaging zlib1g-dev pkgconf`, then `rustup default stable`); the inputs pinned in `pins/` it fetches itself.

Offline regressions do not touch devices:

```sh
python3 tests/installer/test_install.py --logs /path/to/private-test-logs -v
python3 tests/installer/test_transport.py -v
```

The first command also accepts `--recorded-gpt /path/to/private-gpt-capture.txt` containing this tablet's `sgdisk --print`, `--info` and `lsblk` capture. Source fixtures retain only shared geometry; real device GUIDs remain in local logs.
