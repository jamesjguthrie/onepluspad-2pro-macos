// SPDX-License-Identifier: BSD-2-Clause-Patent
/* vkver: load a Vulkan ICD directly and print what it reports: API and
 * conformance version, and every core feature that Vulkan 1.1, 1.2 or 1.3
 * requires, with the ones it does not have marked MISSING.
 * usage: vkver /path/to/libvulkan_xxx.{so,dylib} */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>

typedef PFN_vkVoidFunction (*icd_gipa)(VkInstance, const char *);

static int missing;

static void
need(const char *ver, const char *name, VkBool32 v)
{
   printf("  %-4s %-48s %s\n", ver, name, v ? "yes" : "MISSING");
   if (!v)
      missing++;
}

int
main(int argc, char **argv)
{
   if (argc < 2) {
      fprintf(stderr, "usage: %s ICD\n", argv[0]);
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

   PFN_vkCreateInstance create_instance =
      (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "vkver",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app,
   };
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

   uint32_t n = 1;
   VkPhysicalDevice pdev;
   r = vkEnumeratePhysicalDevices(inst, &n, &pdev);
   if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || n == 0) {
      fprintf(stderr, "no physical device (%d)\n", r);
      return 1;
   }

   VkPhysicalDeviceVulkan12Properties p12 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES,
   };
   VkPhysicalDeviceProperties2 props = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
      .pNext = &p12,
   };
   vkGetPhysicalDeviceProperties2(pdev, &props);
   uint32_t v = props.properties.apiVersion;
   printf("device %s\napiVersion %u.%u.%u\ndriver %s %s\nconformance %u.%u.%u.%u\n",
          props.properties.deviceName, VK_API_VERSION_MAJOR(v),
          VK_API_VERSION_MINOR(v), VK_API_VERSION_PATCH(v), p12.driverName,
          p12.driverInfo, p12.conformanceVersion.major,
          p12.conformanceVersion.minor, p12.conformanceVersion.subminor,
          p12.conformanceVersion.patch);

   VkPhysicalDeviceVulkan13Features f13 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
   };
   VkPhysicalDeviceVulkan12Features f12 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
      .pNext = &f13,
   };
   VkPhysicalDeviceVulkan11Features f11 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
      .pNext = &f12,
   };
   VkPhysicalDeviceFeatures2 f = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
      .pNext = &f11,
   };
   vkGetPhysicalDeviceFeatures2(pdev, &f);

   /* The spec's "Feature Requirements" for these versions. */
   printf("required features:\n");
   need("1.0", "robustBufferAccess", f.features.robustBufferAccess);
   need("1.1", "multiview", f11.multiview);
   need("1.2", "subgroupBroadcastDynamicId", f12.subgroupBroadcastDynamicId);
   need("1.2", "imagelessFramebuffer", f12.imagelessFramebuffer);
   need("1.2", "uniformBufferStandardLayout", f12.uniformBufferStandardLayout);
   need("1.2", "shaderSubgroupExtendedTypes", f12.shaderSubgroupExtendedTypes);
   need("1.2", "separateDepthStencilLayouts", f12.separateDepthStencilLayouts);
   need("1.2", "hostQueryReset", f12.hostQueryReset);
   need("1.2", "timelineSemaphore", f12.timelineSemaphore);
   need("1.3", "robustImageAccess", f13.robustImageAccess);
   need("1.3", "inlineUniformBlock", f13.inlineUniformBlock);
   need("1.3", "pipelineCreationCacheControl", f13.pipelineCreationCacheControl);
   need("1.3", "privateData", f13.privateData);
   need("1.3", "shaderDemoteToHelperInvocation",
        f13.shaderDemoteToHelperInvocation);
   need("1.3", "shaderTerminateInvocation", f13.shaderTerminateInvocation);
   need("1.3", "subgroupSizeControl", f13.subgroupSizeControl);
   need("1.3", "computeFullSubgroups", f13.computeFullSubgroups);
   need("1.3", "synchronization2", f13.synchronization2);
   need("1.3", "shaderZeroInitializeWorkgroupMemory",
        f13.shaderZeroInitializeWorkgroupMemory);
   need("1.3", "dynamicRendering", f13.dynamicRendering);
   need("1.3", "shaderIntegerDotProduct", f13.shaderIntegerDotProduct);
   need("1.3", "maintenance4", f13.maintenance4);
   need("1.3", "bufferDeviceAddress", f12.bufferDeviceAddress);
   need("1.3", "vulkanMemoryModel", f12.vulkanMemoryModel);
   need("1.3", "vulkanMemoryModelDeviceScope", f12.vulkanMemoryModelDeviceScope);
   if (f12.descriptorIndexing)
      need("1.3", "descriptorBindingInlineUniformBlockUpdateAfterBind",
           f13.descriptorBindingInlineUniformBlockUpdateAfterBind);

   printf("optional, for reference: descriptorIndexing %u, scalarBlockLayout %u, "
          "samplerMirrorClampToEdge %u, shaderDrawParameters %u, "
          "drawIndirectCount %u, multiDrawIndirect %u, geometryShader %u\n",
          f12.descriptorIndexing, f12.scalarBlockLayout,
          f12.samplerMirrorClampToEdge, f11.shaderDrawParameters,
          f12.drawIndirectCount, f.features.multiDrawIndirect,
          f.features.geometryShader);
   printf("%d required feature(s) missing\n", missing);
   return missing ? 3 : 0;
}
