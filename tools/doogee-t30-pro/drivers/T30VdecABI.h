// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30VdecABI.h   the video decoder's user client (service T30Vdec; root, VideoToolbox's decoder service and Safari's graphics process only, T30VdecWho.h). Several clients at a time, each with
// its own piece of the decoder's memory: bits 0-15 of the connection type are its size in MB (0: all that is left), bits 16-23 the codec (T30VdecCodec). Pictures of all clients are decoded in turn. The client hands over one access unit after
// the other (Annex B: start codes, parameter sets included when they change) and gets at most one picture for each, in decoding order.
// H.264: both fields of a frame belong in one unit; if they come in two, the picture is there with the second one.
// Pictures lie in the decoder's own memory, which the client maps read-only (memory type 0: not cached; 1: cached, the driver keeps
// each new picture coherent), as the decoder writes them: tiles of 16x32 luma and
// 16x16 CbCr samples, row by row; 10 bits: 5/4 of the bytes. A picture stays until the client releases its slot, later ones may refer to it.
#ifndef T30_VDEC_ABI_H
#define T30_VDEC_ABI_H
#include <stdint.h>
enum { kT30VdecAbiVersion = 3 };
enum T30VdecCodec { kT30VdecHevc, kT30VdecH264, kT30VdecCodecs };
enum T30VdecMemory { kT30VdecMemoryPlain, kT30VdecMemoryCached };
enum T30VdecMethod { kT30VdecInfo, kT30VdecDecode, kT30VdecRelease, kT30VdecFlush, kT30VdecMethods };
// Info: out T30VdecAbiInfo. Decode: in the access unit (structure input of any size up to unitBytes), out T30VdecAbiPicture.
// Release: scalar in: slot. Flush: forget all references (seek); the next picture has to be a random access point.
enum T30VdecStatus {
  kT30VdecPicture,        // a picture, in `slot`
  kT30VdecNothing,        // no picture in this unit (parameter sets only, or the first field of a frame alone)
  kT30VdecLeftOut,        // a leading picture whose references come before the starting point: not decodable by design
  kT30VdecRefused,        // `parse` says why (t30hevc::Result, t30h264::Result): broken, or something this decoder cannot do
  kT30VdecTwoPictures,    // more than one picture in the unit: nothing was done (H.264: or the first was lost, start again)
  kT30VdecTooLarge,       // the unit does not fit
  kT30VdecNoMemory,       // pictures of this size and number do not fit into the decoder's memory
  kT30VdecBusy,           // no free slot, or the picture size changes while slots are held: release them and send the unit again
  kT30VdecNotStarted,     // the decoder did not take it (`start`: t30hevc::Done)
  kT30VdecFailed,         // started, but no picture came
  kT30VdecOff             // the decoder is off or stuck: close and open again
};
struct T30VdecAbiInfo { uint32_t version, memoryBytes, unitBytes, slots, codedWidth, codedHeight; };
struct T30VdecAbiPicture {
  uint32_t status, parse, start;
  uint32_t slot; int32_t poc; uint32_t newSequence, output;            // output 0: decoded for others only, not to be shown
  uint32_t width, height, cropLeft, cropRight, cropTop, cropBottom, bitDepth;
  uint32_t storedWidth, storedHeight, lumaAt, lumaBytes, chromaAt, chromaBytes;      // offsets in the mapped memory
  uint32_t microseconds, lastBlock, errors[2];
  uint32_t dpbSize, reorder, slots;
};
#endif
