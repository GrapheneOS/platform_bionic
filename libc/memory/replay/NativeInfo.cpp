/*
 * Copyright (C) 2014 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <android-base/unique_fd.h>

#include "NativeInfo.h"
#include "Utils.h"

constexpr size_t kMapPath = 128;
static char g_maps_file[kMapPath] = "/proc/self/maps";

void NativeSetMapsFile(const char* maps_file) {
  strncpy(g_maps_file, maps_file, sizeof(g_maps_file));
}

void NativeFormatFloat(char* buffer, size_t buffer_len, uint64_t value, uint64_t divisor) {
  uint64_t hundreds = ((((value % divisor) * 1000) / divisor) + 5) / 10;
  uint64_t whole = value / divisor;

  // Handle carry-over if fractional part rounded up to 100
  if (hundreds >= 100) {
    whole += 1;
    hundreds -= 100;
  }

  snprintf(buffer, buffer_len, "%" PRIu64 ".%02" PRIu64, whole, hundreds);
}

void NativeGetInfo(int maps_fd, size_t* rss_bytes, size_t* va_bytes) {
  size_t total_rss_bytes = 0;
  size_t total_va_bytes = 0;

  char buf[4096];
  size_t buf_start = 0;
  size_t buf_bytes = 0;
  while (true) {
    ssize_t bytes = TEMP_FAILURE_RETRY(read(maps_fd, buf + buf_bytes, sizeof(buf) - buf_bytes - 1));
    if (bytes <= 0) {
      break;
    }
    buf_bytes += bytes;
    while (buf_bytes > 0) {
      char* newline = reinterpret_cast<char*>(memchr(&buf[buf_start], '\n', buf_bytes));
      if (newline == nullptr) {
        break;
      }
      *newline = '\0';
      uintptr_t start, end;
      int name_pos;
      if (sscanf(&buf[buf_start], "%" SCNxPTR "-%" SCNxPTR " %*4s %*x %*x:%*x %*d %n", &start, &end,
                 &name_pos) == 2) {
        char* map_name = &buf[buf_start + name_pos];
        if (strcmp(map_name, "[anon:libc_malloc]") == 0 || strcmp(map_name, "[heap]") == 0 ||
            strncmp(map_name, "[anon:scudo:", 12) == 0 ||
            strncmp(map_name, "[anon:GWP-ASan", 14) == 0) {
          total_va_bytes += end - start;
          total_rss_bytes += GetRssBytes(start, end);
        }
      }
      buf_bytes -= newline - &buf[buf_start] + 1;
      buf_start = newline - buf + 1;
    }
    if (buf_start > 0) {
      if (buf_bytes > 0) {
        memmove(buf, &buf[buf_start], buf_bytes);
      }
      buf_start = 0;
    }
  }
  *rss_bytes = total_rss_bytes;
  *va_bytes = total_va_bytes;
}

void NativePrintInfo(const char* preamble, bool display_max) {
  static size_t max_rss_bytes = 0;
  static size_t max_va_bytes = 0;
  size_t rss_bytes;
  size_t va_bytes;

  android::base::unique_fd maps_fd(open(g_maps_file, O_RDONLY));
  if (maps_fd == -1) {
    err(1, "Cannot open %s", g_maps_file);
  }

  NativeGetInfo(maps_fd, &rss_bytes, &va_bytes);
  if (rss_bytes > max_rss_bytes) {
    max_rss_bytes = rss_bytes;
  }
  if (va_bytes > max_va_bytes) {
    max_va_bytes = va_bytes;
  }

  // Avoid any allocations, so use special non-allocating printfs.
  char buffer[256];
  NativeFormatFloat(buffer, sizeof(buffer), rss_bytes, 1024 * 1024);
  dprintf(STDOUT_FILENO, "%sNative RSS: %zu bytes %sMB\n", preamble, rss_bytes, buffer);
  NativeFormatFloat(buffer, sizeof(buffer), va_bytes, 1024 * 1024);
  dprintf(STDOUT_FILENO, "%sNative VA Space: %zu bytes %sMB\n", preamble, va_bytes, buffer);

  if (display_max) {
    NativeFormatFloat(buffer, sizeof(buffer), max_rss_bytes, 1024 * 1024);
    dprintf(STDOUT_FILENO, "Max Native RSS: %zu bytes %sMB\n", max_rss_bytes, buffer);
    NativeFormatFloat(buffer, sizeof(buffer), max_va_bytes, 1024 * 1024);
    dprintf(STDOUT_FILENO, "Max Native VA Space: %zu bytes %sMB\n", max_va_bytes, buffer);
  }
}
