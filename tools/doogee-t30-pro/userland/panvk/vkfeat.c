// SPDX-License-Identifier: BSD-2-Clause-Patent
/* vkfeat: load a Vulkan ICD directly (as vkver does) and print the device extensions whose names contain one of the
 * given words, and the draw features and limits the T30 work touches (multi-draw, indirect draws).
 * usage: vkfeat /path/to/libvulkan_xxx.{so,dylib} [WORD...] */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

typedef PFN_vkVoidFunction (*icd_gipa)(VkInstance, const char *);

int
main(int argc, char **argv)
{
   if (argc < 2) {
      fprintf(stderr, "usage: %s ICD [WORD...]\n", argv[0]);
      return 2;
   }
   void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
   if (!lib) {
      fprintf(stderr, "dlopen: %s\n", dlerror());
      return 1;
   }
   icd_gipa gipa = (icd_gipa)dlsym(lib, "vk_icdGetInstanceProcAddr");
   if (!gipa) {
      fprintf(stderr, "no vk_icdGetInstanceProcAddr\n");
      return 1;
   }
   PFN_vkCreateInstance create_instance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
   VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "vkfeat",
                            .apiVersion = VK_API_VERSION_1_3};
   VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
   VkInstance inst;
   VkResult r = create_instance(&ici, NULL, &inst);
   if (r != VK_SUCCESS) {
      fprintf(stderr, "vkCreateInstance: %d\n", r);
      return 1;
   }
#define GET(name) PFN_##name name = (PFN_##name)gipa(inst, #name)
   GET(vkEnumeratePhysicalDevices);
   GET(vkGetPhysicalDeviceProperties2);
   GET(vkGetPhysicalDeviceFeatures2);
   GET(vkEnumerateDeviceExtensionProperties);
   uint32_t n = 1;
   VkPhysicalDevice pdev;
   r = vkEnumeratePhysicalDevices(inst, &n, &pdev);
   if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || n == 0) {
      fprintf(stderr, "no physical device (%d)\n", r);
      return 1;
   }

   uint32_t count = 0;
   vkEnumerateDeviceExtensionProperties(pdev, NULL, &count, NULL);
   VkExtensionProperties *ext = calloc(count, sizeof(*ext));
   vkEnumerateDeviceExtensionProperties(pdev, NULL, &count, ext);
   printf("%u device extensions\n", count);
   for (uint32_t i = 0; i < count; i++)
      for (int w = 2; w < argc; w++)
         if (strstr(ext[i].extensionName, argv[w])) {
            printf("  %s %u\n", ext[i].extensionName, ext[i].specVersion);
            break;
         }

   VkPhysicalDeviceMultiDrawFeaturesEXT mdf = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_FEATURES_EXT};
   VkPhysicalDeviceVulkan11Features f11 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &mdf};
   VkPhysicalDeviceFeatures2 f = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f11};
   vkGetPhysicalDeviceFeatures2(pdev, &f);
   VkPhysicalDeviceMultiDrawPropertiesEXT mdp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_PROPERTIES_EXT};
   VkPhysicalDeviceProperties2 p = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &mdp};
   vkGetPhysicalDeviceProperties2(pdev, &p);
   printf("apiVersion %u.%u.%u\n", VK_API_VERSION_MAJOR(p.properties.apiVersion),
          VK_API_VERSION_MINOR(p.properties.apiVersion), VK_API_VERSION_PATCH(p.properties.apiVersion));
   printf("multiDraw %u, maxMultiDrawCount %u\n", mdf.multiDraw, mdp.maxMultiDrawCount);
   printf("multiDrawIndirect %u, drawIndirectFirstInstance %u, maxDrawIndirectCount %u, shaderDrawParameters %u\n",
          f.features.multiDrawIndirect, f.features.drawIndirectFirstInstance, p.properties.limits.maxDrawIndirectCount,
          f11.shaderDrawParameters);
   return 0;
}
