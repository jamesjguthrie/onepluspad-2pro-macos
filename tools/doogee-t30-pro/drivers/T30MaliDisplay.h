// SPDX-License-Identifier: MIT
// What NativeGopDisplay asks T30Mali for: "turn this frame onto the panel" (callPlatformFunction kT30MaliTurnFunction, p1 this record).
// The call returns once the GPU has written the panel's memory; anything but kIOReturnSuccess: nothing can be said about it, the caller
// copies the frame itself. One caller at a time (others wait). The frame's own GPU work must be finished before.
// T30Mdp, the chip's picture unit, takes the same record under kT30MdpTurnFunction (kIOReturnBusy: its self-test runs just now).
#pragma once
#include <IOKit/IOMemoryDescriptor.h>
#include <stdint.h>
#define kT30MaliTurnFunction "t30-mali-turn"
#define kT30MdpTurnFunction "t30-mdp-turn"
struct T30MaliTurnRequest {
  uint32_t size;                    // of this record
  uint32_t rowBytes;                // of the frame; 32 bits a pixel
  IOMemoryDescriptor *memory;       // the frame's; kept (retained and wired) for the next turns while it is among the last used
  uint64_t offset;                  // of the frame's first pixel in it
  uint32_t width, height;           // the frame's (landscape)
  uint64_t panel;                   // physical address of the panel buffer (portrait, height x width pixels)
  uint32_t panelRowBytes;
  uint32_t fresh;                   // out, T30Mdp: 1 = the first frame from this memory since it was looked up: worth a comparison
  uint64_t ns;                      // out: from the hand-over to the GPU's answer
};
