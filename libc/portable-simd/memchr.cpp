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
#include <wchar.h>

#include "portable_simd_detail.h"
#include "portable_simd_exports.h"
#include "portable_simd_search.h"

extern "C" wchar_t* __wmemchr_misaligned(const wchar_t*, wchar_t, size_t);

namespace portable_simd {
namespace {

// All functions here share a 'driver' implementation, with a `Traits` object
// to encapsulate their differences.
template <typename Traits>
struct CharAgnosticMemchrTraits {
  using CharType = Traits::CharType;
  using VectorTag = Traits::VectorTag;

  // As of C11, calling `memchr` with a length greater than the size of the
  // buffer pointed to is well-defined _if_ the needle can be found in that
  // buffer. `wmemchr` provides no such guarantee, but treat it similarly
  // anyway for simplicity.
  constexpr static bool kIsMaxLengthGuaranteed = false;

  // Advance `ptr` in the direction of this memchr.
  PSIMD_FLATTEN static const CharType* advance_ptr(const CharType* p, size_t n = 1) {
    constexpr VectorTag d;
    return p + n * d.MaxLanes();
  }

  // Performs adjustment on `p` before starting the algorithm. Memchr starts at `p`.
  PSIMD_FLATTEN static const CharType* initial_adjust_ptr(const CharType* p, size_t) { return p; }

  // `align_forward_to_vec`.
  PSIMD_FLATTEN static auto align_ptr_to_vec(const CharType* s, auto f) {
    return align_forward_to_vec<VectorTag>(s, f);
  }

  // Since the max length is never guaranteed, 'known safe' isn't possible.
  __attribute__((diagnose_if(true, "This is unsafe, and should never be called",
                             "error"))) static auto
  align_ptr_to_vec_known_safe(auto...) {
    __builtin_unreachable();
  }
};

// NOTE: "3 checks per loop," was chosen based on experimentation on Brya,
// which ships with chips like the 2024 Intel Core 3 100U. 2 loads was as
// much as 1.1x slower on very long inputs. There was no obvious
// improvement in doing 4 per loop.
//
// That said, do 4 checks per loop if the size isn't a guaranteed
// upper-bound. It needs to be _some_ power of two, since the batches below
// can't safely cross a page boundary.
constexpr static size_t kMemchrBatchSize = 4;
constexpr static size_t kMemrchrBatchSize = 3;

template <typename CharTraits>
struct CharAgnosticMemchrSearcher {
  using CharType = CharTraits::CharType;
  using VectorTag = CharTraits::VectorTag;

  constexpr static size_t kBatchSize = kMemchrBatchSize;

  CharAgnosticMemchrSearcher(CharType needle) : ch_(needle) {}

  PSIMD_FLATTEN optional<const void*> find_result_in(const CharType* ptr, hn::VFromD<VectorTag> val,
                                                     optional<size_t> count = {},
                                                     optional<size_t> lanes_to_skip = {}) {
    constexpr VectorTag d;
    const auto all_ch = Set(d, ch_);
    const size_t raw_eq_mask = BitsFromMask(d, all_ch == val);
    size_t eq_mask = raw_eq_mask >> lanes_to_skip.unwrap_or(0);

    if (count) {
      const size_t inbounds_mask = ~(kMaxSizeT << *count);
      eq_mask &= inbounds_mask;
    }

    if (!eq_mask) {
      return {};
    }

    return ptr_plus_mask_offset(ptr, eq_mask);
  }

  PSIMD_FLATTEN optional<const void*> find_result_in_batch(
      const CharType* ptr, hn::VFromD<VectorTag> (&val)[kBatchSize]) {
    constexpr VectorTag d;
    const auto needle = Set(d, ch_);
    hn::MFromD<VectorTag> equal_results[kBatchSize];
#pragma unroll
    for (size_t i = 0; i < kBatchSize; ++i) {
      equal_results[i] = val[i] == needle;
    }

    auto merged_eq = Or(equal_results[0], equal_results[1]);
#pragma unroll
    for (size_t i = 2; i < kBatchSize; ++i) {
      merged_eq = Or(merged_eq, equal_results[i]);
    }

    const size_t eq_bits = BitsFromMask(d, merged_eq);
    if (!eq_bits) {
      return {};
    }

#pragma unroll
    for (size_t i = 0; i < kBatchSize - 1; ++i) {
      if (const size_t m = BitsFromMask(d, equal_results[i])) {
        return ptr_plus_mask_offset(ptr, m);
      }
      ptr += d.MaxLanes();
    }
    // We know any equal bits applied to the last vec.
    return ptr_plus_mask_offset(ptr, eq_bits);
  }

