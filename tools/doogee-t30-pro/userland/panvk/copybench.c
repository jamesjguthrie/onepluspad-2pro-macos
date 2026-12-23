/* SPDX-License-Identifier: MIT */
/* copybench: why a plain full-screen copy takes ~17 ms on the desktop and 2.5 ms in gpubench. Copies 2560x1600 B8G8R8A8 with one draw
 * (texelFetch) in every mix of: source and target tiled (the driver's layout) / linear in the driver's memory / linear in imported pages
 * of the caller's (as the desktop's IOSurfaces); with and without an RGBA16F scratch target beside it (cleared, not stored); target loaded
 * first or not. The result of each mix is compared pixel by pixel. "COPYBENCH|" lines, then "COPYBENCH: PASSED/FAILED n/m".
 * Then "kill" cases, two targets each: an upper full draw that leaves the second target alone (no output, or its writes masked) must not
 * lose what a lower draw, a load or a clear put there. Runs = 0: those alone. PAN_KILL_OVER_UNTOUCHED=0: the driver's rule before metal30.
 * usage: copybench driver.dylib [runs=8] */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "rect_vert.h"
#include "flat_frag.h"
#include "cb_fetch.h"
#include "kr_two.h"
#define W 2560u
#define H 1600u
#define BYTES (W * H * 4ull)
enum { HOST = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, TILED = 0, LINEAR, IMPORTED, KINDS };
static const char *const kind_name[] = { "tiled", "linear", "imported" };
#define FNS(X) X(vkGetDeviceQueue) X(vkCreateBuffer) X(vkGetBufferMemoryRequirements) X(vkAllocateMemory) X(vkBindBufferMemory) X(vkMapMemory) \
   X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkResetCommandBuffer) X(vkCreateFence) \
   X(vkWaitForFences) X(vkResetFences) X(vkQueueSubmit) X(vkCmdPipelineBarrier) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) \
   X(vkCmdPushConstants) X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdDraw) X(vkCmdBeginRendering) X(vkCmdEndRendering) \
   X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkCmdClearColorImage) X(vkCreateImage) X(vkCreateImageView) \
   X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkGetImageSubresourceLayout) X(vkCreateSampler) X(vkCreateShaderModule) \
   X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkCreateGraphicsPipelines) X(vkCreateDescriptorPool) \
   X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkDeviceWaitIdle) X(vkInvalidateMappedMemoryRanges) X(vkFlushMappedMemoryRanges)
