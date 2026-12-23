// SPDX-License-Identifier: BSD-2-Clause-Patent
// A loader's entry in front of one Vulkan driver: vkGetInstanceProcAddr answered by the driver's vk_icdGetInstanceProcAddr.
// The metal2vulkan runtime opens a loader by path and looks up vkGetInstanceProcAddr; Mesa's PanVK exports only the ICD entry
// points (upstream's Turnip patch 0005 adds the export to the driver itself on Apple). The driver: T30_VK_DRIVER, else
// libvulkan_panfrost.dylib (Apple) / libvulkan_panfrost.so beside this library.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void (*vk_void_fn)(void);
typedef vk_void_fn (*gipa_fn)(void *instance, const char *name);
static gipa_fn driver_gipa;

__attribute__((constructor)) static void open_driver(void)
{
    char path[4096];
    const char *chosen = getenv("T30_VK_DRIVER");
    if (!chosen) {
        Dl_info self;
        if (!dladdr((void *)open_driver, &self) || !self.dli_fname || strlen(self.dli_fname) >= sizeof path - 32)
            return;
        strcpy(path, self.dli_fname);
        char *slash = strrchr(path, '/');
        strcpy(slash ? slash + 1 : path,
#ifdef __APPLE__
               "libvulkan_panfrost.dylib");
#else
               "libvulkan_panfrost.so");
#endif
        chosen = path;
    }
    void *driver = dlopen(chosen, RTLD_NOW | RTLD_LOCAL);
    if (!driver) {
        fprintf(stderr, "t30vkentry: cannot open %s: %s\n", chosen, dlerror());
        return;
    }
    driver_gipa = (gipa_fn)dlsym(driver, "vk_icdGetInstanceProcAddr");
    if (!driver_gipa)
        fprintf(stderr, "t30vkentry: %s has no vk_icdGetInstanceProcAddr\n", chosen);
}

__attribute__((visibility("default"))) vk_void_fn vkGetInstanceProcAddr(void *instance, const char *name)
{
    return driver_gipa ? driver_gipa(instance, name) : NULL;
}