 private:
  const CharType ch_;

  PSIMD_FLATTEN static optional<const void*> ptr_plus_mask_offset(const CharType* ptr,
                                                                  ScalarMaskForD<VectorTag> m) {
    return optional<const void*>{ptr + stdc_trailing_zeros(m)};
  }
};

// Use `struct`s instead of `using`s so error messages and stack traces are
// prettier.
struct MemchrTraits : CharAgnosticMemchrTraits<CharTraits> {};
struct WmemchrTraits : CharAgnosticMemchrTraits<WcharTraits> {};

struct MemrchrTraits : CharTraits {
  // memrchr always walks to its maximum length, so we can treat it as a
  // guarantee.
  constexpr static bool kIsMaxLengthGuaranteed = true;

  // Advance `ptr` in the direction of this memchr.
  PSIMD_FLATTEN static const CharType* advance_ptr(const CharType* p, size_t n = 1) {
    constexpr VectorTag d;
    return p - n * d.MaxLanes();
  }

  // Performs adjustment on `p` before starting the algorithm.
  // Memrchr starts at the end and immediately calls alignment functions that
  // expect the pointer to be adjusted backwards by one vector width.
  PSIMD_FLATTEN static const CharType* initial_adjust_ptr(const CharType* p, size_t count) {
    constexpr VectorTag d;
    return p + count - d.MaxLanes();
  }

  // `align_backward_to_vec`.
  PSIMD_FLATTEN static auto align_ptr_to_vec(const CharType* s, auto f) {
    return align_backward_to_vec<VectorTag>(s, f);
  }

  // `align_backward_to_vec_known_safe`.
  PSIMD_FLATTEN static auto align_ptr_to_vec_known_safe(const CharType* s, auto f) {
    return align_backward_to_vec_known_safe<VectorTag>(s, f);
  }
};

struct MemrchrSearcher {
  using CharType = CharTraits::CharType;
  using VectorTag = CharTraits::VectorTag;

  constexpr static size_t kBatchSize = kMemrchrBatchSize;

  MemrchrSearcher(CharType needle) : ch_(needle) {}

  PSIMD_FLATTEN optional<const void*> find_result_in(const CharType* ptr, hn::VFromD<VectorTag> val,
                                                     optional<size_t> count = {},
                                                     optional<size_t> lanes_to_skip = {}) {
    constexpr VectorTag d;
    const auto all_ch = Set(d, ch_);

    // NOTE: The size of this type is important; this code ends up simpler if we
    // can rely on this mask only ever containing bits that correspond with
    // vector lanes.
    ScalarMaskForD<VectorTag> eq_mask = BitsFromMask(d, all_ch == val);

    // TODO(gbiv): This was written expecting that `count` and `lanes_to_skip`
    // would both trivially `has_value` or not, so there'll no be actual
    // branches here. It could be nice to either:
    // - have an assertion of that here (though attempts like
    //   `if (!__builtin_constant_p(has_value())) warning_func();` have failed,
    //   despite no branches existing in the LLVM IR related to the optionals),
    //   or
    // - template this on some kind of `const_optional` type so we can `if
    //   constexpr` these branches
    if (lanes_to_skip) {
      eq_mask <<= *lanes_to_skip;
    }

    if (count) {
      const size_t count_mask = kMaxSizeT << (d.MaxLanes() - *count);
      eq_mask &= count_mask;
    }

    if (!eq_mask) {
      return {};
    }
    return ptr_plus_mask_offset(ptr, eq_mask);
  }

