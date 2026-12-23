/* SPDX-License-Identifier: MIT */
/* gpubench: how fast the T30's Mali-G57 does full-screen work through PanVK, to tell a slow GPU (clock, memory) from a slow
 * shader. Renders 2560x1600 B8G8R8A8 frames (WindowServer's size) with: a flat colour (fill rate and framebuffer writes), a full-screen
 * texture read (memory bandwidth) and 1024 FMA per pixel (shader speed); then a 16 MiB buffer copy. Each test is submitted on its own
 * and waited for; 8 runs, min and median printed as "GPUBENCH| ...". Shaders from t30vk (rect.vert, flat.frag, tex.frag) + heavy.frag.
 * usage: gpubench [driver.dylib] */
#include <dlfcn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "rect_vert.h"
#include "flat_frag.h"
#include "tex_frag.h"
#include "heavy_frag.h"

#define W 2560
#define H 1600
#define RUNS 8
#define COPY_BYTES (16u << 20)

static void say(const char *fmt, ...)
{
   va_list ap; va_start(ap, fmt); printf("GPUBENCH| "); vprintf(fmt, ap); printf("\n"); fflush(stdout); va_end(ap);
}
static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static int cmpd(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

static PFN_vkGetDeviceProcAddr gdpa;
static VkDevice dev;
#define DF(x) PFN_##x x
static DF(vkGetDeviceQueue); static DF(vkCreateImage); static DF(vkGetImageMemoryRequirements); static DF(vkAllocateMemory);
static DF(vkBindImageMemory); static DF(vkCreateImageView); static DF(vkCreateBuffer); static DF(vkGetBufferMemoryRequirements);
static DF(vkBindBufferMemory); static DF(vkCreateCommandPool); static DF(vkAllocateCommandBuffers); static DF(vkBeginCommandBuffer);
static DF(vkEndCommandBuffer); static DF(vkResetCommandBuffer); static DF(vkCmdPipelineBarrier); static DF(vkCmdBeginRenderingKHR);
static DF(vkCmdEndRenderingKHR); static DF(vkCmdBindPipeline); static DF(vkCmdBindDescriptorSets); static DF(vkCmdPushConstants);
static DF(vkCmdSetViewport); static DF(vkCmdSetScissor); static DF(vkCmdDraw); static DF(vkCmdCopyBuffer); static DF(vkCreateFence);
static DF(vkWaitForFences); static DF(vkResetFences); static DF(vkQueueSubmit); static DF(vkCreateShaderModule);
static DF(vkCreateDescriptorSetLayout); static DF(vkCreatePipelineLayout); static DF(vkCreateGraphicsPipelines);
static DF(vkCreateDescriptorPool); static DF(vkAllocateDescriptorSets); static DF(vkUpdateDescriptorSets); static DF(vkCreateSampler);
static DF(vkDeviceWaitIdle);

static VkQueue queue; static VkCommandBuffer cb; static VkFence fence;
static VkPhysicalDeviceMemoryProperties mp;

static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if ((bits >> i & 1) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if (bits >> i & 1) return i;
   return 0;
}
static VkResult begin(void)
{
   vkResetCommandBuffer(cb, 0);
   VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
   return vkBeginCommandBuffer(cb, &bi);
}
static VkResult finish(double *ms)
{
   vkEndCommandBuffer(cb);
   vkResetFences(dev, 1, &fence);
   VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
   const double t0 = now_ms();
   VkResult r = vkQueueSubmit(queue, 1, &si, fence);
   if (!r) r = vkWaitForFences(dev, 1, &fence, VK_TRUE, 30ull * 1000000000ull);
   if (ms) *ms = now_ms() - t0;
   return r;
}
static void barrier(VkImage img, VkImageLayout from, VkImageLayout to, VkAccessFlags src, VkAccessFlags dst,
                    VkPipelineStageFlags ss, VkPipelineStageFlags ds)
{
   VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = src, .dstAccessMask = dst, .oldLayout = from,
                              .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .image = img, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
   vkCmdPipelineBarrier(cb, ss, ds, 0, 0, NULL, 0, NULL, 1, &b);
}
static VkResult image(VkImageUsageFlags usage, VkImage *img, VkImageView *view)
{
   VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_B8G8R8A8_UNORM,
                            .extent = { W, H, 1 }, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
   VkResult r = vkCreateImage(dev, &ii, NULL, img);
   if (r) return r;
   VkMemoryRequirements mr; vkGetImageMemoryRequirements(dev, *img, &mr);
   VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                               .memoryTypeIndex = mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
   VkDeviceMemory m; if ((r = vkAllocateMemory(dev, &ai, NULL, &m))) return r;
   if ((r = vkBindImageMemory(dev, *img, m, 0))) return r;
   VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = *img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                .format = VK_FORMAT_B8G8R8A8_UNORM, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
   return vkCreateImageView(dev, &vi, NULL, view);
}
static VkResult buffer(VkBufferUsageFlags usage, VkBuffer *b)
{
   VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = COPY_BYTES, .usage = usage };
   VkResult r = vkCreateBuffer(dev, &bi, NULL, b);
   if (r) return r;
   VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, *b, &mr);
   VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                               .memoryTypeIndex = mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
   VkDeviceMemory m; if ((r = vkAllocateMemory(dev, &ai, NULL, &m))) return r;
   return vkBindBufferMemory(dev, *b, m, 0);
}
static VkPipeline pipeline(VkPipelineLayout pl, const uint32_t *fs, size_t fs_size)
{
   VkShaderModule vm, fm;
   VkShaderModuleCreateInfo smi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(rect_vert), .pCode = rect_vert };
   vkCreateShaderModule(dev, &smi, NULL, &vm);
   smi.codeSize = fs_size; smi.pCode = fs;
   vkCreateShaderModule(dev, &smi, NULL, &fm);
   VkPipelineShaderStageCreateInfo st[2] = {
      { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vm, .pName = "main" },
      { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fm, .pName = "main" } };
   VkPipelineVertexInputStateCreateInfo vin = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
   VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
   VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1 };
   VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1.0f };
   VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
   VkPipelineColorBlendAttachmentState ba = { .colorWriteMask = 0xf };
   VkPipelineColorBlendStateCreateInfo cbs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1,
                                               .pAttachments = &ba };
   VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
   VkPipelineDynamicStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn };
   VkFormat fmt = VK_FORMAT_B8G8R8A8_UNORM;
   VkPipelineRenderingCreateInfoKHR ri = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR, .colorAttachmentCount = 1,
                                           .pColorAttachmentFormats = &fmt };
   VkGraphicsPipelineCreateInfo gi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .stageCount = 2, .pStages = st,
                                       .pVertexInputState = &vin, .pInputAssemblyState = &ia, .pViewportState = &vp,
                                       .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cbs,
                                       .pDynamicState = &ds, .layout = pl };
   VkPipeline p = VK_NULL_HANDLE;
   VkResult r = vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gi, NULL, &p);
   if (r) say("pipeline refused: VkResult %d", (int)r);
   return p;
}
static void report(const char *what, double *t, double mpix)
{
   qsort(t, RUNS, sizeof *t, cmpd);
   say("%-34s min %8.2f ms  median %8.2f ms%s", what, t[0], t[RUNS / 2], "");
   if (mpix > 0) say("%-34s %.0f Mpixel/s at the min", "", mpix / (t[0] / 1e3));
}

