/* SPDX-License-Identifier: MIT */
/* turnbench: turns a 2560 x 1600 picture onto a 1600 x 2560 panel buffer with compute shaders (turn.comp in its variants), checks every
 * pixel against the CPU and gives the time of each. The faster one goes into the kernel (T30Mali's turn job).
 * "TURN|" lines, then "TURN: PASSED/FAILED n/m". usage: turnbench driver.dylib [RUNS=40] */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "turn_40.h"
#include "turn_41.h"
#include "turn_42.h"
#include "turn_80.h"
#include "turn_81.h"
#include "turn_82.h"
enum { W = 2560, H = 1600 };
#define FNS(X) X(vkGetDeviceQueue) X(vkCreateBuffer) X(vkGetBufferMemoryRequirements) X(vkAllocateMemory) X(vkBindBufferMemory) X(vkMapMemory) \
   X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdPushConstants) \
   X(vkCmdBindPipeline) X(vkCmdDispatch) X(vkCreateFence) X(vkWaitForFences) X(vkResetFences) X(vkQueueSubmit) X(vkResetCommandBuffer) \
   X(vkCreateShaderModule) X(vkCreatePipelineLayout) X(vkCreateComputePipelines) X(vkFlushMappedMemoryRanges) X(vkInvalidateMappedMemoryRanges)
#define D(n) static PFN_##n n;
FNS(D)
static PFN_vkGetBufferDeviceAddress address;
static VkDevice dev; static VkPhysicalDeviceMemoryProperties mp;
struct buf { VkBuffer b; VkDeviceMemory m; uint32_t *p; uint64_t bytes, at; };
struct push { uint64_t src, dst; uint32_t srcRow, dstRow, height, alpha; };
static int mkbuf(struct buf *b, uint64_t bytes)
{
   VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = bytes, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT };
   if (vkCreateBuffer(dev, &bi, NULL, &b->b)) return 0;
   VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, b->b, &mr);
   uint32_t t = 0; while (t < mp.memoryTypeCount && !((mr.memoryTypeBits >> t & 1) && (mp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))) t++;
   VkMemoryAllocateFlagsInfo fi = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
   VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &fi, .allocationSize = mr.size, .memoryTypeIndex = t };
   b->bytes = bytes;
   if (t == mp.memoryTypeCount || vkAllocateMemory(dev, &ai, NULL, &b->m) || vkBindBufferMemory(dev, b->b, b->m, 0) || vkMapMemory(dev, b->m, 0, VK_WHOLE_SIZE, 0, (void **)&b->p)) return 0;
   VkBufferDeviceAddressInfo di = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = b->b };
   return (b->at = address(dev, &di)) != 0;
}
static void sync_(struct buf *b, int inv)
{
   VkMappedMemoryRange r = { .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = b->m, .size = VK_WHOLE_SIZE };
   if (inv) vkInvalidateMappedMemoryRanges(dev, 1, &r); else vkFlushMappedMemoryRanges(dev, 1, &r);
}
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static int up(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
int main(int argc, char **argv)
{
   unsigned passed = 0, failed = 0; const int runs = argc > 2 ? atoi(argv[2]) : 40;
   void *h = dlopen(argc > 1 ? argv[1] : "/private/var/t30pay/lib/libvulkan_panfrost.dylib", RTLD_NOW);
   if (!h) { printf("TURN: FAILED dlopen %s\n", dlerror()); return 1; }
   PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vk_icdGetInstanceProcAddr");
   VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_2 };
   VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
   VkInstance inst; VkResult r = ((PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance"))(&ici, NULL, &inst);
   if (r) { printf("TURN: FAILED instance %d\n", r); return 1; }
#define I(n) PFN_##n n = (PFN_##n)gipa(inst, #n)
   I(vkEnumeratePhysicalDevices); I(vkGetPhysicalDeviceMemoryProperties); I(vkCreateDevice); I(vkGetDeviceProcAddr);
   uint32_t n = 1; VkPhysicalDevice pd = VK_NULL_HANDLE; vkEnumeratePhysicalDevices(inst, &n, &pd);
   if (!n || !pd) { printf("TURN: FAILED no device\n"); return 1; }
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   float prio = 1; VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &prio };
   VkPhysicalDeviceBufferDeviceAddressFeatures bf = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES, .bufferDeviceAddress = VK_TRUE };
   VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &bf, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci };
   r = vkCreateDevice(pd, &dci, NULL, &dev);
   if (r) { printf("TURN: FAILED device %d\n", r); return 1; }
