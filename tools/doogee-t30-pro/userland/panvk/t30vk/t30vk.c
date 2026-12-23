/* SPDX-License-Identifier: MIT */
/* t30vk: first Vulkan checks of PanVK on the Doogee T30 Pro's Mali-G57 (T30Mali + t30drm). Loads the driver dylib directly (no
 * loader), then: instance, physical devices, device + queue, host memory map/unmap, an empty submit with a fence, vkCmdFillBuffer,
 * a compute dispatch, vkCmdCopyBuffer, each checked on the CPU; draws into a 64x64 image (draw.c); then a second device whose shader faults must be lost
 * (VK_ERROR_DEVICE_LOST) while the first keeps working. One "VKTEST|" line per step, then "VKTEST: PASSED/FAILED n/m".
 * usage: t30vk [driver.dylib] */
#include <dlfcn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include "fill_comp.h"           /* glslangValidator -V --vn fill_comp: v[i] = i * 3 + 1 */
#include "fault_comp.h"          /* glslangValidator -V --vn fault_comp: writes through a push-constant device address */

#define DEFAULT_DRIVER "/usr/local/t30/lib/libvulkan_panfrost.dylib"
#define N 4096                   /* uints per buffer */

static unsigned passed, failed;

static void say(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   printf("VKTEST| ");
   vprintf(fmt, ap);
   printf("\n");
   fflush(stdout);
   va_end(ap);
}

static int check(int ok, const char *what, VkResult r)
{
   if (ok) passed++; else failed++;
   say("%s %s (VkResult %d)", ok ? "ok  " : "FAIL", what, (int)r);
   return ok;
}

static double ms_since(const struct timespec *t0)
{
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   return (t.tv_sec - t0->tv_sec) * 1e3 + (t.tv_nsec - t0->tv_nsec) / 1e6;
}

#define FN(x) PFN_##x x
static struct {
   FN(vkCreateInstance); FN(vkEnumeratePhysicalDevices); FN(vkGetPhysicalDeviceProperties);
   FN(vkGetPhysicalDeviceQueueFamilyProperties); FN(vkGetPhysicalDeviceMemoryProperties); FN(vkCreateDevice);
   FN(vkGetDeviceProcAddr); FN(vkDestroyInstance);
   FN(vkGetDeviceQueue); FN(vkCreateBuffer); FN(vkGetBufferMemoryRequirements); FN(vkAllocateMemory); FN(vkBindBufferMemory);
   FN(vkMapMemory); FN(vkUnmapMemory); FN(vkCreateCommandPool); FN(vkAllocateCommandBuffers); FN(vkBeginCommandBuffer);
   FN(vkEndCommandBuffer); FN(vkCmdFillBuffer); FN(vkCmdCopyBuffer); FN(vkCmdPipelineBarrier); FN(vkCmdBindPipeline);
   FN(vkCmdBindDescriptorSets); FN(vkCmdDispatch); FN(vkCreateFence); FN(vkWaitForFences); FN(vkResetFences);
   FN(vkQueueSubmit); FN(vkResetCommandBuffer); FN(vkCreateShaderModule); FN(vkCreateDescriptorSetLayout);
   FN(vkCreatePipelineLayout); FN(vkCreateComputePipelines); FN(vkCreateDescriptorPool); FN(vkAllocateDescriptorSets);
   FN(vkUpdateDescriptorSets); FN(vkDeviceWaitIdle); FN(vkDestroyDevice); FN(vkQueueWaitIdle);
   FN(vkDestroyPipeline); FN(vkDestroyPipelineLayout); FN(vkDestroyDescriptorSetLayout); FN(vkDestroyShaderModule);
   FN(vkDestroyDescriptorPool); FN(vkDestroyCommandPool); FN(vkDestroyFence); FN(vkDestroyBuffer); FN(vkFreeMemory);
   FN(vkCmdPushConstants); FN(vkGetPhysicalDeviceFormatProperties);
} vk;

struct buf { VkBuffer b; VkDeviceMemory m; uint32_t *p; };

static VkDevice dev;
static VkQueue queue;
static VkCommandBuffer cmd;
static VkFence fence;