#define D(n) static PFN_##n n;
FNS(D)
static PFN_vkGetMemoryHostPointerPropertiesEXT hostprops;
static VkDevice dev; static VkQueue queue; static VkCommandBuffer cb, cbs[2]; static VkFence fence; static VkPhysicalDeviceMemoryProperties mp;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static int cmpd(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
static void die(const char *what, long r) { printf("COPYBENCH: FAILED %s (%ld)\n", what, r); exit(1); }
static void ok(VkResult r, const char *what) { if (r) die(what, r); }
static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if ((bits >> i & 1) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
   die("no memory type", bits); return 0;
}
static VkDeviceMemory import(uint64_t bytes)
{
   void *p = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0); if (p == MAP_FAILED) die("mmap", 0);
   memset(p, 0, bytes);
   VkMemoryHostPointerPropertiesEXT hp = { VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT }; ok(hostprops(dev, HOST, p, &hp), "host pointer properties");
   if (!hp.memoryTypeBits) die("no type for the pages", 0);
   VkImportMemoryHostPointerInfoEXT ii = { VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, .handleType = HOST, .pHostPointer = p };
   VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &ii, .allocationSize = bytes, .memoryTypeIndex = (uint32_t)__builtin_ctz(hp.memoryTypeBits) };
   VkDeviceMemory m; ok(vkAllocateMemory(dev, &ai, NULL, &m), "import");
   /* the CPU's lines of the pages leave its caches before the GPU, which does not snoop them, uses the pages */
   VkMappedMemoryRange r = { VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = m, .size = VK_WHOLE_SIZE };
   ok(vkFlushMappedMemoryRanges(dev, 1, &r), "flush"); ok(vkInvalidateMappedMemoryRanges(dev, 1, &r), "invalidate"); return m;
}
struct img { VkImage i; VkImageView v; };
static struct img image(int kind, VkFormat f)
{
   struct img o;
   VkExternalMemoryImageCreateInfo xi = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, .handleTypes = HOST };
   VkImageCreateInfo ic = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = kind == IMPORTED ? &xi : NULL, .imageType = VK_IMAGE_TYPE_2D, .format = f,
      .extent = { W, H, 1 }, .mipLevels = 1, .arrayLayers = 1, .samples = 1, .tiling = kind ? VK_IMAGE_TILING_LINEAR : VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
   ok(vkCreateImage(dev, &ic, NULL, &o.i), "image");
   VkMemoryRequirements r; vkGetImageMemoryRequirements(dev, o.i, &r); VkDeviceMemory m;
   if (kind == IMPORTED) m = import((r.size + 16383) & ~16383ull);
   else { VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
      ok(vkAllocateMemory(dev, &ai, NULL, &m), "image memory"); }
   ok(vkBindImageMemory(dev, o.i, m, 0), "bind");
   if (kind) { VkImageSubresource s = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0 }; VkSubresourceLayout l; vkGetImageSubresourceLayout(dev, o.i, &s, &l);
      printf("COPYBENCH| %s image: %llu bytes a row, offset %llu\n", kind_name[kind], (unsigned long long)l.rowPitch, (unsigned long long)l.offset); }
   VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = o.i, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = f, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
   ok(vkCreateImageView(dev, &vi, NULL, &o.v), "view"); return o;
}
static VkBuffer buffer(uint32_t **p)
{
   VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = BYTES, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT };
   VkBuffer b; ok(vkCreateBuffer(dev, &bi, NULL, &b), "buffer"); VkMemoryRequirements r; vkGetBufferMemoryRequirements(dev, b, &r);
   VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
   VkDeviceMemory m; ok(vkAllocateMemory(dev, &ai, NULL, &m), "buffer memory"); ok(vkBindBufferMemory(dev, b, m, 0), "bind buffer");
   ok(vkMapMemory(dev, m, 0, VK_WHOLE_SIZE, 0, (void **)p), "map"); return b;
}
static void begin(void)
{
   vkResetCommandBuffer(cb, 0); VkCommandBufferBeginInfo b = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
   ok(vkBeginCommandBuffer(cb, &b), "begin");
}
static double finish(void)
{
   ok(vkEndCommandBuffer(cb), "end"); vkResetFences(dev, 1, &fence); VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1u + (cb != cbs[0]), .pCommandBuffers = cbs };
   const double t = now(); ok(vkQueueSubmit(queue, 1, &si, fence), "submit"); ok(vkWaitForFences(dev, 1, &fence, VK_TRUE, 20000000000ull), "wait"); return now() - t;
}
/* everything stays in GENERAL: one full barrier between uses */
static void to_general(VkImage i)
{
   VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = i, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}
static void full(void)
{
   VkMemoryBarrier b = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT };
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b, 0, NULL, 0, NULL);
}
static VkPipelineLayout pl;
static VkPipeline pipeline2(const uint32_t *fs, size_t n, int scratch, VkFormat second, VkColorComponentFlags mask)
{
   VkShaderModule m[2]; VkShaderModuleCreateInfo si = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(rect_vert), .pCode = rect_vert };
   ok(vkCreateShaderModule(dev, &si, NULL, &m[0]), "module"); si.codeSize = n; si.pCode = fs; ok(vkCreateShaderModule(dev, &si, NULL, &m[1]), "module");
   VkPipelineShaderStageCreateInfo st[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = m[0], .pName = "main" },
      { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = m[1], .pName = "main" } };
   VkPipelineVertexInputStateCreateInfo vin = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
   VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
   VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1 };
   VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1 };
   VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = 1 };
   VkPipelineColorBlendAttachmentState ba[2] = { { .colorWriteMask = 0xf }, { .colorWriteMask = mask } };
   VkPipelineColorBlendStateCreateInfo bs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1u + (scratch != 0), .pAttachments = ba };
   VkDynamicState dy[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
   VkPipelineDynamicStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dy };
   VkFormat f[2] = { VK_FORMAT_B8G8R8A8_UNORM, second };
   VkPipelineRenderingCreateInfo ri = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1u + (scratch != 0), .pColorAttachmentFormats = f };
   VkGraphicsPipelineCreateInfo gi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .stageCount = 2, .pStages = st, .pVertexInputState = &vin, .pInputAssemblyState = &ia,
      .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &bs, .pDynamicState = &ds, .layout = pl };
   VkPipeline p; ok(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gi, NULL, &p), "pipeline"); return p;
}
static VkPipeline pipeline(const uint32_t *fs, size_t n, int scratch) { return pipeline2(fs, n, scratch, VK_FORMAT_R16G16B16A16_SFLOAT, 0); }

