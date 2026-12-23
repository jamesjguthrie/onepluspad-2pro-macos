// SPDX-License-Identifier: BSD-2-Clause-Patent
/* vkfmt: load a Vulkan ICD directly (as vkver does) and print the optimal-tiling, linear-tiling and buffer features of
 * the given formats (VkFormat numbers), as letters: S sampled, L linear filter, C color attachment, B blend,
 * D depth/stencil attachment, s blit src, d blit dst, T transfer src, t transfer dst, I storage image, V vertex buffer.
 * usage: vkfmt /path/to/libvulkan_xxx.{so,dylib} FORMAT... */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <vulkan/vulkan.h>

typedef PFN_vkVoidFunction (*icd_gipa)(VkInstance, const char *);

static const char *
feat(VkFormatFeatureFlags f, char *buf)
{
   static const struct { VkFormatFeatureFlags bit; char c; } m[] = {
      {VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT, 'S'},
      {VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT, 'L'},
      {VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT, 'C'},
      {VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT, 'B'},
      {VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT, 'D'},
      {VK_FORMAT_FEATURE_BLIT_SRC_BIT, 's'},
      {VK_FORMAT_FEATURE_BLIT_DST_BIT, 'd'},
      {VK_FORMAT_FEATURE_TRANSFER_SRC_BIT, 'T'},
      {VK_FORMAT_FEATURE_TRANSFER_DST_BIT, 't'},
      {VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT, 'I'},
      {VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT, 'V'},
   };
   for (unsigned i = 0; i < sizeof(m) / sizeof(m[0]); i++)
      buf[i] = (f & m[i].bit) ? m[i].c : '.';
   buf[sizeof(m) / sizeof(m[0])] = 0;
   return buf;
}

int
main(int argc, char **argv)
{
   if (argc < 3) {
      fprintf(stderr, "usage: %s ICD FORMAT...\n", argv[0]);
      return 2;
   }
   void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
   if (!lib) {
      fprintf(stderr, "dlopen: %s\n", dlerror());
      return 1;
   }
   icd_gipa gipa = (icd_gipa)dlsym(lib, "vk_icdGetInstanceProcAddr");
   PFN_vkCreateInstance create_instance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
   VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "vkfmt",
                            .apiVersion = VK_API_VERSION_1_3};
   VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
   VkInstance inst;
   if (create_instance(&ici, NULL, &inst) != VK_SUCCESS)
      return 1;
   PFN_vkEnumeratePhysicalDevices enum_pdev =
      (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
   PFN_vkGetPhysicalDeviceFormatProperties get_fmt =
      (PFN_vkGetPhysicalDeviceFormatProperties)gipa(inst, "vkGetPhysicalDeviceFormatProperties");
   uint32_t n = 1;
   VkPhysicalDevice pdev;
   VkResult r = enum_pdev(inst, &n, &pdev);
   if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || n == 0)
      return 1;
   printf("%-5s %-11s %-11s %-11s\n", "fmt", "optimal", "linear", "buffer");
   for (int i = 2; i < argc; i++) {
      VkFormatProperties p;
      char a[16], b[16], c[16];
      get_fmt(pdev, (VkFormat)atoi(argv[i]), &p);
      printf("%-5s %s %s %s\n", argv[i], feat(p.optimalTilingFeatures, a), feat(p.linearTilingFeatures, b),
             feat(p.bufferFeatures, c));
   }
   return 0;
}
