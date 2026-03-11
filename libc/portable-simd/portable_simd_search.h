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

#pragma once

#include <stdbit.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>

#include "portable_simd_detail.h"

namespace portable_simd {
namespace {
struct CharTraits {
  // Highway doesn't support direct `char` usage in vector types, presumably
  // because it can vary in signed-ness. `memchr` does not care at all; choose
  // signed because hwy docs say it's slightly more efficient on older x86_64
  // CPUs. If there's any better argument for unsigned, that should probably be
  // preferred.
  using CharType = int8_t;
  using VectorTag = portable_simd::FullVector<CharType>;
};

struct WcharTraits {
  using CharType = int32_t;
  static_assert(sizeof(CharType) == sizeof(wchar_t));
  using VectorTag = portable_simd::FullVector<CharType>;
};

struct UCharTraits {
  using CharType = uint8_t;
  using VectorTag = portable_simd::FullVector<CharType>;
};

struct UWcharTraits {
  using CharType = uint32_t;
  static_assert(sizeof(CharType) == sizeof(wchar_t));
  using VectorTag = portable_simd::FullVector<CharType>;
};

// The `search_vectorized` implementation needs a Searcher. These look like:
//
// struct Searcher {
//   // The type that the searcher yields. This is expected to be an
//   // optional<T>. If the search bound is hit without a match, the search
//   // will return an empty optional; otherwise, it will return a populated one.
//   using Result;
//
//   // During a large search, we may fall back to a 'batch' loop where we want
//   // to do N comparisons at once. The searcher controls the N. Note that if
//   // the full size of the search isn't guaranteed, this must be a power of 2.
//   // At present, this must be within the range [2, 4].
//   constexpr static size_t kBatchSize;
//   // Returns a ``Result` pointing to the first match in the given vectors.
//   // The vectors were loaded per the search's pointer direction, starting at
//   // `ptr`.
//   Result find_result_in_batch(const CharType* ptr,
//                                         hn::VFromD<VectorTag> (&val)[kBatchSize]);
//
//   // Returns a `Result` pointing to the first match in the given vector.
//   // `count` is the maximum number of lanes to consider in `val`, and
//   // `lanes_to_skip` is the number of lanes to ignore from the front of `val`.
//   //
//   // For example, `find_result_in(foo, bar, {4}, {3})` loaded vector `bar` from
//   // `foo - 3`, and the callee should look at elements 3 through 7 for matches.
//   //
//   // The search function is carefully written such that the optionality of
//   // `count` and `lanes_to_skip` are trivially knowable at each callsite, so checks
//   // should constant-fold away after inlining.
//   Result find_result_in(const CharType* ptr, hn::VFromD<VectorTag> val,
//                                   optional<size_t> count = {},
//                                   optional<size_t> lanes_to_skip = {});
//};

// Further, they need a Bound. These generally fall into one of three categories, below:
// - Bounded, with non-guaranteed length (SearchBound)
// - Bounded, with guaranteed length (GuaranteedSearchBound)
// - Unbounded (SearchUnbound)

struct SearchBound {
  constexpr static bool kIsMaxLengthGuaranteed = false;

  PSIMD_FLATTEN SearchBound(size_t count) : count(count) {}

  PSIMD_FLATTEN optional<size_t> remaining_elems() const { return optional<size_t>{count}; }
  PSIMD_FLATTEN bool has_at_least_elems(size_t n) const { return count >= n; }

  PSIMD_FLATTEN void subtract_elems(size_t n) {
    PSIMD_DCHECK(n <= count);
    count -= n;
  }

 private:
  size_t count;
};

struct GuaranteedSearchBound : SearchBound {
  constexpr static bool kIsMaxLengthGuaranteed = true;
};

struct SearchUnbound {
  constexpr static bool kIsMaxLengthGuaranteed = false;

