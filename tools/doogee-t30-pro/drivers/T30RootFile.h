// SPDX-License-Identifier: BSD-2-Clause-Patent
// Reads a whole file for a driver: only a regular file that belongs to root, that nobody else can write, and of exactly the size expected. No links at its last place.
// Free with IOFreeData(result, size). May sleep on the disk: not under a lock that the way to a restart needs.
#ifndef T30_ROOT_FILE_H
#define T30_ROOT_FILE_H
#include <IOKit/IOLib.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/uio.h>
#include <sys/vnode.h>

// found: any size from 1 to 4096 will do and is told there; and nobody else may read the file either.
static inline uint8_t *readRootFile(const char *path, uint32_t size, const char *&why, uint32_t *found = nullptr)
{
  vfs_context_t ctx = vfs_context_kernel();
  vnode_t file = NULLVP;
  why = "not found";
  if (vnode_open(path, FREAD, 0, VNODE_LOOKUP_NOFOLLOW, &file, ctx)) return nullptr;
  vnode_attr a;
  VATTR_INIT(&a); VATTR_WANTED(&a, va_uid); VATTR_WANTED(&a, va_mode); VATTR_WANTED(&a, va_data_size);
  uint8_t *data = nullptr;
  if (!vnode_isreg(file) || vnode_getattr(file, &a, ctx) || !VATTR_IS_SUPPORTED(&a, va_uid) || !VATTR_IS_SUPPORTED(&a, va_mode) || !VATTR_IS_SUPPORTED(&a, va_data_size)) why = "not a plain file";
  else if (a.va_uid != 0 || (a.va_mode & (found ? 077 : 022))) why = "does not belong to root alone";
  else if (found ? !a.va_data_size || a.va_data_size > 4096 : a.va_data_size != size) why = "another size than expected";
  else if (found && !(*found = size = uint32_t(a.va_data_size))) why = "empty";
  else if (!(data = static_cast<uint8_t *>(IOMallocData(size)))) why = "no memory";
  else {
    int left = 0;
    const int error = vn_rdwr(UIO_READ, file, reinterpret_cast<caddr_t>(data), int(size), 0, UIO_SYSSPACE, IO_NOAUTH, vfs_context_ucred(ctx), &left, vfs_context_proc(ctx));
    if (error || left) { why = "could not be read"; for (uint32_t i = 0; i < size; i++) const_cast<volatile uint8_t *>(data)[i] = 0; IOFreeData(data, size); data = nullptr; }
  }
  vnode_close(file, FREAD, ctx);
  if (data) why = nullptr;
  return data;
}
#endif
