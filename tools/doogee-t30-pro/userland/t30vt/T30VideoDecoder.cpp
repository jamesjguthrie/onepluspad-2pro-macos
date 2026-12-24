// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30VideoDecoder   a VideoToolbox decoder plug-in: HEVC (Main, Main 10) and H.264 (Baseline to High 10, 4:2:0) on the MT6789's hardware decoder,
// through the driver T30Vdec.
// VideoToolbox finds the bundle in /Library/Video/Plug-Ins and loads it into VTDecoderXPCService (Info.plist: rated above the software decoder).
// A session: the parameter sets are read here first (T30Hevc.h, T30H264.h, the parsers the driver uses). What the hardware cannot do, or no memory or no driver, is
// refused at the start, so that VideoToolbox takes its software decoder. Each sample becomes one access unit for the driver; the picture is brought into
// rows (detile.h) on a queue of its own while the next one is being decoded, then given to VideoToolbox. Pictures leave in decoding order, as they come in.
#include "VTPlugInABI.h"
#include "detile.h"
#include "../../drivers/T30HevcHw.h"
#include "../../drivers/T30H264Hw.h"
#include "../../drivers/T30VdecABI.h"
#include <IOKit/IOKitLib.h>
#include <dispatch/dispatch.h>
#include <os/log.h>
#include <atomic>
#include <memory>
#include <vector>

namespace {
os_log_t logger() { static os_log_t l = os_log_create("org.t30.videodecoder", "decoder"); return l; }
#define NOTE(...) os_log(logger(), "T30VT: " __VA_ARGS__)
constexpr uint32_t kInFlight = 2;      // pictures being brought into rows while the decoder goes on: that many slots more than the stream asks for
constexpr uint32_t kRestarts = 2;      // so often a session may open the driver again when it has given up

struct Format {      // what the parameter sets of a stream say
  bool good = false; T30VdecCodec codec = kT30VdecHevc; bool grey = false; uint32_t width = 0, height = 0, cropLeft = 0, cropRight = 0, cropTop = 0, cropBottom = 0, bitDepth = 0, dpbSize = 0; bool fullRange = false; uint64_t memory = 0;
  uint32_t shownWidth() const { return width - cropLeft - cropRight; } uint32_t shownHeight() const { return height - cropTop - cropBottom; }
  bool same(const Format &o) const { return codec == o.codec && grey == o.grey && width == o.width && height == o.height && cropLeft == o.cropLeft && cropRight == o.cropRight && cropTop == o.cropTop && cropBottom == o.cropBottom && bitDepth == o.bitDepth && fullRange == o.fullRange; }
};
struct NoIo { uint32_t read(uint32_t) { return 0; } void write(uint32_t, uint32_t) {} void delay(uint32_t) {} };

constexpr uint64_t up(uint64_t v) { return (v + 4095) & ~uint64_t(4095); }
void add(std::vector<uint8_t> &v, const uint8_t *p, size_t n) { static const uint8_t code[4] = { 0, 0, 0, 1 }; v.insert(v.end(), code, code + 4); v.insert(v.end(), p, p + n); }

bool readH264(CMFormatDescriptionRef f, size_t count, int bytes, std::vector<uint8_t> &sets, int &lengthBytes, Format &out)
{
  if (!count || count > 256 || (bytes != 1 && bytes != 2 && bytes != 4)) return false;
  lengthBytes = bytes; auto h = std::make_unique<t30h264::Headers>(); auto none = std::make_unique<t30h264::Picture>(); h->clear(); uint32_t good = 0;
  for (size_t i = 0; i < count; i++) {
    const uint8_t *p = nullptr; size_t n = 0;
    if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(f, i, &p, &n, nullptr, nullptr) != noErr || !p || n < 2 || n > 65536) return false;
    add(sets, p, n); if (const uint32_t type = p[0] & 31; type == 7 || type == 8) h->feed(p, uint32_t(n), *none);
  }
  for (const t30h264::Pps &p : h->pps) {      // as with HEVC below
    if (!p.valid) continue;
    const t30h264::Sps &s = h->sps[p.sps]; if (!s.valid || !t30h264::Decoder<NoIo>::can(s, p)) return false;
    Format x; x.good = true; x.codec = kT30VdecH264; x.grey = !s.chromaFormat; x.width = s.width(); x.height = s.height(); x.cropLeft = s.cropLeft; x.cropRight = s.cropRight; x.cropTop = s.cropTop; x.cropBottom = s.cropBottom;
    x.bitDepth = s.bitDepthY; x.dpbSize = (s.refFrames ? s.refFrames : 1u) + 1; x.fullRange = s.fullRange;
    if (good++ && !x.same(out)) return false;
    const t30h264::Layout y(s); const uint32_t slots = x.dpbSize + kInFlight > t30h264::kSlots ? uint32_t(t30h264::kSlots) : x.dpbSize + kInFlight;
    x.memory = ((up(y.chromaAt + y.chromaBytes) + up(y.motionBytes)) * slots + t30h264::kWorkBytes + 0x3000) * 16 / 15;      // T30VdecStream.h: a sixteenth is for the stream,
    if (const uint64_t least = uint64_t(x.width) * x.height * 8; x.memory < least) x.memory = least;                          // and that has to do for a picture of a third of its size
    if (x.memory < out.memory) x.memory = out.memory;
    if (x.dpbSize < out.dpbSize) x.dpbSize = out.dpbSize;
    out = x;
  }
  return good != 0;
}

