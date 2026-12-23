/* SPDX-License-Identifier: MIT */
/* hostimport: checks PanVK's VK_EXT_external_memory_host over T30Mali (BoImport/BoSync) on the tablet, before the desktop uses it.
 * The CPU keeps its normal cacheable mapping; the GPU does not snoop, so every GPU use has vkFlush/InvalidateMappedMemoryRanges
 * around it, as the translator does. "HOSTIMPORT|" lines, then "HOSTIMPORT: PASSED/FAILED n/m". usage: hostimport driver.dylib */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "fill_comp.h"           /* v[i] = i * 3 + 1 */

static unsigned passed, failed;
static int check(int ok, const char *what, long v)
{
   if (ok) passed++; else failed++;
   printf("HOSTIMPORT| %s %s (%ld)\n", ok ? "ok  " : "FAIL", what, v); fflush(stdout);
   return ok;
}
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }

#define FNS(X) X(vkGetDeviceQueue) X(vkCreateBuffer) X(vkGetBufferMemoryRequirements) X(vkAllocateMemory) X(vkBindBufferMemory) \
   X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdFillBuffer) \
   X(vkCmdCopyBuffer) X(vkCmdPipelineBarrier) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdDispatch) X(vkCreateFence) \
   X(vkWaitForFences) X(vkResetFences) X(vkQueueSubmit) X(vkResetCommandBuffer) X(vkCreateShaderModule) X(vkCreateDescriptorSetLayout) \
   X(vkCreatePipelineLayout) X(vkCreateComputePipelines) X(vkCreateDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
   X(vkDestroyBuffer) X(vkFreeMemory) X(vkFlushMappedMemoryRanges) X(vkInvalidateMappedMemoryRanges) X(vkGetMemoryHostPointerPropertiesEXT) \
   X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkGetImageSubresourceLayout) \
   X(vkCmdClearColorImage) X(vkMapMemory) X(vkUnmapMemory) X(vkDeviceWaitIdle)
#define D(n) static PFN_##n n;
FNS(D)
static VkDevice dev; static VkQueue queue; static VkCommandBuffer cmd; static VkFence fence; static uint32_t ntypes; static VkPhysicalDeviceMemoryProperties mp;
enum { HOST = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT };

struct mem { VkDeviceMemory m; uint8_t *p; uint64_t bytes; };
static uint8_t *pages(uint64_t bytes) { void *p = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0); return p == MAP_FAILED ? NULL : p; }
static VkResult import(void *p, uint64_t bytes, VkDeviceMemory *out)
{
   VkMemoryHostPointerPropertiesEXT hp = { .sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT };
   VkResult r = vkGetMemoryHostPointerPropertiesEXT(dev, HOST, p, &hp);
   if (r) return r;
   if (!hp.memoryTypeBits) return VK_ERROR_UNKNOWN;
   VkImportMemoryHostPointerInfoEXT ii = { .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, .handleType = HOST, .pHostPointer = p };
   VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &ii, .allocationSize = bytes, .memoryTypeIndex = (uint32_t)__builtin_ctz(hp.memoryTypeBits) };
   return vkAllocateMemory(dev, &ai, NULL, out);
}
static VkResult sync_(VkDeviceMemory m, uint64_t off, uint64_t size, int inv)
{
   VkMappedMemoryRange r = { .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = m, .offset = off, .size = size };
   return inv ? vkInvalidateMappedMemoryRanges(dev, 1, &r) : vkFlushMappedMemoryRanges(dev, 1, &r);
}
static VkBuffer buffer(uint64_t bytes, int external)
{
   VkExternalMemoryBufferCreateInfo e = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = HOST };
   VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = external ? &e : NULL, .size = bytes,
      .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT };
   VkBuffer b = VK_NULL_HANDLE; vkCreateBuffer(dev, &bi, NULL, &b); return b;
}
static void begin(void)
{
   vkResetCommandBuffer(cmd, 0);
   VkCommandBufferBeginInfo b = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
   vkBeginCommandBuffer(cmd, &b);
}
static VkResult finish(void)
{
   VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
   vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
   vkEndCommandBuffer(cmd); vkResetFences(dev, 1, &fence);
   VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
   VkResult r = vkQueueSubmit(queue, 1, &si, fence);
   return r ? r : vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
}

