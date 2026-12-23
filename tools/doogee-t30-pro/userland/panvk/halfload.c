/* SPDX-License-Identifier: MIT */
/* halfload: checks the two compiler changes of metal28 on the tablet: (1) 16-bit float sources folded into 32-bit instructions, all
 * 65,536 values against the CPU; (2) merged buffer loads, at every word offset and up to the last word of a bounds-checked buffer.
 * Run it plain and with BIFROST_MESA_DEBUG=nomerge,nowiden; the OUT files of both runs must be equal.
 * "HALFLOAD|" lines, then "HALFLOAD: PASSED/FAILED n/m". usage: halfload driver.dylib [OUT] */
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "hl_widen.h"
#include "hl_ssbo.h"
#include "hl_ubo.h"

static unsigned passed, failed;
static int check(int ok, const char *what, long v)
{
   if (ok) passed++; else failed++;
   printf("HALFLOAD| %s %s (%ld)\n", ok ? "ok  " : "FAIL", what, v); fflush(stdout);
   return ok;
}
#define FNS(X) X(vkGetDeviceQueue) X(vkCreateBuffer) X(vkGetBufferMemoryRequirements) X(vkAllocateMemory) X(vkBindBufferMemory) X(vkMapMemory) \
   X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdPushConstants) X(vkCmdPipelineBarrier) \
   X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdDispatch) X(vkCreateFence) X(vkWaitForFences) X(vkResetFences) X(vkQueueSubmit) \
   X(vkResetCommandBuffer) X(vkCreateShaderModule) X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkCreateComputePipelines) \
   X(vkCreateDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkFlushMappedMemoryRanges) X(vkInvalidateMappedMemoryRanges)
#define D(n) static PFN_##n n;
FNS(D)
static VkDevice dev; static VkQueue queue; static VkCommandBuffer cmd; static VkFence fence; static VkPhysicalDeviceMemoryProperties mp;
struct buf { VkBuffer b; VkDeviceMemory m; uint32_t *p; uint64_t bytes; };
struct push { float one, zero, inf, ninf; uint32_t base; };

static int mkbuf(struct buf *b, uint64_t bytes)
{
   VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = bytes, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT };
   if (vkCreateBuffer(dev, &bi, NULL, &b->b)) return 0;
   VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, b->b, &mr);
   uint32_t t = 0; while (t < mp.memoryTypeCount && !((mr.memoryTypeBits >> t & 1) && (mp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))) t++;
   VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t };
   b->bytes = bytes;
   return t < mp.memoryTypeCount && !vkAllocateMemory(dev, &ai, NULL, &b->m) && !vkBindBufferMemory(dev, b->b, b->m, 0) && !vkMapMemory(dev, b->m, 0, VK_WHOLE_SIZE, 0, (void **)&b->p);
}
static void sync_(struct buf *b, int inv)
{
   VkMappedMemoryRange r = { .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = b->m, .size = VK_WHOLE_SIZE };
   if (inv) vkInvalidateMappedMemoryRanges(dev, 1, &r); else vkFlushMappedMemoryRanges(dev, 1, &r);
}
struct prog { VkPipeline pipe; VkPipelineLayout pl; VkDescriptorSet ds; VkDescriptorType in; };
static VkResult mkprog(struct prog *p, const uint32_t *code, size_t size, VkDescriptorType in)
{
   p->in = in;
   VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size, .pCode = code };
   VkShaderModule sm; VkResult r = vkCreateShaderModule(dev, &smi, NULL, &sm); if (r) return r;
   VkDescriptorSetLayoutBinding lb[2] = { { 0, in, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL }, { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL } };
   VkDescriptorSetLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = lb };
   VkDescriptorSetLayout dl; vkCreateDescriptorSetLayout(dev, &li, NULL, &dl);
   VkPushConstantRange pr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(struct push) };
   VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr };
   vkCreatePipelineLayout(dev, &pli, NULL, &p->pl);
   VkComputePipelineCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = p->pl, .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main" } };
   if ((r = vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &pci, NULL, &p->pipe))) return r;
   VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 }, { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1 } };
   VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 2, .pPoolSizes = ps };
   VkDescriptorPool dp; vkCreateDescriptorPool(dev, &dpi, NULL, &dp);
   VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp, .descriptorSetCount = 1, .pSetLayouts = &dl };
   return vkAllocateDescriptorSets(dev, &dai, &p->ds);
}
static VkResult run(struct prog *p, struct buf *in, uint64_t range, struct buf *out, struct push pc, uint32_t groups)
{
   VkDescriptorBufferInfo a = { in->b, 0, range }, b = { out->b, 0, VK_WHOLE_SIZE };
   VkWriteDescriptorSet w[2] = { { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = p->ds, .descriptorCount = 1, .descriptorType = p->in, .pBufferInfo = &a },
      { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = p->ds, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &b } };
   vkUpdateDescriptorSets(dev, 2, w, 0, NULL);
   memset(out->p, 0xcc, out->bytes); sync_(in, 0); sync_(out, 0);
   vkResetCommandBuffer(cmd, 0);
   VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
   vkBeginCommandBuffer(cmd, &bi);
   vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p->pipe);
   vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p->pl, 0, 1, &p->ds, 0, NULL);
   vkCmdPushConstants(cmd, p->pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
   vkCmdDispatch(cmd, groups, 1, 1);
   VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
   vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
   vkEndCommandBuffer(cmd); vkResetFences(dev, 1, &fence);
   VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
   if (getenv("HALFLOAD_COMPILE")) return VK_SUCCESS;            /* build machine without a GPU: only the compiler's output counts */
   VkResult r = vkQueueSubmit(queue, 1, &si, fence); if (!r) r = vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
   sync_(out, 1); return r;
}
static float half(uint32_t h)
{
   int e = h >> 10 & 31, m = h & 1023; float f = e == 31 ? (m ? NAN : INFINITY) : e ? ldexpf((float)(m + 1024), e - 25) : ldexpf((float)m, -24);
   return h >> 15 & 1 ? -f : f;
}
static uint32_t bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
/* equal bits; -0 and +0 are the same only where the operation leaves that open */
static int same(uint32_t got, float want, int zero_free) { return got == bits(want) || (zero_free && want == 0 && !(got << 1)); }

