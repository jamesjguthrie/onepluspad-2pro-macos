# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build with: docker build -t doogee-qemu - < qemu.Dockerfile
FROM ubuntu:26.04
RUN apt-get update && apt-get install -y --no-install-recommends qemu-system-arm ipxe-qemu- python3 python3-pil gdb-multiarch clang lld llvm device-tree-compiler
