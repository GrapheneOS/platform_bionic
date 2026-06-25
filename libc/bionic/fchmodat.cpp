/*
 * Copyright (C) 2015 The Android Open Source Project
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *  * Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 *  * Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in
 *    the documentation and/or other materials provided with the
 *    distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS
 * FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE
 * COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 * BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS
 * OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED
 * AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
 * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT
 * OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <errno.h>
#include <unistd.h>

#include "private/ScopedFd.h"

extern "C" int __fchmodat(int, const char*, mode_t);
extern "C" int __fchmodat2(int, const char*, mode_t, int flags);

int __fchmodat_fallback_for_old_kernels(int dirfd, const char* path, mode_t mode, int flags) {
  // AT_SYMLINK_NOFOLLOW is the only flag we have a fallback implementation for.
  if (flags != AT_SYMLINK_NOFOLLOW) {
    errno = EINVAL;
    return -1;
  }

  // Emulate AT_SYMLINK_NOFOLLOW using the mechanism described
  // at https://sourceware.org/bugzilla/show_bug.cgi?id=14578
  // comment #10.
  ScopedFd fd(openat(dirfd, path, O_PATH | O_NOFOLLOW | O_CLOEXEC));
  if (fd.get() == -1) return -1;

  // POSIX requires that ENOTSUP be returned when the system
  // doesn't support setting the mode of a symbolic link.
  // This is true for all Linux kernels.
  // We rely on the O_PATH compatibility layer added in the
  // fchmod() function to get errno correct.
  return fchmod(fd.get(), mode);
}

int fchmodat(int dirfd, const char* path, mode_t mode, int flags) {
  // Kernels >= 6.6 have an fchmodat2() system call that corresponds
  // to POSIX fchmodat(); older kernels have an fchmodat() system call
  // that doesn't take a flags argument.

  // We still give the easy cases to fchmodat() because all kernels
  // support that, and it's the historical behavior (so unsurprising
  // for anyone with a custom seccomp filter).
  if (flags == 0) return __fchmodat(dirfd, path, mode);

  // Interesting cases with flags go to fchmodat2(), if it's available.
  int saved_errno = errno;
  int result = __fchmodat2(dirfd, path, mode, flags);
  if (result != -1 || errno != ENOSYS) return result;
  errno = saved_errno;

  // TODO: remove this when we no longer support kernels < 6.6 without fchmodat2().
  return __fchmodat_fallback_for_old_kernels(dirfd, path, mode, flags);
}
