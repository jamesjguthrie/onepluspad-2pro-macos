// SPDX-License-Identifier: BSD-2-Clause-Patent
// After an MMU fault of a fragment chain: is it the tile lists, and why? Follows job -> framebuffer -> tiler context -> heap descriptor in memory,
// as the GPU does, and looks at the list header that the fault address points back to. Descriptor layouts: Mesa genxml/v9.xml.
// Read only, a few dozen words, without IOKit (host test: listlook-host.cpp). Call it after the address space was flushed and taken from the GPU.
// What a header's bits mean is not documented; that a fault lies at "header + a signed multiple of 64 MiB" is measured (decode.py).
#pragma once
#include <stdint.h>

struct T30ListLook {
  enum Why : uint8_t {
    NotLists,        // not a fragment job, or one of its descriptors cannot be read
    NeverTiled,      // the tiler context has no list: descriptors written anew under the waiting chain, or its vertex chain never ran
    OtherContext,    // it has a list, but the fault does not point back to it: the descriptors were changed since the GPU read them
    Overwritten,     // the header holds the very value that leads to the fault: another pass in this heap, or this pass's lists never got there
    MemoryRight      // the header holds something else, or nothing: the GPU used an old copy (caches), or it was written or cleared after the fault. No proof of an old copy: read the words
  };
  Why why = NotLists;
  bool shared = false;              // the vertex chain on the other slot at that moment uses the same heap
  uint64_t frame = 0, context = 0, list = 0, heap = 0, base = 0, bottom = 0, top = 0, header = 0;
  uint32_t mask = 0, width = 0, height = 0, headerBytes = 0, layer = 0, added = 0;
  uint32_t words[8] = {};           // from the header the fault points to, else from the first
  uint64_t otherContext = 0, otherBase = 0;

  static const char *text(Why w)
  {
    switch (w) {
    case NeverTiled: return "the tiler context has no list (written anew, or the vertex chain never ran)";
    case OtherContext: return "the fault is not from this list (descriptors changed since)";
    case Overwritten: return "the list header holds the value that led there (overwritten or never written)";
    case MemoryRight: return "the list header in memory does not lead there (old copy in the GPU, written since, or empty: see its words)";
    default: return "not about tile lists";
    }
  }
  static uint32_t sizeOfHeaders(uint32_t w, uint32_t h, uint32_t mask)
  {
    uint32_t n = 0;
    for (unsigned l = 0; l < 8; l++) if (mask >> l & 1) n += ((w + (16u << l) - 1) >> (4 + l)) * ((h + (16u << l) - 1) >> (4 + l));
    return (n * 8 + 127) & ~127u;
  }
  // The top 6 bits of what a list word adds to the list's start: a fault may lie at "list start + value", whichever header the value is from. 0: none to look for
  static uint32_t valueOf(uint64_t fault, uint64_t list) { return uint32_t(fault - list) & 0xfc000000; }
  // read(va, &word): false when nothing is mapped there. Any address may be asked for: the descriptors can hold anything
  template <class Read> static bool wide(Read &read, uint64_t va, uint64_t *v)
  {
    uint32_t lo, hi;
    if (!read(va, &lo) || !read(va + 4, &hi)) return false;
    *v = uint64_t(hi) << 32 | lo;
    return true;
  }
  static constexpr uint64_t kAddress = (1ull << 48) - 1;

  // head: the failed job (JS_HEAD of slot 0). other: JS_HEAD of slot 1 then, 0: none
  template <class Read> static T30ListLook look(uint64_t head, uint64_t fault, uint64_t other, Read read)
  {
    T30ListLook r;
    uint32_t w = 0;
    if (!read(head + 16, &w) || (w >> 1 & 127) != 9 || !wide(read, head + 40, &r.frame)) return r;
    r.frame &= kAddress & ~63ull;
    if (!read(r.frame, &w)) return r;
    r.layer = w >> 24;
    if (!wide(read, r.frame + 56, &r.context) || !(r.context &= kAddress)) return r;
    uint32_t size = 0;
    if (!wide(read, r.context, &r.list) || !read(r.context + 8, &r.mask) || !read(r.context + 12, &size) || !wide(read, r.context + 24, &r.heap)) return r;
    r.list &= kAddress; r.mask &= 0x1fff; r.width = (size & 0xffff) + 1; r.height = (size >> 16) + 1; r.heap &= kAddress;
    if (!wide(read, r.heap + 8, &r.base) || !wide(read, r.heap + 16, &r.bottom) || !wide(read, r.heap + 24, &r.top)) return r;
    if (other && read(other + 16, &w) && (w >> 1 & 127) == 11 && wide(read, other + 56, &r.otherContext)) {
      uint64_t h = 0;
      r.otherContext &= kAddress;
      if (wide(read, r.otherContext + 24, &h) && wide(read, (h & kAddress) + 8, &r.otherBase)) r.shared = r.otherBase == r.base;
    }
    if (!r.list) { r.why = NeverTiled; return r; }
    r.headerBytes = sizeOfHeaders(r.width, r.height, r.mask);
    r.header = r.list;
    const uint64_t off = (fault - r.list) & ((1ull << 26) - 1), lists = uint64_t(r.layer + 1) * r.headerBytes;
    r.why = OtherContext;
    if (off < lists) {
      r.header = r.list + (off & ~7ull);
      r.added = uint32_t(fault - r.header);
      r.why = MemoryRight;
    }
    for (unsigned i = 0; i < 8; i++) if (!read(r.header + i * 4, &r.words[i])) { r.why = NotLists; return r; }
    constexpr uint32_t kHigh = 0xfc000000;
    if (r.why == MemoryRight && (r.added & kHigh) && ((r.words[0] & kHigh) == (r.added & kHigh) || (r.words[1] & kHigh) == (r.added & kHigh))) r.why = Overwritten;
    return r;
  }
};