  PSIMD_FLATTEN optional<const void*> find_result_in_batch(
      const CharType* ptr, hn::VFromD<VectorTag> (&val)[kBatchSize]) {
    constexpr VectorTag d;
    const auto needle = Set(d, ch_);
    hn::MFromD<VectorTag> equal_results[kBatchSize];
#pragma unroll
    for (size_t i = 0; i < kBatchSize; ++i) {
      equal_results[i] = val[i] == needle;
    }

    auto merged_eq = Or(equal_results[0], equal_results[1]);
#pragma unroll
    for (size_t i = 2; i < kBatchSize; ++i) {
      merged_eq = Or(merged_eq, equal_results[i]);
    }

    const size_t eq_bits = BitsFromMask(d, merged_eq);
    if (!eq_bits) {
      return {};
    }

#pragma unroll
    for (size_t i = 0; i < kBatchSize - 1; ++i) {
      if (const size_t m = BitsFromMask(d, equal_results[i])) {
        return ptr_plus_mask_offset(ptr, m);
      }
      ptr -= d.MaxLanes();
    }
    // We know any equal bits applied to the last vec.
    return ptr_plus_mask_offset(ptr, eq_bits);
  }

 private:
  const CharType ch_;

  PSIMD_FLATTEN static optional<const void*> ptr_plus_mask_offset(const CharType* ptr,
                                                                  ScalarMaskForD<VectorTag> m) {
    constexpr VectorTag d;
    const size_t leading_zeros = stdc_leading_zeros(m);
    const size_t distance_of_one = leading_zeros + 1;
    const size_t offset_from_start = d.MaxLanes() - distance_of_one;
    return optional<const void*>{ptr + offset_from_start};
  }
};

}  // namespace
}  // namespace portable_simd

using namespace portable_simd;

PSIMD_LIBC_FUNCTION(void*, memchr, const void* ptr, int ch, size_t count) {
  return const_cast<void*>(
      search_vectorized<MemchrTraits>(reinterpret_cast<const MemchrTraits::CharType*>(ptr),
                                      CharAgnosticMemchrSearcher<MemchrTraits>(ch), count));
}

PSIMD_LIBC_FUNCTION(void*, memrchr, const void* ptr, int ch, size_t count) {
  return const_cast<void*>(search_vectorized<MemrchrTraits>(
      reinterpret_cast<const MemrchrTraits::CharType*>(ptr), MemrchrSearcher(ch), count));
}

PSIMD_LIBC_FUNCTION(size_t, strnlen, const char* ptr, size_t count) {
  // strnlen is just `memchr(ptr, '\0', count)` with an extra step.
  const auto* s = static_cast<const char*>(PSIMD_LIBC_FUNCTION_NAME(memchr)(ptr, '\0', count));
  if (!s) {
    return count;
  }
  return static_cast<size_t>(s - ptr);
}

PSIMD_LIBC_FUNCTION(wchar_t*, wmemchr, const wchar_t* ptr, wchar_t ch, size_t count) {
  // We might have received a misaligned pointer. Support that with a slow case
  // if needed. It's expected that the 99% case will be properly-aligned, so no
  // meaningful effort is put into making the misaligned case fast.
  if (reinterpret_cast<uintptr_t>(ptr) % alignof(wchar_t)) [[unlikely]] {
    return __wmemchr_misaligned(ptr, ch, count);
  }

  return const_cast<wchar_t*>(static_cast<const wchar_t*>(
      search_vectorized<WmemchrTraits>(reinterpret_cast<const WmemchrTraits::CharType*>(ptr),
                                       CharAgnosticMemchrSearcher<WmemchrTraits>(ch), count)));
}

#if defined(__aarch64__)
PSIMD_MAYBE_STRONG_ALIAS(wmemchr);
#elif defined(__x86_64__)
PSIMD_MAYBE_STRONG_ALIAS(memchr);
PSIMD_MAYBE_STRONG_ALIAS(memrchr);
PSIMD_MAYBE_STRONG_ALIAS(strnlen);
PSIMD_MAYBE_STRONG_ALIAS(wmemchr);
#endif
