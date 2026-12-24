// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30dec   decodes HEVC or H.264 streams (Annex B) with the tablet's video decoder (T30Vdec, t30-vdec=2; root). One line per file: pictures, time, and a
// digest = MD5 over the MD5 texts of all shown pictures in output order (8 bits: yuv420p, 10 bits: yuv420p10le, as ffmpeg has them).
//   t30dec [-n PICTURES] [-l] [-p FILE.md5] [-o FILE.yuv] [-r FILE.raw] [-b 0-3] [-s] [-m MEGABYTES] [-c: cached] [-4: H.264] [-v FILE] [-y] [-w MICROSECONDS] STREAM...
//   -y: checksums of the luma only
//   -v: the decoder's motion data of each picture, once at the end of the picture and once 20 ms later
//   -l: a line per picture   -p: MD5 of each shown picture, in output order (as ffmpeg's framemd5)   -o: the shown pictures in decoding order
//   -r: the decoder's memory of each picture as it is (luma, chroma)   -b: how 10-bit samples lie in memory (see untile10); default: HEVC 0, H.264 1 (both seen on the tablet)
//   -s: speed only: pictures are not read back
#include <IOKit/IOKitLib.h>
#include <CommonCrypto/CommonDigest.h>
#include <mach/mach_time.h>
#include <unistd.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "units.h"
#include "tiles.h"
#include "hash.h"
#include "../../drivers/T30VdecABI.h"
#pragma clang diagnostic ignored "-Wdeprecated-declarations"      // MD5: to compare with ffmpeg and with the checksums in the streams

static double now() { static mach_timebase_info_data_t t; if (!t.denom) mach_timebase_info(&t); return double(mach_absolute_time()) * t.numer / t.denom / 1e9; }

struct Decoder {
  io_connect_t port = 0; const uint8_t *memory = nullptr; T30VdecAbiInfo info{};
  bool open(uint32_t megabytes, uint32_t kind, uint32_t codec)      // 0: all the memory that is left; kind: T30VdecMemory
  {
    const io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("T30Vdec"));
    if (!s) { fprintf(stderr, "t30dec: no T30Vdec\n"); return false; }
    const kern_return_t r = IOServiceOpen(s, mach_task_self(), megabytes | codec << 16, &port); IOObjectRelease(s);
    if (r) { fprintf(stderr, "t30dec: cannot open the decoder: %#x\n", r); return false; }
    size_t n = sizeof(info);
    if (const kern_return_t e = IOConnectCallStructMethod(port, kT30VdecInfo, nullptr, 0, &info, &n)) { fprintf(stderr, "t30dec: info: %#x\n", e); return false; }
    if (info.version != kT30VdecAbiVersion) { fprintf(stderr, "t30dec: version %u\n", info.version); return false; }
    mach_vm_address_t at = 0; mach_vm_size_t size = 0;
    if (const kern_return_t e = IOConnectMapMemory64(port, kind, mach_task_self(), &at, &size, kIOMapAnywhere | kIOMapReadOnly)) { fprintf(stderr, "t30dec: memory: %#x\n", e); return false; }
    memory = reinterpret_cast<const uint8_t *>(at); return true;
  }
  void close() { if (port) IOServiceClose(port); port = 0; }
  kern_return_t decode(const uint8_t *d, size_t n, T30VdecAbiPicture &p) { size_t m = sizeof(p); return IOConnectCallStructMethod(port, kT30VdecDecode, d, n, &p, &m); }
  void release(uint32_t slot) { const uint64_t v = slot; IOConnectCallScalarMethod(port, kT30VdecRelease, &v, 1, nullptr, nullptr); }
  void flush() { IOConnectCallScalarMethod(port, kT30VdecFlush, nullptr, 0, nullptr, nullptr); }
};

struct Shown { uint32_t sequence; int32_t poc; std::string md5; };

