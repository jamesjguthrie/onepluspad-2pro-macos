// SPDX-License-Identifier: MIT
// T30PageSize.h   included ONCE in each of our two libraries (T30MaliMetalPlugin.mm; a copy is in Mesa's t30drm.c): the page size without asking the kernel.
// libc's getpagesize() and sysconf(_SC_PAGESIZE) read hw.pagesize, which Safari's graphics process may not (sandbox): they answer -1 there, every
// check of a shared surface failed and pages stayed empty. vm_page_size needs no permission. Hidden symbols: the linker takes them for all
// objects of this library before the system's; other libraries see nothing of it.
#pragma once
#include <dlfcn.h>
#include <mach/vm_page_size.h>
#include <sys/sysctl.h>
#include <unistd.h>
#ifdef __cplusplus
extern "C" {
#endif
__attribute__((visibility("hidden"), used)) int getpagesize(void) { return (int)vm_page_size; }
__attribute__((visibility("hidden"), used)) long sysconf(int name)
{
   if (name == _SC_PAGESIZE) return (long)vm_page_size;
   if (name == _SC_PHYS_PAGES) { uint64_t bytes = 0; size_t size = sizeof(bytes); if (!sysctlbyname("hw.memsize", &bytes, &size, NULL, 0)) return (long)(bytes / vm_page_size); }
   static long (*system_sysconf)(int);
   if (!system_sysconf) *(void **)&system_sysconf = dlsym(RTLD_NEXT, "sysconf");
   return system_sysconf ? system_sysconf(name) : -1;
}
#ifdef __cplusplus
}
#endif