  PSIMD_FLATTEN optional<size_t> remaining_elems() const { return {}; }
  PSIMD_FLATTEN bool has_at_least_elems(size_t) const { return true; }
  PSIMD_FLATTEN void subtract_elems(size_t) {}
};

// Finally, they need a direction to push pointers, called SearchDirection.
// For convenience (and less templating...), this type is where the search sources
// its CharType and VectorTag definitions from.
template <typename CharTraits>
struct ForwardSearch {
  using CharType = CharTraits::CharType;
  using VectorTag = CharTraits::VectorTag;

  PSIMD_FLATTEN static const CharType* advance_ptr(const CharType* p, size_t n = 1) {
    constexpr VectorTag d;
    return p + n * d.MaxLanes();
  }

  PSIMD_FLATTEN static auto align_ptr_to_vec(const CharType* s, auto f) {
    return align_forward_to_vec<VectorTag>(s, f);
  }

  PSIMD_FLATTEN static auto align_ptr_to_vec_known_safe(const CharType* s, auto f) {
    return align_forward_to_vec_known_safe<VectorTag>(s, f);
  }
};

template <typename CharTraits>
struct BackwardSearch {
  using CharType = CharTraits::CharType;
  using VectorTag = CharTraits::VectorTag;

  // Advance `ptr` in the direction of this memchr.
  PSIMD_FLATTEN static const CharType* advance_ptr(const CharType* p, size_t n = 1) {
    constexpr VectorTag d;
    return p - n * d.MaxLanes();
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

namespace search_impl {
template <typename SearchDirection, typename Searcher>
typename Searcher::Result result_from_final_vec(
    const typename SearchDirection::CharType* ptr,
    const hn::VFromD<typename SearchDirection::VectorTag> vec_val, Searcher searcher, size_t count,
    optional<size_t> lanes_to_skip = {}) {
  // If `count == 0`, we loaded `vec_val` when we shouldn't have. This is a
  // correctness issue, since `ptr` might've been at the start of a new page.
  PSIMD_DCHECK(count != 0);
  return searcher.find_result_in(ptr, vec_val, optional<size_t>{count}, lanes_to_skip);
};

template <typename SearchDirection, typename Searcher>
PSIMD_FLATTEN static typename Searcher::Result two_or_fewer(
    const typename SearchDirection::CharType* s, Searcher searcher, size_t count) {
  using CharType = SearchDirection::CharType;
  using VectorTag = SearchDirection::VectorTag;
  using SearchResult = Searcher::Result;

  constexpr VectorTag d;
  PSIMD_DCHECK(count <= d.MaxLanes());
  // Unlikely because it seems rare that people would depend on 0-sized
  // memrchrs being a very fast case.
  if (count == 0) [[unlikely]] {
    return {};
  }

  // We know for certain that we need 2 or fewer loads to service this request.
  const auto [ptr, maybe_result] = SearchDirection::align_ptr_to_vec(
      s,
      [&](const auto val, optional<size_t> bytes_to_skip, optional<size_t>)
          PSIMD_FLATTEN -> optional<SearchResult> {
            // If we loaded `ptr` directly, one vector op is all this will
            // take.
            if (!bytes_to_skip.has_value()) {
              return optional<SearchResult>{
                  result_from_final_vec<SearchDirection>(s, val, searcher, count)};
            }

            // If pointers are properly aligned, we should never load a partial
            // CharType.
            PSIMD_DCHECK(*bytes_to_skip % sizeof(CharType) == 0);

            const size_t lanes_to_skip = *bytes_to_skip / sizeof(CharType);
            // Reiterating from `align_forward_to_vec`, this is expected to
            // be inlined such that `lanes_to_skip.has_value()` always
            // trivially folds to a constant.
            if (const SearchResult x = searcher.find_result_in(s, val, optional<size_t>{count},
                                                               optional<size_t>{lanes_to_skip})) {
              return optional<SearchResult>{x};
            }

            const auto lanes_read = d.MaxLanes() - lanes_to_skip;
            if (lanes_read >= count) {
              return optional<SearchResult>{SearchResult{}};
            }

            count -= lanes_read;
            return {};
          });

  if (maybe_result) {
    return *maybe_result;
  }
  return result_from_final_vec<SearchDirection>(ptr, Load(d, ptr), searcher, count);
}

template <typename SearchDirection, typename Searcher, typename Bound>
PSIMD_FLATTEN static typename Searcher::Result search_vectorized(
    const typename SearchDirection::CharType* s, Searcher searcher, Bound bound) {
  using CharType = SearchDirection::CharType;
  using VectorTag = SearchDirection::VectorTag;
  using SearchResult = Searcher::Result;

  constexpr VectorTag d;

  if (const optional<size_t> count = bound.remaining_elems();
      count.has_value() && *count <= d.MaxLanes()) {
    return two_or_fewer<SearchDirection>(s, searcher, *count);
  }

  auto align_func = [&](auto val, optional<size_t> bytes_to_skip, optional<size_t> overlap_bytes)
                        PSIMD_FLATTEN -> optional<SearchResult> {
    // If pointers are properly aligned, we should never load a partial
    // CharType, since vector alignments are all multiples of `char`
    // and `wchar_t`.
    optional<size_t> lanes_to_skip;
    optional<size_t> overlap_lanes;
    size_t lanes_consumed = d.MaxLanes();
    if (bytes_to_skip) {
      PSIMD_DCHECK(*bytes_to_skip % sizeof(CharType) == 0);
      lanes_to_skip = optional<size_t>{*bytes_to_skip / sizeof(CharType)};
      lanes_consumed -= *lanes_to_skip;
    } else {
      PSIMD_DCHECK(overlap_bytes.has_value());
      PSIMD_DCHECK(*overlap_bytes % sizeof(CharType) == 0);
      overlap_lanes = optional<size_t>{*overlap_bytes / sizeof(CharType)};
      lanes_consumed -= *overlap_lanes;
    }

    if (const SearchResult x = searcher.find_result_in(s, val, /*count=*/{}, lanes_to_skip)) {
      // No need to bounds-check, due to `count`'s size.
      return optional<SearchResult>{x};
    }

    bound.subtract_elems(lanes_consumed);
    return {};
  };

  GenericAlignResult<VectorTag, optional<SearchResult>> first_align_result;
  if constexpr (Bound::kIsMaxLengthGuaranteed) {
    first_align_result = SearchDirection::align_ptr_to_vec_known_safe(s, align_func);
  } else {
    first_align_result = SearchDirection::align_ptr_to_vec(s, align_func);
  }
  auto [ptr, maybe_result] = first_align_result;
  if (maybe_result) {
    return *maybe_result;
  }

  const auto check_ptr_and_advance = [&]() PSIMD_FLATTEN -> optional<SearchResult> {
    if (const SearchResult x = searcher.find_result_in(ptr, Load(d, ptr))) {
      return optional<SearchResult>{x};
    }
    ptr = SearchDirection::advance_ptr(ptr);
    bound.subtract_elems(d.MaxLanes());
    return {};
  };

  // Can't do fancy unrolling tricks if we can't read ahead.
  if constexpr (!kReadAheadToPageBoundaryIsOK) {
    while (bound.has_at_least_elems(d.MaxLanes())) {
      if (const optional<SearchResult> x = check_ptr_and_advance()) {
        return *x;
      }
    }

    // Unconditional optional deref is fine here, since `has_at_least_elems`
    // should never stop looping if this is unbounded
    if (const size_t residual_count = *bound.remaining_elems() % d.MaxLanes()) {
      return result_from_final_vec<SearchDirection>(ptr, Load(d, ptr), searcher, residual_count);
    }
    return {};
  }

  // The simplest implementation from here would be:
  //
  // while (true) {
  //   // check for char, return if found
  //   ++ptr;
  // }
  //
  // `perf` says that x86_64 CPUs stall on 'check for char, return if found'
  // branches really badly, so it's a better balance if we can work in batches.
  // Work in batches until heuristics say that running down an unrolled
  // loop is likely to be better.
  constexpr size_t kUnrolledLoopSize = 4;

  static_assert(Bound::kIsMaxLengthGuaranteed || __builtin_popcount(Searcher::kBatchSize) == 1,
                "If the max length isn't guaranteed, batch size must be a power of two!");
  static_assert(Searcher::kBatchSize > 1,
                "Only searches with meaningful batches are supported at the moment.");
  static_assert(Searcher::kBatchSize <= kUnrolledLoopSize,
                "Search batches can't exceed the post-loop unrolled loop size.");

  auto run_loop_until_near_end = [&]() PSIMD_FLATTEN -> optional<SearchResult> {
    // Be sure to align.
    if constexpr (!Bound::kIsMaxLengthGuaranteed) {
      constexpr size_t misaligned_mask = vector_align(d) * Searcher::kBatchSize - 1;
      // Bring us to a correct multiple-of-vector-size alignment...
#pragma unroll
      for (size_t i = 0; i < Searcher::kBatchSize - 1; ++i) {
        bool is_misaligned = reinterpret_cast<uintptr_t>(ptr) & misaligned_mask;
        if (!is_misaligned) {
          break;
        }
        if (const optional<SearchResult> x = check_ptr_and_advance()) {
          return x;
        }
      }
      PSIMD_DCHECK(!(reinterpret_cast<uintptr_t>(ptr) & misaligned_mask));
    }

    while (bound.has_at_least_elems(kUnrolledLoopSize * d.MaxLanes())) {
      hn::VFromD<VectorTag> vecs[Searcher::kBatchSize];
#pragma unroll
      for (size_t i = 0; i < Searcher::kBatchSize; ++i) {
        vecs[i] = Load(d, SearchDirection::advance_ptr(ptr, i));
      }

      // Mark as unlikely to keep this loop tight.
      if (SearchResult result = searcher.find_result_in_batch(ptr, vecs)) [[unlikely]] {
        return optional<SearchResult>{result};
      }
      bound.subtract_elems(d.MaxLanes() * Searcher::kBatchSize);
      ptr = SearchDirection::advance_ptr(ptr, Searcher::kBatchSize);
    }
    return {};
  };

  // Doing a few loops while we're in "small case" territory helps smaller
  // cases. Up to this point, we've advanced anywhere from 1 to d.MaxBytes()
  // bytes.
  constexpr size_t kItersBeforeBatch = 2;
  static_assert(kItersBeforeBatch <= kUnrolledLoopSize);
  if (bound.has_at_least_elems(kItersBeforeBatch * d.MaxLanes())) {
#pragma unroll
    for (size_t i = 0; i < kItersBeforeBatch; ++i) {
      if (const optional<SearchResult> x = check_ptr_and_advance()) {
        return *x;
      }
    }

    if (bound.has_at_least_elems(kUnrolledLoopSize * d.MaxLanes())) {
      if (const optional<SearchResult> result = run_loop_until_near_end()) {
        return *result;
      }
      // If there's no bound, `run_loop_until_near_end` should never exit with
      // a nonempty value.
      PSIMD_DCHECK(bound.remaining_elems().has_value());
    }
  }

  const size_t residual_count = *bound.remaining_elems() % d.MaxLanes();
  switch (*bound.remaining_elems() / d.MaxLanes()) {
    case 3:
      if (const optional<SearchResult> x = check_ptr_and_advance()) {
        return *x;
      }
      [[fallthrough]];
    case 2:
      if (const optional<SearchResult> x = check_ptr_and_advance()) {
        return *x;
      }
      [[fallthrough]];
    case 1:
      if (const optional<SearchResult> x = check_ptr_and_advance()) {
        return *x;
      }
      [[fallthrough]];
    case 0:
      if (residual_count) {
        return result_from_final_vec<SearchDirection>(ptr, Load(d, ptr), searcher, residual_count);
      }
      return {};
    default:
      __builtin_unreachable();
  }
}
}  // namespace search_impl

// search_vectorized should stick to its namespace with its own helpers for
// convenience, but always qualifying
// portable_simd::search_impl::search_vectorized is a bit repetitive.
using search_impl::search_vectorized;
}  // namespace
}  // namespace portable_simd