int main(int argc, char **argv)
{
   void *h = dlopen(argc > 1 ? argv[1] : "/usr/local/t30/lib/libvulkan_panfrost.dylib", RTLD_NOW);
   if (!h) { printf("HALFLOAD: FAILED dlopen %s\n", dlerror()); return 1; }
   PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vk_icdGetInstanceProcAddr");
   VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1 };
   VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
   VkInstance inst; VkResult r = ((PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance"))(&ici, NULL, &inst);
   if (r) { printf("HALFLOAD: FAILED instance %d\n", r); return 1; }
#define I(n) PFN_##n n = (PFN_##n)gipa(inst, #n)
   I(vkEnumeratePhysicalDevices); I(vkGetPhysicalDeviceMemoryProperties); I(vkCreateDevice); I(vkGetDeviceProcAddr);
   uint32_t n = 1; VkPhysicalDevice pd = VK_NULL_HANDLE; vkEnumeratePhysicalDevices(inst, &n, &pd);
   if (!n || !pd) { printf("HALFLOAD: FAILED no device\n"); return 1; }
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   float prio = 1; VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &prio };
   VkPhysicalDeviceFeatures f = { .robustBufferAccess = VK_TRUE };
   VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci, .pEnabledFeatures = &f };
   r = vkCreateDevice(pd, &dci, NULL, &dev);
   if (!check(!r, "device with robustBufferAccess", r)) goto out;