static int make_buffer(uint32_t mem_type, struct buf *out)
{
   VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = N * 4,
      .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT };
   VkResult r = vk.vkCreateBuffer(dev, &bi, NULL, &out->b);
   if (r) return r;
   VkMemoryRequirements req;
   vk.vkGetBufferMemoryRequirements(dev, out->b, &req);
   VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                               .memoryTypeIndex = mem_type };
   if ((r = vk.vkAllocateMemory(dev, &ai, NULL, &out->m))) return r;
   if ((r = vk.vkBindBufferMemory(dev, out->b, out->m, 0))) return r;
   return vk.vkMapMemory(dev, out->m, 0, VK_WHOLE_SIZE, 0, (void **)&out->p);
}

static VkResult begin(void)
{
   vk.vkResetCommandBuffer(cmd, 0);
   VkCommandBufferBeginInfo b = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                  .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
   return vk.vkBeginCommandBuffer(cmd, &b);
}

static void to_host(void)
{
   VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                          .dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT };
   vk.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                           0, 1, &mb, 0, NULL, 0, NULL);
}

static VkResult submit_wait(double *ms)
{
   VkResult r = vk.vkEndCommandBuffer(cmd);
   if (r) return r;
   vk.vkResetFences(dev, 1, &fence);
   VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
   struct timespec t0;
   clock_gettime(CLOCK_MONOTONIC, &t0);
   if ((r = vk.vkQueueSubmit(queue, 1, &si, fence))) return r;
   r = vk.vkWaitForFences(dev, 1, &fence, VK_TRUE, 3000000000ull);
   if (ms) *ms = ms_since(&t0);
   return r;
}

static unsigned mismatches(const uint32_t *p, uint32_t (*want)(uint32_t), uint32_t *first)
{
   unsigned bad = 0;
   for (uint32_t i = 0; i < N; i++) if (p[i] != want(i)) { if (!bad) *first = i; bad++; }
   return bad;
}
static uint32_t want_fill(uint32_t i) { (void)i; return 0x5a5a1234u; }
static uint32_t want_dead(uint32_t i) { return 0xdead0000u | i; }
static uint32_t want_beef(uint32_t i) { return 0xbeef0000u | i; }
static uint32_t want_shader(uint32_t i) { return i * 3u + 1u; }

#include "draw.c"
#include "draw2.c"

/* A second device (its own T30Mali connection, so its own GPU address space) runs fault.comp with address 0x1000: the chain
 * faults, so vkWaitForFences and vkQueueWaitIdle must answer VK_ERROR_DEVICE_LOST. The device is then destroyed. */
