// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30MaliMetal: the Metal plugin of T30Mali's AGXAccelerator (drivers/T30Mali.cpp, t30-metal=1). IOGPU's +[IOGPUMetalDevice
// registerAcceleratorService:] loads this bundle from /Library/GPUBundles, takes T30MaliMetalDevice (it must subclass IOGPUMetalDevice)
// and registers what -initWithAcceleratorPort: returns with MTLAddDevice: NativeMetal's frontend (NativeBridgeMetalFrontend.mm, the
// metal2vulkan runtime) on PanVK, which talks to T30Mali through its own user client. One device per process.
// Adapted from upstream 0.13.0's userland/metal/macOS-DroidVM/overlay/metal/NativeAdrenoMetalPlugin.mm (macOS-DroidVM 854aac22,
// BSD-2-Clause-Patent); see FROM-UPSTREAM for what changed. Reports go to stderr (the kernel's stderr-log=1).
#import <Foundation/Foundation.h>
#include <notify.h>
#include <CommonCrypto/CommonDigest.h>
#include <IOKit/IOKitLib.h>
#include <atomic>
#include <dlfcn.h>
#include <mach/mach_time.h>
#include <objc/runtime.h>
#include <objc/message.h>
#include <stdio.h>
#include <os/lock.h>
#include <os/log.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include "MetalCacheDir.h"
#include "NativeBridgeMetalFrontend.h"
#include "bridge/NativeMetalObjects.h"
#include "T30Pace.h"
#include "T30PageSize.h"

@interface IOGPUMetalDevice : NSObject
@end

@interface T30MaliMetalDevice : IOGPUMetalDevice
- (id)initWithAcceleratorPort:(io_service_t)port;
@end

static void missingSelector(const char *cls, const char *selector)
{
    fprintf(stderr, "T30MaliMetal: %s: missing %s %s\n", getprogname(), cls, selector);
}

// The Vulkan entry travels beside this executable (Contents/MacOS/libt30vkentry.dylib): it answers the runtime's vkGetInstanceProcAddr
// with PanVK's vk_icdGetInstanceProcAddr (Contents/MacOS/libvulkan_panfrost.dylib), as upstream's Turnip exports it itself.
static bool turnipPath(char *path, size_t size)
{
    Dl_info info = {};
    if (!dladdr(reinterpret_cast<const void *>(&turnipPath), &info) || !info.dli_fname)
        return false;
    snprintf(path, size, "%s", info.dli_fname);
    char *slash = strrchr(path, '/');
    if (!slash)
        return false;
    snprintf(slash + 1, size - size_t(slash + 1 - path), "libt30vkentry.dylib");
    return access(path, R_OK) == 0;
}

// What +[IOGPUMetalDevice registerAcceleratorService:] and its clients take from an IOGPUMetalDevice, which the frontend's device (an _MTLDevice)
// is not: registration hands it the accelerator's service object (-_setAcceleratorService:, kept like IOGPU's ivar), Metal's wrappers set
// themselves (-_setDeviceWrapper:, weak; -_deviceWrapper is the device itself without one, over _MTLDevice's nil, which made
// MTLCopyDeviceForRegistryID answer nil and VFX key its resource managers by nil). -acceleratorPort replaces _MTLDevice's 0: SkyLight
// composites with Metal only when the first device has a port (WSGetDefaultMetalAccelerator), else in software (CompositorSW).
static io_service_t gAcceleratorPort;
static id gAcceleratorService;
static __weak id gDeviceWrapper;

static void setAcceleratorService(id, SEL, id service) { gAcceleratorService = service; }
static io_service_t acceleratorPort(id, SEL) { return gAcceleratorPort; }
static void setDeviceWrapper(id, SEL, id wrapper) { gDeviceWrapper = wrapper; }
static id deviceWrapper(id self, SEL) { id wrapper = gDeviceWrapper; return wrapper ? wrapper : self; }
static BOOL isBuiltIn(id, SEL) { return YES; }
// IOGPUMetalDevice's answers about features this device has not got (no priority bands, background role, slot, peers, vertex amplification,
// detachable backings) and its resource-pool housekeeping, which has nothing to do here.
static BOOL no(id, SEL) { return NO; }
static uint64_t zero(id, SEL) { return 0; }
static uint32_t one(id, SEL) { return 1; }
static void nothing(id, SEL) {}
static void nothingWith(id, SEL, uint64_t) {}
static BOOL amplificationCount(id, SEL, NSUInteger count) { return count == 1; }
static uint64_t commandBufferArgumentsSize(id, SEL) { return 48; }   // IOGPU's
// A texture over a buffer (IconRendering's symbol images) starts where a linear texture may: the driver's texel-buffer alignment, which the
// frontend answers for the linear one; unanswered, iconservicesagent threw and no icon was drawn.
static NSUInteger textureBufferAlignment(id self, SEL, NSUInteger format)
{
    return ((NSUInteger (*)(id, SEL, NSUInteger))objc_msgSend)(self, sel_registerName("minimumLinearTextureAlignmentForPixelFormat:"), format);
}
// NativeMetal's shader priming (PrimeShaders.h) is not run on this board; the frontend's telemetry reads its progress.
extern "C" {volatile uint32_t native_prime_compiling, native_prime_libraries_done, native_prime_libraries_total, native_prime_made,
    native_prime_rate;}
// Unified memory: two thirds of RAM, as Metal recommends on Apple GPUs.
static uint64_t workingSetSize(id, SEL) { return NSProcessInfo.processInfo.physicalMemory / 3 * 2; }