int main(int argc, char **argv)
{
   void *h = dlopen(argc > 1 ? argv[1] : "/usr/local/t30/lib/libvulkan_panfrost.dylib", RTLD_NOW);
   if (!h) { printf("HOSTIMPORT: FAILED dlopen %s\n", dlerror()); return 1; }
   PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vk_icdGetInstanceProcAddr");
   VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
   VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
   VkInstance inst; VkResult r = ((PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance"))(&ici, NULL, &inst);
   if (r) { printf("HOSTIMPORT: FAILED instance %d\n", r); return 1; }
#define I(n) PFN_##n n = (PFN_##n)gipa(inst, #n)
   I(vkEnumeratePhysicalDevices); I(vkEnumerateDeviceExtensionProperties); I(vkGetPhysicalDeviceProperties2); I(vkGetPhysicalDeviceMemoryProperties);
   I(vkCreateDevice); I(vkGetDeviceProcAddr); I(vkGetPhysicalDeviceExternalBufferProperties);
   uint32_t n = 1; VkPhysicalDevice pd; vkEnumeratePhysicalDevices(inst, &n, &pd);
   if (!n) { printf("HOSTIMPORT: FAILED no device\n"); return 1; }
   n = 0; vkEnumerateDeviceExtensionProperties(pd, NULL, &n, NULL);
   VkExtensionProperties *ex = calloc(n, sizeof(*ex)); vkEnumerateDeviceExtensionProperties(pd, NULL, &n, ex);
   int have = 0, mods = 0; for (uint32_t i = 0; i < n; i++) { have |= !strcmp(ex[i].extensionName, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME); mods |= !strcmp(ex[i].extensionName, VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME); }
   const char *off = getenv("T30_HOST_IMPORT");
   if (off && !strcmp(off, "0")) { check(!have, "extension absent with T30_HOST_IMPORT=0", have); goto out; }
   if (!check(have, "VK_EXT_external_memory_host offered", have)) goto out;
   VkPhysicalDeviceExternalMemoryHostPropertiesEXT hp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT };
   VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &hp }; vkGetPhysicalDeviceProperties2(pd, &p2);
   check(hp.minImportedHostPointerAlignment == 4096, "minImportedHostPointerAlignment 4096", (long)hp.minImportedHostPointerAlignment);
   vkGetPhysicalDeviceMemoryProperties(pd, &mp); ntypes = mp.memoryTypeCount;
   VkPhysicalDeviceExternalBufferInfo xb = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, .handleType = HOST };
   VkExternalBufferProperties xp = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES }; vkGetPhysicalDeviceExternalBufferProperties(pd, &xb, &xp);
   check(xp.externalMemoryProperties.externalMemoryFeatures == VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT, "buffers importable, not dedicated only", xp.externalMemoryProperties.externalMemoryFeatures);

   float prio = 1; VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &prio };
   const char *exts[] = { VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME, VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME };
   VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci, .enabledExtensionCount = 1 + (uint32_t)mods, .ppEnabledExtensionNames = exts };
   r = vkCreateDevice(pd, &dci, NULL, &dev);
   if (!check(!r, "device", r)) goto out;
