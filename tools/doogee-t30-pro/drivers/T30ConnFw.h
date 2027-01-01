// SPDX-License-Identifier: BSD-2-Clause-Patent
// Reads the firmware files of the MT6789's radio part ("connsys"): the three files its processor runs from memory (soc2_2_ram_*_hdr.bin) and the
// Wi-Fi image (WIFI_RAM_CODE_*.bin). Nothing is copied or changed here; the results point into the file.
// Where the layouts come from: work/wifi/firmware/firmware.txt A, B and D (computed from the tablet's own files), power/layouts.txt.
// Rules: every number in a file is untrusted. Nothing outside [file, file + size) is read, the file may lie at any address, all reads are by bytes.
#ifndef T30_CONN_FW_H
#define T30_CONN_FW_H
#include <stddef.h>
#include <stdint.h>

namespace t30conn {
enum : uint32_t {
  kRamHeader = 48, kDateBytes = 16,
  kFwConnBytes = 0x500000,                                             // the 5 MB the chip sees at 0xF0000000
  kFwWindow = 0xF0000000,
  kMcuAt = 0, kMcuEnd = 0x88000,                                       // from 0x88000 on: control words and the crash dump
  kBtAt = 0x170000, kWifiAt = 0x2A0000,
  kWifiEnd = 0x2F0000,                                                 // from here on: the Wi-Fi image's own parts
  kImageLowest = 0x2E0000,                                             // lowest place for parts of the Wi-Fi image
  kTypeBt = 0, kTypeWifi = 3, kTypeMcu = 4,
  kTrailer = 36, kRecord = 40, kRelease = 0x88, kMostRegions = 8,
  kInEmi = 0x80,                                                       // feature bit 7: the processor copies this part into the 5 MB
};

struct RamFile { uint32_t offset /* in the 5 MB */, type, bytes; const uint8_t *payload; const uint8_t *date /* 16 */; };
struct Region { uint32_t address, bytes, at /* in the file */; uint8_t feature; };
struct WifiImage { uint32_t regions; Region region[kMostRegions]; uint32_t crc; char version[11], build[16]; };

static inline uint32_t little32(const uint8_t *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

// CRC32 as in zlib, four bits at a time.
static inline uint32_t crc32(const uint8_t *p, size_t n)
{
  static constexpr uint32_t t[16] = { 0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
                                      0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c };
  uint32_t c = 0xffffffff;
  for (size_t i = 0; i < n; i++) { c ^= p[i]; c = c >> 4 ^ t[c & 15]; c = c >> 4 ^ t[c & 15]; }
  return ~c;
}

// 48 bytes, then the code: date[16] | "ALPS" | hw, sw version, high byte first | 4 address bytes, the lowest first | type, high byte first | the rest is not used.
// The lowest address byte holds the number and the order of the files (0x11), not a part of the address: the vendor's loader sets it to 0.
static inline const char *parseRamFile(const uint8_t *file, size_t size, RamFile &out)
{
  out = RamFile{};
  if (!file || size <= kRamHeader) return "too short for a header and code";
  if (file[16] != 'A' || file[17] != 'L' || file[18] != 'P' || file[19] != 'S') return "no ALPS mark";
  if (file[20] != 0x8a || file[21] != 0x00) return "hardware version is not 0x8a00";
  if (file[22] != 0x8a || file[23] != 0x00) return "software version is not 0x8a00";
  const uint32_t type = uint32_t(file[28]) << 24 | uint32_t(file[29]) << 16 | uint32_t(file[30]) << 8 | file[31];
  uint32_t at, end;
  switch (type) {
    case kTypeMcu: at = kMcuAt; end = kMcuEnd; break;
    case kTypeBt: at = kBtAt; end = kWifiAt; break;
    case kTypeWifi: at = kWifiAt; end = kWifiEnd; break;
    default: return "unknown type";
  }
  if (file[27] != kFwWindow >> 24) return "address is not in the chip's window to the 5 MB";
  if ((uint32_t(file[26]) << 16 | uint32_t(file[25]) << 8) != at) return "address does not belong to the type";
  const size_t bytes = size - kRamHeader;
  if (bytes > end - at) return "larger than its place";
  out.offset = at; out.type = type; out.bytes = uint32_t(bytes); out.payload = file + kRamHeader; out.date = file;
  return nullptr;
}

// The data of all regions | 0x88 bytes about the release | one record of 40 bytes for each region | 36 bytes: chip, eco, regions, format, flag, 2 free,
// version[10], build[15], CRC32 of everything before it. A record: +16 address, +20 length, +24 feature.
static inline const char *parseWifiImage(const uint8_t *file, size_t size, WifiImage &out)
{
  out = WifiImage{};
  if (!file || size < kTrailer) return "too short for a trailer";
  if (size > 0x1000000) return "too large";                            // 16 MB: all numbers below fit into 32 bits
  const uint8_t *const t = file + (size - kTrailer);
  if (t[0] != 0x0e) return "made for another chip";
  if (t[3] != 2) return "unknown format";
  const uint32_t n = t[2];
  if (n == 0 || n > kMostRegions) return "number of regions";
  const size_t tail = kTrailer + size_t(kRecord) * n + kRelease;
  if (size < tail) return "too short for its regions";
  const uint32_t crc = little32(t + 32);
  if (crc32(file, size - 4) != crc) return "CRC32 is wrong";
  const uint32_t data = uint32_t(size - tail);
  const uint8_t *const records = t - size_t(kRecord) * n;
  WifiImage w = {};
  uint32_t at = 0;
  for (uint32_t i = 0; i < n; i++) {
    const uint8_t *const r = records + size_t(kRecord) * i;
    const Region g = { little32(r + 16), little32(r + 20), at, r[24] };
    if (g.bytes == 0) return "an empty region";
    if (g.bytes > data - at) return "the regions are longer than the file";
    if (g.feature & kInEmi) {
      if (g.address < kFwWindow + kImageLowest || g.address >= kFwWindow + kFwConnBytes || g.bytes > kFwWindow + kFwConnBytes - g.address) return "a region is outside its part of the 5 MB";
      if (g.address & 3) return "a region for the 5 MB is not on a 4-byte boundary";
    }
    at += g.bytes;
    w.region[i] = g;
  }
  if (at != data) return "the regions do not add up to the file";
  w.regions = n; w.crc = crc;
  for (uint32_t i = 0; i < 10; i++) w.version[i] = char(t[7 + i]);     // the byte after each stays 0
  for (uint32_t i = 0; i < 15; i++) w.build[i] = char(t[17 + i]);
  out = w;
  return nullptr;
}
}
#endif