// Any other IOGPU method a client sends the device or a frontend object gets a stub answering 0 (nil, NO), named on stderr when it is
// resolved (once per class): a bring-up survey of what WindowServer and the rest take from a GPU, instead of one -doesNotRecognizeSelector:
// abort per boot. Only the selectors of the IOGPU class the object stands in for: -respondsToSelector: stays NO for everything a real IOGPU
// object does not answer either. Silent when called: WindowServer sends some for every texture of every frame.
static uint64_t stub(id, SEL) { return 0; }

// The frontend's classes (NativeBridgeMetalFrontend.mm) and the IOGPU class each stands in for; the device is any other class.
static Class referenceClass(Class cls)
{
    static const struct { const char *frontend, *iogpu; } classes[] = {
        {"NBBuffer", "IOGPUMetalBuffer"}, {"NBTexture", "IOGPUMetalTexture"}, {"NBHeap", "IOGPUMetalHeap"},
        {"NBQueue", "IOGPUMetalCommandQueue"}, {"NBCommandBuffer", "IOGPUMetalCommandBuffer"},
        {"NBComputeEncoder", "IOGPUMetalComputeCommandEncoder"}, {"NBRenderEncoder", "IOGPUMetalRenderCommandEncoder"},
        {"NBBlitEncoder", "IOGPUMetalBlitCommandEncoder"}, {"NBEncoder", "IOGPUMetalCommandEncoder"}, {"NBFence", "IOGPUMetalFence"},
        {"NBSharedEvent", "IOGPUMetalSharedEvent"}, {"NBEvent", "IOGPUMetalEvent"}, {"NBObject", nullptr},
    };
    for (Class c = cls; c; c = class_getSuperclass(c))
        for (const auto &entry : classes)
            if (!strcmp(class_getName(c), entry.frontend))
                return entry.iogpu ? objc_getClass(entry.iogpu) : nil;
    return objc_getClass("IOGPUMetalDevice");
}

static BOOL resolveStub(id cls, SEL, SEL selector)
{
    Class reference = referenceClass((Class)cls);
    Method method = reference ? class_getInstanceMethod(reference, selector) : nullptr;
    if (!method)
        return NO;
    fprintf(stderr, "T30MaliMetal: %s: stubbed %s %s\n", getprogname(), class_getName((Class)cls), sel_getName(selector));
    return class_addMethod((Class)cls, selector, (IMP)stub, method_getTypeEncoding(method));
}

