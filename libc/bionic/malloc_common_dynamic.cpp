/*
 * Copyright (C) 2009 The Android Open Source Project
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

#if defined(LIBC_STATIC)
#error This file should not be compiled for static targets.
#endif

// Contains a thin layer that calls whatever real native allocator
// has been defined. For the libc shared library, this allows the
// implementation of a debug malloc that can intercept all of the allocation
// calls and add special debugging code to attempt to catch allocation
// errors. All of the debugging code is implemented in a separate shared
// library that is only loaded when the property "libc.debug.malloc.options"
// is set to a non-zero value. There are three functions exported to
// allow ddms, or other external users to get information from the debug
// allocation.
//   get_malloc_leak_info: Returns information about all of the known native
//                         allocations that are currently in use.
//   free_malloc_leak_info: Frees the data allocated by the call to
//                          get_malloc_leak_info.
//   write_malloc_leak_info: Writes the leak info data to a file.

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <android/dlext.h>

#include <platform/bionic/malloc.h>
#include <private/ScopedPthreadMutexLocker.h>
#include <private/bionic_config.h>
#include <private/bionic_defs.h>
#include <private/bionic_malloc_dispatch.h>

#include <sys/system_properties.h>

#include "gwp_asan_wrappers.h"
#include "heap_tagging.h"
#include "heap_zero_init.h"
#include "malloc_common.h"
#include "malloc_common_dynamic.h"
#include "malloc_heapprofd.h"
#include "malloc_limit.h"

// =============================================================================
// Global variables instantations.
// =============================================================================
pthread_mutex_t gGlobalsMutateLock = PTHREAD_MUTEX_INITIALIZER;

_Atomic bool gGlobalsMutating = false;

bool gZygoteChild = false;

// In a Zygote child process, this is set to true if profiling of this process
// is allowed. Note that this is set at a later time than gZygoteChild. The
// latter is set during the fork (while still in zygote's SELinux domain). While
// this bit is set after the child is specialized (and has transferred SELinux
// domains if applicable). These two flags are read by the
// BIONIC_SIGNAL_PROFILER handler, which does nothing if the process is not
// profileable.
_Atomic bool gZygoteChildProfileable = false;

// =============================================================================

static constexpr char kHooksSharedLib[] = "libc_malloc_hooks.so";
static constexpr char kHooksPrefix[] = "hooks";
static constexpr char kHooksPropertyEnable[] = "libc.debug.hooks.enable";
static constexpr char kHooksEnvEnable[] = "LIBC_HOOKS_ENABLE";

static constexpr char kDebugSharedLib[] = "libc_malloc_debug.so";
static constexpr char kDebugPrefix[] = "debug";
static constexpr char kDebugPropertyOptions[] = "libc.debug.malloc.options";
static constexpr char kDebugPropertyProgram[] = "libc.debug.malloc.program";
static constexpr char kDebugEnvOptions[] = "LIBC_DEBUG_MALLOC_OPTIONS";

typedef bool (*InitializeFuncType)(const MallocDispatch*, bool*, const char*);
typedef void (*FinalizeFuncType)();
typedef void (*GetMallocLeakInfoFuncType)(uint8_t**, size_t*, size_t*, size_t*, size_t*);
typedef void (*FreeMallocLeakInfoFuncType)(uint8_t*);
typedef bool (*WriteMallocLeakInfoFuncType)(FILE*);
typedef ssize_t (*MallocBacktraceFuncType)(void*, uintptr_t*, size_t);

struct MallocExtrasDispatch {
  InitializeFuncType initialize;
  FinalizeFuncType finalize;
  GetMallocLeakInfoFuncType get_malloc_leak_info;
  FreeMallocLeakInfoFuncType free_malloc_leak_info;
  WriteMallocLeakInfoFuncType write_malloc_leak_info;
  MallocBacktraceFuncType malloc_backtrace;
};

static MallocExtrasDispatch gMallocExtrasDispatch = {};

extern "C" int __cxa_atexit(void (*func)(void *), void *arg, void *dso);

template <typename FunctionType>
inline bool InitMallocFunction(void* impl_handle, FunctionType* func, const char* symbol,
                               char* suffix_start, const char* suffix) {
  strcpy(suffix_start, suffix);
  *func = reinterpret_cast<FunctionType>(dlsym(impl_handle, symbol));
  if (*func == nullptr) {
    error_log("%s: dlsym(\"%s\") failed", getprogname(), symbol);
    return false;
  }
  return true;
}

static bool InitMallocExtras(void* impl_handle, const char* symbol, char* suffix_start) {
  // It is presumed that the last library that is loaded will be the set of extra
  // functions used.
  if (!InitMallocFunction<InitializeFuncType>(impl_handle, &gMallocExtrasDispatch.initialize,
                                              symbol, suffix_start, "initialize")) {
    return false;
  }
  if (!InitMallocFunction<FinalizeFuncType>(impl_handle, &gMallocExtrasDispatch.finalize, symbol,
                                            suffix_start, "finalize")) {
    return false;
  }
  if (!InitMallocFunction<GetMallocLeakInfoFuncType>(
          impl_handle, &gMallocExtrasDispatch.get_malloc_leak_info, symbol, suffix_start,
          "get_malloc_leak_info")) {
    return false;
  }
  if (!InitMallocFunction<FreeMallocLeakInfoFuncType>(
          impl_handle, &gMallocExtrasDispatch.free_malloc_leak_info, symbol, suffix_start,
          "free_malloc_leak_info")) {
    return false;
  }
  if (!InitMallocFunction<WriteMallocLeakInfoFuncType>(
          impl_handle, &gMallocExtrasDispatch.write_malloc_leak_info, symbol, suffix_start,
          "write_malloc_leak_info")) {
    return false;
  }
  if (!InitMallocFunction<MallocBacktraceFuncType>(impl_handle,
                                                   &gMallocExtrasDispatch.malloc_backtrace, symbol,
                                                   suffix_start, "malloc_backtrace")) {
    return false;
  }
  return true;
}

static bool InitMallocFunctions(void* impl_handle, MallocDispatch* table, const char* symbol,
                                char* suffix_start) {
  if (!InitMallocFunction<MallocFree>(impl_handle, &table->free, symbol, suffix_start, "free")) {
    return false;
  }
  if (!InitMallocFunction<MallocFreeSized>(impl_handle, &table->free_sized, symbol, suffix_start,
                                           "free_sized")) {
    return false;
  }
  if (!InitMallocFunction<MallocFreeAlignedSized>(impl_handle, &table->free_aligned_sized, symbol,
                                                  suffix_start, "free_aligned_sized")) {
    return false;
  }
  if (!InitMallocFunction<MallocCalloc>(impl_handle, &table->calloc, symbol, suffix_start,
                                        "calloc")) {
    return false;
  }
  if (!InitMallocFunction<MallocMallinfo>(impl_handle, &table->mallinfo, symbol, suffix_start,
                                          "mallinfo")) {
    return false;
  }
  if (!InitMallocFunction<MallocMallopt>(impl_handle, &table->mallopt, symbol, suffix_start,
                                         "mallopt")) {
    return false;
  }
  if (!InitMallocFunction<MallocMalloc>(impl_handle, &table->malloc, symbol, suffix_start,
                                        "malloc")) {
    return false;
  }
  if (!InitMallocFunction<MallocMallocInfo>(impl_handle, &table->malloc_info, symbol, suffix_start,
                                            "malloc_info")) {
    return false;
  }
  if (!InitMallocFunction<MallocMallocUsableSize>(impl_handle, &table->malloc_usable_size, symbol,
                                                  suffix_start, "malloc_usable_size")) {
    return false;
  }
  if (!InitMallocFunction<MallocMemalign>(impl_handle, &table->memalign, symbol, suffix_start,
                                          "memalign")) {
    return false;
  }
  if (!InitMallocFunction<MallocPosixMemalign>(impl_handle, &table->posix_memalign, symbol,
                                               suffix_start, "posix_memalign")) {
    return false;
  }
  if (!InitMallocFunction<MallocAlignedAlloc>(impl_handle, &table->aligned_alloc, symbol,
                                              suffix_start, "aligned_alloc")) {
    return false;
  }
  if (!InitMallocFunction<MallocRealloc>(impl_handle, &table->realloc, symbol, suffix_start,
                                         "realloc")) {
    return false;
  }
  if (!InitMallocFunction<MallocReallocArray>(impl_handle, &table->reallocarray, symbol,
                                              suffix_start, "reallocarray")) {
    return false;
  }
  if (!InitMallocFunction<MallocIterate>(impl_handle, &table->malloc_iterate, symbol, suffix_start,
                                         "malloc_iterate")) {
    return false;
  }
  if (!InitMallocFunction<MallocMallocDisable>(impl_handle, &table->malloc_disable, symbol,
                                               suffix_start, "malloc_disable")) {
    return false;
  }
  if (!InitMallocFunction<MallocMallocEnable>(impl_handle, &table->malloc_enable, symbol,
                                              suffix_start, "malloc_enable")) {
    return false;
  }
#if defined(HAVE_DEPRECATED_MALLOC_FUNCS)
  if (!InitMallocFunction<MallocPvalloc>(impl_handle, &table->pvalloc, symbol, suffix_start,
                                         "pvalloc")) {
    return false;
  }
  if (!InitMallocFunction<MallocValloc>(impl_handle, &table->valloc, symbol, suffix_start,
                                        "valloc")) {
    return false;
  }
#endif

  return true;
}

bool InitSharedLibrary(void* impl_handle, const char* shared_lib, const char* prefix, MallocDispatch* dispatch_table) {
  // In order to avoid having to copying the prefix over and over, set it once
  // and pass in the start of the suffix to InitMallocFunction to be filled in.
  char symbol[128];
  char* suffix_start = stpcpy(symbol, prefix);
  *suffix_start++ = '_';

  if (InitMallocExtras(impl_handle, symbol, suffix_start) &&
      InitMallocFunctions(impl_handle, dispatch_table, symbol, suffix_start)) {
    return true;
  }

  error_log("%s: library %s didn't implement all needed functions", getprogname(), shared_lib);
  gMallocExtrasDispatch = {};
  return false;
}

extern "C" struct android_namespace_t* android_get_exported_namespace(const char* name);

void* LoadSharedLibrary(const char* shared_lib, const char* prefix, MallocDispatch* dispatch_table) {
  void* impl_handle = nullptr;
  // TODO(b/369944471) Remove com.android.runtime support
  // Try to load the libc_malloc_* libs from the "runtime" namespace and then
  // fall back to dlopen() to load them from the default namespace.
  //
  // The libraries are packaged in the runtime APEX together with libc.so.
  // However, since the libc.so is searched via the symlink in the system
  // partition (/system/lib/libc.so -> /apex/com.android.runtime/bionic/libc.so)
  // libc.so is loaded into the default namespace. If we just dlopen() here, the
  // linker will load the libs found in /system/lib which might be incompatible
  // with libc.so in the runtime APEX. Use android_dlopen_ext to explicitly load
  // the ones in the runtime APEX.
  struct android_namespace_t* runtime_ns = android_get_exported_namespace("com_android_runtime");
  if (runtime_ns != nullptr) {
    const android_dlextinfo dlextinfo = {
      .flags = ANDROID_DLEXT_USE_NAMESPACE,
      .library_namespace = runtime_ns,
    };
    impl_handle = android_dlopen_ext(shared_lib, RTLD_NOW | RTLD_LOCAL, &dlextinfo);
  }

  if (impl_handle == nullptr) {
    impl_handle = dlopen(shared_lib, RTLD_NOW | RTLD_LOCAL);
  }

  if (impl_handle == nullptr) {
    error_log("%s: Unable to open shared library %s: %s", getprogname(), shared_lib, dlerror());
    return nullptr;
  }

  if (!InitSharedLibrary(impl_handle, shared_lib, prefix, dispatch_table)) {
    dlclose(impl_handle);
    impl_handle = nullptr;
  }

  return impl_handle;
}

bool FinishInstallHooks(libc_globals* globals, const char* options, const char* prefix) {
  // If GWP-ASan was initialised, we should use it as the dispatch table for
  // heapprofd/malloc_debug/malloc_debug.
  const MallocDispatch* prev_dispatch = GetDefaultDispatchTable();
  if (prev_dispatch == nullptr) {
    prev_dispatch = NativeAllocatorDispatch();
  }

  if (!gMallocExtrasDispatch.initialize(prev_dispatch, &gZygoteChild, options)) {
    error_log("%s: failed to enable malloc %s", getprogname(), prefix);
    gMallocExtrasDispatch = {};
    return false;
  }

  // Do a pointer swap so that all of the functions become valid at once to
  // avoid any initialization order problems.
  atomic_store(&globals->default_dispatch_table, &globals->malloc_dispatch_table);
  if (!MallocLimitInstalled()) {
    atomic_store(&globals->current_dispatch_table, &globals->malloc_dispatch_table);
  }

  // Use atexit to trigger the cleanup function. This avoids a problem
  // where another atexit function is used to cleanup allocated memory,
  // but the finalize function was already called. This particular error
  // seems to be triggered by a zygote spawned process calling exit.
  int ret_value = __cxa_atexit(
      [](void*) {
        // Our BSD stdio implementation doesn't close the standard streams,
        // it only flushes them. Other unclosed FILE*s will show up as
        // malloc leaks, but to avoid the standard streams showing up in
        // leak reports, close them here.
        fclose(stdin);
        fclose(stdout);
        fclose(stderr);

        gMallocExtrasDispatch.finalize();
      },
      nullptr, nullptr);
  if (ret_value != 0) {
    // We don't consider this a fatal error.
    warning_log("failed to set atexit cleanup function: %d", ret_value);
  }
  return true;
}

static bool InstallHooks(libc_globals* globals, const char* options, const char* prefix,
                         const char* shared_lib) {
  void* impl_handle = LoadSharedLibrary(shared_lib, prefix, &globals->malloc_dispatch_table);
  if (impl_handle == nullptr) {
    return false;
  }

  if (!FinishInstallHooks(globals, options, prefix)) {
    dlclose(impl_handle);
    return false;
  }
  return true;
}

static bool CheckLoadMallocHooks(char** options) {
  char* env = getenv(kHooksEnvEnable);
  if ((env == nullptr || env[0] == '\0' || env[0] == '0') &&
      (__system_property_get(kHooksPropertyEnable, *options) == 0 || *options[0] == '\0' ||
       *options[0] == '0')) {
    return false;
  }
  *options = nullptr;
  return true;
}

static bool CheckLoadMallocDebug(char** options) {
  // If kDebugMallocEnvOptions is set then it overrides the system properties.
  char* env = getenv(kDebugEnvOptions);
  if (env == nullptr || env[0] == '\0') {
    if (__system_property_get(kDebugPropertyOptions, *options) == 0 || *options[0] == '\0') {
      return false;
    }

    // Check to see if only a specific program should have debug malloc enabled.
    char program[PROP_VALUE_MAX];
    if (__system_property_get(kDebugPropertyProgram, program) != 0 &&
        strstr(getprogname(), program) == nullptr) {
      return false;
    }
  } else {
    *options = env;
  }
  return true;
}

extern "C" const char* __scudo_get_stack_depot_addr();
extern "C" const char* __scudo_get_region_info_addr();
extern "C" const char* __scudo_get_ring_buffer_addr();
extern "C" size_t __scudo_get_ring_buffer_size();
extern "C" size_t __scudo_get_stack_depot_size();

// Initializes memory allocation framework once per process.
void MallocInitImpl(libc_globals* globals) {
  char prop[PROP_VALUE_MAX];
  char* options = prop;

  MaybeInitGwpAsanFromLibc(globals);

#if defined(USE_SCUDO) && !__has_feature(hwaddress_sanitizer)
  __libc_shared_globals()->scudo_stack_depot = __scudo_get_stack_depot_addr();
  __libc_shared_globals()->scudo_region_info = __scudo_get_region_info_addr();
  __libc_shared_globals()->scudo_ring_buffer = __scudo_get_ring_buffer_addr();
  __libc_shared_globals()->scudo_ring_buffer_size = __scudo_get_ring_buffer_size();
  __libc_shared_globals()->scudo_stack_depot_size = __scudo_get_stack_depot_size();
#endif

  // Prefer malloc debug since it existed first and is a more complete
  // malloc interceptor than the hooks.
  bool hook_installed = false;
  if (CheckLoadMallocDebug(&options)) {
    hook_installed = InstallHooks(globals, options, kDebugPrefix, kDebugSharedLib);
  } else if (CheckLoadMallocHooks(&options)) {
    hook_installed = InstallHooks(globals, options, kHooksPrefix, kHooksSharedLib);
  }

  if (!hook_installed) {
    if (HeapprofdShouldLoad()) {
      HeapprofdInstallHooksAtInit(globals);
    }
  } else {
    // Record the fact that incompatible hooks are active, to skip any later
    // heapprofd signal handler invocations.
    HeapprofdRememberHookConflict();
  }
}

// =============================================================================
// Functions to support dumping of native heap allocations using malloc debug.
// =============================================================================
bool GetMallocLeakInfo(android_mallopt_leak_info_t* leak_info) {
  if (gMallocExtrasDispatch.get_malloc_leak_info == nullptr) {
    errno = ENOTSUP;
    return false;
  }
  gMallocExtrasDispatch.get_malloc_leak_info(&leak_info->buffer, &leak_info->overall_size,
                                             &leak_info->info_size, &leak_info->total_memory,
                                             &leak_info->backtrace_size);
  return true;
}

bool FreeMallocLeakInfo(android_mallopt_leak_info_t* leak_info) {
  if (gMallocExtrasDispatch.free_malloc_leak_info == nullptr) {
    errno = ENOTSUP;
    return false;
  }
  gMallocExtrasDispatch.free_malloc_leak_info(leak_info->buffer);
  return true;
}

bool WriteMallocLeakInfo(FILE* fp) {
  bool written = false;
  if (gMallocExtrasDispatch.write_malloc_leak_info != nullptr) {
    written = gMallocExtrasDispatch.write_malloc_leak_info(fp);
  }

  if (!written) {
    fprintf(fp, "Native heap dump not available. To enable, run these commands (requires root):\n");
    fprintf(fp, "# adb shell stop\n");
    fprintf(fp, "# adb shell setprop libc.debug.malloc.options backtrace\n");
    fprintf(fp, "# adb shell start\n");
    errno = ENOTSUP;
  }
  return written;
}
// =============================================================================

// =============================================================================
// Exported for use by libmemunreachable.
// =============================================================================
extern "C" ssize_t malloc_backtrace(void* pointer, uintptr_t* frames, size_t frame_count) {
  if (gMallocExtrasDispatch.malloc_backtrace == nullptr) {
    return 0;
  }
  return gMallocExtrasDispatch.malloc_backtrace(pointer, frames, frame_count);
}
// =============================================================================

#if !defined(__LP64__) && defined(__arm__)
// =============================================================================
// Old platform only functions that some old 32 bit apps are still using.
// See b/132175052.
// Only compile the functions for 32 bit arm, so that new apps do not use
// these functions.
// =============================================================================
extern "C" void get_malloc_leak_info(uint8_t** info, size_t* overall_size, size_t* info_size,
                                     size_t* total_memory, size_t* backtrace_size) {
  if (info == nullptr || overall_size == nullptr || info_size == nullptr ||
      total_memory == nullptr || backtrace_size == nullptr) {
    return;
  }

  *info = nullptr;
  *overall_size = 0;
  *info_size = 0;
  *total_memory = 0;
  *backtrace_size = 0;

  android_mallopt_leak_info_t leak_info = {};
  if (android_mallopt(M_GET_MALLOC_LEAK_INFO, &leak_info, sizeof(leak_info))) {
    *info = leak_info.buffer;
    *overall_size = leak_info.overall_size;
    *info_size = leak_info.info_size;
    *total_memory = leak_info.total_memory;
    *backtrace_size = leak_info.backtrace_size;
  }
}

extern "C" void free_malloc_leak_info(uint8_t* info) {
  android_mallopt_leak_info_t leak_info = { .buffer = info };
  android_mallopt(M_FREE_MALLOC_LEAK_INFO, &leak_info, sizeof(leak_info));
}
// =============================================================================
#endif
