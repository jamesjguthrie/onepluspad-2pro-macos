<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# HEVC in hardware for every program

`T30VideoDecoder.bundle` is a decoder plug-in for VideoToolbox. VideoToolbox's decoder service loads it from `/Library/Video/Plug-Ins/`, offers it HEVC video before Apple's software decoder, and falls back to that one when the plug-in refuses.

- `T30VideoDecoder.cpp`: the plug-in. Each sample goes to the driver (`../../drivers/T30VdecABI.h`), which decodes one picture at a time; `detile.h` turns the decoder's tiles into rows, in a CoreVideo buffer.
- `VTPlugInABI.h`: what such a plug-in has to look like, from WebKit's published declarations.
- `plain.py`: replaces the pointer-authentication instructions before the bundle is signed. Without it the plug-in is used once and never again: the kernel replaces them in the loaded file, and CoreMedia, which checks a plug-in's signature at every look-up, then finds it modified.
- `vtcheck.cpp`: plays streams through VideoToolbox as programs do, says which decoder did it and how fast, and writes a checksum for every picture.
- `build.sh OUTDIR`: builds both on a Mac with Xcode.

The driver opens to VideoToolbox's service only with the boot argument `t30-vdec=3`, and needs a piece of memory that macOS does not use (`t30-vdec-mem=`, `t30-vdec-size=`). The tablet's code signature check must know the bundle: its CDHash belongs in the trust cache of the boot image. To install, copy the bundle to `/Library/Video/Plug-Ins/`, owned by root; to remove it, delete it there.

`../hevc/t30dec.cpp` uses the driver directly, for tests.
