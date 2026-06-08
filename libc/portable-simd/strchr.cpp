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

#include <stdbit.h>
#include <stdint.h>
#include <string.h>

#include "portable_simd_detail.h"
#include "portable_simd_exports.h"
#include "portable_simd_search.h"
#include "private/bionic_fortify.h"

namespace portable_simd {
namespace {

struct StrchrnulSearcher {
  using CharType = CharTraits::CharType;
  using VectorTag = CharTraits::VectorTag;
  using Result = optional<const CharType*>;

  StrchrnulSearcher(char c) : ch_(c) {}

  // This must be a power of two since we have no bound. Experimentation on a
  // 2024 Intel Core 3 100U doesn't show meaningful speedups with a batch size
  // of 4, so stick with 2.
  constexpr static size_t kBatchSize = 2;

  PSIMD_FLATTEN Result find_result_in(const CharType* ptr, hn::VFromD<VectorTag> val,
                                      optional<size_t> count = {},
                                      optional<size_t> lanes_to_skip = {}) {
    constexpr VectorTag d;
    const auto all_zero = Zero(d);
    const auto all_ch = Set(d, ch_);
    const size_t raw_eq_mask = BitsFromMask(d, Or(all_ch == val, all_zero == val));
    size_t eq_mask = raw_eq_mask >> lanes_to_skip.unwrap_or(0);

    if (count) {
      eq_mask &= (1ul << *count) - 1;
    }

    if (!eq_mask) {
      return {};
    }

    return Result{ptr_plus_mask_offset(ptr, eq_mask)};
  }

  PSIMD_FLATTEN Result find_result_in_batch(const CharType* ptr,
                                            hn::VFromD<VectorTag> (&val)[kBatchSize]) {
    constexpr VectorTag d;
    const auto all_zero = Zero(d);
    const auto all_ch = Set(d, ch_);
    const auto first_mask = Or(all_ch == val[0], all_zero == val[0]);
    const auto second_mask = Or(all_ch == val[1], all_zero == val[1]);
    const auto all_mask = BitsFromMask(d, Or(first_mask, second_mask));
    if (!all_mask) {
      return {};
    }

    if (const size_t first = BitsFromMask(d, first_mask)) {
      return Result{ptr_plus_mask_offset(ptr, first)};
    }
    return Result{ptr_plus_mask_offset(ptr + d.MaxLanes(), all_mask)};
  }

 private:
  const char ch_;

  PSIMD_FLATTEN static const CharType* ptr_plus_mask_offset(const CharType* ptr,
                                                            ScalarMaskForD<VectorTag> m) {
    return ptr + stdc_trailing_zeros(m);
  }
};

struct StrrchrSearcher {
  using CharType = CharTraits::CharType;
  using VectorTag = CharTraits::VectorTag;
  using Result = optional<const CharType*>;
  using ScalarMask = ScalarMaskForD<VectorTag>;

  StrrchrSearcher(char c) : ch_(c) {}

  // This must be a power of two since we have no bound. Experimentation on a
  // 2024 Intel Core 3 100U doesn't show meaningful speedups with a batch size
  // of 4, so stick with 2.
  constexpr static size_t kBatchSize = 2;

  PSIMD_FLATTEN Result find_result_in(const CharType* ptr, hn::VFromD<VectorTag> val,
                                      optional<size_t> count = {},
                                      optional<size_t> lanes_to_skip = {}) {
    constexpr VectorTag d;
    size_t zero_mask = BitsFromMask(d, val == Zero(d));
    size_t ch_mask = BitsFromMask(d, val == Set(d, ch_));
    if (lanes_to_skip) {
      zero_mask >>= *lanes_to_skip;
      ch_mask >>= *lanes_to_skip;
    }

    if (count) {
      const size_t count_mask = (1ul << *count) - 1;
      zero_mask &= count_mask;
      ch_mask &= count_mask;
    }

    if (zero_mask) {
      return result_from_last_needle_mask(ptr, zero_mask, ch_mask);
    }
    if (ch_mask) {
      last_ptr_ = ptr_plus_mask_offset(ptr, ch_mask);
    }
    return {};
  }

  PSIMD_FLATTEN Result find_result_in_batch(const CharType* ptr,
                                            hn::VFromD<VectorTag> (&val)[kBatchSize]) {
    constexpr VectorTag d;
    const auto zero_mask_0 = val[0] == Zero(d);
    const auto zero_mask_1 = val[1] == Zero(d);
    const auto ch_mask_0 = val[0] == Set(d, ch_);
    const auto ch_mask_1 = val[1] == Set(d, ch_);
    const auto combined_zero_mask = BitsFromMask(d, Or(zero_mask_0, zero_mask_1));
    if (!combined_zero_mask) {
      if (const ScalarMask this_result = BitsFromMask(d, ch_mask_1)) {
        last_ptr_ = ptr_plus_mask_offset(ptr + d.MaxLanes(), this_result);
      } else if (const ScalarMask this_result = BitsFromMask(d, ch_mask_0)) {
        last_ptr_ = ptr_plus_mask_offset(ptr, this_result);
      }
      return {};
    }

    if (const size_t zero_mask = BitsFromMask(d, zero_mask_0)) {
      const ScalarMask this_result = BitsFromMask(d, ch_mask_0);
      return result_from_last_needle_mask(ptr, zero_mask, this_result);
    }

    if (const ScalarMask this_result = BitsFromMask(d, ch_mask_1)) {
      // N.B., can't use result_from_last_needle_mask here, since `last_ptr_`
      // hasn't been populated from ch_mask_0 yet.
      if (const ScalarMask m = clear_needle_mask_for_nul(combined_zero_mask, this_result)) {
        return Result{ptr_plus_mask_offset(ptr + d.MaxLanes(), m)};
      }
    }

    if (const ScalarMask this_result = BitsFromMask(d, ch_mask_0)) {
      return Result{ptr_plus_mask_offset(ptr, this_result)};
    }
    return Result{last_ptr_};
  }