#define L(x) x = (PFN_##x)vkGetDeviceProcAddr(dev, #x); if (!x) { check(0, "no " #x, 0); goto out; }
   FNS(L)
   vkGetDeviceQueue(dev, 0, 0, &queue);
   VkCommandPoolCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
   VkCommandPool pool; vkCreateCommandPool(dev, &cpi, NULL, &pool);
   VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
   vkAllocateCommandBuffers(dev, &cai, &cmd);
   VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; vkCreateFence(dev, &fci, NULL, &fence);

   /* 1. the GPU writes the caller's pages (compute), after the CPU dirtied them */
   const uint64_t A = 1920 * 1200 * 4 + 16384 - (1920 * 1200 * 4) % 16384;       /* about a screen */
   uint8_t *a = pages(A); VkDeviceMemory am;
   memset(a, 0xaa, A);
   double t = now(); r = import(a, A, &am);
   printf("HOSTIMPORT| import of %llu KiB took %.2f ms\n", (unsigned long long)A >> 10, now() - t);
   if (!check(!r, "import of anonymous pages", r)) goto out;
   VkBuffer ab = buffer(A, 1); r = vkBindBufferMemory(dev, ab, am, 0); check(!r, "buffer bound in the import", r);
   VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(fill_comp), .pCode = fill_comp };
   VkShaderModule sm; vkCreateShaderModule(dev, &smi, NULL, &sm);
   VkDescriptorSetLayoutBinding lb = { .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT };
   VkDescriptorSetLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &lb };
   VkDescriptorSetLayout dl; vkCreateDescriptorSetLayout(dev, &li, NULL, &dl);
   VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dl };
   VkPipelineLayout pl; vkCreatePipelineLayout(dev, &pli, NULL, &pl);
   VkComputePipelineCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pl, .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main" } };
   VkPipeline pipe; r = vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &pci, NULL, &pipe); check(!r, "compute pipeline", r);
   VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
   VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &ps };
   VkDescriptorPool dp; vkCreateDescriptorPool(dev, &dpi, NULL, &dp);
   VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp, .descriptorSetCount = 1, .pSetLayouts = &dl };
   VkDescriptorSet ds; vkAllocateDescriptorSets(dev, &dai, &ds);
   VkDescriptorBufferInfo dbi = { ab, 0, VK_WHOLE_SIZE };
   VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &dbi };
   vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
   uint32_t *u = (uint32_t *)a; const uint32_t words = (uint32_t)(A / 4), groups = words / 64 / 64 * 64 > 65535 ? 65535 : words / 64;
   unsigned long bad = 0;
   for (int round = 0; round < 20; round++) {
      memset(a, round, A);                                        /* dirty lines everywhere: must not be written back over the GPU's */
      sync_(am, 0, VK_WHOLE_SIZE, 1);
      begin(); vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe); vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, NULL);
      vkCmdDispatch(cmd, groups, 1, 1);
      r = finish(); if (r) { check(0, "compute submission", r); goto out; }
      sync_(am, 0, VK_WHOLE_SIZE, 1);
      unsigned long b = 0; for (uint32_t i = 0; i < groups * 64; i++) b += u[i] != i * 3 + 1;
      bad += b;
   }
   check(!bad, "GPU writes read by the CPU, 20 rounds: wrong words", (long)bad);

   /* 2. the GPU reads what the CPU wrote: copied into memory of the driver's */
   VkBuffer nb = buffer(A, 0); VkMemoryRequirements nr; vkGetBufferMemoryRequirements(dev, nb, &nr);
   VkMemoryAllocateInfo nai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = nr.size, .memoryTypeIndex = (uint32_t)__builtin_ctz(nr.memoryTypeBits) };
   VkDeviceMemory nm; r = vkAllocateMemory(dev, &nai, NULL, &nm); if (!r) r = vkBindBufferMemory(dev, nb, nm, 0);
   uint32_t *np = NULL; if (!r) r = vkMapMemory(dev, nm, 0, VK_WHOLE_SIZE, 0, (void **)&np);
   if (!check(!r, "a buffer of the driver's own", r)) goto out;
   bad = 0;
   for (int round = 0; round < 10; round++) {
      for (uint32_t i = 0; i < words; i++) u[i] = i * 7 + (uint32_t)round;
      sync_(am, 0, VK_WHOLE_SIZE, 0);
      begin(); VkBufferCopy c = { 0, 0, A }; vkCmdCopyBuffer(cmd, ab, nb, 1, &c);
      r = finish(); if (r) { check(0, "copy submission", r); goto out; }
      for (uint32_t i = 0; i < words; i += 5) bad += np[i] != i * 7 + (uint32_t)round;
   }
   check(!bad, "CPU writes read by the GPU, 10 rounds: wrong words", (long)bad);

   /* 3. a line the CPU writes beside the GPU's bytes stays the CPU's: fill the middle, write the ends meanwhile */
   memset(a, 0, A); sync_(am, 0, VK_WHOLE_SIZE, 1);
   begin(); vkCmdFillBuffer(cmd, ab, 1 << 20, 1 << 20, 0x5a5a1234u);
   memset(a, 0x11, 1 << 20); r = finish(); memset(a + (2 << 20), 0x22, 1 << 20); sync_(am, 0, VK_WHOLE_SIZE, 1);
   bad = 0; for (uint32_t i = 0; i < 1 << 18; i++) bad += (u[i] != 0x11111111u) + (u[(1 << 18) + i] != 0x5a5a1234u) + (u[(2 << 18) + i] != 0x22222222u);
   check(!r && !bad, "CPU writes beside the GPU's kept: wrong words", (long)bad);

   /* 4. linear images at the caller's offset: the driver's own pitch, and an explicit one (IOSurface rows) */
   for (int e = 0; e < 1 + mods; e++) {
      const uint32_t W = 1000, H = 200, off = 64 * 1024 + 64;
      VkExternalMemoryImageCreateInfo xi = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, .handleTypes = HOST };
      VkSubresourceLayout pls = { .rowPitch = 4096 };
      VkImageDrmFormatModifierExplicitCreateInfoEXT me = { .sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT, .pNext = &xi, .drmFormatModifierPlaneCount = 1, .pPlaneLayouts = &pls };
      VkImageCreateInfo ic = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = e ? (void *)&me : (void *)&xi, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_B8G8R8A8_UNORM, .extent = { W, H, 1 }, .mipLevels = 1, .arrayLayers = 1,
         .samples = 1, .tiling = e ? VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT : VK_IMAGE_TILING_LINEAR, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT };
      VkImage im = VK_NULL_HANDLE; r = vkCreateImage(dev, &ic, NULL, &im);
      if (!check(!r, e ? "image at an explicit pitch" : "linear image", r)) continue;
      VkMemoryRequirements ir; vkGetImageMemoryRequirements(dev, im, &ir);
      VkImageSubresource sr = { e ? VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 0 }; VkSubresourceLayout sl; vkGetImageSubresourceLayout(dev, im, &sr, &sl);
      printf("HOSTIMPORT| image %d: size %llu alignment %llu types %#x pitch %llu\n", e, (unsigned long long)ir.size, (unsigned long long)ir.alignment, ir.memoryTypeBits, (unsigned long long)sl.rowPitch);
      r = vkBindImageMemory(dev, im, am, off); if (!check(!r, "bound in the import at 64 KiB + 64", r)) continue;
      memset(a, 0x33, A); sync_(am, 0, VK_WHOLE_SIZE, 1);
      begin();
      VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = im, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
      vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
      VkClearColorValue cc = { .float32 = { 1, 0, 0, 1 } }; vkCmdClearColorImage(cmd, im, VK_IMAGE_LAYOUT_GENERAL, &cc, 1, &ib.subresourceRange);
      r = finish(); sync_(am, 0, VK_WHOLE_SIZE, 1);
      unsigned long in = 0, out = 0; uint8_t *base = a + off;
      for (uint64_t y = 0; y < H; y++) for (uint32_t x = 0; x < W; x++) in += *(uint32_t *)(base + y * sl.rowPitch + x * 4) != 0xffff0000u;
      for (uint64_t y = 0; y < H; y++) for (uint64_t x = W * 4; x < sl.rowPitch; x++) out += base[y * sl.rowPitch + x] != 0x33;
      for (uint64_t i = 0; i < off; i++) out += a[i] != 0x33;
      check(!r && !in, "cleared texels: wrong", (long)in); check(!out, "bytes beside the texels changed", (long)out);
      vkDestroyImage(dev, im, NULL);
   }

   /* 5. refusals: pages the process cannot write, and an odd address */
   uint8_t *ro = pages(65536); memset(ro, 1, 65536); mprotect(ro, 65536, PROT_READ); VkDeviceMemory x = VK_NULL_HANDLE;
   r = import(ro, 65536, &x); check(r == VK_ERROR_INVALID_EXTERNAL_HANDLE, "read-only pages refused", r);
   r = import(ro + 64, 4096, &x); check(r == VK_ERROR_INVALID_EXTERNAL_HANDLE, "unaligned pages refused", r);

   /* 6. many short-lived imports, their pages unmapped right after */
   bad = 0; t = now();
   for (int i = 0; i < 300; i++) { uint8_t *q = pages(1 << 20); q[0] = 1; VkDeviceMemory qm; if (import(q, 1 << 20, &qm)) bad++; else vkFreeMemory(dev, qm, NULL); munmap(q, 1 << 20); }
   check(!bad, "300 imports of 1 MiB made and freed: refused", (long)bad); printf("HOSTIMPORT| %.3f ms each\n", (now() - t) / 300);

   /* 7. what maintenance costs */
   for (int dirty = 0; dirty < 2; dirty++) for (int inv = 0; inv < 2; inv++) {
      double sum = 0; for (int i = 0; i < 10; i++) { if (dirty) memset(a, i, A); t = now(); sync_(am, 0, VK_WHOLE_SIZE, inv); sum += now() - t; }
      printf("HOSTIMPORT| %s of %llu KiB, %s: %.2f ms\n", inv ? "clean+invalidate" : "clean", (unsigned long long)A >> 10, dirty ? "all dirty" : "clean already", sum / 10);
   }
   vkDeviceWaitIdle(dev); vkDestroyBuffer(dev, ab, NULL); vkFreeMemory(dev, am, NULL); munmap(a, A);
   check(1, "freed", 0);
out:
   printf("HOSTIMPORT: %s %u/%u\n", failed ? "FAILED" : "PASSED", passed, passed + failed);
   return failed != 0;
}
