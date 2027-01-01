// SPDX-License-Identifier: BSD-2-Clause-Patent
// For t30connshell-host.cpp: a made-up disk under the real drivers/T30RootFile.h, which is taken as it is at the end. Only what that file calls is here.
// The disk counts files left open and calls gDisk before each step, so that a test can look at the locks or let something happen just then.
#pragma once
#include <functional>
#include <map>
#include <vector>
#include "kernel.h"
#include <sys/fcntl.h>
#include <sys/uio.h>
struct HostFile {
  std::vector<uint8_t> bytes; uint32_t uid = 0, mode = 0100644; bool regular = true, link = false;
  uint32_t supported = 7; int attrError = 0, readError = 0, left = 0; uint64_t sizeSaid = 0;      // sizeSaid: another size than bytes has (0: the true one)
};
struct vnode { const HostFile *file; }; typedef vnode *vnode_t; struct vfs_context {}; typedef vfs_context *vfs_context_t;
inline std::map<std::string, HostFile> gFiles; inline std::function<void(const char *step)> gDisk;
inline long gFilesOpen = 0; inline uint32_t gDiskSteps = 0, gDiskWrong = 0;
inline void diskStep(const char *step) { gDiskSteps++; const auto f = gDisk; if (f) f(step); }      // a copy: it may set another one
#define NULLVP (static_cast<vnode_t>(nullptr))
enum { VNODE_LOOKUP_NOFOLLOW = 1, UIO_SYSSPACE = 2, IO_NOAUTH = 0x8000, va_uid_bit = 1, va_mode_bit = 2, va_data_size_bit = 4 };
struct vnode_attr { uint32_t wanted, supported, va_uid, va_mode; uint64_t va_data_size; };
#define VATTR_INIT(a) memset((a), 0, sizeof(*(a)))
#define VATTR_WANTED(a, f) ((a)->wanted |= f##_bit)
#define VATTR_IS_SUPPORTED(a, f) (((a)->supported & f##_bit) != 0)
inline vfs_context_t vfs_context_kernel() { static vfs_context c; return &c; }
inline Credential *vfs_context_ucred(vfs_context_t) { return nullptr; } inline void *vfs_context_proc(vfs_context_t) { return nullptr; }
inline int vnode_open(const char *path, int how, int, int flags, vnode_t *out, vfs_context_t)
{
  diskStep("open"); const auto f = gFiles.find(path); if (how != FREAD) gDiskWrong++;
  if (f == gFiles.end()) return ENOENT;
  if (f->second.link && flags & VNODE_LOOKUP_NOFOLLOW) return ELOOP;
  *out = new vnode { &f->second }; gFilesOpen++; return 0;
}
inline int vnode_close(vnode_t v, int how, vfs_context_t) { diskStep("close"); if (how != FREAD) gDiskWrong++; delete v; gFilesOpen--; return 0; }
inline int vnode_isreg(vnode_t v) { return v->file->regular; }
inline int vnode_getattr(vnode_t v, vnode_attr *a, vfs_context_t)
{
  diskStep("attributes"); const HostFile &f = *v->file; if (f.attrError) return f.attrError;
  a->supported = a->wanted & f.supported;      // what is not supported holds rubbish
  a->va_uid = a->supported & va_uid_bit ? f.uid : 0; a->va_mode = a->supported & va_mode_bit ? f.mode : 0; a->va_data_size = f.sizeSaid ? f.sizeSaid : f.bytes.size();
  return 0;
}
inline int vn_rdwr(uio_rw rw, vnode_t v, caddr_t to, int size, off_t at, int, int, Credential *, int *left, void *)
{
  diskStep("read"); const HostFile &f = *v->file; if (rw != UIO_READ || at || size < 0) gDiskWrong++;
  if (f.readError) return f.readError;
  const size_t n = std::min(size_t(size), f.bytes.size()) - size_t(f.left); memcpy(to, f.bytes.data(), n); *left = int(size_t(size) - n); return 0;
}
#include "../../T30RootFile.h"