// The parameter sets of a format description, as Annex B, and what they say. False: not something for this decoder.
bool readSets(CMFormatDescriptionRef f, std::vector<uint8_t> &sets, int &lengthBytes, Format &out)
{
  size_t count = 0; int bytes = 0; sets.clear(); out = {};
  if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(f, 0, nullptr, nullptr, &count, &bytes) == noErr) return readH264(f, count, bytes, sets, lengthBytes, out);
  count = 0; bytes = 0;
  if (CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(f, 0, nullptr, nullptr, &count, &bytes) != noErr || !count || count > 256) return false;
  if (bytes != 1 && bytes != 2 && bytes != 4) return false;
  lengthBytes = bytes;
  auto h = std::make_unique<t30hevc::Headers>(); h->clear(); uint32_t good = 0;
  for (size_t i = 0; i < count; i++) {
    const uint8_t *p = nullptr; size_t n = 0;
    if (CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(f, i, &p, &n, nullptr, nullptr) != noErr || !p || n < 3 || n > 65536) return false;
    add(sets, p, n); const uint32_t type = p[0] >> 1 & 63; if (type == 33) h->readSps(p, uint32_t(n)); else if (type == 34) h->readPps(p, uint32_t(n));
  }
  for (const t30hevc::Pps &p : h->pps) {      // every picture parameter set must be fine, and all sequence parameter sets they name alike
    if (!p.valid) continue;
    const t30hevc::Sps &s = h->sps[p.sps]; if (!s.valid || !t30hevc::Decoder<NoIo>::can(s, p)) return false;
    Format x; x.good = true; x.width = s.width; x.height = s.height; x.cropLeft = s.cropLeft; x.cropRight = s.cropRight; x.cropTop = s.cropTop; x.cropBottom = s.cropBottom; x.bitDepth = s.bitDepthY; x.dpbSize = s.dpbSize; x.fullRange = s.fullRange;
    if (good++ && !x.same(out)) return false;
    const t30hevc::Layout y(s);
    const uint32_t slots = s.dpbSize + kInFlight > t30hevc::kSlots ? uint32_t(t30hevc::kSlots) : s.dpbSize + kInFlight;
    x.memory = ((up(y.lumaBytes) + up(y.chromaBytes) + up(y.motionBytes)) * slots + 0x3000) * 16 / 15;      // T30VdecStream.h: a sixteenth is for the stream
    if (x.memory < out.memory) x.memory = out.memory;
    out = x;
  }
  return good != 0;
}

