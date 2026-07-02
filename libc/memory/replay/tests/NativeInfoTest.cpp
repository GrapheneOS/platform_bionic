/*
 * Copyright (C) 2015 The Android Open Source Project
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

#include <stdint.h>
#include <sys/mman.h>
#include <unistd.h>

#include <format>
#include <string>
#include <utility>
#include <vector>

#include <android-base/file.h>
#include <android-base/test_utils.h>
#include <gtest/gtest.h>

#include "NativeInfo.h"
#include "Utils.h"

class NativeInfoTest : public ::testing::Test {
 protected:
  void SetUp() override {
    tmp_file_ = new TemporaryFile();
    ASSERT_TRUE(tmp_file_->fd != -1);
    maps_data = "";
    maps.clear();
    page_size = getpagesize();
  }

  void TearDown() override {
    for (auto& [ptr, size] : maps) {
      munmap(ptr, size);
    }
    delete tmp_file_;
  }

  void* CreateMap(const size_t num_pages, const std::string& name) {
    size_t bytes = num_pages * page_size;
    void* map = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (map == MAP_FAILED) {
      return nullptr;
    }
    maps.emplace_back(map, bytes);
    uintptr_t map_start = reinterpret_cast<uintptr_t>(map);
    maps_data += std::format("{:x}-{:x} rw-p 00000000 00:00 0          {}\n", map_start,
                             map_start + bytes, name);
    return map;
  }

  void AddMap(const size_t num_pages, const size_t present_pages, const std::string& name) {
    size_t bytes = num_pages * page_size;
    void* map = CreateMap(num_pages, name);
    ASSERT_TRUE(map != nullptr);
    MakeAllocationResident(map, bytes, present_pages * page_size, page_size);
  }

  TemporaryFile* tmp_file_ = nullptr;
  std::string maps_data;
  std::vector<std::pair<void*, size_t>> maps;
  size_t page_size;
};

TEST_F(NativeInfoTest, no_matching) {
  AddMap(/*num_pages*/ 3, /*present_pages*/ 3, "[anon:thread signal stack]");

  ASSERT_TRUE(TEMP_FAILURE_RETRY(write(tmp_file_->fd, maps_data.c_str(), maps_data.size())) != -1);
  ASSERT_TRUE(lseek(tmp_file_->fd, 0, SEEK_SET) != off_t(-1));

  size_t rss_bytes = 1;
  size_t va_bytes = 1;
  NativeGetInfo(tmp_file_->fd, &rss_bytes, &va_bytes);
  ASSERT_EQ(0U, va_bytes);
  ASSERT_EQ(0U, rss_bytes);
}

TEST_F(NativeInfoTest, all_matching_maps) {
  size_t total_va_pages = 0;
  size_t total_present_pages = 0;

  AddMap(/*num_pages*/ 3, /*present_pages*/ 3, "[anon:libc_malloc]");
  total_va_pages += 3;
  total_present_pages += 3;

  AddMap(/*num_pages*/ 5, /*present_pages*/ 5, "[anon:scudo:primary]");
  total_va_pages += 5;
  total_present_pages += 5;

  AddMap(/*num_pages*/ 7, /*present_pages*/ 7, "[anon:scudo:secondary]");
  total_va_pages += 7;
  total_present_pages += 7;

  AddMap(/*num_pages*/ 10, /*present_pages*/ 10, "[anon:GWP-ASan]");
  total_va_pages += 10;
  total_present_pages += 10;

  AddMap(/*num_pages*/ 15, /*present_pages*/ 15, "[heap]");
  total_va_pages += 15;
  total_present_pages += 15;

  ASSERT_TRUE(TEMP_FAILURE_RETRY(write(tmp_file_->fd, maps_data.c_str(), maps_data.size())) != -1);
  ASSERT_TRUE(lseek(tmp_file_->fd, 0, SEEK_SET) != off_t(-1));

  size_t rss_bytes = 1;
  size_t va_bytes = 1;
  NativeGetInfo(tmp_file_->fd, &rss_bytes, &va_bytes);
  ASSERT_EQ(total_va_pages * page_size, va_bytes);
  ASSERT_EQ(total_present_pages * page_size, rss_bytes);
}