static void fault_test(VkPhysicalDevice pd, uint32_t family)
{
   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family,
                                   .queueCount = 1, .pQueuePriorities = &prio };
   VkPhysicalDeviceBufferDeviceAddressFeatures bda = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES,
                                                       .bufferDeviceAddress = VK_TRUE };
   const char *ext = VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME;
   VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &bda, .queueCreateInfoCount = 1,
                              .pQueueCreateInfos = &qci, .enabledExtensionCount = 1, .ppEnabledExtensionNames = &ext };
   VkDevice d2;
   VkResult r = vk.vkCreateDevice(pd, &dci, NULL, &d2);
   if (!check(r == VK_SUCCESS, "second device, with bufferDeviceAddress", r)) return;
   VkQueue q2;
   vk.vkGetDeviceQueue(d2, family, 0, &q2);

   VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(fault_comp),
                                    .pCode = fault_comp };
   VkShaderModule sm = VK_NULL_HANDLE;
   r = vk.vkCreateShaderModule(d2, &smi, NULL, &sm);
   VkPushConstantRange pcr = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .offset = 0, .size = 8 };
   VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .pushConstantRangeCount = 1,
                                      .pPushConstantRanges = &pcr };
   VkPipelineLayout pl = VK_NULL_HANDLE;
   if (!r) r = vk.vkCreatePipelineLayout(d2, &pli, NULL, &pl);
   VkComputePipelineCreateInfo cpci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pl,
      .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                 .module = sm, .pName = "main" } };
   VkPipeline pipe = VK_NULL_HANDLE;
   if (!r) r = vk.vkCreateComputePipelines(d2, VK_NULL_HANDLE, 1, &cpci, NULL, &pipe);
   VkCommandPoolCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family };
   VkCommandPool pool = VK_NULL_HANDLE;
   if (!r) r = vk.vkCreateCommandPool(d2, &cpi, NULL, &pool);
   VkCommandBuffer c2 = VK_NULL_HANDLE;
   VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
                                       .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
   if (!r) r = vk.vkAllocateCommandBuffers(d2, &cai, &c2);
   VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
   VkFence f2 = VK_NULL_HANDLE;
   if (!r) r = vk.vkCreateFence(d2, &fci, NULL, &f2);
   if (check(r == VK_SUCCESS, "fault shader pipeline on the second device", r)) {
      VkCommandBufferBeginInfo b = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                     .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
      uint32_t addr[2] = { 0x1000, 0 };
      vk.vkBeginCommandBuffer(c2, &b);
      vk.vkCmdBindPipeline(c2, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
      vk.vkCmdPushConstants(c2, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(addr), addr);
      vk.vkCmdDispatch(c2, 1, 1, 1);
      vk.vkEndCommandBuffer(c2);
      VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &c2 };
      struct timespec t0;
      clock_gettime(CLOCK_MONOTONIC, &t0);
      r = vk.vkQueueSubmit(q2, 1, &si, f2);
      if (r == VK_SUCCESS) r = vk.vkWaitForFences(d2, 1, &f2, VK_TRUE, 3000000000ull);
      say("faulting dispatch: %.3f ms, VkResult %d", ms_since(&t0), (int)r);
      check(r == VK_ERROR_DEVICE_LOST, "write to GPU address 0x1000: vkWaitForFences says VK_ERROR_DEVICE_LOST", r);
      r = vk.vkQueueWaitIdle(q2);
      check(r == VK_ERROR_DEVICE_LOST, "vkQueueWaitIdle on the lost device: VK_ERROR_DEVICE_LOST", r);
   }
   vk.vkDestroyFence(d2, f2, NULL);
   vk.vkDestroyCommandPool(d2, pool, NULL);
   vk.vkDestroyPipeline(d2, pipe, NULL);
   vk.vkDestroyPipelineLayout(d2, pl, NULL);
   vk.vkDestroyShaderModule(d2, sm, NULL);
   vk.vkDestroyDevice(d2, NULL);
   check(1, "lost device destroyed", 0);
}

