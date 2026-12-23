/* SPDX-License-Identifier: MIT */
/* cleantile: do the tiles a pass draws nothing on keep, or get, the right contents? Small draws on large targets in every mix of load, store,
 * scratch target, render area, split pass and depth, each target read back and compared pixel by pixel; then the time of a small draw on a
 * loaded and stored linear 2560x1600 target beside a cleared scratch nothing stores (WindowServer's pass).
 * usage: cleantile [driver.dylib]   CLEANTILE_ONLY=tiling,size,area,clear,scratch,depth,split,draws as 8 digits: that case alone   PAN_SKIP_UNSTORED_CLEARS=0: the driver as it was before */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "ct_vert.h"
#include "ct_frag.h"
#define SAY(...) do { printf("CLEANTILE| " __VA_ARGS__); printf("\n"); fflush(stdout); } while (0)
#define DIE(...) do { printf("CLEANTILE: FAILED " __VA_ARGS__); printf("\n"); exit(1); } while (0)
#define OK(x) do { VkResult r_ = (x); if (r_) DIE("%s: %d", #x, r_); } while (0)
#define FNS(X) X(vkGetDeviceQueue) X(vkCreateImage) X(vkGetImageMemoryRequirements) X(vkAllocateMemory) X(vkBindImageMemory) X(vkCreateImageView) \
   X(vkCreateBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkMapMemory) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) \
   X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdPipelineBarrier) X(vkCmdBeginRendering) X(vkCmdEndRendering) X(vkCmdBindPipeline) \
   X(vkCmdPushConstants) X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdDraw) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkCreateFence) \
   X(vkWaitForFences) X(vkResetFences) X(vkQueueSubmit) X(vkCreateShaderModule) X(vkCreatePipelineLayout) X(vkCreateGraphicsPipelines)
#define D(n) static PFN_##n n;
FNS(D)
static VkDevice dev; static VkQueue queue; static VkCommandBuffer cb[4]; static VkFence fence; static VkPhysicalDeviceMemoryProperties mp;
static VkPipelineLayout pl; static VkPipeline pipe_[2][2]; /* [scratch][depth] */
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static int cmpd(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }
static VkDeviceMemory memory(VkMemoryRequirements mr, VkMemoryPropertyFlags want)
{
   uint32_t t = 0; while (t < mp.memoryTypeCount && !((mr.memoryTypeBits >> t & 1) && (mp.memoryTypes[t].propertyFlags & want) == want)) t++;
   if (t == mp.memoryTypeCount) DIE("no memory type");
   VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t };
   VkDeviceMemory m; OK(vkAllocateMemory(dev, &ai, NULL, &m)); return m;
}
struct img { VkImage i; VkImageView v; VkBuffer in, out; void *pin, *pout; };
struct set { uint32_t w, h; struct img c, s, z; };
static void *buffer(VkDeviceSize n, VkBufferUsageFlags u, VkBuffer *b)
{
   VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = u }; OK(vkCreateBuffer(dev, &bi, NULL, b));
   VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, *b, &mr);
   VkDeviceMemory m = memory(mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   void *p; OK(vkBindBufferMemory(dev, *b, m, 0)); OK(vkMapMemory(dev, m, 0, VK_WHOLE_SIZE, 0, &p)); return p;
}
static struct img target(uint32_t w, uint32_t h, VkFormat f, VkImageTiling tl, unsigned bpp)
{
   struct img o = { 0 }; const int z = f == VK_FORMAT_D32_SFLOAT;
   VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f, .extent = { w, h, 1 }, .mipLevels = 1,
      .arrayLayers = 1, .samples = 1, .tiling = tl, .usage = z ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
      : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
   OK(vkCreateImage(dev, &ii, NULL, &o.i)); VkMemoryRequirements mr; vkGetImageMemoryRequirements(dev, o.i, &mr);
   OK(vkBindImageMemory(dev, o.i, memory(mr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT), 0));
   VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = o.i, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = f,
      .subresourceRange = { z ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
   OK(vkCreateImageView(dev, &vi, NULL, &o.v));
   if (!z) { o.pin = buffer((VkDeviceSize)w * h * bpp, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &o.in);
             o.pout = buffer((VkDeviceSize)w * h * bpp, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &o.out); }
   return o;
}
static struct set make(uint32_t w, uint32_t h, VkImageTiling tl)
{
   struct set s = { w, h, target(w, h, VK_FORMAT_B8G8R8A8_UNORM, tl, 4), target(w, h, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_TILING_OPTIMAL, 8),
                    target(w, h, VK_FORMAT_D32_SFLOAT, VK_IMAGE_TILING_OPTIMAL, 4) };
   for (uint32_t i = 0; i < w * h; i++) { ((uint32_t *)s.c.pin)[i] = 0xff000000u | (i * 2654435761u >> 8);
                                          ((uint64_t *)s.s.pin)[i] = 0x3c00340038000000ull | (i & 0x3ff); }
   return s;
}
static void begin(VkCommandBuffer c) { VkCommandBufferBeginInfo b = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }; OK(vkBeginCommandBuffer(c, &b)); }
static void all(VkCommandBuffer c)
{
   VkMemoryBarrier m = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT };
   vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &m, 0, NULL, 0, NULL);
}
static void general(VkCommandBuffer c, VkImage i, VkImageAspectFlags a)
{
   VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = i, .subresourceRange = { a, 0, 1, 0, 1 } };
   vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}