int main(int argc, char **argv)
{
  long most = -1; bool lines = false, speed = false; int mode = -1, megabytes = 0, pause = 0; bool cached = false; uint32_t codec = kT30VdecHevc; const char *md5s = nullptr, *yuv = nullptr, *raw = nullptr, *moves = nullptr; bool grey = false; std::vector<const char *> files;
  for (int i = 1; i < argc; i++) {
    const std::string a = argv[i]; const bool more = i + 1 < argc;
    if (a == "-l") lines = true; else if (a == "-4") codec = kT30VdecH264; else if (a == "-c") cached = true; else if (a == "-m" && more) megabytes = atoi(argv[++i]); else if (a == "-s") speed = true; else if (a == "-n" && more) most = atol(argv[++i]); else if (a == "-p" && more) md5s = argv[++i];
    else if (a == "-o" && more) yuv = argv[++i]; else if (a == "-r" && more) raw = argv[++i]; else if (a == "-v" && more) moves = argv[++i]; else if (a == "-y") grey = true; else if (a == "-w" && more) pause = atoi(argv[++i]); else if (a == "-b" && more) mode = atoi(argv[++i]); else if (a[0] == '-') { fprintf(stderr, "t30dec: %s?\n", argv[i]); return 2; } else files.push_back(argv[i]);
  }
  if (mode < 0) mode = codec == kT30VdecH264;
  if (files.empty()) { fprintf(stderr, "t30dec [-n PICTURES] [-l] [-p FILE.md5] [-o FILE.yuv] [-r FILE.raw] [-b 0-3] [-s] [-m MEGABYTES] [-c: cached] [-4: H.264] [-v FILE] [-y] [-w MICROSECONDS] STREAM...\n"); return 2; }
  Decoder d; if (!d.open(uint32_t(megabytes), cached ? kT30VdecMemoryCached : kT30VdecMemoryPlain, codec)) return 1;
  FILE *fm = md5s ? fopen(md5s, "w") : nullptr, *fy = yuv ? fopen(yuv, "wb") : nullptr, *fr = raw ? fopen(raw, "wb") : nullptr, *fv = moves ? fopen(moves, "wb") : nullptr; int wrong = 0;
  for (const char *name : files) {
    FILE *f = fopen(name, "rb"); if (!f) { perror(name); wrong++; continue; }
    std::vector<uint8_t> s; static uint8_t part[1 << 20]; size_t n; while ((n = fread(part, 1, sizeof(part), f))) s.insert(s.end(), part, part + n); fclose(f);
    const char *base = strrchr(name, '/'); base = base ? base + 1 : name;
    d.flush(); uint32_t count[12] = {}, sequence = 0; uint64_t us = 0, slowest = 0, faulty = 0; std::vector<Shown> shown; std::vector<uint8_t> tiles, y, uv, out, planes[3]; uint32_t marked = 0, right = 0, late = 0; std::vector<uint8_t> early; T30VdecAbiPicture p{}, last{}; kern_return_t e = 0; const double began = now();
    for (const auto &u : codec == kT30VdecH264 ? h264Units(s.data(), s.size()) : hevcUnits(s.data(), s.size())) {
      if (most >= 0 && count[0] >= uint32_t(most)) break;
      if ((e = d.decode(s.data() + u.first, u.second - u.first, p))) { fprintf(stderr, "t30dec: %s: decode: %#x\n", base, e); break; }
      count[p.status < 12 ? p.status : 11]++;
      if (lines || (p.status > kT30VdecLeftOut && count[p.status] <= 3))
        printf("%s: status %u parse %u start %u: slot %u poc %d%s%s, %ux%u %u bits, %u us, last block %#x, errors %#x %#x\n", base, p.status, p.parse, p.start, p.slot, p.poc, p.newSequence ? ", new sequence" : "", p.output ? "" : ", not shown", p.width, p.height, p.bitDepth, p.microseconds, p.lastBlock, p.errors[0], p.errors[1]);
      if (p.status != kT30VdecPicture) continue;
      last = p; us += p.microseconds; slowest = std::max<uint64_t>(slowest, p.microseconds); if (p.newSequence) sequence++;
      if (p.errors[0] || p.errors[1]) faulty++;
      if (fv) for (int k = 0; k < 2; k++) { const uint32_t n = p.width / 16 * ((p.height / 16 + 1) & ~1u) * 64; fwrite(d.memory + p.lumaAt + ((p.chromaAt - p.lumaAt + p.chromaBytes + 4095) & ~4095u), 1, n, fv); if (!k) usleep(20000); }
      if (pause) {      // does the picture still change after the decoder said it was finished?
        const size_t n = p.chromaAt - p.lumaAt + p.chromaBytes; early.assign(d.memory + p.lumaAt, d.memory + p.lumaAt + n); usleep(useconds_t(pause));
        if (memcmp(early.data(), d.memory + p.lumaAt, n)) late++;
      }
      if (speed) { d.release(p.slot); continue; }
      tiles.resize(p.lumaBytes + p.chromaBytes); memcpy(tiles.data(), d.memory + p.lumaAt, p.lumaBytes); memcpy(tiles.data() + p.lumaBytes, d.memory + p.chromaAt, p.chromaBytes); d.release(p.slot);
      if (fr) fwrite(tiles.data(), 1, tiles.size(), fr);
      const uint32_t wide = p.bitDepth > 8 ? 2 : 1, cw = p.width - p.cropLeft - p.cropRight, ch = p.height - p.cropTop - p.cropBottom;
      if (wide == 1) { untile8(tiles.data(), p.width, p.height, p.storedWidth, 32, y); untile8(tiles.data() + p.lumaBytes, p.width, p.height / 2, p.storedWidth, 16, uv); }
      else { untile10(tiles.data(), p.width, p.height, p.storedWidth, 32, mode, y); untile10(tiles.data() + p.lumaBytes, p.width, p.height / 2, p.storedWidth, 16, mode, uv); }
      const size_t half = size_t(p.width / 2) * wide; planes[0] = y; for (uint32_t c = 0; c < 2; c++) { planes[1 + c].resize(half * (p.height / 2)); uint8_t *o = planes[1 + c].data(); const uint8_t *i = uv.data() + c * wide; for (size_t k = 0; k < planes[1 + c].size(); k += wide, i += 2 * wide) memcpy(o + k, i, wide); }
      if (const PictureHash own = codec == kT30VdecHevc ? hevcHash(s.data() + u.first, u.second - u.first) : PictureHash{}; own.type >= 0) {
        marked++; const bool good = hashIsRight(own, 0, planes[0].data(), p.width, p.height, p.bitDepth) && hashIsRight(own, 1, planes[1].data(), p.width / 2, p.height / 2, p.bitDepth) && hashIsRight(own, 2, planes[2].data(), p.width / 2, p.height / 2, p.bitDepth);
        right += good; if (!good && marked - right <= 3) printf("%s: picture %u (poc %d): NOT what the stream's own checksum says\n", base, count[0] - 1, p.poc);
      }
      if (!p.output) continue;
      out.resize(size_t(cw) * ch * 3 / 2 * wide); uint8_t *o = out.data();
      for (uint32_t c = 0; c < 3; c++) { const uint32_t by = c ? 2 : 1; for (uint32_t r = 0; r < ch / by; r++, o += size_t(cw / by) * wide) memcpy(o, &planes[c][(size_t(r + p.cropTop / by) * (p.width / by) + p.cropLeft / by) * wide], size_t(cw / by) * wide); }
      unsigned char h[16]; CC_MD5(out.data(), CC_LONG(grey ? size_t(cw) * ch * wide : out.size()), h); char text[33]; for (int i = 0; i < 16; i++) snprintf(text + 2 * i, 3, "%02x", h[i]);
      shown.push_back({ sequence, p.poc, text }); if (fy) fwrite(out.data(), 1, out.size(), fy);
    }
    const double took = now() - began;
    std::stable_sort(shown.begin(), shown.end(), [](const Shown &a, const Shown &b) { return a.sequence != b.sequence ? a.sequence < b.sequence : a.poc < b.poc; });
    CC_MD5_CTX all; CC_MD5_Init(&all); for (const Shown &x : shown) { CC_MD5_Update(&all, x.md5.data(), 32); if (fm) fprintf(fm, "%s %s\n", base, x.md5.c_str()); }
    unsigned char h[16]; CC_MD5_Final(h, &all); static const char *const w[12] = { "pictures", "nothing", "left out", "REFUSED", "two pictures", "too large", "no memory", "busy", "NOT STARTED", "FAILED", "off", "?" };
    printf("%s:", base); for (int i = 0; i < 12; i++) if (count[i]) printf(" %u %s", count[i], w[i]);
    if (pause) printf(", %u changed after they were finished", late);
    printf(", %zu shown, checksums %u of %u right, %ux%u %u bits, decoder %.1f ms (%.0f us a picture, slowest %llu), all %.2f s, %llu with errors, digest ", shown.size(), right, marked, last.width, last.height, last.bitDepth, double(us) / 1e3, count[0] ? double(us) / count[0] : 0.0, static_cast<unsigned long long>(slowest), took, static_cast<unsigned long long>(faulty));
    for (int i = 0; i < 16; i++) printf("%02x", h[i]); printf("\n"); fflush(stdout); wrong += e || count[3] || count[8] || count[9] || count[10] || right != marked;
    if (count[kT30VdecOff]) break;
  }
  if (fm) fclose(fm); if (fy) fclose(fy); if (fr) fclose(fr); if (fv) fclose(fv); d.close(); return wrong ? 1 : 0;
}
