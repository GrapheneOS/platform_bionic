/*
 * Copyright (C) 2026 The Android Open Source Project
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

#include <stdint.h>

#include <format>
#include <string>

#include <android-base/macros.h>
#include <android-base/strings.h>
#include <gtest/gtest.h>

// Use wrappers to go through a library since the backtrace_get function
// does not get frames within their own elf file. Thus compiling the
// library into the test itself will not test backtrace_get properly.
extern "C" void backtrace_startup_wrapper();
extern "C" void backtrace_shutdown_wrapper();
extern "C" size_t backtrace_get_wrapper(uintptr_t*, size_t);

class BacktraceTest : public ::testing::Test {
 protected:
  void SetUp() override { backtrace_startup_wrapper(); }

  void TearDown() override { backtrace_shutdown_wrapper(); }
};

TEST_F(BacktraceTest, backtrace_get_zero_frames) {
  EXPECT_EQ(0U, backtrace_get_wrapper(nullptr, 0));
}

TEST_F(BacktraceTest, backtrace_get_truncated) {
  // There are always at least two frames here.
  uintptr_t frames[1];
  EXPECT_EQ(1U, backtrace_get_wrapper(frames, 1));
}

TEST_F(BacktraceTest, backtrace_get_full) {
  const size_t kNumFrames = 50;
  uintptr_t frames[kNumFrames];
  size_t num_frames = backtrace_get_wrapper(frames, arraysize(frames));
  EXPECT_NE(0U, num_frames);
  // Make sure the frames don't go on forever.
  EXPECT_GT(kNumFrames, num_frames);
}

static std::string get_frame_str(uintptr_t* frames, size_t num_frames) {
  std::string frame_str;
  for (size_t i = 0; i < num_frames; i++) {
    frame_str += std::format(" {} {}\n", i, frames[i]);
  }
  return frame_str;
}

__attribute__((__noinline__)) extern "C" void TestFunctionBacktrace() {
  uintptr_t frames[20];
  size_t num_frames = backtrace_get_wrapper(frames, arraysize(frames));
  // Do a quick check for this function.
  uintptr_t func = reinterpret_cast<uintptr_t>(TestFunctionBacktrace);
  const size_t kMaxDiff = 100;
  bool found = false;
  for (uintptr_t pc : frames) {
    if (pc >= func && pc <= func + kMaxDiff) {
      found = true;
      break;
    }
  }
  EXPECT_TRUE(found) << "Could not find " << func << " in frames:\n"
                     << get_frame_str(frames, num_frames);
}

TEST_F(BacktraceTest, backtrace_get_verify) {
  TestFunctionBacktrace();
}