struct Session {
  VTVideoDecoderSession vt = nullptr; io_connect_t port = 0; const uint8_t *memory = nullptr; mach_vm_size_t memoryBytes = 0; uint32_t unitBytes = 0;
  std::vector<uint8_t> sets, unit; int lengthBytes = 4; Format format; CMFormatDescriptionRef described = nullptr;
  dispatch_queue_t queue = nullptr; dispatch_semaphore_t room = nullptr; std::atomic<uint32_t> free{ 0 };      // free: slots done with, given back before the next picture
  uint64_t pictures = 0, micro = 0, slow = 0, dropped = 0, bad = 0; uint32_t restarts = 0;
  // H.264: the parameter sets go in front of the first sample (`tell`). Where decoding begins at an I picture that is no IDR, the pictures after it that are
  // shown before it refer to what was not decoded: they are left out (`begin`: still to come; `early`: its order, while such pictures are possible).
  bool tell = true, begin = true, early = false; int32_t firstOrder = 0;

  ~Session() { end(); if (queue) dispatch_release(queue); if (room) dispatch_release(room); if (described) CFRelease(described); }
  void drain() { if (queue) dispatch_sync_f(queue, nullptr, [](void *) {}); }
  void again() { tell = begin = true; early = false; }      // the driver has forgotten everything
  void close() { drain(); if (port) IOServiceClose(port); port = 0; memory = nullptr; free = 0; }
  bool revive()      // the driver has given up: this connection stays dead, a new one may work
  {
    if (restarts++ >= kRestarts) return false;
    close(); again(); if (open()) { NOTE("the decoder got stuck, opened again"); return true; }
    close(); return false;
  }
  void end()
  {
    drain();
    if (port) { NOTE("end: %llu pictures, %llu us each on average, slowest %llu us, %llu left out, %llu bad", pictures, pictures ? micro / pictures : 0, slow, dropped, bad); IOServiceClose(port); }
    port = 0; memory = nullptr;
  }
  void giveBack() { uint32_t f = free.exchange(0); for (uint32_t i = 0; f; i++, f >>= 1) if (f & 1) { const uint64_t v = i; IOConnectCallScalarMethod(port, kT30VdecRelease, &v, 1, nullptr, nullptr); } }