/* the kill cases. ONE: the shader has no second output; MASKED: it has, the target's writes are off; BOTH writes both */
enum { NONE, ONE, MASKED, BOTH };
static const struct kill { const char *name; int load, inset, split, draws[3]; } kills[] = {
   { "second target loaded, not written", 1, 0, 0, { ONE } },
   { "second target loaded, writes masked", 1, 0, 0, { MASKED } },
   { "second target cleared, not written", 0, 0, 0, { ONE } },
   { "second target cleared, writes masked", 0, 0, 0, { MASKED } },
   { "drawn, then not written", 0, 0, 0, { BOTH, ONE } },
   { "drawn, then writes masked", 0, 0, 0, { BOTH, MASKED } },
   { "drawn, then not written twice", 0, 0, 0, { BOTH, ONE, ONE } },
   { "not written, drawn, not written", 0, 0, 0, { ONE, BOTH, ONE } },
   { "not written, then drawn", 0, 0, 0, { ONE, BOTH } },
   { "cleared inside a loaded border, not written", 0, 1, 0, { ONE } },
   { "drawn inside a loaded border, then not written", 0, 1, 0, { BOTH, ONE } },
   { "loaded inside a loaded border, not written", 1, 1, 0, { ONE } },
   { "drawn, pass split, then not written", 0, 0, 1, { BOTH, ONE } },
   { "drawn, pass split, then writes masked", 0, 0, 1, { BOTH, MASKED } },
   { "cleared, pass split, not written", 0, 0, 1, { NONE, ONE } },
};
static int killcase(const struct kill *k, const struct img *t, const VkPipeline *pipe, VkBuffer db, const uint32_t *down)
{
   /* 8-bit values that come back exactly; B8G8R8A8 in memory = 0xAARRGGBB */
   static const float colour[3][4] = { { 1, 0, 0.2f, 1 }, { 0.4f, 1, 0, 1 }, { 0, 0.6f, 1, 1 } };
   static const uint32_t first[3] = { 0xffff0033, 0xff66ff00, 0xff0099ff }, second[3] = { 0xff00ff33, 0xffff6600, 0xff9900ff };
   const uint32_t before = 0xffcc3399, cleared = 0xff336699;      /* contents before the pass; the second target's clear */
   const VkClearColorValue c0 = { .float32 = { 0.8f, 0.2f, 0.6f, 1 } }; const VkClearValue c1 = { .color.float32 = { 0.2f, 0.4f, 0.6f, 1 } };
   const VkImageSubresourceRange all = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
   const uint32_t in = k->inset ? 37 : 0; const VkRect2D area = { { (int)in, (int)in }, { W - 2 * in, H - 2 * in } };
   uint32_t want[2] = { before, k->load ? before : cleared }; int bad = 0;
   cb = cbs[0]; begin(); full(); for (int i = 0; i < 2; i++) vkCmdClearColorImage(cb, t[i].i, VK_IMAGE_LAYOUT_GENERAL, &c0, 1, &all); full(); finish();
   begin(); full();
   VkRenderingAttachmentInfo a[2] = { { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = t[0].v, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE },
      { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = t[1].v, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = k->load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue = c1 } };
   VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO, .flags = k->split ? VK_RENDERING_SUSPENDING_BIT : 0, .renderArea = area, .layerCount = 1, .colorAttachmentCount = 2, .pColorAttachments = a };
   vkCmdBeginRendering(cb, &ri);
   for (int d = 0; d < 3; d++) {
      if (d == 1 && k->split) {
         vkCmdEndRendering(cb); ok(vkEndCommandBuffer(cb), "end"); cb = cbs[1]; begin();
         ri.flags = VK_RENDERING_RESUMING_BIT; vkCmdBeginRendering(cb, &ri);
      }
      if (k->draws[d] == NONE) continue;
      vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe[k->draws[d]]);
      const VkViewport v = { 0, 0, W, H, 0, 1 }; vkCmdSetViewport(cb, 0, 1, &v); vkCmdSetScissor(cb, 0, 1, &area);
      float push[8] = { -1, -1, 1, 1 }; memcpy(push + 4, colour[d], 16); vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, push);
      vkCmdDraw(cb, 6, 1, 0, 0);
      want[0] = first[d]; if (k->draws[d] == BOTH) want[1] = second[d];
   }
   vkCmdEndRendering(cb); full(); finish(); cb = cbs[0];
   const VkBufferImageCopy whole = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { W, H, 1 } };
   for (int i = 0; i < 2; i++) {
      begin(); full(); vkCmdCopyImageToBuffer(cb, t[i].i, VK_IMAGE_LAYOUT_GENERAL, db, 1, &whole); full(); finish();
      unsigned long wrong = 0; uint32_t got = 0;
      for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < W; x++) {
         const uint32_t p = down[y * W + x], e = x >= in && x < W - in && y >= in && y < H - in ? want[i] : before;
         if (p != e && !wrong++) got = p;
      }
      if (wrong) { bad = 1; printf("COPYBENCH| kill: %s: target %d WRONG PIXELS %lu, first %08x, want %08x\n", k->name, i + 1, wrong, got, want[i]); }
   }
   if (!bad) printf("COPYBENCH| kill: %s: ok\n", k->name);
   fflush(stdout); return bad;
}