int main(int argc, char **argv)
{
   const char *path = argc > 1 ? argv[1] : "/usr/local/t30/lib/libvulkan_panfrost.dylib";
   setenv("PAN_I_WANT_A_BROKEN_VULKAN_DRIVER", "1", 0);
   setenv("MESA_SHADER_CACHE_DISABLE", "1", 0);
   void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
   if (!lib) { say("dlopen: %s", dlerror()); return 1; }
   PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
   VkInstance inst = VK_NULL_HANDLE;
   PFN_vkCreateInstance ci = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
   VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "gpubench", .apiVersion = VK_API_VERSION_1_1 };
   VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
   if (ci(&ici, NULL, &inst)) { say("no instance"); return 1; }
   PFN_vkEnumeratePhysicalDevices epd = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
   uint32_t n = 1; VkPhysicalDevice pd;
   if (epd(inst, &n, &pd) < 0 || !n) { say("no GPU"); return 1; }
   VkPhysicalDeviceProperties props;
   ((PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties"))(pd, &props);
   ((PFN_vkGetPhysicalDeviceMemoryProperties)gipa(inst, "vkGetPhysicalDeviceMemoryProperties"))(pd, &mp);
   say("device \"%s\", %ux%u B8G8R8A8, %d runs each", props.deviceName, W, H, RUNS);
   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0, .queueCount = 1, .pQueuePriorities = &prio };
   VkPhysicalDeviceDynamicRenderingFeaturesKHR dynr = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR, .dynamicRendering = VK_TRUE };
   const char *exts[] = { VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME, VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME };
   VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &dynr, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci,
                              .enabledExtensionCount = 3, .ppEnabledExtensionNames = exts };
   VkResult r = ((PFN_vkCreateDevice)gipa(inst, "vkCreateDevice"))(pd, &dci, NULL, &dev);
   if (r) { say("vkCreateDevice: %d", (int)r); return 1; }
   gdpa = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