// IOGPUMetalCommandQueue's GPU priorities (MTLGPUPriority 0-5; IOGPU starts a queue at 1, its background priority at 2), on the frontend's
// queue (NBQueue): kept, nothing schedules by them here.
static char kPriorityKey, kBackgroundPriorityKey;
static NSUInteger priorityOf(id queue, const void *key, NSUInteger initial)
{
    NSNumber *value = objc_getAssociatedObject(queue, key);
    return value ? value.unsignedIntegerValue : initial;
}
static NSUInteger getGPUPriority(id self, SEL) { return priorityOf(self, &kPriorityKey, 1); }
static NSUInteger getBackgroundGPUPriority(id self, SEL) { return priorityOf(self, &kBackgroundPriorityKey, 2); }
static void setPriorities(id self, NSUInteger priority, NSUInteger background)
{
    objc_setAssociatedObject(self, &kPriorityKey, @(priority), OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    objc_setAssociatedObject(self, &kBackgroundPriorityKey, @(background), OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}
static BOOL setGPUPriority(id self, SEL, NSUInteger priority)
{
    setPriorities(self, priority, getBackgroundGPUPriority(self, nullptr));
    return YES;
}
static BOOL setGPUPriorityOffset(id self, SEL, NSUInteger priority, NSUInteger) { return setGPUPriority(self, nullptr, priority); }
static BOOL setBothGPUPriorities(id self, SEL, NSUInteger priority, NSUInteger background)
{
    setPriorities(self, priority, background);
    return YES;
}

// IOGPUMetalCommandBuffer's userDictionary: a mutable dictionary per command buffer, which MPS keeps its per-buffer state in. The stub's
// nil lost it: MPSCore made an array for the buffer, stored it in nil, released it and then added to it (WindowServer's desktop window
// effects, a pointer authentication failure in objc_msgSend once logged in).
static char kUserDictionaryKey;
static id userDictionary(id self, SEL)
{
    @synchronized(self) {
        NSMutableDictionary *dictionary = objc_getAssociatedObject(self, &kUserDictionaryKey);
        if (!dictionary) {
            dictionary = [NSMutableDictionary dictionary];
            objc_setAssociatedObject(self, &kUserDictionaryKey, dictionary, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        }
        return dictionary;
    }
}

// The device's GPU core count, which MPSCore's MPSDevice::GetMPSDevice reads for every Apple GPU family: without it MPS has no device,
// MPSCommandBufferImageCache's init returns nil and MPSAutoCache reads through it (WindowServer's desktop window effects after login).
// The bridge has no answer for it: the Mali-G57 MC2 has two shader cores, which only sizes MPS's kernel choices.
static NSUInteger gpuCoreCount(id, SEL) { return 2; }

// _MTLFunction's bitCodeHash, a 32-byte digest: Metal's stitched-library path hashes each function's (createStitchingScriptHash), and the
// frontend's function had none, so the runtime's doesNotRecognizeSelector: threw (iconservicesagent crashed on every launch, and its
// relaunches used up its GPU opens). The digest names the function object: its name and a serial no other function in the process has.
static char kBitCodeHashKey;
static const void *bitCodeHash(id self, SEL)
{
    @synchronized(self) {
        NSData *hash = objc_getAssociatedObject(self, &kBitCodeHashKey);
        if (!hash) {
            static std::atomic<uint64_t> serial;
            NSString *text = [NSString stringWithFormat:@"%@#%llu", [self valueForKey:@"name"], (unsigned long long)++serial];
            NSData *bytes = [text dataUsingEncoding:NSUTF8StringEncoding];
            NSMutableData *digest = [NSMutableData dataWithLength:CC_SHA256_DIGEST_LENGTH];
            CC_SHA256(bytes.bytes, (CC_LONG)bytes.length, (unsigned char *)digest.mutableBytes);
            hash = digest;
            objc_setAssociatedObject(self, &kBitCodeHashKey, hash, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        }
        return hash.bytes;
    }
}

struct MethodSpec {
    const char *name;
    IMP imp;
    const char *types;
    bool override;   // also over a base class's answer
};

static void addMethods(Class cls, const MethodSpec *methods, size_t count)
{
    for (size_t i = 0; i < count; i++) {   // otherwise the base class's own answers stay
        SEL selector = sel_registerName(methods[i].name);
        if (methods[i].override || ![cls instancesRespondToSelector:selector])
            class_addMethod(cls, selector, methods[i].imp, methods[i].types);
    }
}

static void addIOGPUMethods(id device)
{
    static const MethodSpec deviceMethods[] = {
        {"_setAcceleratorService:", (IMP)setAcceleratorService, "v24@0:8@16", false},
        {"acceleratorPort", (IMP)acceleratorPort, "I16@0:8", true},
        {"_setDeviceWrapper:", (IMP)setDeviceWrapper, "v24@0:8@16", true},
        {"_deviceWrapper", (IMP)deviceWrapper, "@16@0:8", true},
        {"isBuiltIn", (IMP)isBuiltIn, "B16@0:8", false},
        {"supportPriorityBand", (IMP)no, "B16@0:8", false},
        {"supportsBackgroundAppRole", (IMP)no, "B16@0:8", false},
        {"isSlotted", (IMP)no, "B16@0:8", false},
        {"supportsResourceDetachBacking", (IMP)no, "B16@0:8", false},
        {"supportsVertexAmplification", (IMP)no, "B16@0:8", false},
        {"supportsVertexAmplificationCount:", (IMP)amplificationCount, "B24@0:8Q16", false},
        {"maxTransferRate", (IMP)zero, "Q16@0:8", false},
        {"location", (IMP)zero, "Q16@0:8", false},
        {"locationNumber", (IMP)zero, "Q16@0:8", false},
        {"peerGroupID", (IMP)zero, "Q16@0:8", false},
        {"peerIndex", (IMP)zero, "I16@0:8", false},
        {"peerCount", (IMP)one, "I16@0:8", false},
        {"dedicatedMemorySize", (IMP)zero, "Q16@0:8", false},
        {"hwResourcePoolCount", (IMP)zero, "I16@0:8", false},
        {"cmdBufArgsSize", (IMP)commandBufferArgumentsSize, "Q16@0:8", false},
        {"kickCleanupQueue", (IMP)nothing, "v16@0:8", false},
        {"updateGPUSelectionProperties", (IMP)nothing, "v16@0:8", false},
        {"updateResourcePoolPurgeability", (IMP)nothing, "v16@0:8", false},
        {"periodicUpdateResourcePoolPurgeability", (IMP)nothing, "v16@0:8", false},
        {"cancelPeriodicUpdateResourcePoolPurgeability", (IMP)nothing, "v16@0:8", false},
        {"recommendedMaxWorkingSetSize", (IMP)workingSetSize, "Q16@0:8", false},
        {"sharedMemorySize", (IMP)workingSetSize, "Q16@0:8", false},
        {"currentAllocatedSize", (IMP)zero, "Q16@0:8", false},
        {"gpuCoreCount", (IMP)gpuCoreCount, "Q16@0:8", false},
        // _MTLGetMTLCompilerLLVMVersionForDevice reads it for a stitched library (Core Image's DAG programs): below 8 it takes the
        // default compiler version 0x7d17; unanswered, iconservicesagent threw and crashed on every launch
        {"featureProfile", (IMP)zero, "Q16@0:8", false},
        {"minimumTextureBufferAlignmentForPixelFormat:", (IMP)textureBufferAlignment, "Q24@0:8Q16", false},
    };
    Class cls = object_getClass(device);
    addMethods(cls, deviceMethods, sizeof deviceMethods / sizeof *deviceMethods);
    class_addMethod(object_getClass(cls), @selector(resolveInstanceMethod:), (IMP)resolveStub, "B24@0:8:16");
    static const MethodSpec queueMethods[] = {
        {"getGPUPriority", (IMP)getGPUPriority, "Q16@0:8", false},
        {"getBackgroundGPUPriority", (IMP)getBackgroundGPUPriority, "Q16@0:8", false},
        {"setGPUPriority:", (IMP)setGPUPriority, "B24@0:8Q16", false},
        {"setGPUPriority:offset:", (IMP)setGPUPriorityOffset, "B32@0:8Q16Q24", false},
        {"_setGPUPriority:backgroundPriority:", (IMP)setBothGPUPriorities, "B32@0:8Q16Q24", false},
    };
    if (Class queue = objc_getClass("NBQueue"))
        addMethods(queue, queueMethods, sizeof queueMethods / sizeof *queueMethods);
    // IOGPUMetalResource's: the process charged for a resource's memory (one pool here, charged to nobody), and aliasing (a heap's
    // placement here never reuses a live resource's range).
    static const MethodSpec resourceMethods[] = {
        {"setResponsibleProcess:", (IMP)nothingWith, "v20@0:8i16", false},
        {"makeAliasable", (IMP)nothing, "v16@0:8", false},
    };
    static const char *const resources[] = {"NBBuffer", "NBTexture"};
    for (const char *name : resources)
        if (Class resource = objc_getClass(name))
            addMethods(resource, resourceMethods, sizeof resourceMethods / sizeof *resourceMethods);
    static const MethodSpec commandBufferMethods[] = {
        {"userDictionary", (IMP)userDictionary, "@16@0:8", true},
    };
    static const MethodSpec functionMethods[] = {
        {"bitCodeHash", (IMP)bitCodeHash, "^v16@0:8", false},
    };
    if (Class function = objc_getClass("NBFunction"))
        addMethods(function, functionMethods, sizeof functionMethods / sizeof *functionMethods);
    if (Class commandBuffer = objc_getClass("NBCommandBuffer"))
        addMethods(commandBuffer, commandBufferMethods, sizeof commandBufferMethods / sizeof *commandBufferMethods);
    // The frontend's classes declare no Metal protocols, and clients check them: MPSCommandBufferImageCache's init returns nil for a
    // command buffer that does not conform to MTLCommandBuffer, and MPSAutoCache reads through it (WindowServer after login).
    static const char *const conformances[][2] = {
        {"NBBuffer", "MTLBuffer"}, {"NBTexture", "MTLTexture"}, {"NBLibrary", "MTLLibrary"}, {"NBFunction", "MTLFunction"},
        {"NBComputePipeline", "MTLComputePipelineState"}, {"NBRenderPipeline", "MTLRenderPipelineState"},
        {"NBSampler", "MTLSamplerState"}, {"NBDepthStencil", "MTLDepthStencilState"}, {"NBEvent", "MTLEvent"},
        {"NBSharedEvent", "MTLSharedEvent"}, {"NBFence", "MTLFence"}, {"NBQueue", "MTLCommandQueue"},
        {"NBCommandBuffer", "MTLCommandBuffer"}, {"NBEncoder", "MTLCommandEncoder"}, {"NBComputeEncoder", "MTLComputeCommandEncoder"},
        {"NBRenderEncoder", "MTLRenderCommandEncoder"}, {"NBBlitEncoder", "MTLBlitCommandEncoder"}, {"NBHeap", "MTLHeap"},
        {"NBBinaryArchive", "MTLBinaryArchive"},
    };
    for (const auto &conformance : conformances) {
        Class cls = objc_getClass(conformance[0]);
        Protocol *protocol = objc_getProtocol(conformance[1]);
        if (cls && protocol)
            class_addProtocol(cls, protocol);
        else
            fprintf(stderr, "T30MaliMetal: %s: no %s for %s\n", getprogname(), conformance[1], conformance[0]);
    }
    if (Class object = objc_getClass("NBObject"))
        class_addMethod(object_getClass(object), @selector(resolveInstanceMethod:), (IMP)resolveStub, "B24@0:8:16");
}

static id deviceForPort(io_service_t port)
{
    static id device;
    static bool opening;
    @synchronized([T30MaliMetalDevice class]) {
        if (device || opening)
            return device;
        struct OpeningDevice {
            bool &flag;
            explicit OpeningDevice(bool &value) : flag(value) { flag = true; }
            ~OpeningDevice() { flag = false; }
        } guard(opening);
        const bool window = !strcmp(getprogname(), "WindowServer");
        if (window) os_log(OS_LOG_DEFAULT, "T30 Metal: plugin entered");
        char turnip[1024];
        if (!turnipPath(turnip, sizeof turnip)) {
            if (window) os_log_error(OS_LOG_DEFAULT, "T30 Metal: cannot locate the Vulkan entry beside the plugin");
            fprintf(stderr, "T30MaliMetal: %s: no Vulkan entry beside the plugin\n", getprogname());
            return nil;
        }
        // PanVK lists a v9 (job manager) GPU only with PAN_I_WANT_A_BROKEN_VULKAN_DRIVER set (Mesa's warning for the architectures
        // it does not test); our payloads and CTS runs set it the same way. Set once, before the first device, unless already set.
        setenv("PAN_I_WANT_A_BROKEN_VULKAN_DRIVER", "1", 0);
        // Diagnostics, both only when their file exists (root-owned folder): /private/var/t30metal/env holds NAME=VALUE lines set
        // here before the first device (for example METAL2VULKAN_ENCODER_TIMES=200ms: launchctl setenv is lost at every restart);
        // /private/var/t30metal/stderr sends this process's stderr to /private/var/tmp/t30-stderr-<process>.txt (the translator's
        // diagnostics go to stderr: the frontend gives it no message sink; /private/var/tmp is writable inside WindowServer's sandbox).
        static bool diagDone = false;
        if (!diagDone) {
            diagDone = true;
            if (FILE *env = fopen("/private/var/t30metal/env", "r")) {
                char line[512];
                while (fgets(line, sizeof line, env)) {
                    line[strcspn(line, "\r\n")] = 0;
                    char *eq = strchr(line, '=');
                    if (line[0] == '#' || !eq || eq == line) continue;
                    *eq = 0;
                    setenv(line, eq + 1, 1);
                    os_log(OS_LOG_DEFAULT, "T30 Metal: %{public}s set from /private/var/t30metal/env", line);
                }
                fclose(env);
            }
            if (access("/private/var/t30metal/stderr", F_OK) == 0) {
                char path[160];
                snprintf(path, sizeof path, "/private/var/tmp/t30-stderr-%s.txt", getprogname());
                if (freopen(path, "a", stderr)) { setvbuf(stderr, nullptr, _IOLBF, 0); fprintf(stderr, "T30 Metal: stderr of %s (pid %d) from here\n", getprogname(), getpid()); }
                os_log(OS_LOG_DEFAULT, "T30 Metal: stderr to %{public}s", path);
            }
        }
        // Mesa's disk cache of compiled shaders: its default folder is under the home folder, which _windowserver and the other
        // system users cannot write, so it was off and every login compiled WindowServer's shaders again (one took hours before
        // Mesa patch 0020). /private/var/tmp is writable inside WindowServer's sandbox; one folder per user, as Mesa makes it 0700.
        if (!getenv("MESA_SHADER_CACHE_DIR")) {
            char cache[64];
            snprintf(cache, sizeof cache, "/private/var/tmp/t30-mesa-cache-%u", (unsigned)getuid());
            // Where a sandbox refuses that folder (Safari's graphics process), the user cache directory: without one, each new process
            // would compile all its shaders again.
            char own[512] = {};
            if (((mkdir(cache, 0700) && errno != EEXIST) || access(cache, W_OK)) && confstr(_CS_DARWIN_USER_CACHE_DIR, own, sizeof own - 16)) {
                strlcat(own, "t30-mesa-cache", sizeof own);
                if (!mkdir(own, 0700) || errno == EEXIST) setenv("MESA_SHADER_CACHE_DIR", own, 0);
            }
            setenv("MESA_SHADER_CACHE_DIR", cache, 0);
        }
        // Bring-up check (metal2: PanVK found no GPU inside WindowServer, none outside it): the steps t30drm takes, logged.
        {
            io_service_t mali = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("T30Mali"));
            io_connect_t conn = 0;
            const kern_return_t opened = mali ? IOServiceOpen(mali, mach_task_self(), 0, &conn) : KERN_FAILURE;
            io_connect_t viaAccel = 0;
            const kern_return_t openedAccel = IOServiceOpen(port, mach_task_self(), 0, &viaAccel);
            os_log(OS_LOG_DEFAULT, "T30 Metal: check in %{public}s (uid %d): T30Mali service %#x, open %#x; accelerator open %#x; "
                   "PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=%{public}s",
                   getprogname(), (int)getuid(), mali, opened, openedAccel, getenv("PAN_I_WANT_A_BROKEN_VULKAN_DRIVER") ?: "(unset)");
            fprintf(stderr, "T30MaliMetal: %s: check: T30Mali service %#x open %#x, accelerator open %#x\n", getprogname(), mali, opened, openedAccel);
            if (conn) IOServiceClose(conn);
            if (viaAccel) IOServiceClose(viaAccel);
            if (mali) IOObjectRelease(mali);
        }
        uint64_t registryID = 0;
        IORegistryEntryGetRegistryEntryID(port, &registryID);
        // The display takes plain rows: no Apple framebuffer or IOSurface compression, which this GPU does not write. QuartzCore reads
        // the preferences once (CADeviceUseCompression, CADeviceUseFramebufferCompression) wherever it would choose a compressed format.
        // Only WindowServer's display code reads the variable, which also lets it detach a layer it gives an uncompressed format; in an
        // app, a setenv here races the app's threads reading the environment.
        if (window)
            setenv("CA_DISABLE_FRAMEBUFFER_COMPRESSION", "1", 1);
        CFPreferencesSetAppValue(CFSTR("CAEnableFramebufferCompression"), kCFBooleanFalse, kCFPreferencesCurrentApplication);
        CFPreferencesSetAppValue(CFSTR("CAEnableIOSurfaceCompression"), kCFBooleanFalse, kCFPreferencesCurrentApplication);
        // The system shader cache (NativeMetal SharedShaderCache.h): /Library/GPUBundles/T30MaliMetal.cache, which every sandbox that
        // may use graphics reads. Upstream's kernel makes a directory for the render server and shows it read-only there; this guest's
        // does not, so only the superuser writes it: the Shader Cache app's worker (scripts/build-shader-cache-app.py), as root with
        // NATIVE_METAL_PRIMER=1, opens its device in it and compiles the OS's Metal libraries there. Every other process reads it as a
        // layer after its own cache (owner root, nothing on the way writable by group or others, no link followed: the runtime's
        // system layer). /private/var/t30metal/no-system-cache turns the layer off.
        static const char kSystemCache[] = "/Library/GPUBundles/T30MaliMetal.cache";
        static const uint32_t kSystemCacheOwners[] = {0};
        if (geteuid() == 0 && getenv("NATIVE_METAL_PRIMER")) {
            struct stat st = {};
            if (lstat(kSystemCache, &st) || !S_ISDIR(st.st_mode) || st.st_uid != 0 || (st.st_mode & 0022)) {
                fprintf(stderr, "T30MaliMetal: %s: %s is not a directory of the superuser's only\n", getprogname(), kSystemCache);
                return nil;
            }
            native_bridge_metal_system_cache(nullptr, nullptr, 0, true);
            @try {
                device = native_bridge_metal_open(turnip, kSystemCache, registryID, missingSelector);
            } @catch (NSException *exception) {
                fprintf(stderr, "T30MaliMetal: %s: %s\n", getprogname(), exception.reason.UTF8String);
                device = nil;
            }
        } else if (access("/private/var/t30metal/no-system-cache", F_OK) != 0)
            native_bridge_metal_system_cache(kSystemCache, kSystemCacheOwners, 1, false);
        // The runtime needs a writable shader-cache directory. First where Metal itself keeps one, the user cache directory's
        // com.apple.metal/<bundle or program> (sandbox profiles allow METAL_CACHE_PATH), then the user cache directory, the process's
        // own folder in it, the temp directory, else /private/var/tmp. Probe at the m2v/v1 depth the runtime actually writes so a
        // sandbox that allows only one directory level fails here and falls through.
        char cacheDir[512] = {};
        char tempDir[512] = {};
        if (!confstr(_CS_DARWIN_USER_CACHE_DIR, cacheDir, sizeof cacheDir))
            cacheDir[0] = 0;
        if (!confstr(_CS_DARWIN_USER_TEMP_DIR, tempDir, sizeof tempDir))
            tempDir[0] = 0;
        NSString *bundle = NSBundle.mainBundle.bundleIdentifier;
        char candidates[5][512] = {};
        buildMetalCacheCandidates(cacheDir, tempDir, bundle.length ? bundle.UTF8String : nullptr, getprogname(), candidates);
        if (!device && !(geteuid() == 0 && getenv("NATIVE_METAL_PRIMER"))) {
            unsigned writable = 0;
            for (unsigned i = 0; i < 5 && !device; i++) {
                char m2v[544] = {};
                if (!probeMetalCacheDir(candidates[i], m2v, sizeof m2v))
                    continue;
                writable++;
                if (window) os_log(OS_LOG_DEFAULT, "T30 Metal: opening native device, explicit cache=1");
                @try {
                    device = native_bridge_metal_open(turnip, m2v, registryID, missingSelector);
                } @catch (NSException *exception) {
                    if (window) os_log_error(OS_LOG_DEFAULT, "T30 Metal: %{public}@", exception.reason);
                    device = nil;
                }
                if (!device) {
                    const char *reason = nmb_last_error();
                    if (window) os_log_error(OS_LOG_DEFAULT, "T30 Metal: device creation failed: %{public}s", reason ? reason : "no detail");
                    const char *kind = reason ? strstr(reason, "kind") : nullptr;
                    fprintf(stderr, "T30MaliMetal: %s: %s refused: %.160s\n", getprogname(), m2v, kind ? kind : reason ? reason : "");
                }
            }
            if (!device && !writable) {
                if (window) os_log(OS_LOG_DEFAULT, "T30 Metal: opening native device, explicit cache=0");
                @try {
                    device = native_bridge_metal_open(turnip, nullptr, registryID, missingSelector);
                } @catch (NSException *exception) {
                    if (window) os_log_error(OS_LOG_DEFAULT, "T30 Metal: %{public}@", exception.reason);
                    device = nil;
                }
                if (!device && window) {
                    const char *reason = nmb_last_error();
                    os_log_error(OS_LOG_DEFAULT, "T30 Metal: device creation failed: %{public}s", reason ? reason : "no detail");
                }
            }
        }
        if (device) {
            IOObjectRetain(port);
            gAcceleratorPort = port;
            addIOGPUMethods(device);
            if (window) os_log(OS_LOG_DEFAULT, "T30 Metal: device registered");
            fprintf(stderr, "T30MaliMetal: %s: device %s\n", getprogname(), [[device name] UTF8String]);
        } else
            fprintf(stderr, "T30MaliMetal: %s: no device: %.100s\n", getprogname(), nmb_last_error());
        return device;
    }
}

@implementation T30MaliMetalDevice
- (id)initWithAcceleratorPort:(io_service_t)port
{
    // The registered device is the frontend's object, not this one (IOGPUMetalDevice's own initializer would open an IOGPU user client).
    // This one is kept: -[IOGPUMetalDevice dealloc] tears down state its initializer never made (a NULL dispatch queue).
    static NSMutableArray *kept;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ kept = [NSMutableArray array]; });
    @synchronized(kept) {
        [kept addObject:self];
    }
    return deviceForPort(port);
}
@end

// The kernel boot argument ca-triple-buffer=1 sets WindowServer's CA_FORCE_TRIPLE_BUFFERED_LATENCY (QuartzCore's debug option 198,
// read by IOMFBDisplay::can_update_): CoreAnimation then renders a frame ahead (a frame of presentation latency) instead of starting
// each frame only after the last one's buffer came back, which it otherwise does whenever a frame took longer than a refresh. A window
// drag of the heavy window went from 56-60 to 61-67 frames a second (kc253).
static void setTripleBuffer(bool on) {
 auto setOption=reinterpret_cast<void(*)(unsigned,bool)>(dlsym(RTLD_DEFAULT,"CASetDebugOption"));
 if(setOption)setOption(198,on);
 fprintf(stderr,"T30MaliMetal: CA_FORCE_TRIPLE_BUFFERED_LATENCY %s\n",setOption?on?"on":"off":"not found");
}

// The kernel boot argument ca-free-wakeup=1: SkyLight starts each WindowServer update at -[CAWindowServerDisplay nextWakeupTime], which
// QuartzCore's IOMFBServer::next_wakeup_time puts on the refresh grid (the last VBL plus a frame): an update that took 13 ms is
// followed by one at 16.7 ms. This answers the earlier of that and max(now, the last update's start + a refresh), the start being the
// last -beginExternalUpdate:usingSoftwareRenderer:; DroidVMDisplay shows a swap when it comes, not at a VBL. Without an update in the
// last second the grid's answer stands. The refresh is the panel's own (panelRefresh). A heavy window drag went from 60 frames
// a second (updates 16.6 ms apart, kc283) to 96 (10.4 ms, kc282), its input to GPU end from 18.7 to 14.7 ms (medians).
static std::atomic<uint64_t> gUpdateBegan{0},gLastAsk{0};
static double hostSeconds(uint64_t t) {
 static mach_timebase_info_data_t base;if(!base.denom)mach_timebase_info(&base);
 return (double)t*base.numer/base.denom/1e9;
}
static uint64_t hostTicks(double seconds) {
 static mach_timebase_info_data_t base;if(!base.denom)mach_timebase_info(&base);
 return (uint64_t)(seconds*1e9*base.denom/base.numer);
}
// The panel's true refresh, which the display driver reads from the same place (the T30's panel runs at 58.70 Hz, not 60); 1/60 without it.
static double panelRefresh() {
 double period=1.0/60;
 io_registry_entry_t node=IORegistryEntryFromPath(kIOMainPortDefault,kIODeviceTreePlane ":/arm-io/gop-display");
 if(!node)return period;
 CFTypeRef value=IORegistryEntryCreateCFProperty(node,CFSTR("refresh-period-ns"),kCFAllocatorDefault,0);
 if(value && CFGetTypeID(value)==CFDataGetTypeID() && CFDataGetLength((CFDataRef)value)>=4) {
  uint32_t ns=0;memcpy(&ns,CFDataGetBytePtr((CFDataRef)value),4);
  if(ns>=4000000 && ns<=34000000)period=ns/1e9;
 }
 if(value)CFRelease(value);
 IOObjectRelease(node);
 return period;
}
// The pace word "steady": starts keep to slots one refresh apart (T30Pace.h). "wakeup" counts from the last start, so each late timer is added to the
// next; its 3 ms below also came to be too short (a window drag prepares for 3.5 ms), and content that came after the due time waited for 1.25 frames,
// because SkyLight's scheduler sets its timer to the same answer that a pass only compares. -canUpdateWithFlags: and -vblDelta, which SkyLight calls before
// some of its asks, tell the rule what an ask is for.
enum { StartOnGrid, StartFree, StartSteady };
static T30Pace gPace;
static os_unfair_lock gPaceLock=OS_UNFAIR_LOCK_INIT;
// The panel's own refresh, in host time, from the display driver (machdep.t30_refresh: the last one and the measured length); a driver without it: false,
// and the slots lie on QuartzCore's grid, which slides through the panel's refresh by about 1 ms a minute.
static bool panelClock(double refresh,double &at,double &length) {
 static const struct Name { int id[8];size_t count=8;Name() {if(sysctlnametomib("machdep.t30_refresh",id,&count))count=0;} } name;
 uint64_t value[2]={};size_t size=sizeof(value);
 if(!name.count || sysctl(const_cast<int *>(name.id),(u_int)name.count,value,&size,nullptr,0) || size!=sizeof(value) || !value[0])return false;
 at=hostSeconds(value[0]);length=hostSeconds(value[1]);
 if(fabs(length-refresh)>refresh*0.01)length=refresh;      // not measured yet
 return true;
}
static bool takeRefresh(double refresh) {      // under gPaceLock
 double at=0,length=refresh;const bool known=panelClock(refresh,at,length);
 if(known)gPace.refresh(at,length);else gPace.noRefresh(refresh);
 return known;
}
static std::atomic<int> gStartRule{StartOnGrid};
static void setStartRule(int rule,double phase) {
 // The methods are replaced at the first rule and stay; without one they answer as QuartzCore's own.
 static bool installed,canAsk;
 os_unfair_lock_lock(&gPaceLock);
 gPace.phase=phase;
 os_unfair_lock_unlock(&gPaceLock);
 if(installed || rule==StartOnGrid) {
  if(rule==StartSteady && !canAsk)rule=StartOnGrid;
  gStartRule.store(rule,std::memory_order_relaxed);
  fprintf(stderr,"T30MaliMetal: updates start %s (%.1f ms)\n",rule==StartSteady?"in steady slots":rule==StartFree?"freely":"on the grid",phase*1e3);
  return;
 }
 static const double refresh=panelRefresh();
 Class display=objc_getClass("CAWindowServerDisplay");
 static SEL wakeSel=sel_registerName("nextWakeupTime"),beginSel=sel_registerName("beginExternalUpdate:usingSoftwareRenderer:"),
  canSel=sel_registerName("canUpdateWithFlags:"),deltaSel=sel_registerName("vblDelta");
 Method wake=display?class_getInstanceMethod(display,wakeSel):nullptr,begin=display?class_getInstanceMethod(display,beginSel):nullptr,
  can=display?class_getInstanceMethod(display,canSel):nullptr,delta=display?class_getInstanceMethod(display,deltaSel):nullptr;
 if(!wake || !begin || method_getTypeEncoding(wake)[0]!='d' || method_getNumberOfArguments(begin)!=4) {
  fprintf(stderr,"T30MaliMetal: free wakeup: CAWindowServerDisplay lacks %s\n",!wake?"nextWakeupTime":"beginExternalUpdate:usingSoftwareRenderer:");
  return;
 }
 static auto wakeGrid=reinterpret_cast<double(*)(id,SEL)>(method_getImplementation(wake));
 static auto beginOriginal=reinterpret_cast<uint64_t(*)(id,SEL,void *,uint64_t)>(method_getImplementation(begin));
 method_setImplementation(begin,imp_implementationWithBlock(^uint64_t(id self,void *update,uint64_t software) {
  // The update's start is SkyLight's last ask before it, where its update callback began (the callback prepares for 0.8 ms before
  // this, kc290): updates a refresh apart from there are a refresh apart here too.
  const uint64_t now=mach_absolute_time(),asked=gLastAsk.load(std::memory_order_relaxed);
  gUpdateBegan.store(asked && now-asked<hostTicks(0.003)?asked:now,std::memory_order_relaxed);
  if(gStartRule.load(std::memory_order_relaxed)==StartSteady) {
   os_unfair_lock_lock(&gPaceLock);
   const bool known=takeRefresh(refresh);
   gPace.begin(hostSeconds(now));
   static int told=-1;
   if(told!=known) {
    told=known;
    fprintf(stderr,"T30MaliMetal: the slots lie on %s\n",known?"the panel's own refresh":"QuartzCore's grid (no machdep.t30_refresh)");
   }
   os_unfair_lock_unlock(&gPaceLock);
  }
  return beginOriginal(self,beginSel,update,software);
 }));
 method_setImplementation(wake,imp_implementationWithBlock(^double(id self) {
  const double grid=wakeGrid(self,wakeSel);
  const int rule=gStartRule.load(std::memory_order_relaxed);
  if(rule==StartSteady) {
   os_unfair_lock_lock(&gPaceLock);
   const double now=hostSeconds(mach_absolute_time());
   if(gPace.panel && now-gPace.tick>1)takeRefresh(refresh);      // after a rest: a clock carried on for minutes is off by milliseconds
   const double answer=gPace.answer(grid,now);
   os_unfair_lock_unlock(&gPaceLock);
   return answer;
  }
  gLastAsk.store(mach_absolute_time(),std::memory_order_relaxed);
  const uint64_t began=gUpdateBegan.load(std::memory_order_relaxed);
  if(grid<=0 || !began || rule!=StartFree)return grid;
  const double now=hostSeconds(mach_absolute_time()),start=hostSeconds(began);
  if(now-start>1.0)return grid;
  // SkyLight (WS::Updater::UpdateDisplays) adds its updater delay (0.5 ms) to the answer and updates at once only when the last update
  // is more than 1.25 frames before that; otherwise it schedules the update for then. Told "now" once a refresh had passed, it put the
  // update off until 1.25 frames after the last, and updates came 10 ms apart (kc288). Before the due time the answer is the due time
  // less the delay, when SkyLight's timer fires; from then on it is the least that is 1.25 frames past the last start (and 1 ms over),
  // so SkyLight updates at once. With "now" plus 1.25 frames, a wakeup with nothing new to draw put the next one 11 ms off, and a
  // tenth of the updates came 20 ms apart (kc291).
  const double due=start+refresh-0.0005,ahead=start+1.25*refresh+0.001;
  if(now<due)return due<grid?due:grid;
  return now>ahead?now:ahead;
 }));
 const char *type=can?method_getTypeEncoding(can):nullptr;
 if(type && (type[0]=='B' || type[0]=='c') && method_getNumberOfArguments(can)==3 && delta && method_getTypeEncoding(delta)[0]=='Q') {
  static auto deltaOriginal=reinterpret_cast<uint64_t(*)(id,SEL)>(method_getImplementation(delta));
  method_setImplementation(delta,imp_implementationWithBlock(^uint64_t(id self) {
   const uint64_t length=deltaOriginal(self,deltaSel);
   if(gStartRule.load(std::memory_order_relaxed)==StartSteady) {
    os_unfair_lock_lock(&gPaceLock);
    gPace.timing=hostSeconds(mach_absolute_time());
    os_unfair_lock_unlock(&gPaceLock);
   }
   return length;
  }));
  static auto canOriginal=reinterpret_cast<BOOL(*)(id,SEL,uint32_t)>(method_getImplementation(can));
  method_setImplementation(can,imp_implementationWithBlock(^BOOL(id self,uint32_t flags) {
   const BOOL yes=canOriginal(self,canSel,flags);
   if(gStartRule.load(std::memory_order_relaxed)==StartSteady) {
    os_unfair_lock_lock(&gPaceLock);
    gPace.canUpdate(yes,hostSeconds(mach_absolute_time()));
    os_unfair_lock_unlock(&gPaceLock);
   }
   return yes;
  }));
  canAsk=true;
 } else fprintf(stderr,"T30MaliMetal: CAWindowServerDisplay lacks canUpdateWithFlags: or vblDelta, no steady slots\n");
 installed=true;
 fprintf(stderr,"T30MaliMetal: a refresh is %.2f ms\n",refresh*1e3);
 setStartRule(rule,phase);
}

// The switches in WindowServer: from the boot arguments, or, where the root-owned file /private/var/t30metal/pace exists, from it ("triple", and one of
// "wakeup" and "steady", each on when named; "steady" goes before "wakeup"). "steady9" puts the slots 9 ms after the panel's refresh; without a number
// they lie at 14 ms, just after a finger's move has been taken in (kern.t30_touch_pace 12 ms and up to 2.4 ms of work). The file is read again at the notification org.t30.metal.pace (notifyutil -p), so they change while the desktop runs.
static void applyPace() {
 char text[1024]={};size_t size=sizeof(text)-1;
 static int triple=0,rule=StartOnGrid;
 static double phase=0.014;
 bool wantTriple=false;
 int wantRule=StartOnGrid;
 double wantPhase=0.014;
 if(FILE *file=fopen("/private/var/t30metal/pace","r")) {
  text[fread(text,1,size,file)]=0;fclose(file);
  wantTriple=strstr(text,"triple");
  if(strstr(text,"wakeup"))wantRule=StartFree;
  if(const char *word=strstr(text,"steady")) {
   wantRule=StartSteady;
   if(word[6]>='0' && word[6]<='9')wantPhase=atof(word+6)/1e3;
  }
 } else if(!sysctlbyname("kern.bootargs",text,&size,nullptr,0)) {
  wantTriple=strstr(text,"ca-triple-buffer=1");
  if(strstr(text,"ca-free-wakeup=1"))wantRule=StartFree;
 }
 if(wantTriple!=triple)setTripleBuffer(triple=wantTriple);
 if(wantRule!=rule || wantPhase!=phase)setStartRule(rule=wantRule,phase=wantPhase);
}
__attribute__((constructor)) static void paceFromSettings() {
 if(strcmp(getprogname(),"WindowServer"))return;
 applyPace();
 static int token;
 notify_register_dispatch("org.t30.metal.pace",&token,dispatch_queue_create("org.t30.metal.pace",DISPATCH_QUEUE_SERIAL),^(int){applyPace();});
}