static double submit(unsigned from, unsigned n)
{
   VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = n, .pCommandBuffers = cb + from };
   OK(vkResetFences(dev, 1, &fence)); double t = now(); OK(vkQueueSubmit(queue, 1, &si, fence)); OK(vkWaitForFences(dev, 1, &fence, 1, 20000000000ull)); return now() - t;
}
enum { NONE, CLEAR_DROP, CLEAR_KEEP, LOAD_DROP, LOAD_KEEP, SCRATCHES };
static const char *const sname[] = { "no scratch", "scratch cleared, dropped", "scratch cleared, stored", "scratch loaded, dropped", "scratch loaded, stored" };
struct rect { uint32_t x0, y0, x1, y1; float z; int kill; };
struct push { float rect[4], c0[4], c1[4], z, kill; };
struct kase { int clear, scratch, depth, split, from, ndraw; VkRect2D area; const struct rect *r; };
static void pass(const struct set *s, const struct kase *k, unsigned half, VkCommandBuffer c)
{
   VkRenderingAttachmentInfo a[2] = {
      { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = s->c.v, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = k->clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue.color.float32 = { 1, 0, 1, 1 } },
      { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = s->s.v, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = k->scratch == CLEAR_DROP || k->scratch == CLEAR_KEEP ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
        .storeOp = k->scratch == CLEAR_KEEP || k->scratch == LOAD_KEEP ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE, .clearValue.color.float32 = { 0.5f, 0, 1, 0.25f } } };
   VkRenderingAttachmentInfo z = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = s->z.v, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .clearValue.depthStencil.depth = 0.5f };
   VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO, .flags = !k->split ? 0 : half ? VK_RENDERING_RESUMING_BIT : VK_RENDERING_SUSPENDING_BIT, .renderArea = k->area, .layerCount = 1,
      .colorAttachmentCount = k->scratch ? 2 : 1, .pColorAttachments = a, .pDepthAttachment = k->depth ? &z : NULL };
   vkCmdBeginRendering(c, &ri);
   VkViewport vp = { 0, 0, s->w, s->h, 0, 1 }; vkCmdSetViewport(c, 0, 1, &vp); vkCmdSetScissor(c, 0, 1, &k->area); vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_[k->scratch != 0][k->depth]);
   for (int i = k->from; i < k->ndraw; i++) {
      if (k->split && (i & 1) != (int)half) continue;
      const struct rect *r = &k->r[i];
      struct push p = { { 2.f * r->x0 / s->w - 1, 2.f * r->y0 / s->h - 1, 2.f * r->x1 / s->w - 1, 2.f * r->y1 / s->h - 1 }, { 0, (i + 1) / 5.f, 0, 1 }, { 0.125f * (i + 1), 1, 0, 1 }, r->z, r->kill };
      vkCmdPushConstants(c, pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(p), &p); vkCmdDraw(c, 6, 1, 0, 0);
   }
   vkCmdEndRendering(c);
}
static uint32_t half_[9] = { 0, 0x3000, 0x3400, 0x3600, 0x3800 }; /* 0.125 * n */
static unsigned run(const struct set *s, const struct kase *k, const char *what)
{
   VkBufferImageCopy bc = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { s->w, s->h, 1 } };
   begin(cb[0]); general(cb[0], s->c.i, VK_IMAGE_ASPECT_COLOR_BIT); general(cb[0], s->s.i, VK_IMAGE_ASPECT_COLOR_BIT); general(cb[0], s->z.i, VK_IMAGE_ASPECT_DEPTH_BIT);
   vkCmdCopyBufferToImage(cb[0], s->c.in, s->c.i, VK_IMAGE_LAYOUT_GENERAL, 1, &bc); vkCmdCopyBufferToImage(cb[0], s->s.in, s->s.i, VK_IMAGE_LAYOUT_GENERAL, 1, &bc); all(cb[0]); OK(vkEndCommandBuffer(cb[0]));
   begin(cb[1]); pass(s, k, 0, cb[1]); OK(vkEndCommandBuffer(cb[1])); begin(cb[2]); if (k->split) pass(s, k, 1, cb[2]); OK(vkEndCommandBuffer(cb[2]));
   begin(cb[3]); all(cb[3]); vkCmdCopyImageToBuffer(cb[3], s->c.i, VK_IMAGE_LAYOUT_GENERAL, s->c.out, 1, &bc); vkCmdCopyImageToBuffer(cb[3], s->s.i, VK_IMAGE_LAYOUT_GENERAL, s->s.out, 1, &bc); all(cb[3]); OK(vkEndCommandBuffer(cb[3]));
   submit(0, 4);
   const int keep = k->scratch == CLEAR_KEEP || k->scratch == LOAD_KEEP; unsigned bad0 = 0, bad1 = 0, fx = 0, fy = 0; uint32_t got = 0, exp = 0;
   for (uint32_t y = 0; y < s->h; y++) for (uint32_t x = 0; x < s->w; x++) {
      const uint32_t i = y * s->w + x, in = x >= (uint32_t)k->area.offset.x && x < k->area.offset.x + k->area.extent.width && y >= (uint32_t)k->area.offset.y && y < k->area.offset.y + k->area.extent.height;
      uint32_t e0 = ((uint32_t *)s->c.pin)[i]; uint64_t e1 = ((uint64_t *)s->s.pin)[i];
      if (in) {
         if (k->clear) e0 = 0xffff00ff;
         if (k->scratch == CLEAR_KEEP) e1 = 0x34003c0000003800ull;
         for (int half = 0; half < 2; half++) for (int d = k->from; d < k->ndraw; d++) { const struct rect *r = &k->r[d];
            if (k->split ? (d & 1) != half : half) continue;
            if (!r->kill && (!k->depth || r->z < 0.5f) && x >= r->x0 && x < r->x1 && y >= r->y0 && y < r->y1) { e0 = 0xff000000u | (51u * (d + 1)) << 8; e1 = 0x3c0000003c000000ull | half_[d + 1]; } }
      }
      const uint32_t g0 = ((uint32_t *)s->c.pout)[i]; if (g0 != e0 && !bad0++) { fx = x; fy = y; got = g0; exp = e0; }
      if (keep && ((uint64_t *)s->s.pout)[i] != e1 && !bad1++ && !bad0) { fx = x; fy = y; got = ((uint64_t *)s->s.pout)[i]; exp = e1; }
   }
   static unsigned told; if ((bad0 || bad1) && told++ < 12) SAY("WRONG %s, %s, %s%s%s, area %ux%u+%d+%d, %d draws: %u screen and %u scratch pixels, first at %u,%u: %08x, not %08x", what, k->clear ? "cleared" : "loaded", sname[k->scratch],
      k->depth ? ", depth" : "", k->split ? ", split" : "", k->area.extent.width, k->area.extent.height, k->area.offset.x, k->area.offset.y, k->ndraw - k->from, bad0, bad1, fx, fy, got, exp);
   return bad0 || bad1;
}
int main(int argc, char **argv)
{
   void *h = dlopen(argc > 1 ? argv[1] : "/usr/local/t30/lib/libvulkan_panfrost.dylib", RTLD_NOW); if (!h) DIE("dlopen %s", dlerror());
   PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vk_icdGetInstanceProcAddr");
   VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 }; VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
   VkInstance inst; OK(((PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance"))(&ici, NULL, &inst));
#define I(n) PFN_##n n = (PFN_##n)gipa(inst, #n)
   I(vkEnumeratePhysicalDevices); I(vkGetPhysicalDeviceMemoryProperties); I(vkCreateDevice); I(vkGetDeviceProcAddr);
   uint32_t n = 1; VkPhysicalDevice pd; vkEnumeratePhysicalDevices(inst, &n, &pd); if (!n) DIE("no device (PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1?)"); vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   float pr = 1; VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &pr };
   VkPhysicalDeviceDynamicRenderingFeatures dr = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES, .dynamicRendering = 1 };
   VkPhysicalDeviceFeatures ft = { .independentBlend = 0 };
   VkDeviceCreateInfo di = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &dr, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi, .pEnabledFeatures = &ft }; OK(vkCreateDevice(pd, &di, NULL, &dev));