 private:
  const char ch_;
  const CharType* last_ptr_ = nullptr;

  PSIMD_FLATTEN static ScalarMask clear_needle_mask_for_nul(ScalarMask nul_mask,
                                                            ScalarMask needle_mask) {
    PSIMD_DCHECK(nul_mask);

    const ScalarMask lowest_nul_bit = nul_mask & -nul_mask;
    const ScalarMask pre_nul_mask = lowest_nul_bit | (lowest_nul_bit - 1);
    return needle_mask & pre_nul_mask;
  }

  PSIMD_FLATTEN Result result_from_last_needle_mask(const CharType* ptr, ScalarMask nul_mask,
                                                    ScalarMask needle_mask) {
    if (const ScalarMask mask = clear_needle_mask_for_nul(nul_mask, needle_mask)) {
      return Result{ptr_plus_mask_offset(ptr, mask)};
    }
    return Result{last_ptr_};
  }

  PSIMD_FLATTEN static const CharType* ptr_plus_mask_offset(const CharType* ptr, ScalarMask m) {
    PSIMD_DCHECK(m);
    const size_t leading_zeros = stdc_leading_zeros(m);
    const size_t highest_bit_index = sizeof(m) * 8 - 1 - leading_zeros;
    return ptr + highest_bit_index;
  }
};
}  // namespace
}  // namespace portable_simd

using namespace portable_simd;

PSIMD_LIBC_FUNCTION(char*, strchrnul, const char* s_raw, int c) {
  const auto* s = reinterpret_cast<const CharTraits::CharType*>(s_raw);
  const CharTraits::CharType* result =
      *search_vectorized<ForwardSearch<CharTraits>>(s, StrchrnulSearcher(c), SearchUnbound());
  return const_cast<char*>(reinterpret_cast<const char*>(result));
}

PSIMD_LIBC_FUNCTION(char*, strchr, const char* s_raw, int c) {
  char* result = PSIMD_LIBC_FUNCTION_NAME(strchrnul)(s_raw, c);
  if (*result != static_cast<char>(c)) {
    return nullptr;
  }
  return result;
}

PSIMD_LIBC_FUNCTION(char*, __strchr_chk, const char* s_raw, int c, size_t s_len) {
  const auto* s = reinterpret_cast<const CharTraits::CharType*>(s_raw);
  optional<const CharTraits::CharType*> maybe_result =
      search_vectorized<ForwardSearch<CharTraits>>(s, StrchrnulSearcher(c), SearchBound(s_len));
  if (!maybe_result) [[unlikely]] {
    __fortify_fatal("strchr: prevented read past end of buffer");
  }
  const char* result = reinterpret_cast<const char*>(*maybe_result);
  if (*result != static_cast<char>(c)) {
    return nullptr;
  }
  return const_cast<char*>(result);
}

PSIMD_LIBC_FUNCTION(char*, strrchr, const char* s_raw, int c) {
  const auto* s = reinterpret_cast<const CharTraits::CharType*>(s_raw);
  // Note that this is a forward search since we don't know how long the string
  // will be.
  const CharTraits::CharType* result =
      *search_vectorized<ForwardSearch<CharTraits>>(s, StrrchrSearcher(c), SearchUnbound());
  return const_cast<char*>(reinterpret_cast<const char*>(result));
}

PSIMD_LIBC_FUNCTION(char*, __strrchr_chk, const char* s_raw, int c, size_t s_len) {
  const auto* s = reinterpret_cast<const CharTraits::CharType*>(s_raw);
  // Note that this is a forward search since we don't know how long the string
  // will be.
  optional<const CharTraits::CharType*> maybe_result =
      search_vectorized<ForwardSearch<CharTraits>>(s, StrrchrSearcher(c), SearchBound(s_len));
  if (!maybe_result) [[unlikely]] {
    __fortify_fatal("strrchr: prevented read past end of buffer");
  }
  return const_cast<char*>(reinterpret_cast<const char*>(*maybe_result));
}

#if defined(__aarch64__)
PSIMD_MAYBE_STRONG_ALIAS(__strchr_chk);
PSIMD_MAYBE_STRONG_ALIAS(__strrchr_chk);
#elif defined(__x86_64__)
PSIMD_MAYBE_STRONG_ALIAS(__strchr_chk);
PSIMD_MAYBE_STRONG_ALIAS(__strrchr_chk);
PSIMD_MAYBE_STRONG_ALIAS(strchr);
PSIMD_MAYBE_STRONG_ALIAS(strchrnul);
PSIMD_MAYBE_STRONG_ALIAS(strrchr);
#endif