int main(int argc, char **argv)
{
   const char *path = argc > 1 ? argv[1] : DEFAULT_DRIVER;
   setenv("PAN_I_WANT_A_BROKEN_VULKAN_DRIVER", "1", 0);   /* PanVK marks v9 as not yet conformant */
   setenv("MESA_SHADER_CACHE_DISABLE", "1", 0);
   say("start, driver %s", path);

   void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
   if (!check(lib != NULL, "dlopen", 0)) { say("dlerror: %s", dlerror()); goto out; }
   PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
   if (!check(gipa != NULL, "vk_icdGetInstanceProcAddr", 0)) goto out;
#define G(x) vk.x = (PFN_##x)gipa(inst, #x)
   VkInstance inst = VK_NULL_HANDLE;
   G(vkCreateInstance);
   VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "t30vk",
                             .apiVersion = VK_API_VERSION_1_1 };
   VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
   VkResult r = vk.vkCreateInstance(&ici, NULL, &inst);
   if (!check(r == VK_SUCCESS, "vkCreateInstance", r)) goto out;
   G(vkEnumeratePhysicalDevices); G(vkGetPhysicalDeviceProperties); G(vkGetPhysicalDeviceQueueFamilyProperties);
   G(vkGetPhysicalDeviceMemoryProperties); G(vkCreateDevice); G(vkGetDeviceProcAddr); G(vkDestroyInstance);
   G(vkGetPhysicalDeviceFormatProperties);

   uint32_t count = 0;
   r = vk.vkEnumeratePhysicalDevices(inst, &count, NULL);
   say("physical devices: %u", count);
   if (!check(r == VK_SUCCESS && count >= 1, "vkEnumeratePhysicalDevices (needs the T30Mali service)", r)) goto out;
   VkPhysicalDevice pd;
   count = 1;
   vk.vkEnumeratePhysicalDevices(inst, &count, &pd);
   VkPhysicalDeviceProperties props;
   vk.vkGetPhysicalDeviceProperties(pd, &props);
   say("device \"%s\", API %u.%u.%u, driver 0x%x, vendor 0x%x, device id 0x%x", props.deviceName,
       VK_API_VERSION_MAJOR(props.apiVersion), VK_API_VERSION_MINOR(props.apiVersion), VK_API_VERSION_PATCH(props.apiVersion),
       props.driverVersion, props.vendorID, props.deviceID);
   VkPhysicalDeviceMemoryProperties mp;
   vk.vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   uint32_t host_type = UINT32_MAX;
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      VkMemoryPropertyFlags f = mp.memoryTypes[i].propertyFlags;
      say("memory type %u: flags 0x%x heap %u (%llu MiB)", i, f, mp.memoryTypes[i].heapIndex,
          (unsigned long long)(mp.memoryHeaps[mp.memoryTypes[i].heapIndex].size >> 20));
      if (host_type == UINT32_MAX && (f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) && (f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
         host_type = i;
   }
   uint32_t qf_count = 8;
   VkQueueFamilyProperties qf[8];
   vk.vkGetPhysicalDeviceQueueFamilyProperties(pd, &qf_count, qf);
   uint32_t family = UINT32_MAX;
   for (uint32_t i = 0; i < qf_count; i++) if ((qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && family == UINT32_MAX) family = i;
   for (uint32_t i = 0; i < qf_count; i++) say("queue family %u: flags 0x%x, %u queues", i, qf[i].queueFlags, qf[i].queueCount);
   if (!check(family != UINT32_MAX && host_type != UINT32_MAX, "compute queue family and host-coherent memory type", 0)) goto out;

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family,
                                   .queueCount = 1, .pQueuePriorities = &prio };
   /* dynamic rendering and synchronization2 (extensions on v9, which reports API 1.0): what metal2vulkan uses; without them if refused */
   VkPhysicalDeviceSynchronization2FeaturesKHR sync2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES_KHR,
                                                         .synchronization2 = VK_TRUE };
   VkPhysicalDeviceDynamicRenderingFeaturesKHR dynr = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR,
                                                        .pNext = &sync2, .dynamicRendering = VK_TRUE };
   const char *exts[] = { VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME, VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME,
                          VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME };
   VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &dynr, .queueCreateInfoCount = 1,
                              .pQueueCreateInfos = &qci, .enabledExtensionCount = 4, .ppEnabledExtensionNames = exts };
   int dynamic = 1;
   r = vk.vkCreateDevice(pd, &dci, NULL, &dev);
   if (r) {
      say("vkCreateDevice with dynamic rendering + synchronization2: VkResult %d; again without", (int)r);
      dynamic = 0; dci.pNext = NULL; dci.enabledExtensionCount = 0;
      r = vk.vkCreateDevice(pd, &dci, NULL, &dev);
   }
   if (!check(r == VK_SUCCESS, "vkCreateDevice", r)) goto out;
