// SPDX-License-Identifier: MIT
// cabench [FRAMES=120] [PROFILE_OUT|-] [server]   Core Animation (CARenderer) draws a desktop-like scene into a 2560x1600 IOSurface through the system's Metal
// driver, in this process: a picture behind, widgets with round corners, a bar and a dock over a blur, a window with a shadow that moves each
// frame. Prints the CPU time of a frame on the calling thread (which is where the driver translates, but in WindowServer) and, with PROFILE_OUT,
// writes that thread's stacks (about 2 a millisecond; prof.py reads them). "server": the driver behaves as in WindowServer (calls translated
// on its encode thread, which is then the one measured). CABENCH_COUNT=1 counts the encoder calls of a frame and how the driver
// recorded its draws (all steps, or a kept draw again). Draws nothing on the screen.
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <signal.h>
#include <unistd.h>
#include <mach-o/dyld.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <algorithm>
#include <atomic>
#include <vector>
static const int W = 2560, H = 1600; static NSString *gBundle;
static double ms(uint64_t t) { static mach_timebase_info_data_t b; if (!b.denom) mach_timebase_info(&b); return double(t) * b.numer / b.denom / 1e6; }
static double cpu() { timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static CGImageRef picture(int w, int h, unsigned seed) CF_RETURNS_RETAINED;
static CGImageRef picture(int w, int h, unsigned seed)
{
  CGColorSpaceRef c = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  CGContextRef g = CGBitmapContextCreate(nullptr, w, h, 8, w * 4, c, uint32_t(kCGImageAlphaPremultipliedFirst) | uint32_t(kCGBitmapByteOrder32Little));
  uint32_t *p = static_cast<uint32_t *>(CGBitmapContextGetData(g));
  for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) p[y * w + x] = 0xff000000u | ((x * 255 / w) << 16) | ((y * 255 / h) << 8) | ((x * seed ^ y) & 255);
  CGImageRef i = CGBitmapContextCreateImage(g); CGContextRelease(g); CGColorSpaceRelease(c); return i;
}
static CALayer *box(CALayer *in, CGRect f, CGFloat radius, unsigned seed, bool clip)
{
  CALayer *l = [CALayer layer]; l.frame = f; l.cornerRadius = radius; l.cornerCurve = kCACornerCurveContinuous; l.masksToBounds = clip;
  if (seed) { CGImageRef i = picture(int(f.size.width), int(f.size.height), seed); l.contents = (__bridge_transfer id)i; }
  [in addSublayer:l]; return l;
}
static CALayer *blur(CALayer *in, CGRect f, CGFloat radius)
{
  Class backdrop = NSClassFromString(@"CABackdropLayer"), filter = NSClassFromString(@"CAFilter");
  CALayer *l = backdrop ? [[backdrop alloc] init] : [CALayer layer]; l.frame = f; l.cornerRadius = radius; l.masksToBounds = YES;
  if (backdrop && filter) {
    id b = [filter performSelector:@selector(filterWithType:) withObject:@"gaussianBlur"]; [b setValue:@30 forKey:@"inputRadius"];
    l.filters = @[b]; [l setValue:@0.25 forKey:@"scale"];
  }
  [in addSublayer:l]; CALayer *tint = box(l, CGRectMake(0, 0, f.size.width, f.size.height), 0, 0, false);
  CGColorRef c = CGColorCreateSRGB(1, 1, 1, 0.3); tint.backgroundColor = c; CGColorRelease(c); return l;
}
static thread_t named(const char *want)
{
  thread_act_array_t l; mach_msg_type_number_t n = 0; if (task_threads(mach_task_self(), &l, &n)) return 0;
  for (mach_msg_type_number_t i = 0; i < n; i++) { char b[64] = {}; pthread_t p = pthread_from_mach_thread_np(l[i]); if (p && !pthread_getname_np(p, b, sizeof(b)) && !strcmp(b, want)) return l[i]; }
  return 0;
}
static double threadCpu(thread_t t)
{
  thread_basic_info_data_t i; mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT; if (thread_info(t, THREAD_BASIC_INFO, thread_info_t(&i), &n)) return 0;
  return (i.user_time.seconds + i.system_time.seconds) * 1e3 + (i.user_time.microseconds + i.system_time.microseconds) / 1e3;
}
// the calls of a frame, by selector: every method of the encoder classes is wrapped by a block that counts and forwards (void methods of up to 8 words)
static std::atomic<uint64_t> gCalls[256]; static const char *gNames[256]; static int gNamed;
static void countCalls(id object)
{
  for (Class c = object_getClass(object); c && c != [NSObject class]; c = class_getSuperclass(c)) {
    unsigned n = 0; Method *m = class_copyMethodList(c, &n);
    for (unsigned i = 0; i < n && gNamed < 256; i++) {
      const char *name = sel_getName(method_getName(m[i])), *type = method_getTypeEncoding(m[i]);
      if (type[0] != 'v' || strchr(type, '{') || strchr(type, 'd') || strchr(type, 'f') || name[0] == '_' || name[0] == '.' || !strcmp(name, "dealloc")) continue;
      const int k = gNamed++; gNames[k] = name; const SEL sel = method_getName(m[i]); using F = void (*)(void *, SEL, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t); const F f = reinterpret_cast<F>(method_getImplementation(m[i]));
      method_setImplementation(m[i], imp_implementationWithBlock(^(void *self, uint64_t a, uint64_t b, uint64_t c1, uint64_t d, uint64_t e, uint64_t g, uint64_t h, uint64_t j, uint64_t l) { gCalls[k]++; f(self, sel, a, b, c1, d, e, g, h, j, l); }));
    }
    free(m);
  }
}
// how the driver recorded the draws so far, each count with its name (metal2vulkan's WorkCounts); none where the driver has no such call
struct DrawCount { const char *name; uint64_t value; };
static std::vector<DrawCount> drawCounts()
{
  void *h = dlopen(gBundle.UTF8String, RTLD_NOW | RTLD_NOLOAD); auto read = reinterpret_cast<size_t (*)(DrawCount *, size_t)>(h ? dlsym(h, "native_bridge_metal_draw_counts") : nullptr);
  std::vector<DrawCount> l(256); l.resize(read ? read(l.data(), l.size()) : 0); return l;
}
// the sampler
enum { kDepth = 64, kStack = 65536 };
static std::atomic<bool> gRun{false}, gOn{false}; static thread_t gThread; static std::vector<uint64_t> gOut; static double gStopped;
static void *sampler(void *)
{
  const uint64_t step = uint64_t(500000.0 / (ms(1000000) / 1e0)) ; (void)step;
  mach_timebase_info_data_t tb; mach_timebase_info(&tb); const uint64_t half = 500000ull * tb.denom / tb.numer;
  static uint8_t stack[kStack]; thread_time_constraint_policy_data_t p = {uint32_t(half), uint32_t(half / 8), uint32_t(half / 2), 1};
  thread_policy_set(mach_thread_self(), THREAD_TIME_CONSTRAINT_POLICY, thread_policy_t(&p), THREAD_TIME_CONSTRAINT_POLICY_COUNT);
  const uint8_t *top = static_cast<const uint8_t *>(pthread_get_stackaddr_np(pthread_from_mach_thread_np(gThread)));
  for (uint64_t next = mach_absolute_time(); gRun; next += half) {
    mach_wait_until(next); if (!gOn) { next = mach_absolute_time(); continue; }
    arm_thread_state64_t s; mach_msg_type_number_t n = ARM_THREAD_STATE64_COUNT; const uint64_t t0 = mach_absolute_time();
    if (thread_suspend(gThread)) break;
    const kern_return_t k = thread_get_state(gThread, ARM_THREAD_STATE64, thread_state_t(&s), &n);
    uint64_t sp = 0; size_t have = 0;
    if (!k) { sp = uint64_t(arm_thread_state64_get_sp(s)); have = std::min<size_t>(kStack, size_t(uint64_t(top) - sp)); memcpy(stack, reinterpret_cast<void *>(sp), have); }
    thread_resume(gThread); gStopped += ms(mach_absolute_time() - t0);
    if (k) continue;
    constexpr uint64_t mask = 0x00007fffffffffffull; const size_t at = gOut.size(); gOut.push_back(0);
    gOut.push_back(uint64_t(arm_thread_state64_get_pc(s)) & mask); gOut.push_back(uint64_t(arm_thread_state64_get_lr(s)) & mask);
    for (uint64_t fp = uint64_t(arm_thread_state64_get_fp(s)); gOut.size() - at < kDepth && fp >= sp && fp + 16 <= sp + have && !(fp & 7);) {
      uint64_t f[2]; memcpy(f, stack + (fp - sp), 16); if (!f[1]) break;
      gOut.push_back(f[1] & mask); if ((f[0] & mask) <= fp) break;
      fp = f[0] & mask;
    }
    gOut[at] = gOut.size() - at - 1;
    const uint64_t now = mach_absolute_time(); if (now > next + half) next = now - half;
  }
  return nullptr;
}
static void crashed(int n) { void *p[40]; const int k = backtrace(p, 40); dprintf(2, "CABENCH: signal %d\n", n); backtrace_symbols_fd(p, k, 2); _exit(128 + n); }
// CABENCH_PAIR="A B": small layers jump about the whole screen and only what changed is drawn again, as WindowServer does. Every picture is drawn twice in this one
// process, into two targets from two equal layer trees, the first with the driver's switches as A says, the second as B, and compared pixel by pixel. A and B are
// four numbers each: rects,tight,few,early (T30Live.h; tight and limits as there). CABENCH_LAYERS (20), CABENCH_SEED (1), CABENCH_GLASS=0: without the two blurred bars.
struct Scene { CALayer *root; std::vector<CALayer *> jump; CARenderer *r; IOSurfaceRef surface; id<MTLTexture> target; };
static int pairs(id<MTLDevice> device, id<MTLCommandQueue> queue, int frames)
{
  int v[8] = {}; if (sscanf(getenv("CABENCH_PAIR"), "%d,%d,%d,%d %d,%d,%d,%d", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7) != 8) { printf("CABENCH: FAILED, CABENCH_PAIR\n"); return 1; }
  void *h = dlopen(gBundle.UTF8String, RTLD_NOW | RTLD_NOLOAD), *vk = dlopen([[gBundle stringByDeletingLastPathComponent] stringByAppendingPathComponent:@"libvulkan_panfrost.dylib"].UTF8String, RTLD_NOW | RTLD_NOLOAD);
  auto tight = reinterpret_cast<bool (*)(int32_t)>(h ? dlsym(h, "nmb_set_tight_draws") : nullptr); auto rects = reinterpret_cast<void (*)(int)>(vk ? dlsym(vk, "panvk_t30_set_tile_rects") : nullptr);
  auto limits = reinterpret_cast<void (*)(uint32_t, uint32_t)>(vk ? dlsym(vk, "panvk_t30_set_limits") : nullptr); auto count = reinterpret_cast<bool (*)(uint64_t *)>(h ? dlsym(h, "nmb_tight_draw_counts") : nullptr);
  auto text = reinterpret_cast<int (*)(char *, uint32_t)>(vk ? dlsym(vk, "panvk_t30_tile_text") : nullptr);
  if (!tight || !rects || !limits) { printf("CABENCH: this driver has no switches (tight %d, rects %d, limits %d): both ways are the same\n", tight != nullptr, rects != nullptr, limits != nullptr); }
  auto set = [&](const int *m) { if (rects) rects(m[0]); if (tight) tight(m[1]); if (limits) limits(uint32_t(m[2]), uint32_t(m[3])); };
  const int layers = getenv("CABENCH_LAYERS") ? std::clamp(atoi(getenv("CABENCH_LAYERS")), 1, 200) : 20; uint32_t dice = getenv("CABENCH_SEED") ? uint32_t(atoi(getenv("CABENCH_SEED"))) : 1; const bool glass = !getenv("CABENCH_GLASS") || atoi(getenv("CABENCH_GLASS"));
  auto roll = [&](uint32_t n) { dice = dice * 1664525u + 1013904223u; return (dice >> 8) % n; };
  Scene two[2]; [CATransaction begin]; [CATransaction setDisableActions:YES]; const uint32_t start = dice;
  for (Scene &s : two) {
    dice = start; s.surface = IOSurfaceCreate((__bridge CFDictionaryRef)@{(id)kIOSurfaceWidth: @(W), (id)kIOSurfaceHeight: @(H), (id)kIOSurfaceBytesPerElement: @4, (id)kIOSurfaceBytesPerRow: @(W * 4), (id)kIOSurfacePixelFormat: @(uint32_t('BGRA'))});
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:W height:H mipmapped:NO]; d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead; d.storageMode = MTLStorageModeShared;
    s.target = [device newTextureWithDescriptor:d iosurface:s.surface plane:0]; s.r = [CARenderer rendererWithMTLTexture:s.target options:@{kCARendererMetalCommandQueue: queue}];
    s.root = [CALayer layer]; s.root.frame = CGRectMake(0, 0, W, H); s.root.geometryFlipped = YES; box(s.root, s.root.bounds, 0, 3, false); box(s.root, CGRectMake(300, 200, 1100, 700), 20, 11, true);
    if (glass) { CALayer *bar = blur(s.root, CGRectMake(0, 0, W, 60), 0); for (int i = 0; i < 6; i++) box(bar, CGRectMake(20 + i * 120, 12, 90, 36), 0, 17 + i, false); CALayer *dock = blur(s.root, CGRectMake(620, 1440, 1320, 144), 40); for (int i = 0; i < 13; i++) box(dock, CGRectMake(20 + i * 98, 24, 92, 92), 0, 31 + i, false); }
    for (int i = 0; i < layers; i++) {
      const int w = 40 + int(roll(260)), t = 30 + int(roll(200)); CALayer *l = box(s.root, CGRectMake(0, 0, w, t), i % 3 == 1 ? 14 : 0, 61 + i, i % 4 == 2);
      if (i % 2) l.opacity = 0.6f;
      if (i % 5 == 4) { l.shadowOpacity = 0.5; l.shadowRadius = 12; }
      s.jump.push_back(l);
    }
    s.r.layer = s.root; s.r.bounds = s.root.bounds;
  }
  [CATransaction commit]; [CATransaction flush];
  auto counts = [&](uint64_t *t) { memset(t, 0, 17 * 8); if (count) count(t); };
  uint64_t wrong = 0, off = 0; int bad = 0, most = 0, first = -1; uint64_t t0[17], t1[17], sum[2][17] = {}; const int warm = 20;
  for (int i = 0; i < frames + warm; i++) @autoreleasepool {
    // two of them a picture: often at opposite ends of the screen, sometimes by half a pixel, sometimes turned
    [CATransaction begin]; [CATransaction setDisableActions:YES];
    for (int k = 0; k < 2; k++) {
      const uint32_t which = roll(uint32_t(layers)); const CGPoint at = CGPointMake(int(roll(W)) + (roll(4) ? 0 : 0.5), int(roll(H)) + (roll(4) ? 0 : 0.5)); const CATransform3D turn = roll(6) ? CATransform3DIdentity : CATransform3DMakeRotation(roll(628) / 100.0, 0, 0, 1);
      for (Scene &s : two) { s.jump[which].position = at; s.jump[which].transform = turn; }
    }
    [CATransaction commit]; const double now = CACurrentMediaTime();
    for (int k = 0; k < 2; k++) {
      set(v + 4 * k); counts(t0); Scene &s = two[k];
      [s.r beginFrameAtTime:now timeStamp:nullptr]; [s.r addUpdateRect:i ? [s.r updateBounds] : s.r.bounds]; [s.r render]; [s.r endFrame];
      id<MTLCommandBuffer> b = [queue commandBuffer]; [b commit]; [b waitUntilCompleted]; counts(t1); for (int j = 0; j < 17; j++) sum[k][j] += t1[j] - t0[j];
    }
    for (Scene &s : two) IOSurfaceLock(s.surface, kIOSurfaceLockReadOnly, nullptr);
    const auto *p = static_cast<const uint8_t *>(IOSurfaceGetBaseAddress(two[0].surface)), *q = static_cast<const uint8_t *>(IOSurfaceGetBaseAddress(two[1].surface)); uint64_t here = 0; int far = 0, x0 = W, y0 = H, x1 = 0, y1 = 0;
    for (int y = 0; y < H; y++) if (memcmp(p + size_t(y) * W * 4, q + size_t(y) * W * 4, W * 4)) for (int x = 0; x < W; x++) {
      const uint8_t *a = p + (size_t(y) * W + x) * 4, *c = q + (size_t(y) * W + x) * 4; int f = 0; for (int j = 0; j < 4; j++) f = std::max(f, abs(a[j] - c[j]));
      if (f) { here++; if (f > 1) { off++; x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y); } far = std::max(far, f); }
    }
    for (Scene &s : two) IOSurfaceUnlock(s.surface, kIOSurfaceLockReadOnly, nullptr);
    if (here) { bad++; wrong += here; most = std::max(most, far); if (first < 0) first = i; if (bad <= 6 || (far > 1 && bad <= 40)) printf("  picture %d: %llu pixels differ, by at most %d%s\n", i, here, far, far > 1 ? [NSString stringWithFormat:@", by more than 1 in %d,%d-%d,%d", x0, y0, x1, y1].UTF8String : ""); }
  }
  printf("PAIR %s seed %s: %d pictures, %d differ (first %d), %llu pixels, by at most %d, %llu by more than 1 | A: %llu draws looked at, %llu tight, %llu tiles spared; B: %llu, %llu, %llu\n", getenv("CABENCH_PAIR"), getenv("CABENCH_SEED") ?: "1", frames + warm, bad, first, wrong, most, off,
         sum[0][0], sum[0][1], sum[0][2], sum[1][0], sum[1][1], sum[1][2]);
  for (int k = 0; k < 2; k++) if (sum[k][0]) printf("  %c: left alone: %llu not final, %llu memory, %llu form, %llu waiting, %llu unsure, %llu too large, %llu in passes given up; %llu changed of %llu compared, %llu not judged\n", 'A' + k,
         sum[k][4], sum[k][5], sum[k][6], sum[k][7], sum[k][8], sum[k][9], sum[k][13], sum[k][10] + sum[k][14], sum[k][15], sum[k][16]);
  if (text) { char line[1024] = {}; text(line, sizeof(line)); printf("  %s\n", line); }
  return bad ? 3 : 0;
}
int main(int argc, char **argv)
{
  setlinebuf(stdout); // a stack of its own: endless recursion leaves none
  static char spare[1 << 17]; stack_t own = {}; own.ss_sp = spare; own.ss_size = sizeof(spare); sigaltstack(&own, nullptr);
  struct sigaction on = {}; on.sa_handler = crashed; on.sa_flags = SA_ONSTACK; for (int n : {SIGSEGV, SIGBUS, SIGABRT, SIGTRAP, SIGILL}) sigaction(n, &on, nullptr);
  @autoreleasepool {
    const int frames = std::clamp(argc > 1 ? atoi(argv[1]) : 120, 10, 5000);
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    // CABENCH_BUNDLE=/path/T30MaliMetal.bundle: a test copy of the driver in place of the installed one
    const char *given = getenv("CABENCH_BUNDLE"); gBundle = [NSString stringWithFormat:@"%s/Contents/MacOS/T30MaliMetal", given ?: "/Library/GPUBundles/T30MaliMetal.bundle"];
    const bool server = argc > 3 && !strcmp(argv[3], "server");
    if (server) {
      void *h = dlopen(gBundle.UTF8String, RTLD_NOW); auto say = reinterpret_cast<void (*)(bool)>(h ? dlsym(h, "native_bridge_metal_set_render_server") : nullptr);
      if (!say) { printf("CABENCH: FAILED, the driver has no such switch (%s)\n", dlerror() ?: ""); return 1; }
      say(true);
    }
    id<MTLDevice> device = nil;
    if (given) {
      NSError *why = nil; NSBundle *b = [NSBundle bundleWithPath:@(given)]; if (![b loadAndReturnError:&why]) { printf("CABENCH: FAILED, %s\n", why.description.UTF8String); return 1; }
      { io_service_t port = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AGXAccelerator")); // init consumes what alloc returned and hands back an owned object, which ARC cannot see through objc_msgSend
        device = CFBridgingRelease(((void *(*)(void *, SEL, io_service_t))objc_msgSend)((__bridge_retained void *)[b.principalClass alloc], @selector(initWithAcceleratorPort:), port)); }
    } else device = MTLCreateSystemDefaultDevice();
    id<MTLCommandQueue> queue = [device newCommandQueue];
    if (!queue) { printf("CABENCH: FAILED, no Metal device\n"); return 1; }
    IOSurfaceRef surface = IOSurfaceCreate((__bridge CFDictionaryRef)@{(id)kIOSurfaceWidth: @(W), (id)kIOSurfaceHeight: @(H), (id)kIOSurfaceBytesPerElement: @4,
                                                                         (id)kIOSurfaceBytesPerRow: @(W * 4), (id)kIOSurfacePixelFormat: @(uint32_t('BGRA'))});
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:W height:H mipmapped:NO];
    d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead; d.storageMode = MTLStorageModeShared;
    id<MTLTexture> target = [device newTextureWithDescriptor:d iosurface:surface plane:0];
    if (getenv("CABENCH_PAIR")) return pairs(device, queue, frames);
    CARenderer *r = [CARenderer rendererWithMTLTexture:target options:@{kCARendererMetalCommandQueue: queue}];
    [CATransaction begin]; [CATransaction setDisableActions:YES];
    CALayer *root = [CALayer layer]; root.frame = CGRectMake(0, 0, W, H); root.geometryFlipped = YES;
    box(root, root.bounds, 0, 3, false);
    box(root, CGRectMake(16, 76, 360, 360), 44, 5, true); box(root, CGRectMake(376, 76, 360, 360), 44, 7, true); box(root, CGRectMake(16, 436, 720, 360), 44, 9, true);
    CALayer *window = box(root, CGRectMake(0, 68, 1942, 1382), 20, 11, true);
    CALayer *shadow = [CALayer layer]; shadow.frame = window.frame; shadow.shadowOpacity = 0.5; shadow.shadowRadius = 40; shadow.shadowOffset = CGSizeMake(0, 20);
    CGPathRef path = CGPathCreateWithRoundedRect(shadow.bounds, 20, 20, nullptr); shadow.shadowPath = path; CGPathRelease(path);
    [root insertSublayer:shadow below:window];
    for (int i = 0; i < 3; i++) box(window, CGRectMake(20 + i * 40, 20, 24, 24), 12, 13 + i, true);
    CALayer *bar = blur(root, CGRectMake(0, 0, W, 60), 0); for (int i = 0; i < 12; i++) box(bar, CGRectMake(i < 6 ? 20 + i * 120 : 1500 + i * 80, 12, i < 6 ? 90 : 36, 36), 0, 17 + i, false);
    CALayer *dock = blur(root, CGRectMake(620, 1440, 1320, 144), 40); for (int i = 0; i < 13; i++) box(dock, CGRectMake(20 + i * 98, 24, 92, 92), 0, 31 + i, false);
    // CABENCH_EXTRA=N: N more small pictures, each a texture and a draw of its own
    if (const char *x = getenv("CABENCH_EXTRA")) for (int i = 0; i < atoi(x); i++) box(root, CGRectMake(20 + (i % 60) * 42, 200 + (i / 60) * 42, 32, 32), 0, 51 + i, false);
    [CATransaction commit];
    r.layer = root; r.bounds = root.bounds; [CATransaction flush];
    pthread_t t; const bool profile = argc > 2 && strcmp(argv[2], "-"); gThread = mach_thread_self();
    if (profile && !server) { gOut.reserve(8 << 20); gRun = true; pthread_create(&t, nullptr, sampler, nullptr); }
    // CABENCH_BURST=N: N frames right behind each other before each wait for the GPU
    const int burst = getenv("CABENCH_BURST") ? std::max(1, atoi(getenv("CABENCH_BURST"))) : 1;
    std::vector<double> c, w; std::vector<DrawCount> before; const int warm = 20;
    for (int i = 0; i < frames + warm; i++) @autoreleasepool {
      if (i == warm) {
        if (server) { gThread = named("native-metal-encode"); if (!gThread) { printf("CABENCH: FAILED, no encode thread\n"); return 1; } }
        if (profile && server) { gOut.reserve(8 << 20); gRun = true; pthread_create(&t, nullptr, sampler, nullptr); }
        gOn = profile;
        if (getenv("CABENCH_COUNT")) {
          id<MTLCommandBuffer> b = [queue commandBuffer]; MTLRenderPassDescriptor *q = [MTLRenderPassDescriptor new]; q.colorAttachments[0].texture = target; q.colorAttachments[0].loadAction = MTLLoadActionLoad; q.colorAttachments[0].storeAction = MTLStoreActionStore;
          id<MTLRenderCommandEncoder> e = [b renderCommandEncoderWithDescriptor:q]; countCalls(e); [e endEncoding]; [b commit]; [b waitUntilCompleted]; for (auto &x : gCalls) x = 0;
          before = drawCounts();
        }
      }
      [CATransaction begin]; [CATransaction setDisableActions:YES]; const CGPoint at = CGPointMake(971 + 4 * (i % 100), 759 + 2 * (i % 50)); window.position = at; shadow.position = at; [CATransaction commit];
      const uint64_t a = mach_absolute_time(); const double c0 = server && i >= warm ? threadCpu(gThread) : cpu();
      for (int k = 0; k < burst; k++) { [r beginFrameAtTime:CACurrentMediaTime() timeStamp:nullptr]; [r addUpdateRect:r.bounds]; [r render]; [r endFrame]; }
      double used = cpu() - c0; id<MTLCommandBuffer> b = [queue commandBuffer]; [b commit]; const uint64_t sent = mach_absolute_time(); [b waitUntilCompleted];
      if (server && i >= warm) used = threadCpu(gThread) - c0;
      if (i >= warm) { c.push_back(used / burst); w.push_back(ms(sent - a)); }
    }
    gOn = false; gRun = false; if (profile) pthread_join(t, nullptr);
    std::sort(c.begin(), c.end()); std::sort(w.begin(), w.end());
    printf("CABENCH: %d frames, a frame's CPU time on the drawing thread: median %.2f ms, 10%% %.2f, 90%% %.2f; time to encode it: median %.2f ms (%s)\n", frames, c[c.size() / 2], c[c.size() / 10], c[c.size() * 9 / 10],
           w[w.size() / 2], device.name.UTF8String);
    { Dl_info i = {}; dladdr(reinterpret_cast<void *>(method_getImplementation(class_getInstanceMethod(object_getClass(queue), @selector(commandBuffer)))), &i); printf("driver: %s\n", i.dli_fname ?: "?"); }
    if (getenv("CABENCH_COUNT")) {
      for (int k = 0; k < gNamed; k++) if (gCalls[k]) printf("  %7.1f a frame  %s\n", double(gCalls[k]) / frames, gNames[k]);
      const std::vector<DrawCount> after = drawCounts(); if (after.empty()) printf("  this driver does not say how it recorded the draws\n");
      for (size_t k = 0; k < after.size() && k < before.size(); k++) if (const uint64_t n = after[k].value - before[k].value) printf("  %7.1f a frame  %s\n", double(n) / frames / burst, after[k].name);
    }
    IOSurfaceLock(surface, kIOSurfaceLockReadOnly, nullptr); const uint32_t *p = static_cast<const uint32_t *>(IOSurfaceGetBaseAddress(surface)); uint64_t hash = 1469598103934665603ull;
    for (int i = 0; i < W * H; i++) hash = (hash ^ p[i]) * 1099511628211ull;
    printf("picture: %016llx, middle %08x, window corner %08x, dock %08x\n", hash, p[800 * W + 1280], p[120 * W + 20], p[1500 * W + 700]); IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, nullptr);
    if (const char *raw = getenv("CABENCH_PICTURE")) { if (FILE *f = fopen(raw, "w")) { fwrite(p, 4, W * H, f); fclose(f); } }
    if (profile) if (FILE *f = fopen(argv[2], "w")) {
      for (uint32_t i = 0; i < _dyld_image_count(); i++) fprintf(f, "I %llx %s\n", uint64_t(uintptr_t(_dyld_get_image_header(i))), _dyld_get_image_name(i));
      size_t samples = 0; for (size_t i = 0; i < gOut.size(); i += gOut[i] + 1, samples++) { fprintf(f, "S"); for (uint64_t k = 1; k <= gOut[i]; k++) fprintf(f, " %llx", gOut[i + k]); fprintf(f, "\n"); }
      fclose(f); printf("%zu samples, stopped %.0f us each\n", samples, samples ? gStopped * 1000 / samples : 0);
    }
  }
  return 0;
}
