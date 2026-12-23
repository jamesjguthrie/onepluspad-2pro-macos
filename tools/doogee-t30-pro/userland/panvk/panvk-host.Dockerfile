# SPDX-License-Identifier: BSD-2-Clause-Patent
# Host (x86_64) tools for cross-building PanVK: mesa_clc and panfrost_compile need LLVM, clang, libclc and the SPIR-V translator.
FROM ubuntu:24.04
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    build-essential python3-pip ninja-build pkg-config python3 python3-mako python3-yaml python3-packaging python3-ply \
    bison flex glslang-tools llvm-18-dev libclang-18-dev libclang-cpp18-dev clang-18 libclc-18-dev libclc-18 \
    libllvmspirvlib-18-dev spirv-tools zlib1g-dev libexpat1-dev libdrm-dev git ca-certificates \
    && rm -rf /var/lib/apt/lists/* && pip3 install --break-system-packages meson==1.10.1
# clang/lld 21 for the Darwin arm64e cross build (same major as the kext toolchain)
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends wget gnupg \
    && wget -qO /etc/apt/trusted.gpg.d/apt.llvm.org.asc https://apt.llvm.org/llvm-snapshot.gpg.key \
    && echo "deb http://apt.llvm.org/noble/ llvm-toolchain-noble-21 main" > /etc/apt/sources.list.d/llvm21.list \
    && apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends clang-21 lld-21 llvm-21 \
    && rm -rf /var/lib/apt/lists/*
# Apple's linker (cctools-port ld64, which writes arm64e pointer-authentication fixups; ld64.lld cannot) and rcodesign,
# at the same commits as upstream's tools/build-support/Dockerfile
ARG JOBS=12
ARG LIBTAPI_COMMIT=2a5705470a92691520fa2ff589482ea6c4039740
ARG LIBDISPATCH_COMMIT=75d416fbffb9ef05e94559d193917ffb007c6f0d
ARG CCTOOLS_COMMIT=7c795a0577400813459beed403ac1399197cd9a5
ARG RCODESIGN_URL=https://github.com/indygreg/apple-platform-rs/releases/download/apple-codesign%2F0.29.0/apple-codesign-0.29.0-x86_64-unknown-linux-musl.tar.gz
ARG RCODESIGN_SHA256=dbe85cedd8ee4217b64e9a0e4c2aef92ab8bcaaa41f20bde99781ff02e600002
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    autoconf automake libtool cmake curl libbsd-dev libssl-dev uuid-dev tcsh llvm-21-dev && rm -rf /var/lib/apt/lists/*
RUN set -eu; \
    mkdir -p /tmp/src /opt/apple-toolchain/bin; \
    fetch() { git init -q "$1" && git -C "$1" remote add origin "$2" && git -C "$1" fetch -q --depth 1 origin "$3" && git -C "$1" checkout -q FETCH_HEAD; }; \
    fetch /tmp/src/apple-libtapi https://github.com/tpoechtrager/apple-libtapi.git "${LIBTAPI_COMMIT}"; \
    cmake -G Ninja -S /tmp/src/apple-libtapi/src/llvm -B /tmp/build-tapi -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_C_COMPILER=/usr/lib/llvm-21/bin/clang -DCMAKE_CXX_COMPILER=/usr/lib/llvm-21/bin/clang++ \
      -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF \
      -DLLVM_TARGETS_TO_BUILD=AArch64 -DLLVM_ENABLE_PROJECTS="tapi;clang" -DCMAKE_INSTALL_PREFIX=/opt/apple-toolchain \
      -DTAPI_REPOSITORY_STRING=1600.0.11.8 -DTAPI_FULL_VERSION=1600.0.11.8; \
    ninja -C /tmp/build-tapi -j"${JOBS}" clangBasic vt_gen; \
    ninja -C /tmp/build-tapi -j"${JOBS}" libtapi; \
    ninja -C /tmp/build-tapi -j"${JOBS}" install-libtapi install-tapi-headers; \
    rm -rf /tmp/src/apple-libtapi /tmp/build-tapi; \
    fetch /tmp/src/apple-libdispatch https://github.com/tpoechtrager/apple-libdispatch.git "${LIBDISPATCH_COMMIT}"; \
    cmake -G Ninja -S /tmp/src/apple-libdispatch -B /tmp/build-dispatch -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_C_COMPILER=/usr/lib/llvm-21/bin/clang -DCMAKE_CXX_COMPILER=/usr/lib/llvm-21/bin/clang++ \
      -DCMAKE_INSTALL_PREFIX=/opt/apple-toolchain -DENABLE_TESTING=OFF; \
    ninja -C /tmp/build-dispatch -j"${JOBS}" install; \
    fetch /tmp/src/cctools-port https://github.com/tpoechtrager/cctools-port.git "${CCTOOLS_COMMIT}"; \
    mkdir -p /tmp/build-cctools && cd /tmp/build-cctools; \
    /tmp/src/cctools-port/cctools/configure --prefix=/opt/apple-toolchain --target=aarch64-apple-darwin \
      --with-libtapi=/opt/apple-toolchain --with-libdispatch=/opt/apple-toolchain --with-libblocksruntime=/opt/apple-toolchain \
      --with-llvm-config=/usr/lib/llvm-21/bin/llvm-config CC=/usr/lib/llvm-21/bin/clang CXX=/usr/lib/llvm-21/bin/clang++; \
    make -j"${JOBS}" && make install; \
    cd /; rm -rf /tmp/src /tmp/build-dispatch /tmp/build-cctools; \
    curl -sSfL -o /tmp/rcodesign.tar.gz "${RCODESIGN_URL}"; \
    echo "${RCODESIGN_SHA256}  /tmp/rcodesign.tar.gz" | sha256sum -c -; \
    tar -xzf /tmp/rcodesign.tar.gz --wildcards --strip-components=1 -C /opt/apple-toolchain/bin '*/rcodesign'; \
    rm /tmp/rcodesign.tar.gz
ENV LD_LIBRARY_PATH=/opt/apple-toolchain/lib
