// SPDX-License-Identifier: BSD-2-Clause-Patent
// vtcheck   plays an HEVC or (-4) H.264 stream through VideoToolbox, as programs do, and says which decoder did it, how fast, and what the pictures are.
//   vtcheck [-4] [-h | -s] [-f FPS] [-n PICTURES] [-p FILE.md5] [-c COUNT] [-d] [-y] STREAM...
//   -h only a hardware decoder, -s only a software one; -f: paced like a player; -p: MD5 of every picture in order of display, as t30dec writes them;
//   -k: leave out the first COUNT units (start in the middle); -r: jump back to the first unit after COUNT of them, once;
//   -w: as Safari does: asynchronous, but the next picture only when the last one has come back; -g COUNT: keep the newest COUNT pictures, as a player's queue does;
//   -c: COUNT sessions at the same time; -d: what the first picture is (format, attachments); -y: one picture after the other (not asynchronous)
#include <VideoToolbox/VideoToolbox.h>
#include <CommonCrypto/CommonDigest.h>
#include <sys/resource.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "../../drivers/T30Hevc.h"
#include "../hevc/units.h"
#ifdef T30VT_INSIDE      // the plug-in is part of this program
#include "VTPlugInABI.h"
extern "C" OSStatus T30VideoDecoder_CreateInstance(FourCharCode, CFAllocatorRef, VTVideoDecoderRef *);
extern "C" OSStatus VTRegisterVideoDecoderWithInfo(FourCharCode, CFDictionaryRef, VTVideoDecoderCreate);
static int ours; static OSStatus counted(FourCharCode c, CFAllocatorRef a, VTVideoDecoderRef *o) { ours++; return T30VideoDecoder_CreateInstance(c, a, o); }
#endif
#pragma clang diagnostic ignored "-Wdeprecated-declarations"      // MD5: to compare
static double now() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return double(t.tv_sec) + double(t.tv_nsec) / 1e9; }
static bool describeFirst, wantMd5, lockstep; static size_t keep;
struct Run {
  std::map<int64_t, std::string> shown; pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER; uint32_t pictures = 0, dropped = 0, errors = 0; OSStatus last = 0; bool described = false; std::vector<uint8_t> flat; std::vector<CVPixelBufferRef> held; double first = 0; ~Run() { for (CVPixelBufferRef b : held) CVPixelBufferRelease(b); }
  static void got(void *me, void *, OSStatus e, VTDecodeInfoFlags f, CVImageBufferRef b, CMTime pts, CMTime) { static_cast<Run *>(me)->one(e, f, b, pts); }
  void one(OSStatus e, VTDecodeInfoFlags f, CVImageBufferRef b, CMTime pts)
  {
    pthread_mutex_lock(&lock);
    if (e) { errors++; last = e; } else if (!b) dropped++; else {
      if (!pictures++) first = now();
      if (describeFirst && !described) { described = true; const OSType t = CVPixelBufferGetPixelFormatType(b); printf("  picture '%c%c%c%c' %zux%zu, rows of %zu, IOSurface %s, flags %#x\n", int(t >> 24), int(t >> 16 & 255), int(t >> 8 & 255), int(t & 255), CVPixelBufferGetWidth(b), CVPixelBufferGetHeight(b), CVPixelBufferGetBytesPerRowOfPlane(b, 0), CVPixelBufferGetIOSurface(b) ? "yes" : "no", f);
        if (CFDictionaryRef a = CVBufferCopyAttachments(b, kCVAttachmentMode_ShouldPropagate)) { CFShow(a); CFRelease(a); } }
      if (keep) { held.push_back(CVPixelBufferRetain(b)); if (held.size() > keep) { CVPixelBufferRelease(held.front()); held.erase(held.begin()); } }
      if (wantMd5) shown[pts.value] = md5(b);
    }
    pthread_mutex_unlock(&lock);
  }
  std::string md5(CVPixelBufferRef b)      // as planar 4:2:0, 10 bits in the lower ten of 16
  {
    const OSType t = CVPixelBufferGetPixelFormatType(b); const bool deep = t == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange || t == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange;
    if (!deep && t != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange && t != kCVPixelFormatType_420YpCbCr8BiPlanarFullRange) return "another-format";
    CVPixelBufferLockBaseAddress(b, kCVPixelBufferLock_ReadOnly); const size_t w = CVPixelBufferGetWidth(b), h = CVPixelBufferGetHeight(b), n = deep ? 2 : 1; flat.resize(w * h * 3 / 2 * n); uint8_t *o = flat.data();
    auto put = [&](const uint8_t *row, size_t x) { if (deep) { const uint16_t v = uint16_t(reinterpret_cast<const uint16_t *>(row)[x] >> 6); memcpy(o, &v, 2); o += 2; } else *o++ = row[x]; };
    for (int p = 0; p < 3; p++) { const uint8_t *base = static_cast<const uint8_t *>(CVPixelBufferGetBaseAddressOfPlane(b, p ? 1 : 0)); const size_t s = CVPixelBufferGetBytesPerRowOfPlane(b, p ? 1 : 0); for (size_t y = 0; y < (p ? h / 2 : h); y++) for (size_t x = 0; x < (p ? w / 2 : w); x++) put(base + y * s, p ? 2 * x + size_t(p - 1) : x); }
    CVPixelBufferUnlockBaseAddress(b, kCVPixelBufferLock_ReadOnly); unsigned char d[16]; CC_MD5(flat.data(), CC_LONG(flat.size()), d); char text[33]; for (int i = 0; i < 16; i++) snprintf(text + 2 * i, 3, "%02x", d[i]); return text;
  }
};
struct Piece { size_t from, to; int64_t pts; };
int main(int argc, char **argv)
{
  int kind = 0, count = 1; size_t skip = 0, back = 0; bool avc = false; double fps = 0; long most = -1; bool sync = false; const char *md5s = nullptr; std::vector<const char *> files;
  for (int i = 1; i < argc; i++) { const std::string a = argv[i]; const bool more = i + 1 < argc; if (a == "-4") avc = true; else if (a == "-w") lockstep = true; else if (a == "-g" && more) keep = size_t(atol(argv[++i])); else if (a == "-k" && more) skip = size_t(atol(argv[++i])); else if (a == "-r" && more) back = size_t(atol(argv[++i])); else if (a == "-h") kind = 1; else if (a == "-s") kind = 2; else if (a == "-d") describeFirst = true; else if (a == "-y") sync = true; else if (a == "-f" && more) fps = atof(argv[++i]); else if (a == "-n" && more) most = atol(argv[++i]); else if (a == "-p" && more) md5s = argv[++i]; else if (a == "-c" && more) count = atoi(argv[++i]); else files.push_back(argv[i]); }
  if (files.empty() || count < 1 || count > 8) { fprintf(stderr, "vtcheck [-4] [-h|-s] [-f FPS] [-n PICTURES] [-p FILE.md5] [-c COUNT] [-d] [-y] STREAM...\n"); return 2; }
#ifdef T30VT_INSIDE
  CFMutableDictionaryRef how = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);      // as the bundle's Info.plist says it
  if (getenv("T30VT_RATING")) { const int32_t v = atoi(getenv("T30VT_RATING")); CFNumberRef n = CFNumberCreate(nullptr, kCFNumberSInt32Type, &v); CFDictionarySetValue(how, CFSTR("VTRating"), n); CFDictionarySetValue(how, CFSTR("VTIsHardwareAccelerated"), kCFBooleanTrue); CFRelease(n); }
  if (kind != 2) if (const OSStatus e = VTRegisterVideoDecoderWithInfo(T30VT_INSIDE, how, counted)) { printf("registering: %d\n", int(e)); return 1; }