TEST_F(NativeInfoTest, mix_maps) {
  size_t total_va_pages = 0;
  size_t total_present_pages = 0;

  AddMap(/*num_pages*/ 10, /*present_pages*/ 10, "[heap]");
  total_va_pages += 10;
  total_present_pages += 10;

  AddMap(/*num_pages*/ 11, /*present_pages*/ 11, "[anon:skip]");

  AddMap(/*num_pages*/ 12, /*present_pages*/ 12, "[anon:libc_malloc]");
  total_va_pages += 12;
  total_present_pages += 12;

  AddMap(/*num_pages*/ 13, /*present_pages*/ 13, "[anon:nothing]");
  AddMap(/*num_pages*/ 14, /*present_pages*/ 14, "/system/lib/libc.so");

  ASSERT_TRUE(TEMP_FAILURE_RETRY(write(tmp_file_->fd, maps_data.c_str(), maps_data.size())) != -1);
  ASSERT_TRUE(lseek(tmp_file_->fd, 0, SEEK_SET) != off_t(-1));

  size_t rss_bytes = 1;
  size_t va_bytes = 1;
  NativeGetInfo(tmp_file_->fd, &rss_bytes, &va_bytes);
  EXPECT_EQ(total_va_pages * page_size, va_bytes);
  EXPECT_EQ(total_present_pages * page_size, rss_bytes);
}

TEST_F(NativeInfoTest, partial_present_maps) {
  size_t total_va_pages = 0;
  size_t total_present_pages = 0;

  AddMap(/*num_pages*/ 6, /*present_pages*/ 1, "[anon:libc_malloc]");
  total_va_pages += 6;
  total_present_pages += 1;

  AddMap(/*num_pages*/ 10, /*present_pages*/ 2, "[anon:scudo:primary]");
  total_va_pages += 10;
  total_present_pages += 2;

  ASSERT_TRUE(TEMP_FAILURE_RETRY(write(tmp_file_->fd, maps_data.c_str(), maps_data.size())) != -1);
  ASSERT_TRUE(lseek(tmp_file_->fd, 0, SEEK_SET) != off_t(-1));

  size_t rss_bytes = 1;
  size_t va_bytes = 1;
  NativeGetInfo(tmp_file_->fd, &rss_bytes, &va_bytes);
  ASSERT_EQ(total_va_pages * page_size, va_bytes);
  ASSERT_EQ(total_present_pages * page_size, rss_bytes);
}

TEST_F(NativeInfoTest, large_map) {
  if (page_size > 4096) {
    GTEST_SKIP() << "Page size " << page_size << " is too large to run this test properly.";
  }

  size_t total_va_pages = 0;
  size_t total_present_pages = 0;

  // Needs to be larger than the array in GetRssBytes (set to 4096 currently).
  AddMap(/*num_pages*/ 6000, /*present_pages*/ 6000, "[anon:libc_malloc]");
  total_va_pages += 6000;
  total_present_pages += 6000;

  ASSERT_TRUE(TEMP_FAILURE_RETRY(write(tmp_file_->fd, maps_data.c_str(), maps_data.size())) != -1);
  ASSERT_TRUE(lseek(tmp_file_->fd, 0, SEEK_SET) != off_t(-1));

  size_t rss_bytes = 1;
  size_t va_bytes = 1;
  NativeGetInfo(tmp_file_->fd, &rss_bytes, &va_bytes);
  ASSERT_EQ(total_va_pages * page_size, va_bytes);
  ASSERT_EQ(total_present_pages * page_size, rss_bytes);
}

TEST(NativeInfoFormatTest, format_float) {
  char buf[256];

  // Test exact division
  NativeFormatFloat(buf, sizeof(buf), 1024 * 1024, 1024 * 1024);
  EXPECT_STREQ("1.00", buf);

  // Test rounding down
  NativeFormatFloat(buf, sizeof(buf), 150, 100);
  EXPECT_STREQ("1.50", buf);

  NativeFormatFloat(buf, sizeof(buf), 154, 100);
  EXPECT_STREQ("1.54", buf);

  NativeFormatFloat(buf, sizeof(buf), 155, 100);
  EXPECT_STREQ("1.55", buf);

  NativeFormatFloat(buf, sizeof(buf), 159, 100);
  EXPECT_STREQ("1.59", buf);

  // Test rounding
  NativeFormatFloat(buf, sizeof(buf), 1544, 1000);
  EXPECT_STREQ("1.54", buf);

  NativeFormatFloat(buf, sizeof(buf), 1545, 1000);
  EXPECT_STREQ("1.55", buf);

  NativeFormatFloat(buf, sizeof(buf), 1546, 1000);
  EXPECT_STREQ("1.55", buf);

  NativeFormatFloat(buf, sizeof(buf), 1549, 1000);
  EXPECT_STREQ("1.55", buf);

  // Test carry-over when fractional part rounds up to 100
  NativeFormatFloat(buf, sizeof(buf), 1048575, 1048576);
  EXPECT_STREQ("1.00", buf);

  NativeFormatFloat(buf, sizeof(buf), 2097151, 1048576);
  EXPECT_STREQ("2.00", buf);

  NativeFormatFloat(buf, sizeof(buf), 1995, 1000);
  EXPECT_STREQ("2.00", buf);

  // Buffer truncation safety
  NativeFormatFloat(buf, 4, 1544, 1000);
  EXPECT_STREQ("1.5", buf);
}