int main(int argc, char **argv)
{
   setenv("PAN_I_WANT_A_BROKEN_VULKAN_DRIVER", "1", 0); setenv("MESA_SHADER_CACHE_DISABLE", "1", 0); setenv("T30_HOST_IMPORT", "1", 1);
   int runs = argc > 2 ? atoi(argv[2]) : 8; if (runs < 0) runs = 0; if (runs > 64) runs = 64;
   void *h = dlopen(argc > 1 ? argv[1] : "/private/var/t30pay/lib/libvulkan_panfrost.dylib", RTLD_NOW); if (!h) { printf("%s\n", dlerror()); die("dlopen", 0); }
   PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vk_icdGetInstanceProcAddr"); if (!gipa) die("no entry", 0);
   VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 }; VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
   VkInstance inst; ok(((PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance"))(&ici, NULL, &inst), "instance");
#define I(n) PFN_##n n = (PFN_##n)gipa(inst, #n)
   I(vkEnumeratePhysicalDevices); I(vkGetPhysicalDeviceProperties); I(vkGetPhysicalDeviceMemoryProperties); I(vkCreateDevice); I(vkGetDeviceProcAddr); I(vkEnumerateDeviceExtensionProperties);
   uint32_t n = 1; VkPhysicalDevice pd; vkEnumeratePhysicalDevices(inst, &n, &pd); if (!n) die("no GPU", 0);
   VkPhysicalDeviceProperties pr; vkGetPhysicalDeviceProperties(pd, &pr); vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   n = 0; vkEnumerateDeviceExtensionProperties(pd, NULL, &n, NULL); VkExtensionProperties *ex = calloc(n, sizeof *ex); vkEnumerateDeviceExtensionProperties(pd, NULL, &n, ex);
   uint32_t have = 0; for (uint32_t i = 0; i < n; i++) have |= !strcmp(ex[i].extensionName, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
   printf("COPYBENCH| device \"%s\", %ux%u, %d runs each, imported pages %s\n", pr.deviceName, W, H, runs, have ? "yes" : "NOT OFFERED: left out");
   float prio = 1; VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &prio };
   VkPhysicalDeviceDynamicRenderingFeatures dr = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES, .dynamicRendering = VK_TRUE };
   const char *en[] = { VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME };
   VkDeviceCreateInfo di = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &dr, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi, .enabledExtensionCount = have, .ppEnabledExtensionNames = en };
   ok(vkCreateDevice(pd, &di, NULL, &dev), "device");
#define L(x) if (!(x = (PFN_##x)vkGetDeviceProcAddr(dev, #x))) die("no " #x, 0);
   FNS(L)
   hostprops = (PFN_vkGetMemoryHostPointerPropertiesEXT)vkGetDeviceProcAddr(dev, "vkGetMemoryHostPointerPropertiesEXT");
   vkGetDeviceQueue(dev, 0, 0, &queue);
   VkCommandPoolCreateInfo pi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT }; VkCommandPool pool; ok(vkCreateCommandPool(dev, &pi, NULL, &pool), "pool");
   VkCommandBufferAllocateInfo ca = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .commandBufferCount = 2 }; ok(vkAllocateCommandBuffers(dev, &ca, cbs), "command buffer"); cb = cbs[0];
   VkFenceCreateInfo fi = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; ok(vkCreateFence(dev, &fi, NULL, &fence), "fence");

   const int kinds = have ? KINDS : IMPORTED;
   struct img src[KINDS], dst[KINDS], scratch = image(TILED, VK_FORMAT_R16G16B16A16_SFLOAT);
   for (int k = 0; k < kinds; k++) { src[k] = image(k, VK_FORMAT_B8G8R8A8_UNORM); dst[k] = image(k, VK_FORMAT_B8G8R8A8_UNORM); }
   VkDescriptorSetLayoutBinding lb = { .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT };
   VkDescriptorSetLayoutCreateInfo li = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &lb }; VkDescriptorSetLayout dl; ok(vkCreateDescriptorSetLayout(dev, &li, NULL, &dl), "set layout");
   VkPushConstantRange pc = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32 };
   VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc }; ok(vkCreatePipelineLayout(dev, &pli, NULL, &pl), "layout");
   VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, KINDS }; VkDescriptorPoolCreateInfo dpi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = KINDS, .poolSizeCount = 1, .pPoolSizes = &ps };
   VkDescriptorPool dp; ok(vkCreateDescriptorPool(dev, &dpi, NULL, &dp), "descriptor pool");
   VkSamplerCreateInfo sc = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO }; VkSampler smp; ok(vkCreateSampler(dev, &sc, NULL, &smp), "sampler");
   VkDescriptorSet set[KINDS];
   for (int k = 0; k < kinds; k++) {
      VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp, .descriptorSetCount = 1, .pSetLayouts = &dl }; ok(vkAllocateDescriptorSets(dev, &ai, &set[k]), "set");
      VkDescriptorImageInfo ii = { smp, src[k].v, VK_IMAGE_LAYOUT_GENERAL };
      VkWriteDescriptorSet w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set[k], .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii }; vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
   }
   /* flat[2]: the scratch is written too, so the draw names both targets */
   VkPipeline copy[2], flat[3]; for (int s = 0; s < 2; s++) { copy[s] = pipeline(cb_fetch, sizeof cb_fetch, s); flat[s] = pipeline(flat_frag, sizeof flat_frag, s); }
   flat[2] = pipeline2(kr_two, sizeof kr_two, 1, VK_FORMAT_R16G16B16A16_SFLOAT, 0xf);

   /* the sources' contents: every pixel its own value, not compressible to a flat tile */
   uint32_t *up, *down; VkBuffer ub = buffer(&up), db = buffer(&down);
   for (uint32_t i = 0; i < W * H; i++) up[i] = i * 2654435761u;
   const VkBufferImageCopy whole = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { W, H, 1 } };
   begin(); to_general(scratch.i);
   for (int k = 0; k < kinds; k++) { to_general(src[k].i); to_general(dst[k].i); vkCmdCopyBufferToImage(cb, ub, src[k].i, VK_IMAGE_LAYOUT_GENERAL, 1, &whole); }
   full(); finish(); begin(); double empty = finish(); printf("COPYBENCH| empty submit %.2f ms\n", empty);
   printf("COPYBENCH| %-9s %-9s %-8s %-5s %8s %8s\n", "source", "target", "scratch", "load", "min ms", "median");
   unsigned good = 0, bad = 0; const VkClearColorValue zero = { .float32 = { 0, 0, 0, 0 } }; const VkImageSubresourceRange all = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
   for (int s = -1; s < (runs ? kinds : -1); s++) for (int d = 0; d < kinds; d++) for (int x = 0; x < (s < 0 ? 3 : 2); x++) for (int l = 0; l < 2; l++) {   /* s -1: a flat colour, no source */
      double t[64];
      begin(); full(); vkCmdClearColorImage(cb, dst[d].i, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all); full(); finish();
      for (int r = 0; r < runs; r++) {
         begin(); full();
         VkRenderingAttachmentInfo a[2] = { { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = dst[d].v, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
               .loadOp = l ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE },
            { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = scratch.v, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE } };
         VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { W, H } }, .layerCount = 1, .colorAttachmentCount = 1u + (x != 0), .pColorAttachments = a };
         vkCmdBeginRendering(cb, &ri); vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s < 0 ? flat[x] : copy[x]);
         vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &set[s < 0 ? 0 : s], 0, NULL);
         const VkViewport v = { 0, 0, W, H, 0, 1 }; const VkRect2D sr = { { 0, 0 }, { W, H } }; vkCmdSetViewport(cb, 0, 1, &v); vkCmdSetScissor(cb, 0, 1, &sr);
         const float push[8] = { -1, -1, 1, 1, 0, 1, 0, 1 }; vkCmdPushConstants(cb, pl, pc.stageFlags, 0, sizeof push, push);
         vkCmdDraw(cb, 6, 1, 0, 0); vkCmdEndRendering(cb); full(); t[r] = finish();
      }
      memset(down, 0x77, BYTES); begin(); full(); vkCmdCopyImageToBuffer(cb, dst[d].i, VK_IMAGE_LAYOUT_GENERAL, db, 1, &whole); full(); finish();
      unsigned long wrong = 0; for (uint32_t i = 0; i < W * H; i++) wrong += down[i] != (s < 0 ? 0xff00ff00u : up[i]);
      if (wrong) bad++; else good++;
      qsort(t, (size_t)runs, sizeof *t, cmpd);
      printf("COPYBENCH| %-9s %-9s %-8s %-5s %8.2f %8.2f", s < 0 ? "(flat)" : kind_name[s], kind_name[d], x == 2 ? "written" : x ? "yes" : "no", l ? "yes" : "no", t[0], t[runs / 2]);
      if (wrong) printf("  WRONG PIXELS %lu", wrong);
      printf("\n"); fflush(stdout);
   }
   const VkFormat f8 = VK_FORMAT_B8G8R8A8_UNORM;
   const VkPipeline kp[4] = { [ONE] = pipeline2(flat_frag, sizeof flat_frag, 1, f8, 0), [MASKED] = pipeline2(kr_two, sizeof kr_two, 1, f8, 0), [BOTH] = pipeline2(kr_two, sizeof kr_two, 1, f8, 0xf) };
   for (int k = 0; k < kinds && k < IMPORTED; k++) {
      printf("COPYBENCH| kill cases, %s targets\n", kind_name[k]);
      const struct img two[2] = { dst[k], src[k] };
      for (unsigned i = 0; i < sizeof kills / sizeof *kills; i++) if (killcase(&kills[i], two, kp, db, down)) bad++; else good++;
   }
   vkDeviceWaitIdle(dev); printf("COPYBENCH: %s %u/%u\n", bad ? "FAILED" : "PASSED", good, good + bad); return bad != 0;
}