#define D(x) vk.x = (PFN_##x)vk.vkGetDeviceProcAddr(dev, #x)
   D(vkGetDeviceQueue); D(vkCreateBuffer); D(vkGetBufferMemoryRequirements); D(vkAllocateMemory); D(vkBindBufferMemory);
   D(vkMapMemory); D(vkUnmapMemory); D(vkCreateCommandPool); D(vkAllocateCommandBuffers); D(vkBeginCommandBuffer);
   D(vkEndCommandBuffer); D(vkCmdFillBuffer); D(vkCmdCopyBuffer); D(vkCmdPipelineBarrier); D(vkCmdBindPipeline);
   D(vkCmdBindDescriptorSets); D(vkCmdDispatch); D(vkCreateFence); D(vkWaitForFences); D(vkResetFences);
   D(vkQueueSubmit); D(vkResetCommandBuffer); D(vkCreateShaderModule); D(vkCreateDescriptorSetLayout);
   D(vkCreatePipelineLayout); D(vkCreateComputePipelines); D(vkCreateDescriptorPool); D(vkAllocateDescriptorSets);
   D(vkUpdateDescriptorSets); D(vkDeviceWaitIdle); D(vkDestroyDevice); D(vkQueueWaitIdle);
   D(vkDestroyPipeline); D(vkDestroyPipelineLayout); D(vkDestroyDescriptorSetLayout); D(vkDestroyShaderModule);
   D(vkDestroyDescriptorPool); D(vkDestroyCommandPool); D(vkDestroyFence); D(vkDestroyBuffer); D(vkFreeMemory);
   D(vkCmdPushConstants);
   vk.vkGetDeviceQueue(dev, family, 0, &queue);

   struct buf a, b;
   r = make_buffer(host_type, &a);
   if (!r) r = make_buffer(host_type, &b);
   if (!check(r == VK_SUCCESS, "two 16 KiB host-coherent buffers, mapped", r)) goto out;
   say("mappings: a %p, b %p", (void *)a.p, (void *)b.p);
   unsigned bad = 0, bad_b = 0;
   uint32_t first = 0;
   for (uint32_t i = 0; i < N; i++) a.p[i] = 0xdead0000u | i;
   bad = mismatches(a.p, want_dead, &first);
   if (bad) say("a alone: %u wrong, first [%u] = 0x%08x", bad, first, a.p[first]);
   for (uint32_t i = 0; i < N; i++) b.p[i] = 0xbeef0000u | i;
   bad_b = mismatches(b.p, want_beef, &first);
   if (bad_b) say("b alone: %u wrong, first [%u] = 0x%08x", bad_b, first, b.p[first]);
   bad = mismatches(a.p, want_dead, &first);
   if (bad) say("a after b written: %u wrong, first [%u] = 0x%08x, last = 0x%08x", bad, first, a.p[first], a.p[N - 1]);
   check(!bad && !bad_b, "CPU writes read back through the mapping", 0);
   for (uint32_t i = 0; i < N; i++) b.p[i] = 0;

   VkCommandPoolCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family,
                                   .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
   VkCommandPool pool;
   vk.vkCreateCommandPool(dev, &cpi, NULL, &pool);
   VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
                                       .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
   vk.vkAllocateCommandBuffers(dev, &cai, &cmd);
   VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
   vk.vkCreateFence(dev, &fci, NULL, &fence);

   double ms = 0;
   begin();
   r = submit_wait(&ms);
   say("empty submit: %.3f ms", ms);
   check(r == VK_SUCCESS, "empty command buffer, fence signaled", r);

   begin();
   vk.vkCmdFillBuffer(cmd, a.b, 0, VK_WHOLE_SIZE, 0x5a5a1234u);
   to_host();
   r = submit_wait(&ms);
   bad = r ? N : mismatches(a.p, want_fill, &first);
   say("fill: %.3f ms, %u wrong", ms, bad);
   if (bad && !r) say("fill: first wrong [%u] = 0x%08x", first, a.p[first]);
   check(!r && !bad, "vkCmdFillBuffer 16 KiB", r);

   /* compute: v[i] = i * 3 + 1 into b */
   VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(fill_comp),
                                    .pCode = fill_comp };
   VkShaderModule sm = VK_NULL_HANDLE;
   r = vk.vkCreateShaderModule(dev, &smi, NULL, &sm);
   VkDescriptorSetLayoutBinding bind = { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                         .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT };
   VkDescriptorSetLayoutCreateInfo dli = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1,
                                           .pBindings = &bind };
   VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
   if (!r) r = vk.vkCreateDescriptorSetLayout(dev, &dli, NULL, &dsl);
   VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                      .pSetLayouts = &dsl };
   VkPipelineLayout pl = VK_NULL_HANDLE;
   if (!r) r = vk.vkCreatePipelineLayout(dev, &pli, NULL, &pl);
   VkComputePipelineCreateInfo cpci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pl,
      .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                 .module = sm, .pName = "main" } };
   VkPipeline pipe = VK_NULL_HANDLE;
   VkDescriptorPool dp = VK_NULL_HANDLE;
   struct timespec t0;
   clock_gettime(CLOCK_MONOTONIC, &t0);
   if (!r) r = vk.vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpci, NULL, &pipe);
   say("compute pipeline compiled in %.1f ms", ms_since(&t0));
   if (check(r == VK_SUCCESS, "compute pipeline (Valhall compiler)", r)) {
      VkDescriptorPoolSize ps = { .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1 };
      VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1,
                                         .poolSizeCount = 1, .pPoolSizes = &ps };
      vk.vkCreateDescriptorPool(dev, &dpi, NULL, &dp);
      VkDescriptorSetAllocateInfo dsai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp,
                                           .descriptorSetCount = 1, .pSetLayouts = &dsl };
      VkDescriptorSet ds;
      vk.vkAllocateDescriptorSets(dev, &dsai, &ds);
      VkDescriptorBufferInfo dbi = { .buffer = b.b, .offset = 0, .range = VK_WHOLE_SIZE };
      VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0,
                                 .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &dbi };
      vk.vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
      begin();
      vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
      vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, NULL);
      vk.vkCmdDispatch(cmd, N / 64, 1, 1);
      to_host();
      r = submit_wait(&ms);
      bad = r ? N : mismatches(b.p, want_shader, &first);
      say("dispatch: %.3f ms, %u wrong", ms, bad);
      if (bad && !r) say("dispatch: first wrong [%u] = 0x%08x", first, b.p[first]);
      check(!r && !bad, "compute dispatch 4096 invocations", r);
   }

   /* copy b (shader output) over a (the fill) */
   begin();
   VkBufferCopy region = { .size = N * 4 };
   vk.vkCmdCopyBuffer(cmd, b.b, a.b, 1, &region);
   to_host();
   r = submit_wait(&ms);
   bad = r ? N : mismatches(a.p, want_shader, &first);
   say("copy: %.3f ms, %u wrong", ms, bad);
   check(!r && !bad, "vkCmdCopyBuffer 16 KiB", r);

   /* the fill again, now that other compute jobs have run: tells a fill problem from a first-job problem */
   begin();
   vk.vkCmdFillBuffer(cmd, b.b, 0, VK_WHOLE_SIZE, 0x5a5a1234u);
   to_host();
   r = submit_wait(&ms);
   bad = r ? N : mismatches(b.p, want_fill, &first);
   say("fill again: %.3f ms, %u wrong", ms, bad);
   if (bad && !r) say("fill again: first wrong [%u] = 0x%08x", first, b.p[first]);
   check(!r && !bad, "vkCmdFillBuffer again, after other jobs", r);

   /* round trip: 100 empty submits */
   clock_gettime(CLOCK_MONOTONIC, &t0);
   unsigned ok = 0;
   for (int i = 0; i < 100; i++) { begin(); ok += submit_wait(NULL) == VK_SUCCESS; }
   say("100 submit+wait: %.1f us each", ms_since(&t0) * 10.0);
   check(ok == 100, "100 submits", 0);

   if (qf[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) { draw_tests(host_type); draw2_tests(pd, host_type, &props, dynamic); }
   else check(0, "queue family with graphics", 0);

   fault_test(pd, family);

   /* the first device has its own address space: the other's fault must not touch it */
   begin();
   vk.vkCmdFillBuffer(cmd, a.b, 0, VK_WHOLE_SIZE, 0x5a5a1234u);
   to_host();
   r = submit_wait(&ms);
   bad = r ? N : mismatches(a.p, want_fill, &first);
   say("fill after the other device's fault: %.3f ms, %u wrong", ms, bad);
   check(!r && !bad, "first device still works after the second one was lost", r);

   vk.vkDeviceWaitIdle(dev);
   vk.vkDestroyPipeline(dev, pipe, NULL);
   vk.vkDestroyPipelineLayout(dev, pl, NULL);
   vk.vkDestroyDescriptorSetLayout(dev, dsl, NULL);
   vk.vkDestroyShaderModule(dev, sm, NULL);
   vk.vkDestroyDescriptorPool(dev, dp, NULL);
   vk.vkDestroyCommandPool(dev, pool, NULL);
   vk.vkDestroyFence(dev, fence, NULL);
   vk.vkUnmapMemory(dev, a.m); vk.vkUnmapMemory(dev, b.m);
   vk.vkDestroyBuffer(dev, a.b, NULL); vk.vkDestroyBuffer(dev, b.b, NULL);
   vk.vkFreeMemory(dev, a.m, NULL); vk.vkFreeMemory(dev, b.m, NULL);
   vk.vkDestroyDevice(dev, NULL);
   vk.vkDestroyInstance(inst, NULL);
   check(1, "device and instance destroyed", 0);
out:
   printf("VKTEST: %s %u/%u\n", failed ? "FAILED" : "PASSED", passed, passed + failed);
   fflush(stdout);
   return failed ? 1 : 0;
}