#define L(x) x = (PFN_##x)vkGetDeviceProcAddr(dev, #x); if (!x) { check(0, "no " #x, 0); goto out; }
   FNS(L)
   vkGetDeviceQueue(dev, 0, 0, &queue);
   VkCommandPoolCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
   VkCommandPool pool; vkCreateCommandPool(dev, &cpi, NULL, &pool);
   VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
   vkAllocateCommandBuffers(dev, &cai, &cmd);
   VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; vkCreateFence(dev, &fci, NULL, &fence);
   FILE *o = argc > 2 ? fopen(argv[2], "wb") : NULL;
   struct push pc = { 1, 0, INFINITY, -INFINITY, 0 };

   /* 1. every half value, against the CPU (subnormal halves are normal 32-bit values: they must not become 0) */
   struct buf in, out; struct prog p;
   if (!check(mkbuf(&in, 65536 * 4) && mkbuf(&out, 65536 * 32), "buffers", 0)) goto out;
   for (uint32_t i = 0; i < 65536; i++) in.p[i] = i | (i * 40503u & 0xffff) << 16;
   r = mkprog(&p, hl_widen, sizeof(hl_widen), VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
   if (!check(!r, "half shader", r)) goto out;
   r = run(&p, &in, VK_WHOLE_SIZE, &out, pc, 1024);
   if (!check(!r, "half run", r)) goto out;
   unsigned long bad[8] = { 0 }, sub = 0, nans = 0, shown = 0;
   for (uint32_t i = 0; i < 65536; i++) {
      float x = half(i), y = half(i * 40503u & 0xffff); const uint32_t *g = out.p + i * 8;
      if (isnan(x) || isnan(y)) {                                 /* a NaN stays a NaN, and compares false */
         nans++;
         for (int k = 0; k < 8; k++) {
            float v; memcpy(&v, g + k, 4);
            bad[k] += k == 0 || k == 7 ? isnan(x) && !isnan(v) : k == 1 || k == 6 ? isnan(y) && !isnan(v) : k == 5 ? !isnan(v) : k == 4 ? (g[4] & 4) || (isnan(x) && (g[4] & 1)) || (isnan(y) && (g[4] & 2)) : 0;
         }
         continue;
      }
      float s = x + y; uint32_t c = (x < 0) | (y >= 1) << 1 | (x == y) << 2;
      int ok[8] = { same(g[0], x, 0), same(g[1], y, 1), same(g[2], x, 0), same(g[3], y, 0), g[4] == c, isnan(s) ? 1 : same(g[5], s, 1), same(g[6], -fabsf(y), 0), same(g[7], floorf(x), 1) };
      for (int k = 0; k < 8; k++) if (!ok[k]) {
         bad[k]++; if (!(i >> 10 & 31)) sub++;
         if (shown++ < 8) printf("HALFLOAD|   half %04x %04x op %d: got %08x\n", i, i * 40503u & 0xffff, k, g[k]);
      }
   }
   static const char *const ops[8] = { "x * 1", "y + 0", "min(x, inf)", "max(y, -inf)", "x < 0, y >= 1, x == y", "x * 1 + y", "-|y| * 1", "floor(x)" };
   for (int k = 0; k < 8; k++) check(!bad[k], ops[k], (long)bad[k]);
   printf("HALFLOAD| wrong with x subnormal or zero: %lu; %lu pairs have a NaN\n", sub, nans);
   if (o) fwrite(out.p, 1, out.bytes, o);

   /* 2. sixteen neighbouring words, at every word offset over a page border, and at the end of a bounds-checked buffer */
   struct buf d, e;
   if (!check(mkbuf(&d, 16384) && mkbuf(&e, 256), "load buffers", 0)) goto out;
   for (uint32_t i = 0; i < 4096; i++) d.p[i] = 0x10000 + i * 7;
   for (int u = 0; u < 2; u++) {
      r = u ? mkprog(&p, hl_ubo, sizeof(hl_ubo), VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) : mkprog(&p, hl_ssbo, sizeof(hl_ssbo), VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
      if (!check(!r, u ? "uniform shader" : "storage shader", r)) goto out;
      unsigned long wrong = 0, lost = 0, leak = 0;
      for (uint32_t w = 1000; w < 1048 && !r; w++) {
         pc.base = w * 4; r = run(&p, &d, 16384, &e, pc, 1);
         for (uint32_t k = 0; k < 16; k++) wrong += e.p[k] != ((0x10000 + (w + k) * 7) ^ 0x5a5a0000u);
      }
      check(!r && !wrong, u ? "uniform words at 48 offsets" : "storage words at 48 offsets", r ? r : (long)wrong);
      for (uint32_t w = 1024 - 16; w < 1024 + 16 && !r; w++) {         /* the buffer ends at word 1024 */
         pc.base = w * 4; r = run(&p, &d, 4096, &e, pc, 1);
         for (uint32_t k = 0; k < 16; k++) {
            uint32_t v = e.p[k] ^ 0x5a5a0000u, want = 0x10000 + (w + k) * 7;
            if (w + k < 1024) lost += v != want; else leak += v != 0 && !(v >= 0x10000 && v < 0x10000 + 1024 * 7 && (v - 0x10000) % 7 == 0);
         }
      }
      check(!r && !leak, u ? "nothing from past a uniform buffer's end" : "nothing from past a storage buffer's end", r ? r : (long)leak);
      printf("HALFLOAD| words inside the buffer that a load over the end lost: %lu (allowed without robustBufferAccess2)\n", lost);
      if (r) break;
   }
out:
   if (dev && !failed && o) fclose(o);
   printf("HALFLOAD: %s %u/%u\n", failed ? "FAILED" : "PASSED", passed, passed + failed);
   return failed != 0;
}