TEST_F(NativeInfoTest, print_info) {
  android::base::CapturedStdout captured;
  NativePrintInfo("Prefix: ");
  captured.Stop();

  std::string output = captured.str();
  EXPECT_MATCH(output, "Prefix: Native RSS:");
  EXPECT_MATCH(output, "Prefix: Native VA Space:");
  EXPECT_NOT_MATCH(output, "Max Native RSS:");
  EXPECT_NOT_MATCH(output, "Max Native VA Space:");
}

TEST_F(NativeInfoTest, print_info_with_max) {
  android::base::CapturedStdout captured;
  NativePrintInfo("Prefix: ", /*display_max*/ true);
  captured.Stop();

  std::string output = captured.str();
  EXPECT_MATCH(output, "Prefix: Native RSS:");
  EXPECT_MATCH(output, "Prefix: Native VA Space:");
  EXPECT_MATCH(output, "Max Native RSS:");
  EXPECT_MATCH(output, "Max Native VA Space:");
}

TEST_F(NativeInfoTest, verify_info_values) {
  AddMap(/*num_pages*/ 6, /*present_pages*/ 6, "[anon:libc_malloc]");
  NativeSetMapsFile(tmp_file_->path);
  ASSERT_TRUE(TEMP_FAILURE_RETRY(write(tmp_file_->fd, maps_data.c_str(), maps_data.size())) != -1);

  android::base::CapturedStdout captured;
  NativePrintInfo("", /*display_max*/ true);
  captured.Stop();
  std::string output = captured.str();

  std::string expected_rss = std::format("Native RSS: {}", 6 * page_size);
  std::string expected_va = std::format("Native VA Space: {}", 6 * page_size);
  EXPECT_MATCH(output, expected_rss);
  EXPECT_MATCH(output, expected_va);
  EXPECT_MATCH(output, "Max " + expected_rss);
  EXPECT_MATCH(output, "Max " + expected_va);

  // Verfy sizes increase.
  AddMap(/*num_pages*/ 3, /*present_pages*/ 3, "[anon:libc_malloc]");
  ASSERT_TRUE(lseek(tmp_file_->fd, 0, SEEK_SET) != off_t(-1));
  ASSERT_TRUE(TEMP_FAILURE_RETRY(write(tmp_file_->fd, maps_data.c_str(), maps_data.size())) != -1);

  captured.Reset();
  captured.Start();
  NativePrintInfo("", /*display_max*/ true);
  captured.Stop();
  output = captured.str();

  expected_rss = std::format("Native RSS: {}", 9 * page_size);
  expected_va = std::format("Native VA Space: {}", 9 * page_size);
  EXPECT_MATCH(output, expected_rss);
  EXPECT_MATCH(output, expected_va);
  EXPECT_MATCH(output, "Max " + expected_rss);
  EXPECT_MATCH(output, "Max " + expected_va);

  // Remove all of the original maps and a single map, max should stay the same.
  maps_data.clear();
  AddMap(/*num_pages*/ 2, /*present_pages*/ 2, "[anon:libc_malloc]");
  ASSERT_TRUE(lseek(tmp_file_->fd, 0, SEEK_SET) != off_t(-1));
  ASSERT_TRUE(ftruncate(tmp_file_->fd, 0) == 0);
  ASSERT_TRUE(TEMP_FAILURE_RETRY(write(tmp_file_->fd, maps_data.c_str(), maps_data.size())) != -1);

  captured.Reset();
  captured.Start();
  NativePrintInfo("", /*display_max*/ true);
  captured.Stop();
  output = captured.str();

  expected_rss = std::format("Native RSS: {}", 2 * page_size);
  expected_va = std::format("Native VA Space: {}", 2 * page_size);
  EXPECT_MATCH(output, expected_rss);
  EXPECT_MATCH(output, expected_va);
  expected_rss = std::format("Max Native RSS: {}", 9 * page_size);
  expected_va = std::format("Max Native VA Space: {}", 9 * page_size);
  EXPECT_MATCH(output, expected_rss);
  EXPECT_MATCH(output, expected_va);
}