#define L(x) x = (PFN_##x)gdpa(dev, #x)
   L(vkGetDeviceQueue); L(vkCreateImage); L(vkGetImageMemoryRequirements); L(vkAllocateMemory); L(vkBindImageMemory);
   L(vkCreateImageView); L(vkCreateBuffer); L(vkGetBufferMemoryRequirements); L(vkBindBufferMemory); L(vkCreateCommandPool);
   L(vkAllocateCommandBuffers); L(vkBeginCommandBuffer); L(vkEndCommandBuffer); L(vkResetCommandBuffer); L(vkCmdPipelineBarrier);
   L(vkCmdBeginRenderingKHR); L(vkCmdEndRenderingKHR); L(vkCmdBindPipeline); L(vkCmdBindDescriptorSets); L(vkCmdPushConstants);
   L(vkCmdSetViewport); L(vkCmdSetScissor); L(vkCmdDraw); L(vkCmdCopyBuffer); L(vkCreateFence); L(vkWaitForFences);
   L(vkResetFences); L(vkQueueSubmit); L(vkCreateShaderModule); L(vkCreateDescriptorSetLayout); L(vkCreatePipelineLayout);
   L(vkCreateGraphicsPipelines); L(vkCreateDescriptorPool); L(vkAllocateDescriptorSets); L(vkUpdateDescriptorSets);
   L(vkCreateSampler); L(vkDeviceWaitIdle);
   if (!vkCmdBeginRenderingKHR) { say("no dynamic rendering"); return 1; }
   vkGetDeviceQueue(dev, 0, 0, &queue);
   VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
   VkCommandPool pool; vkCreateCommandPool(dev, &cpi, NULL, &pool);
   VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
                                       .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
   vkAllocateCommandBuffers(dev, &cai, &cb);
   VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; vkCreateFence(dev, &fci, NULL, &fence);

   VkImage target, tex; VkImageView tview, xview;
   if ((r = image(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &target, &tview)) ||
       (r = image(VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &tex, &xview))) { say("images: %d", (int)r); return 1; }
   /* the texture: drawn once with the flat shader below, then kept in SHADER_READ_ONLY */
   VkDescriptorSetLayoutBinding b0 = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT };
   VkDescriptorSetLayoutCreateInfo dli = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b0 };
   VkDescriptorSetLayout dsl; vkCreateDescriptorSetLayout(dev, &dli, NULL, &dsl);
   VkPushConstantRange pcr = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32 };
   VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dsl,
                                      .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr };
   VkPipelineLayout pl; vkCreatePipelineLayout(dev, &pli, NULL, &pl);
   VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 };
   VkDescriptorPoolCreateInfo dpi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &ps };
   VkDescriptorPool dp; vkCreateDescriptorPool(dev, &dpi, NULL, &dp);
   VkDescriptorSetAllocateInfo dai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp, .descriptorSetCount = 1, .pSetLayouts = &dsl };
   VkDescriptorSet set; vkAllocateDescriptorSets(dev, &dai, &set);
   VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST,
                               .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.25f };
   VkSampler smp; vkCreateSampler(dev, &sci, NULL, &smp);
   VkDescriptorImageInfo dii = { smp, xview, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
   VkWriteDescriptorSet wd = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .descriptorCount = 1,
                               .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &dii };
   vkUpdateDescriptorSets(dev, 1, &wd, 0, NULL);

   double t0 = now_ms();
   VkPipeline flat = pipeline(pl, flat_frag, sizeof flat_frag), texp = pipeline(pl, tex_frag, sizeof tex_frag),
              heavy = pipeline(pl, heavy_frag, sizeof heavy_frag);
   say("3 pipelines compiled in %.1f ms", now_ms() - t0);
   if (!flat || !texp || !heavy) return 1;

   const float push[8] = { -1, -1, 1, 1, 0.2f, 0.4f, 0.6f, 1.0f };
   struct { const char *name; VkPipeline p; VkImage img; VkImageView view; int textured; } tests[] = {
      { "flat colour, full screen", flat, target, tview, 0 },
      { "texture read, full screen", texp, target, tview, 1 },
      { "1024 FMA per pixel, full screen", heavy, target, tview, 0 } };
   /* the texture's contents */
   begin();
   barrier(tex, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
           VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
   {
      VkRenderingAttachmentInfoKHR ca = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR, .imageView = xview,
                                          .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                          .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue.color.float32 = { 0.5f, 0.1f, 0.9f, 1 } };
      VkRenderingInfoKHR ri = { VK_STRUCTURE_TYPE_RENDERING_INFO_KHR, .renderArea = { { 0, 0 }, { W, H } }, .layerCount = 1,
                                .colorAttachmentCount = 1, .pColorAttachments = &ca };
      vkCmdBeginRenderingKHR(cb, &ri); vkCmdEndRenderingKHR(cb);
   }
   barrier(tex, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
           VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
   barrier(target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
           VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
   double ms;
   if ((r = finish(&ms))) { say("setup submit: VkResult %d", (int)r); return 1; }
   begin(); finish(&ms);
   say("empty submit: %.3f ms", ms);

   for (unsigned k = 0; k < sizeof tests / sizeof tests[0]; k++) {
      double t[RUNS];
      for (int i = 0; i < RUNS; i++) {
         begin();
         VkRenderingAttachmentInfoKHR ca = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR, .imageView = tests[k].view,
                                             .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                             .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
         VkRenderingInfoKHR ri = { VK_STRUCTURE_TYPE_RENDERING_INFO_KHR, .renderArea = { { 0, 0 }, { W, H } }, .layerCount = 1,
                                   .colorAttachmentCount = 1, .pColorAttachments = &ca };
         vkCmdBeginRenderingKHR(cb, &ri);
         vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, tests[k].p);
         if (tests[k].textured) vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &set, 0, NULL);
         VkViewport v = { 0, 0, W, H, 0, 1 }; VkRect2D s = { { 0, 0 }, { W, H } };
         vkCmdSetViewport(cb, 0, 1, &v); vkCmdSetScissor(cb, 0, 1, &s);
         vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, push);
         vkCmdDraw(cb, 6, 1, 0, 0);
         vkCmdEndRenderingKHR(cb);
         if ((r = finish(&t[i]))) { say("%s: VkResult %d", tests[k].name, (int)r); return 1; }
      }
      report(tests[k].name, t, (double)W * H / 1e6);
   }
   VkBuffer src, dst;
   if ((r = buffer(VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &src)) || (r = buffer(VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst))) { say("buffers: %d", (int)r); return 1; }
   double t[RUNS];
   for (int i = 0; i < RUNS; i++) {
      begin();
      VkBufferCopy region = { 0, 0, COPY_BYTES };
      vkCmdCopyBuffer(cb, src, dst, 1, &region);
      if ((r = finish(&t[i]))) { say("copy: VkResult %d", (int)r); return 1; }
   }
   report("16 MiB buffer copy", t, 0);
   say("%-34s %.0f MB/s at the min (read + write: twice that moved)", "", COPY_BYTES / 1e6 / (t[0] / 1e3));
   vkDeviceWaitIdle(dev);
   say("done");
   return 0;
}
