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

// T30Mdp alone, under a name of its own: the frame is enlarged to outWidth x outHeight (landscape) on the way, so the panel buffer has outHeight x outWidth pixels.
// turn.size is the size of this whole record. Only 1920x1200 to 2560x1600, and only after the self-test's stage 9 was good since the start (else kIOReturnNotReady).
#define kT30MdpEnlargeFunction "t30-mdp-enlarge"
struct T30MdpEnlargeRequest {
  T30MaliTurnRequest turn;
  uint32_t outWidth, outHeight;
};
