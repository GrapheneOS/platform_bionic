/*
 * Copyright (C) 2025 The Android Open Source Project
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

namespace portable_simd {
namespace {

template <typename CharTraits>
struct CharAgnosticStrlenSearcher {
  using CharType = CharTraits::CharType;
  using VectorTag = CharTraits::VectorTag;
  using Result = optional<size_t>;

  CharAgnosticStrlenSearcher(const CharType* ptr) : start_ptr_(ptr) {}

  // This must be a power of two since we have no bound; experimentally on
  // a 2024 Intel Core 3 100U, anything above 3 led to strongly diminishing
  // returns, so do 4.
  constexpr static size_t kBatchSize = 4;

  PSIMD_FLATTEN Result find_result_in(const CharType* ptr, hn::VFromD<VectorTag> val,
                                      optional<size_t> count = {},
                                      optional<size_t> lanes_to_skip = {},
                                      bool first_find_result = false) {
    constexpr VectorTag d;

    // We should never be bound by count, since this algorithm is unbounded.
    PSIMD_DCHECK(!count.has_value());

    const auto all_ch = Zero(d);
    const size_t raw_eq_mask = BitsFromMask(d, all_ch == val);
    size_t eq_mask = raw_eq_mask >> lanes_to_skip.unwrap_or(0);
    if (!eq_mask) {
      return {};
    }

    // For unclear reasons, LLVM emits a whole
    // `(ptr - start_ptr_) + stdc_trailing_zeros(m)` here, on a codepath where
    // `ptr` and `start_ptr_` are trivially the same value.
    //
    // Since most small strings end up on this path, have a special case to cut
    // out those extra instructions.
    if (first_find_result) {
      return Result{stdc_trailing_zeros(eq_mask)};
    }
    return Result{offset_from_start(ptr, eq_mask)};
  }

  PSIMD_FLATTEN Result find_result_in_batch(const CharType* ptr,
                                            hn::VFromD<VectorTag> (&val)[kBatchSize]) {
    constexpr VectorTag d;
    const auto min_12 = Min(val[0], val[1]);
    const auto min_34 = Min(val[2], val[3]);
    const auto min_all = Min(min_12, min_34);
    const auto zero = Zero(d);
    const auto zero_mask_all = BitsFromMask(d, min_all == zero);
    if (!zero_mask_all) {
      return {};
    }

    // We're in the 'longer string' case, so there's no reason to assume `vec1`
    // is most likely to have the `\0`. Assuming all cases are equally likely,
    // prefer a constant 2 `ptr_of_nul` cost, rather than 1-3.
    if (const auto zero_mask_12 = BitsFromMask(d, min_12 == zero)) {
      if (const auto zero_mask_1 = BitsFromMask(d, val[0] == zero)) {
        return Result{offset_from_start(ptr, zero_mask_1)};
      }
      return Result{offset_from_start(ptr + d.MaxLanes(), zero_mask_12)};
    }

    ptr += 2 * d.MaxLanes();
    if (const auto zero_mask_2 = BitsFromMask(d, val[2] == zero)) {
      return Result{offset_from_start(ptr, zero_mask_2)};
    }
    return Result{offset_from_start(ptr + d.MaxLanes(), zero_mask_all)};
  }

 private:
  const CharType* start_ptr_;

  PSIMD_FLATTEN size_t offset_from_start(const CharType* ptr, ScalarMaskForD<VectorTag> m) const {
    return (ptr - start_ptr_) + stdc_trailing_zeros(m);
  }
};

}  // namespace
}  // namespace portable_simd

using namespace portable_simd;

PSIMD_LIBC_FUNCTION(size_t, strlen, const char* s_raw) {
  const auto* s = reinterpret_cast<const UCharTraits::CharType*>(s_raw);
  return *search_vectorized<ForwardSearch<UCharTraits>>(
      s, CharAgnosticStrlenSearcher<UCharTraits>(s), SearchUnbound());
}

static size_t simplistic_misaligned_wcslen(const wchar_t* s) {
  size_t len = 0;
  while (*s) {
    ++s;
    ++len;
  }
  return len;
}

PSIMD_LIBC_FUNCTION(size_t, wcslen, const wchar_t* s_raw) {
  // We might have received a misaligned pointer. Support that with a slow case
  // if needed. It's expected that the 99% case will be properly-aligned, so no
  // meaningful effort is put into making the misaligned case fast.
  if (reinterpret_cast<uintptr_t>(s_raw) % alignof(wchar_t)) [[unlikely]] {
    return simplistic_misaligned_wcslen(s_raw);
  }

  const auto* s = reinterpret_cast<const UWcharTraits::CharType*>(s_raw);
  return *search_vectorized<ForwardSearch<UWcharTraits>>(
      s, CharAgnosticStrlenSearcher<UWcharTraits>(s), SearchUnbound());
}

#if defined(__x86_64__)
PSIMD_MAYBE_STRONG_ALIAS(strlen);
PSIMD_MAYBE_STRONG_ALIAS(wcslen);
#elif defined(__aarch64__)
PSIMD_MAYBE_STRONG_ALIAS(wcslen);
#endif