#endif
  if (lockstep) pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  wantMd5 = md5s; FILE *fm = md5s ? fopen(md5s, "w") : nullptr; int wrong = 0;
  for (const char *name : files) {
    const char *base = strrchr(name, '/'); base = base ? base + 1 : name; std::vector<uint8_t> d; static uint8_t part[1 << 20]; size_t n; FILE *f = fopen(name, "rb"); if (!f) { perror(name); wrong++; continue; } while ((n = fread(part, 1, sizeof part, f))) d.insert(d.end(), part, part + n); fclose(f);
    // parameter sets up to the first picture, and each picture's place in the order of display
    auto pics = std::make_unique<t30hevc::Pictures>(); pics->clear(); auto pic = std::make_unique<t30hevc::Picture>(); std::vector<std::pair<const uint8_t *, size_t>> sets; std::vector<Piece> pieces; int64_t sequence = 0, order = 0; bool begun = false;
    auto nal = [&](size_t &p, size_t to, size_t &a, size_t &e) { while (p + 3 <= to && (d[p] || d[p + 1] || d[p + 2] != 1)) p++; if (p + 3 > to) return false; a = p + 3; p = a; while (p + 3 <= to && (d[p] || d[p + 1] || d[p + 2] != 1)) p++; if (p + 3 > to) p = to; e = p; while (e > a && !d[e - 1]) e--; return true; };
    // kind of parameter set, or -1: HEVC VPS SPS PPS, H.264 SPS PPS
    const auto setKind = [&](uint8_t first) { if (avc) { const int t = first & 31; return t == 7 || t == 8 ? t - 7 : -1; } const int t = first >> 1 & 63; return t >= 32 && t <= 34 ? t - 32 : -1; };
    const auto isSlice = [&](uint8_t first) { return avc ? (first & 31) >= 1 && (first & 31) <= 5 : (first >> 1 & 63) < 32; };
    auto pics4 = std::make_unique<t30h264::Headers>(); pics4->clear(); auto pic4 = std::make_unique<t30h264::Picture>(); size_t unitsSeen = 0;
    for (const auto &u : avc ? h264Units(d.data(), d.size()) : hevcUnits(d.data(), d.size())) {
      bool have = false, fresh = false; int32_t poc = 0;
      for (size_t p = u.first, a, e; nal(p, u.second, a, e);) {
        if (e - a < 2) continue;
        if (!begun && setKind(d[a]) >= 0) { bool twice = false; for (auto &s : sets) if (s.second == e - a && !memcmp(s.first, &d[a], e - a)) twice = true; if (!twice) sets.push_back({ &d[a], e - a }); }
        if (avc) {
          if (pics4->feed(&d[a], uint32_t(e - a), *pic4) == t30h264::kOk) {
            if (!pic4->secondField) fresh = pic4->newSequence;
            have = true; poc = pic4->h.field() && !pic4->secondField ? pic4->poc[pic4->h.structure == t30h264::kBottom] : std::min(pic4->poc[0], pic4->poc[1]); if (pic4->h.resets()) { fresh = true; poc = 0; }
            pics4->release(pic4->slot);
          }
        } else if (pics->take(&d[a], uint32_t(e - a), *pic) == t30hevc::kOk) { have = true; fresh = pic->fresh; poc = pic->poc; }
        if (isSlice(d[a])) begun = true;
      }
      if (have) { if (!avc) pics->release(pic->slot); if (fresh) sequence++; order = sequence * 1000000 + poc; } else order++;
      if (unitsSeen++ < skip) continue;
      pieces.push_back({ u.first, u.second, order }); if (most >= 0 && pieces.size() >= size_t(most)) break;
    }
    if (back && back < pieces.size()) { std::vector<Piece> twice(pieces.begin(), pieces.begin() + long(back)); for (Piece q : pieces) { q.pts += 1000000000; twice.push_back(q); } pieces.swap(twice); }
    std::vector<const uint8_t *> sp; std::vector<size_t> sn; for (auto &s : sets) { sp.push_back(s.first); sn.push_back(s.second); }
    CMVideoFormatDescriptionRef fd = nullptr; OSStatus e = sets.size() < 2 ? -1 : avc ? CMVideoFormatDescriptionCreateFromH264ParameterSets(nullptr, sp.size(), sp.data(), sn.data(), 4, &fd) : CMVideoFormatDescriptionCreateFromHEVCParameterSets(nullptr, sp.size(), sp.data(), sn.data(), 4, nullptr, &fd);
    if (e) { printf("%s: no format description: %d\n", base, int(e)); wrong++; continue; }
#ifdef T30VT_INSIDE
    if (T30VT_INSIDE != 'hvc1' && T30VT_INSIDE != 'avc1' && kind != 2) { CMVideoFormatDescriptionRef g = nullptr; const CMVideoDimensions q = CMVideoFormatDescriptionGetDimensions(fd); e = CMVideoFormatDescriptionCreate(nullptr, T30VT_INSIDE, q.width, q.height, CMFormatDescriptionGetExtensions(fd), &g); CFRelease(fd); fd = g; if (e) { printf("%s: format %d\n", base, int(e)); wrong++; continue; } }
#endif
    CFMutableDictionaryRef spec = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (kind == 1) CFDictionarySetValue(spec, kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder, kCFBooleanTrue); if (kind == 2) CFDictionarySetValue(spec, kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder, kCFBooleanFalse);
    std::vector<std::unique_ptr<Run>> runs; std::vector<VTDecompressionSessionRef> ses; std::string who; const double t0 = now(); rusage r0; getrusage(RUSAGE_SELF, &r0);
    for (int i = 0; i < count && !e; i++) { runs.push_back(std::make_unique<Run>()); VTDecompressionOutputCallbackRecord cb = { Run::got, runs.back().get() }; VTDecompressionSessionRef s = nullptr; e = VTDecompressionSessionCreate(nullptr, fd, spec, nullptr, &cb, &s); if (e) break; ses.push_back(s);
      CFTypeRef v = nullptr; VTSessionCopyProperty(s, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder, nullptr, &v); who += v && CFBooleanGetValue(CFBooleanRef(v)) ? " hardware" : " software"; if (v) CFRelease(v); if (fps) VTSessionSetProperty(s, kVTDecompressionPropertyKey_RealTime, kCFBooleanTrue); }
    CFRelease(spec); if (e) { printf("%s: no decoder: %d\n", base, int(e)); wrong++; } const double t1 = now(); std::vector<uint8_t> u; size_t k = 0;
    bool changed[3] = {};      // a set of this kind came later with other content: from then on none is left out, going back to the first one is a change too (DBLK_B_SONY_3)
    size_t turn = 0; if (!e) for (const Piece &p : pieces) {
      const bool jump = back && turn++ == back;
      u.clear(); for (size_t q = p.from, a, z; nal(q, p.to, a, z);) { if (z - a < 2) continue; const int t = setKind(d[a]); bool known = false; if (t >= 0 && !changed[t]) for (auto &s : sets) if (s.second == z - a && !memcmp(s.first, &d[a], z - a)) known = true; if (known) continue; if (t >= 0) changed[t] = true; const size_t l = z - a; for (int i = 3; i >= 0; i--) u.push_back(uint8_t(l >> 8 * i)); u.insert(u.end(), d.begin() + long(a), d.begin() + long(z)); }
      if (u.empty()) continue;
      if (fps) { const double due = t1 + double(k) / fps, w = due - now(); if (w > 0) usleep(useconds_t(w * 1e6)); } k++;
      for (VTDecompressionSessionRef s : ses) {
        CMBlockBufferRef b = nullptr; CMSampleBufferRef sb = nullptr; CMBlockBufferCreateWithMemoryBlock(nullptr, nullptr, u.size(), nullptr, nullptr, 0, u.size(), kCMBlockBufferAssureMemoryNowFlag, &b); CMBlockBufferReplaceDataBytes(u.data(), b, 0, u.size());
        const size_t size = u.size(); CMSampleTimingInfo ti = { kCMTimeInvalid, CMTimeMake(p.pts, 30), kCMTimeInvalid }; CMSampleBufferCreateReady(nullptr, b, fd, 1, 1, &ti, 1, &size, &sb);
        if (jump) CMSetAttachment(sb, kCMSampleBufferAttachmentKey_ResetDecoderBeforeDecoding, kCFBooleanTrue, kCMAttachmentMode_ShouldPropagate);      // as a player does after a seek
        VTDecodeInfoFlags info = 0; const OSStatus r = VTDecompressionSessionDecodeFrame(s, sb, sync ? 0 : kVTDecodeFrame_EnableAsynchronousDecompression, nullptr, &info); if (lockstep) VTDecompressionSessionWaitForAsynchronousFrames(s); if (r && e != r) { printf("%s: decode call: %d\n", base, int(r)); e = r; }
        CFRelease(sb); CFRelease(b); }
    }
    for (VTDecompressionSessionRef s : ses) { VTDecompressionSessionFinishDelayedFrames(s); VTDecompressionSessionWaitForAsynchronousFrames(s); VTDecompressionSessionInvalidate(s); CFRelease(s); }
    const double t2 = now(); rusage r1; getrusage(RUSAGE_SELF, &r1); if (fd) CFRelease(fd);
    for (size_t i = 0; i < runs.size(); i++) { Run &r = *runs[i]; printf("%s:%s, %u pictures, %u left out, %u errors (last %d), %.2f s, %.1f a second, first after %.0f ms\n", base, who.c_str(), r.pictures, r.dropped, r.errors, int(r.last), t2 - t1, r.pictures / (t2 - t1), (r.first - t0) * 1e3); wrong += r.errors != 0; if (fm) for (auto &s : r.shown) fprintf(fm, "%s %s\n", base, s.second.c_str()); }
#ifdef T30VT_INSIDE
    printf("  our plug-in was created %d times\n", ours); ours = 0;
#endif
    fflush(stdout);
  }
  if (fm) fclose(fm); return wrong ? 1 : 0;
}