  bool open()
  {
    const io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("T30Vdec")); if (!s) { NOTE("no driver"); return false; }
    uint64_t megabytes = (format.memory + 0xfffff) >> 20; if (megabytes < 16) megabytes = 16;
    const kern_return_t r = IOServiceOpen(s, mach_task_self(), uint32_t(megabytes) | uint32_t(format.codec) << 16, &port); IOObjectRelease(s);
    if (r) { NOTE("the driver does not open (%llu MB): %#x", megabytes, r); port = 0; return false; }
    T30VdecAbiInfo info{}; size_t n = sizeof(info); mach_vm_address_t at = 0;
    if (IOConnectCallStructMethod(port, kT30VdecInfo, nullptr, 0, &info, &n) || info.version != kT30VdecAbiVersion) { NOTE("another version of the driver: %u", info.version); return false; }
    if (const kern_return_t e = IOConnectMapMemory64(port, kT30VdecMemoryCached, mach_task_self(), &at, &memoryBytes, kIOMapAnywhere | kIOMapReadOnly)) { NOTE("no view of the pictures: %#x", e); return false; }
    memory = reinterpret_cast<const uint8_t *>(at); unitBytes = info.unitBytes; return true;
  }

  bool attributes()      // what the pictures will be: two planes, video or full range as the stream says
  {
    const int32_t kind = format.bitDepth > 8 ? (format.fullRange ? kCVPixelFormatType_420YpCbCr10BiPlanarFullRange : kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange)
                                             : (format.fullRange ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
    const int32_t v[4] = { kind, int32_t(format.shownWidth()), int32_t(format.shownHeight()), 64 }; CFNumberRef n[4]; for (int i = 0; i < 4; i++) n[i] = CFNumberCreate(nullptr, kCFNumberSInt32Type, &v[i]);
    CFDictionaryRef none = CFDictionaryCreate(nullptr, nullptr, nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const void *k[5] = { kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferWidthKey, kCVPixelBufferHeightKey, kCVPixelBufferBytesPerRowAlignmentKey, kCVPixelBufferIOSurfacePropertiesKey }, *x[5] = { n[0], n[1], n[2], n[3], none };
    CFDictionaryRef d = CFDictionaryCreate(nullptr, k, x, 5, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const OSStatus e = VTDecoderSessionSetPixelBufferAttributes(vt, d); CFRelease(d); CFRelease(none); for (CFNumberRef i : n) CFRelease(i);
    if (e) NOTE("VideoToolbox does not take the picture format: %d", int(e));
    return !e;
  }

  // The NAL units of a sample (each behind its length) as an access unit; the parameter sets come first when a decoder may start here. `type`: the first slice's.
  bool build(CMSampleBufferRef sample, uint32_t &type)
  {
    CMBlockBufferRef b = CMSampleBufferGetDataBuffer(sample), whole = nullptr; if (!b) return false;
    if (!CMBlockBufferIsRangeContiguous(b, 0, 0)) { if (CMBlockBufferCreateContiguous(nullptr, b, nullptr, nullptr, 0, 0, 0, &whole)) return false; b = whole; }
    size_t have = 0, total = 0; char *raw = nullptr; bool good = !CMBlockBufferGetDataPointer(b, 0, &have, &total, &raw) && raw && have == total;
    const uint8_t *d = reinterpret_cast<const uint8_t *>(raw); unit.clear(); type = 64;
    const bool avc = format.codec == kT30VdecH264; if (avc && tell) unit = sets;
    for (size_t p = 0, w = size_t(lengthBytes); good && p < total;) {
      if (total - p < w) { good = false; break; }
      size_t n = 0; for (size_t i = 0; i < w; i++) n = n << 8 | d[p + i];
      p += w; if (n > total - p) { good = false; break; }
      if (n < 2) { p += n; continue; }
      if (avc) { const uint32_t t = d[p] & 31; if (type == 64 && t >= 1 && t <= 5) type = t; }
      else if (const uint32_t t = d[p] >> 1 & 63; type == 64 && t < 32) { type = t; if (t >= 16 && t <= 23) unit.insert(unit.begin(), sets.begin(), sets.end()); }      // in front of what the sample itself brings
      add(unit, d + p, n); p += n;
    }
    if (whole) CFRelease(whole);
    return good && type < 64;
  }

  struct Job { Session *s; VTVideoDecoderFrame frame; T30VdecAbiPicture p; VTDecodeInfoFlags info; bool show; };
  static void rows(void *v)
  {
    std::unique_ptr<Job> j(static_cast<Job *>(v)); Session &s = *j->s; const T30VdecAbiPicture &p = j->p; CVPixelBufferRef out = nullptr; OSStatus e = noErr;
    if (j->show) {
      CVPixelBufferPoolRef pool = VTDecoderSessionGetPixelBufferPool(s.vt); e = pool ? CVPixelBufferPoolCreatePixelBuffer(nullptr, pool, &out) : kVTAllocationFailedErr;
      const bool deep = p.bitDepth > 8; const uint32_t w = p.width - p.cropLeft - p.cropRight, h = p.height - p.cropTop - p.cropBottom;
      if (!e && (CVPixelBufferGetPlaneCount(out) != 2 || CVPixelBufferGetWidth(out) != w || CVPixelBufferGetHeight(out) != h || CVPixelBufferGetBytesPerRowOfPlane(out, 0) < size_t(w) * (deep ? 2 : 1))) e = kVTPixelTransferNotSupportedErr;
      if (!e) e = CVPixelBufferLockBaseAddress(out, 0);
      if (!e) {
        const bool across = s.format.codec == kT30VdecH264; uint8_t *colour = static_cast<uint8_t *>(CVPixelBufferGetBaseAddressOfPlane(out, 1)); const size_t stride = CVPixelBufferGetBytesPerRowOfPlane(out, 1);
        detile({ s.memory + p.lumaAt, p.storedWidth, 32, deep, across }, { p.cropLeft, p.cropTop, w, h }, static_cast<uint8_t *>(CVPixelBufferGetBaseAddressOfPlane(out, 0)), CVPixelBufferGetBytesPerRowOfPlane(out, 0));
        if (!s.format.grey) detile({ s.memory + p.chromaAt, p.storedWidth, 16, deep, across }, { p.cropLeft, p.cropTop / 2, w, h / 2 }, colour, stride);
        else for (uint32_t y = 0; y < h / 2; y++, colour += stride) { static const uint32_t none = 0x80008000; if (deep) memset_pattern4(colour, &none, size_t(w) * 2); else memset(colour, 0x80, w); }      // no colour: the decoder leaves something else there
        CVPixelBufferUnlockBaseAddress(out, 0);
      } else { if (out) CVPixelBufferRelease(out); out = nullptr; NOTE("no picture buffer: %d", int(e)); }
    }
    s.free.fetch_or(1u << p.slot);
    VTDecoderSessionEmitDecodedFrame(s.vt, j->frame, e, j->info | (out ? 0 : kVTDecodeInfo_FrameDropped), out); if (out) CVPixelBufferRelease(out);
    dispatch_semaphore_signal(s.room);
  }

  OSStatus emit(VTVideoDecoderFrame frame, OSStatus e, VTDecodeInfoFlags info) { drain(); VTDecoderSessionEmitDecodedFrame(vt, frame, e, info | (e ? 0 : kVTDecodeInfo_FrameDropped), nullptr); return noErr; }      // in order

  OSStatus decode(VTVideoDecoderFrame frame, CMSampleBufferRef sample, VTDecodeFrameFlags flags, VTDecodeInfoFlags *infoOut)
  {
    const bool later = flags & kVTDecodeFrame_EnableAsynchronousDecompression; const VTDecodeInfoFlags info = later ? kVTDecodeInfo_Asynchronous : 0; if (infoOut) *infoOut = info;
    if (!port) return emit(frame, kVTInvalidSessionErr, info);
    CMFormatDescriptionRef f = CMSampleBufferGetFormatDescription(sample);
    if (f && f != described && !CMFormatDescriptionEqual(f, described)) {      // new parameter sets, the same kind of picture (accepts())
      Format x; std::vector<uint8_t> n; int w = 0; if (!readSets(f, n, w, x) || !x.same(format)) return emit(frame, kVTFormatDescriptionChangeNotSupportedErr, info);
      sets.swap(n); lengthBytes = w; tell = true; CFRetain(f); CFRelease(described); described = f;
    }
    if (CFTypeRef r = CMGetAttachment(sample, kCMSampleBufferAttachmentKey_ResetDecoderBeforeDecoding, nullptr); r && CFGetTypeID(r) == CFBooleanGetTypeID() && CFBooleanGetValue(CFBooleanRef(r))) { drain(); giveBack(); IOConnectCallScalarMethod(port, kT30VdecFlush, nullptr, 0, nullptr, nullptr); again(); }
    uint32_t type = 64; if (!build(sample, type)) { bad++; NOTE("a sample that is no picture"); return emit(frame, kVTVideoDecoderBadDataErr, info); }
    T30VdecAbiPicture p{}; kern_return_t r = 0;
    for (int turn = 0; turn < 3; turn++) {
      giveBack(); size_t n = sizeof(p); p = {}; r = IOConnectCallStructMethod(port, kT30VdecDecode, unit.data(), unit.size(), &p, &n);
      if (r) break;
      if (p.status == kT30VdecOff) { if (!revive()) break; if (!build(sample, type)) break; }      // from here on until the next picture to start with, all are left out
      else if (p.status == kT30VdecBusy) drain();      // no slot free: all pictures on their way first
      else break;
    }
    if (!port) return emit(frame, kVTInvalidSessionErr, info);
    if (r) { bad++; NOTE("decode: %#x", r); return emit(frame, kVTVideoDecoderMalfunctionErr, info); }
    const bool leading = type == 8 || type == 9;      // RASL behind a random access point where decoding started, or after a jump: not decodable by design
    const bool avc = format.codec == kT30VdecH264;
    if (p.status == kT30VdecLeftOut || (!avc && leading && p.status == kT30VdecRefused && p.parse == t30hevc::kNoReference)) { dropped++; return emit(frame, noErr, info); }
    if (avc && p.status == kT30VdecNothing) { tell = false; return emit(frame, noErr, info); }      // the first field of a frame alone: the picture comes with the second
    if (avc && early && p.status == kT30VdecRefused && p.parse == t30h264::kNoReference) { dropped++; return emit(frame, noErr, info); }
    if (p.status != kT30VdecPicture) {
      if (bad++ < 20) NOTE("no picture: status %u, parse %u, start %u, NAL type %u, %zu bytes", p.status, p.parse, p.start, type, unit.size());
      return emit(frame, p.status == kT30VdecRefused || p.status == kT30VdecTwoPictures || p.status == kT30VdecTooLarge ? kVTVideoDecoderBadDataErr : kVTVideoDecoderMalfunctionErr, info);
    }
    pictures++; micro += p.microseconds; if (p.microseconds > slow) slow = p.microseconds; if (p.errors[0] || p.errors[1]) { if (bad++ < 20) NOTE("picture %llu: errors %#x %#x", pictures, p.errors[0], p.errors[1]); }
    Format now = format; now.width = p.width; now.height = p.height; now.cropLeft = p.cropLeft; now.cropRight = p.cropRight; now.cropTop = p.cropTop; now.cropBottom = p.cropBottom; now.bitDepth = p.bitDepth;
    if (!now.same(format)) { free.fetch_or(1u << p.slot); return emit(frame, kVTFormatDescriptionChangeNotSupportedErr, info); }      // parameter sets inside a sample changed the picture
    if (avc) {
      tell = false;
      if (begin) { begin = false; early = type != 5; firstOrder = p.poc; } else if (p.newSequence) early = false;
      if (early && p.poc < firstOrder) { free.fetch_or(1u << p.slot); dropped++; return emit(frame, noErr, info); }
    }
    if (uint64_t(p.lumaAt) + p.lumaBytes > memoryBytes || uint64_t(p.chromaAt) + p.chromaBytes > memoryBytes || p.slot > 31) return emit(frame, kVTVideoDecoderMalfunctionErr, info);
    dispatch_semaphore_wait(room, DISPATCH_TIME_FOREVER);
    Job *j = new Job{ this, frame, p, info, p.output && !(flags & kVTDecodeFrame_DoNotOutputFrame) };
    if (later) dispatch_async_f(queue, j, rows); else dispatch_sync_f(queue, j, rows);
    return noErr;
  }
};
struct Storage { Session *session; };
Session *&held(void *o) { return static_cast<Storage *>(CMBaseObjectGetDerivedStorage(static_cast<CMBaseObjectRef>(o)))->session; }

OSStatus invalidate(CMBaseObjectRef o) { if (Session *s = held(o)) s->end(); return noErr; }
void finalize(CMBaseObjectRef o) { delete held(o); held(o) = nullptr; }
CFStringRef describe(CMBaseObjectRef o) { return CFStringCreateWithFormat(nullptr, nullptr, CFSTR("<T30VideoDecoder %p>"), static_cast<void *>(o)); }

OSStatus property(CMBaseObjectRef, CFStringRef key, CFAllocatorRef, void *out)      // the one VideoToolbox asks a decoder for and passes on to programs
{
  if (!key || !out) return kVTParameterErr;
  if (!CFEqual(key, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder)) return kVTPropertyNotSupportedErr;
  *static_cast<CFTypeRef *>(out) = CFRetain(kCFBooleanTrue); return noErr;
}

OSStatus startSession(VTVideoDecoderRef o, VTVideoDecoderSession vt, CMVideoFormatDescriptionRef f)
{
  if (!vt || !f || held(o)) return kVTParameterErr;
  auto s = std::make_unique<Session>(); s->vt = vt; const CMVideoDimensions d = CMVideoFormatDescriptionGetDimensions(f);
  if (!readSets(f, s->sets, s->lengthBytes, s->format)) { NOTE("%dx%d: not for this decoder", d.width, d.height); return kVTVideoDecoderUnsupportedDataFormatErr; }
  if (!s->open()) return kVTVideoDecoderNotAvailableNowErr;      // s closes what is open
  s->queue = dispatch_queue_create("org.t30.videodecoder.rows", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0)); s->room = dispatch_semaphore_create(kInFlight);
  if (!s->attributes()) return kVTVideoDecoderNotAvailableNowErr;
  CFRetain(f); s->described = f;
  NOTE("start: %s, %ux%u, %u bits, %u pictures kept, %llu MB", s->format.codec == kT30VdecH264 ? "H.264" : "HEVC", s->format.shownWidth(), s->format.shownHeight(), s->format.bitDepth, s->format.dpbSize, uint64_t(s->memoryBytes) >> 20);
  held(o) = s.release(); return noErr;
}
OSStatus decodeFrame(VTVideoDecoderRef o, VTVideoDecoderFrame frame, CMSampleBufferRef sample, VTDecodeFrameFlags flags, VTDecodeInfoFlags *info) { Session *s = held(o); return s && sample ? s->decode(frame, sample, flags, info) : OSStatus(kVTParameterErr); }
OSStatus supported(VTVideoDecoderRef, CFDictionaryRef *out) { if (!out) return kVTParameterErr; 
  const void *k = kVTPropertyReadWriteStatusKey, *v = kVTPropertyReadWriteStatus_ReadOnly, *name = kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder;
  CFDictionaryRef one = CFDictionaryCreate(nullptr, &k, &v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks); const void *w = one;
  *out = CFDictionaryCreate(nullptr, &name, &w, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks); CFRelease(one); return *out ? OSStatus(noErr) : OSStatus(kVTAllocationFailedErr);
}
OSStatus setProperties(VTVideoDecoderRef, CFDictionaryRef) { return noErr; }      // hints only (real time, thread count): nothing to do
Boolean accepts(VTVideoDecoderRef o, CMVideoFormatDescriptionRef f)
{
  Session *s = held(o); if (!s || !f) return false;
  Format x; std::vector<uint8_t> n; int w = 0; return readSets(f, n, w, x) && x.same(s->format) && x.dpbSize <= s->format.dpbSize;
}
OSStatus finishDelayed(VTVideoDecoderRef o) { if (Session *s = held(o)) s->drain(); return noErr; }

const CMBaseClass kBase = { 1, sizeof(Storage), nullptr, invalidate, finalize, describe, property, nullptr, nullptr, nullptr };
const VTVideoDecoderClass kClass = { 1, startSession, decodeFrame, supported, setProperties, nullptr, accepts, finishDelayed, nullptr, nullptr, nullptr };
const VTVideoDecoderVTable kTable = { { nullptr, &kBase }, &kClass };
}

extern "C" __attribute__((visibility("default"))) OSStatus T30VideoDecoder_CreateInstance(FourCharCode codec, CFAllocatorRef allocator, VTVideoDecoderRef *out)
{
  if (!out) return kVTParameterErr;
  *out = nullptr; CMBaseObjectRef o = nullptr;
  const OSStatus e = CMDerivedObjectCreate(allocator, &kTable.base, VTVideoDecoderGetClassID(), &o);
  if (e || !o) return e ? e : OSStatus(kVTAllocationFailedErr);
  held(o) = nullptr; *out = reinterpret_cast<VTVideoDecoderRef>(o); (void)codec; return noErr;
}
