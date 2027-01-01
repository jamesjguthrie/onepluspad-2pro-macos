<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# HEVC and H.264 in hardware for every program

`T30VideoDecoder.bundle` is a decoder plug-in for VideoToolbox. VideoToolbox loads it from `/System/Library/Video/Plug-Ins/` into its decoder service, and for H.264 into Safari's graphics process (whose sandbox lets it load code from there, but not from `/Library/Video/Plug-Ins/`), offers it HEVC and H.264 video before Apple's software decoders, and falls back to those when the plug-in refuses.

It takes what the chip can decode: 8 and 10 bits, 4:2:0 or grey; H.264 also interlaced. It refuses 4:2:2 and 4:4:4, H.264 with slice groups, pictures that are too large for the memory that is left, and everything while the driver is missing. After a start or a jump to an I picture that is not an IDR picture, the pictures shown before it are left out, because they may refer to pictures that were never sent. If the decoder gets stuck, only that picture is lost when no other refers to it; otherwise the video goes on at the next I picture.

- `T30VideoDecoder.cpp`: the plug-in. Each sample goes to the driver (`../../drivers/T30VdecABI.h`), which decodes one picture at a time; `detile.h` turns the decoder's tiles into rows, in a CoreVideo buffer.
- `VTPlugInABI.h`: what such a plug-in has to look like, from WebKit's published declarations.
- `plain.py`: replaces the pointer-authentication instructions before the bundle is signed. Without it the plug-in is used once and never again: the kernel replaces them in the loaded file, and CoreMedia, which checks a plug-in's signature at every look-up, then finds it modified.
- `vtcheck.cpp`: plays streams through VideoToolbox as programs do, says which decoder did it and how fast, and writes a checksum for every picture. `-4`: H.264; `-k N` leaves out the first N units, `-r N` jumps back to the start after N.
- `build.sh OUTDIR`: builds both on a Mac with Xcode.

The driver opens to these two only with the boot argument `t30-vdec=3` (`t30-vdec-web=0` leaves Safari out), and needs a piece of memory that macOS does not use (`t30-vdec-mem=`, `t30-vdec-size=`). The tablet's code signature check must know the bundle: its CDHash belongs in the trust cache of the boot image. To install, copy the bundle to `/System/Library/Video/Plug-Ins/`, owned by root (the system volume has to be writable for that moment), and keep no second copy in `/Library/Video/Plug-Ins/`; to remove it, delete it there.

`../hevc/t30dec.cpp` uses the driver directly, for tests.