#define G(n) if (!(n = (PFN_##n)vkGetDeviceProcAddr(dev, #n))) DIE("no %s", #n);
   FNS(G)
   vkGetDeviceQueue(dev, 0, 0, &queue); VkFenceCreateInfo fi = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; OK(vkCreateFence(dev, &fi, NULL, &fence));
   VkCommandPoolCreateInfo pi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT }; VkCommandPool cp; OK(vkCreateCommandPool(dev, &pi, NULL, &cp));
   VkCommandBufferAllocateInfo ca = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp, .commandBufferCount = 4 }; OK(vkAllocateCommandBuffers(dev, &ca, cb));
   VkPushConstantRange pc = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(struct push) };
   VkPipelineLayoutCreateInfo li = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc }; OK(vkCreatePipelineLayout(dev, &li, NULL, &pl));
   VkShaderModule vm, fm; VkShaderModuleCreateInfo mi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(ct_vert), .pCode = ct_vert }; OK(vkCreateShaderModule(dev, &mi, NULL, &vm));
   mi.codeSize = sizeof(ct_frag); mi.pCode = ct_frag; OK(vkCreateShaderModule(dev, &mi, NULL, &fm));
   for (int sc = 0; sc < 2; sc++) for (int z = 0; z < 2; z++) {
      VkPipelineShaderStageCreateInfo st[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vm, .pName = "main" },
         { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fm, .pName = "main" } };
      VkPipelineVertexInputStateCreateInfo vin = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
      VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
      VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1 };
      VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1 };
      VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = 1 };
      VkPipelineDepthStencilStateCreateInfo zs = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = z, .depthWriteEnable = z, .depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL };
      VkPipelineColorBlendAttachmentState ba[2] = { { .colorWriteMask = 15 }, { .colorWriteMask = 15 } };
      VkPipelineColorBlendStateCreateInfo cs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1 + sc, .pAttachments = ba };
      VkDynamicState dy[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR }; VkPipelineDynamicStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dy };
      VkFormat cf[2] = { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT };
      VkPipelineRenderingCreateInfo ri = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1 + sc, .pColorAttachmentFormats = cf, .depthAttachmentFormat = z ? VK_FORMAT_D32_SFLOAT : 0 };
      VkGraphicsPipelineCreateInfo gi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .stageCount = 2, .pStages = st, .pVertexInputState = &vin, .pInputAssemblyState = &ia, .pViewportState = &vp,
         .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &zs, .pColorBlendState = &cs, .pDynamicState = &ds, .layout = pl };
      OK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gi, NULL, &pipe_[sc][z]));
   }
   /* small ones away from tile corners, overlapping in time, one hidden by depth, one that discards every pixel, one over everything */
   static const struct rect few[] = { { 37, 51, 60, 58, 0.25f, 0 }, { 200, 130, 233, 170, 0.75f, 0 }, { 210, 140, 215, 145, 0.25f, 0 }, { 90, 200, 180, 260, 0.25f, 1 } }, whole[] = { { 0, 0, 1u << 14, 1u << 14, 0.25f, 0 } };
   static const struct { const char *n; const struct rect *r; int from, c; } draws[] = { { "none", few, 0, 0 }, { "one", few, 0, 1 }, { "four", few, 0, 4 }, { "discarded", few + 3, 0, 1 }, { "whole", whole, 0, 1 }, { "second", few, 1, 2 } };
   unsigned group[2][2][6] = { 0 }; /* wrong ones by tiling, split, draws */
   const char *only = getenv("CLEANTILE_ONLY"); /* eight digits: tiling size area clear scratch depth split draws */
   unsigned cases = 0, wrong = 0; double t0 = now();
   for (int tl = 0; tl < 2; tl++) for (int sz = 0; sz < 2; sz++) {
      const uint32_t w = sz ? 345 : 640, hh = sz ? 279 : 400; struct set s = make(w, hh, tl ? VK_IMAGE_TILING_LINEAR : VK_IMAGE_TILING_OPTIMAL);
      const VkRect2D areas[] = { { { 0, 0 }, { w, hh } }, { { 0, 0 }, { w - 45, hh - 23 } }, { { 33, 47 }, { w - 90, hh - 70 } } };
      for (int ar = 0; ar < 3; ar++) for (int cl = 0; cl < 2; cl++) for (int sc = 0; sc < SCRATCHES; sc++) for (int z = 0; z < 2; z++) for (int sp = 0; sp < 2; sp++) for (int d = 0; d < 6; d++) {
         struct kase k = { cl, sc, z, sp, draws[d].from, draws[d].c, areas[ar], draws[d].r }; char what[64], id[24]; snprintf(id, sizeof(id), "%d%d%d%d%d%d%d%d", tl, sz, ar, cl, sc, z, sp, d); snprintf(what, sizeof(what), "%s %ux%u, draws: %s", tl ? "linear" : "optimal", w, hh, draws[d].n);
         if (only && strcmp(only, id)) continue;
         cases++; if (run(&s, &k, what)) { wrong++; group[tl][sp][d]++; }
      }
   }
   for (int i = 0; i < 24; i++) if (((unsigned *)group)[i]) SAY("wrong: %3u of 120, %s, %s, draws: %s", ((unsigned *)group)[i], i / 12 ? "linear" : "optimal", i / 6 % 2 ? "split" : "one piece", draws[i % 6].n);
   SAY("%u cases, %u wrong, %.1f s", cases, wrong, (now() - t0) / 1e3);
   if (!only) for (int d = 1; d < 5; d += 3) for (int sc = 0; sc < 2; sc++) {
      static struct set s; if (!s.w) s = make(2560, 1600, VK_IMAGE_TILING_LINEAR); struct kase k = { 0, sc, 0, 0, 0, draws[d].c, { { 0, 0 }, { 2560, 1600 } }, draws[d].r }; double ms[24];
      begin(cb[0]); general(cb[0], s.c.i, VK_IMAGE_ASPECT_COLOR_BIT); general(cb[0], s.s.i, VK_IMAGE_ASPECT_COLOR_BIT); OK(vkEndCommandBuffer(cb[0])); submit(0, 1);
      begin(cb[1]); pass(&s, &k, 0, cb[1]); OK(vkEndCommandBuffer(cb[1])); for (int i = 0; i < 24; i++) ms[i] = submit(1, 1);
      qsort(ms, 24, sizeof(*ms), cmpd); SAY("2560x1600 linear, loaded and stored, %s, draw: %-5s min %6.2f ms  median %6.2f ms", sname[sc], draws[d].n, ms[0], ms[12]);
   }
   printf("CLEANTILE: %s %u/%u\n", wrong ? "FAILED" : "PASSED", cases - wrong, cases); return wrong != 0;
}
