// SPDX-License-Identifier: MIT
// cachecheck [SECONDS=20] [server]   does the GPU read what the CPU wrote last, and the CPU what the GPU wrote last? The T30's GPU does not look into the CPU's caches,
// so the driver has to clean and invalidate them around each command buffer. Three threads, each with its own queue and memory, up to three command buffers under way:
//   buffer   memory of this program (newBufferWithBytesNoCopy) copied by the GPU into other such memory
//   surface  an IOSurface filled by the CPU, copied by the GPU into such memory
//   back     an IOSurface cleared by the GPU to a colour of the round, read by the CPU
// Before each round the CPU writes every line of the source, and writes and reads every line of the destination, so stale lines are there to be found.
// Draws nothing on the screen. CACHECHECK_BUNDLE=/path/T30MaliMetal.bundle: a test copy of the driver. A driver that leaves the upkeep out has to FAIL here.
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <objc/message.h>
#include <pthread.h>
#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>
static constexpr size_t kBytes = 512 * 1024, kWords = kBytes / 4; static constexpr int W = 256, H = 256, kUnderWay = 3; static_assert(size_t(W) * H * 4 <= kBytes);
static std::atomic<uint64_t> gRounds[3], gWrong[3], gWrongRounds[3], gFailed; static std::atomic<bool> gStop; static const char *const kNames[3] = {"buffer", "surface", "back"};
static uint32_t pattern(uint32_t round, uint32_t i) { uint32_t x = round * 2654435761u ^ i * 40503u; x ^= x >> 15; return x * 2246822519u | 1; }
static IOSurfaceRef makeSurface() { return IOSurfaceCreate((__bridge CFDictionaryRef)@{(id)kIOSurfaceWidth: @(W), (id)kIOSurfaceHeight: @(H), (id)kIOSurfaceBytesPerElement: @4, (id)kIOSurfaceBytesPerRow: @(W * 4), (id)kIOSurfacePixelFormat: @(uint32_t('BGRA'))}); }
static uint32_t *pages() { vm_address_t a = 0; if (vm_allocate(mach_task_self(), &a, kBytes, VM_FLAGS_ANYWHERE)) abort(); return reinterpret_cast<uint32_t *>(a); }
struct Place {      // the memory of one command buffer under way
  uint32_t *from = pages(), *to = pages(); id<MTLBuffer> source, target; IOSurfaceRef surface = makeSurface(); id<MTLTexture> texture; id<MTLCommandBuffer> running; uint32_t round = 0;
};
static void work(id<MTLDevice> device, int kind)
{
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0); id<MTLCommandQueue> queue = [device newCommandQueue]; std::vector<Place> places(kUnderWay); volatile uint32_t sink = 0;
  for (Place &p : places) {
    p.source = [device newBufferWithBytesNoCopy:p.from length:kBytes options:MTLResourceStorageModeShared deallocator:nil]; p.target = [device newBufferWithBytesNoCopy:p.to length:kBytes options:MTLResourceStorageModeShared deallocator:nil];
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:W height:H mipmapped:NO]; d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead; d.storageMode = MTLStorageModeShared;
    p.texture = [device newTextureWithDescriptor:d iosurface:p.surface plane:0]; if (!p.source || !p.target || !p.texture) { gFailed++; return; }
  }
  const auto pixels = [](Place &p) { return static_cast<uint32_t *>(IOSurfaceGetBaseAddress(p.surface)); }; const size_t rowWords = IOSurfaceGetBytesPerRow(places[0].surface) / 4;
  const auto colour = [](uint32_t round) { return 0xff000000u | (pattern(round, 7) >> 8); };
  for (uint32_t round = 1; ; round++) @autoreleasepool {
    Place &p = places[round % kUnderWay];
    if (p.running) {      // the round before in this place: is every word the one meant?
      [p.running waitUntilCompleted]; uint64_t wrong = 0; if (p.running.status != MTLCommandBufferStatusCompleted) gFailed++;
      if (kind == 0) for (uint32_t i = 0; i < kWords; i++) wrong += p.to[i] != pattern(p.round, i);
      if (kind == 1) for (uint32_t i = 0; i < W * H; i++) wrong += p.to[i] != pattern(p.round, i);
      if (kind == 2) { IOSurfaceLock(p.surface, kIOSurfaceLockReadOnly, nullptr); for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) wrong += pixels(p)[y * rowWords + x] != colour(p.round); IOSurfaceUnlock(p.surface, kIOSurfaceLockReadOnly, nullptr); }
      gRounds[kind]++; gWrong[kind] += wrong; gWrongRounds[kind] += wrong != 0; p.running = nil;
    }
    if (gStop) { bool left = false; for (Place &q : places) left |= q.running != nil; if (!left) break; continue; }
    p.round = round; for (uint32_t i = 0; i < kWords; i++) p.to[i] = ~round; for (uint32_t i = 0; i < kWords; i += 16) sink = sink + p.to[i];
    if (kind == 0) for (uint32_t i = 0; i < kWords; i++) p.from[i] = pattern(round, i);
    else { IOSurfaceLock(p.surface, 0, nullptr); for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) pixels(p)[y * rowWords + x] = kind == 1 ? pattern(round, uint32_t(y * W + x)) : ~colour(round); IOSurfaceUnlock(p.surface, 0, nullptr); }
    id<MTLCommandBuffer> c = [queue commandBuffer];
    if (kind == 2) {
      MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor]; const uint32_t v = colour(round); pass.colorAttachments[0].texture = p.texture; pass.colorAttachments[0].loadAction = MTLLoadActionClear; pass.colorAttachments[0].storeAction = MTLStoreActionStore;
      pass.colorAttachments[0].clearColor = MTLClearColorMake((v >> 16 & 255) / 255.0, (v >> 8 & 255) / 255.0, (v & 255) / 255.0, 1); [[c renderCommandEncoderWithDescriptor:pass] endEncoding];
    } else {
      id<MTLBlitCommandEncoder> b = [c blitCommandEncoder];
      if (kind == 0) [b copyFromBuffer:p.source sourceOffset:0 toBuffer:p.target destinationOffset:0 size:kBytes];
      else [b copyFromTexture:p.texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(W, H, 1) toBuffer:p.target destinationOffset:0 destinationBytesPerRow:W * 4 destinationBytesPerImage:size_t(W) * H * 4];
      [b endEncoding];
    }
    [c commit]; p.running = c;
  }
}
int main(int argc, char **argv)
{
  setlinebuf(stdout);
  @autoreleasepool {
    const int seconds = std::clamp(argc > 1 ? atoi(argv[1]) : 20, 1, 3600); const char *given = getenv("CACHECHECK_BUNDLE"); id<MTLDevice> device = nil;
    NSString *path = @(given ?: "/Library/GPUBundles/T30MaliMetal.bundle");
    if (argc > 2 && !strcmp(argv[2], "server")) {
      void *h = dlopen([path stringByAppendingString:@"/Contents/MacOS/T30MaliMetal"].UTF8String, RTLD_NOW); auto say = reinterpret_cast<void (*)(bool)>(h ? dlsym(h, "native_bridge_metal_set_render_server") : nullptr);
      if (!say) { printf("CACHECHECK: FAILED, no such switch in the driver (%s)\n", dlerror() ?: ""); return 1; } say(true);
    }
    if (given) {
      NSError *why = nil; NSBundle *b = [NSBundle bundleWithPath:path]; if (![b loadAndReturnError:&why]) { printf("CACHECHECK: FAILED, %s\n", why.description.UTF8String); return 1; }
      io_service_t port = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AGXAccelerator"));
      device = CFBridgingRelease(((void *(*)(void *, SEL, io_service_t))objc_msgSend)((__bridge_retained void *)[b.principalClass alloc], @selector(initWithAcceleratorPort:), port));
    } else device = MTLCreateSystemDefaultDevice();
    if (!device) { printf("CACHECHECK: FAILED, no Metal device\n"); return 1; }
    std::vector<std::thread> threads; for (int k = 0; k < 3; k++) threads.emplace_back(work, device, k);
    for (int s = 0; s < seconds && !gFailed; s++) sleep(1);
    gStop = true; for (std::thread &t : threads) t.join();
    bool good = !gFailed; for (int k = 0; k < 3; k++) { printf("%-8s %6llu rounds, %llu with wrong words (%llu words)\n", kNames[k], gRounds[k].load(), gWrongRounds[k].load(), gWrong[k].load()); good &= gRounds[k] > 20 && !gWrong[k]; }
    printf("CACHECHECK: %s%s\n", good ? "PASSED" : "FAILED", gFailed ? ", a command buffer or an allocation failed" : ""); return !good;
  }
}