#define L(x) x = (PFN_##x)vkGetDeviceProcAddr(dev, #x); if (!x) { printf("TURN: FAILED no " #x "\n"); return 1; }
   FNS(L)
   address = (PFN_vkGetBufferDeviceAddress)vkGetDeviceProcAddr(dev, "vkGetBufferDeviceAddress"); if (!address) { printf("TURN: FAILED no addresses\n"); return 1; }
   VkQueue queue; vkGetDeviceQueue(dev, 0, 0, &queue);
   VkCommandPoolCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
   VkCommandPool pool; vkCreateCommandPool(dev, &cpi, NULL, &pool);
   VkCommandBuffer cmd; VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
   vkAllocateCommandBuffers(dev, &cai, &cmd);
   VkFence fence; VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; vkCreateFence(dev, &fci, NULL, &fence);
   struct buf in, out;
   if (!mkbuf(&in, W * H * 4) || !mkbuf(&out, W * H * 4)) { printf("TURN: FAILED buffers\n"); return 1; }
   uint32_t *line = malloc(W * 4), *panel = malloc(W * H * 4);
   for (uint32_t y = 0; y < H; y++) { for (uint32_t x = 0; x < W; x++) line[x] = x | y << 12; memcpy(in.p + y * W, line, W * 4); }
   sync_(&in, 0);
   VkPushConstantRange pr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(struct push) };
   VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr };
   VkPipelineLayout pl; vkCreatePipelineLayout(dev, &pli, NULL, &pl);
   static const struct { const char *name; const uint32_t *code; size_t bytes; uint32_t x, y; } v[] = {
      { "4x4 a thread, along the source's rows", turn_40, sizeof(turn_40), W / 16, H / 16 },
      { "4x4 a thread, along the panel's rows", turn_41, sizeof(turn_41), H / 16, W / 16 },
      { "4x4 a thread, squares of 64", turn_42, sizeof(turn_42), W / 64 * 16, H / 64 },
      { "8x8 a thread, along the source's rows", turn_80, sizeof(turn_80), W / 16, H / 16 },
      { "8x8 a thread, along the panel's rows", turn_81, sizeof(turn_81), H / 16, W / 16 },
      { "8x8 a thread, squares of 64", turn_82, sizeof(turn_82), W / 64 * 16, H / 64 } };
   const int only = getenv("TURN_ONLY") ? atoi(getenv("TURN_ONLY")) : -1;
   for (int k = 0; k < 6; k++) {
      if (only >= 0 && k != only) continue;
      VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = v[k].bytes, .pCode = v[k].code };
      VkShaderModule sm; VkPipeline pipe = VK_NULL_HANDLE; r = vkCreateShaderModule(dev, &smi, NULL, &sm);
      VkComputePipelineCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pl, .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main" } };
      if (!r) r = vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &pci, NULL, &pipe);
      if (r) { printf("TURN| FAIL %s: pipeline %d\n", v[k].name, r); failed++; continue; }
      double t[400]; const int m = runs < 1 ? 1 : runs > 400 ? 400 : runs;
      memset(out.p, 0xcc, out.bytes); sync_(&out, 0);
      const struct push pc = { in.at, out.at, W / 4, H / 4, H, 0xff000000u };
      for (int i = 0; i < m && !r; i++) {
         vkResetCommandBuffer(cmd, 0);
         VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
         vkBeginCommandBuffer(cmd, &bi);
         vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
         vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
         vkCmdDispatch(cmd, v[k].x, v[k].y, 1);
         vkEndCommandBuffer(cmd); vkResetFences(dev, 1, &fence);
         VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
         const double s = now(); r = vkQueueSubmit(queue, 1, &si, fence); if (!r) r = vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
         t[i] = now() - s;
      }
      if (getenv("TURN_COMPILE")) { printf("TURN| built %s\n", v[k].name); continue; }
      sync_(&out, 1); memcpy(panel, out.p, W * H * 4);
      unsigned long wrong = 0;
      for (uint32_t py = 0; py < W; py++) for (uint32_t px = 0; px < H; px++) wrong += panel[py * H + px] != ((py | (H - 1 - px) << 12) | 0xff000000u);
      qsort(t, m, sizeof(t[0]), up);
      printf("TURN| %s %s: result %d, %lu of %d pixels wrong; ms min %.2f median %.2f max %.2f (%d runs)\n", r || wrong ? "FAIL" : "ok  ", v[k].name, r, wrong, W * H, t[0], t[m / 2], t[m - 1], m);
      if (r || wrong) failed++; else passed++;
      fflush(stdout);
   }
   printf("TURN: %s %u/%u\n", failed ? "FAILED" : "PASSED", passed, passed + failed);
   return failed != 0;
}
