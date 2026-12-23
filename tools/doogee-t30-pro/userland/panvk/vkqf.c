// SPDX-License-Identifier: BSD-2-Clause-Patent
/* vkqf: load a Vulkan ICD directly, list its queue families, then create a device with one queue of each family and
 * submit an empty batch with a fence on each queue.
 * usage: vkqf /path/to/libvulkan_xxx.{so,dylib} [only0] */
#include <dlfcn.h>
#include <stdio.h>
#include <vulkan/vulkan.h>

typedef PFN_vkVoidFunction (*icd_gipa)(VkInstance, const char *);

int
main(int argc, char **argv)
{
   if (argc < 2)
      return 2;
   setvbuf(stdout, NULL, _IONBF, 0);
   int only0 = argc > 2; /* any second argument: create family 0 only */
   void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
   if (!lib) {
      fprintf(stderr, "dlopen: %s\n", dlerror());
      return 1;
   }
   icd_gipa gipa = (icd_gipa)dlsym(lib, "vk_icdGetInstanceProcAddr");
   PFN_vkCreateInstance create_instance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
   VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
   VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
   VkInstance inst;
   if (create_instance(&ici, NULL, &inst) != VK_SUCCESS)
      return 1;
#define GET(name) PFN_##name name = (PFN_##name)gipa(inst, #name)
   GET(vkEnumeratePhysicalDevices);
   GET(vkGetPhysicalDeviceQueueFamilyProperties);
   GET(vkCreateDevice);
   GET(vkGetDeviceProcAddr);
   uint32_t n = 1;
   VkPhysicalDevice pdev;
   VkResult r = vkEnumeratePhysicalDevices(inst, &n, &pdev);
   if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || n == 0)
      return 1;
   uint32_t nf = 8;
   VkQueueFamilyProperties qf[8];
   vkGetPhysicalDeviceQueueFamilyProperties(pdev, &nf, qf);
   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci[8];
   for (uint32_t i = 0; i < nf; i++) {
      printf("family %u: flags 0x%x, %u queue(s), timestamp bits %u\n", i, qf[i].queueFlags, qf[i].queueCount,
             qf[i].timestampValidBits);
      qci[i] = (VkDeviceQueueCreateInfo){.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = i,
                                         .queueCount = 1, .pQueuePriorities = &prio};
   }
   if (only0)
      nf = 1;
   VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = nf,
                             .pQueueCreateInfos = qci};
   VkDevice dev;
   r = vkCreateDevice(pdev, &dci, NULL, &dev);
   printf("vkCreateDevice with every family: %d\n", r);
   if (r != VK_SUCCESS)
      return 1;
#define DGET(name) PFN_##name name = (PFN_##name)vkGetDeviceProcAddr(dev, #name)
   DGET(vkGetDeviceQueue);
   DGET(vkCreateFence);
   DGET(vkQueueSubmit);
   DGET(vkWaitForFences);
   DGET(vkDestroyFence);
   DGET(vkDestroyDevice);
   int bad = 0;
   for (uint32_t i = 0; i < nf; i++) {
      if (!(qf[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)))
         continue;
      VkQueue q;
      vkGetDeviceQueue(dev, i, 0, &q);
      VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
      VkFence f;
      vkCreateFence(dev, &fci, NULL, &f);
      VkResult s = vkQueueSubmit(q, 0, NULL, f);
      VkResult w = vkWaitForFences(dev, 1, &f, VK_TRUE, 1000000000ull);
      printf("family %u: submit %d, wait %d\n", i, s, w);
      bad += s != VK_SUCCESS || w != VK_SUCCESS;
      vkDestroyFence(dev, f, NULL);
   }
   vkDestroyDevice(dev, NULL);
   return bad;
}
