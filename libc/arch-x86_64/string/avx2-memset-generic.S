/*
Copyright (c) 2026, Intel Corporation
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

    * Redistributions of source code must retain the above copyright notice,
    * this list of conditions and the following disclaimer.

    * Redistributions in binary form must reproduce the above copyright notice,
    * this list of conditions and the following disclaimer in the documentation
    * and/or other materials provided with the distribution.

    * Neither the name of Intel Corporation nor the names of its contributors
    * may be used to endorse or promote products derived from this software
    * without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

#include <private/bionic_asm.h>

#ifndef L
# define L(label)  .L##label
#endif

#ifndef ALIGN
# define ALIGN(n)  .p2align n
#endif

	.section .text.avx2,"ax",@progbits

/* -------------------------------------------------------------------------
 * __memset_chk_avx2 — bounds-checked wrapper
 * rdi=dst  rsi=byte  rdx=n  rcx=dst_len
 * Falls through into memset_avx2 on success.
 * ------------------------------------------------------------------------- */
ENTRY(__memset_chk_avx2)
	cmp  %rcx, %rdx
	ja   __memset_chk_fail
	/* fall through */
END(__memset_chk_avx2)

/* -------------------------------------------------------------------------
 * memset_avx2 — Intel AVX2 implementation optimised for the 512B–16KB range
 * (dominant call-site profile on Android Desktop workloads: Geekbench,
 *  Speedometer 3.1 — graphics buffers, compositor surfaces, media pipelines).
 *
 * Note: small constant memsets (n < ~16B) are typically inlined by the
 * compiler as direct store instructions and do not reach this function,
 * so the sub-16B path here is a cold fallback, not the primary target.
 * ------------------------------------------------------------------------- */
ENTRY(memset_avx2)
	movq  %rdi, %rax              /* preserve dst for return value */

	/* ── Speculative IMUL in preamble ────────────────────────────────────
	 * Zero-extend the fill byte and compute the replicated GP value now.
	 * For the ≥16B path the IMUL result is unused (ymm0 is used instead);
	 * it runs in the OOO shadow of the branch so it costs nothing there.
	 * For the <16B cold path this early start hides the full IMUL latency
	 * behind the branch resolution at negligible code cost.
	 * -------------------------------------------------------------------- */
	movzbl %sil, %esi
	mov    $0x0101010101010101, %rcx
	imul   %rsi, %rcx             /* rcx = fill byte replicated to all 8 bytes */

	/* branch to cold fallback for < 16 B
	 * (small constant memsets are typically inlined by the compiler as
	 *  direct stores; explicit calls with n < 16 are rare in practice) */
	cmpq  $16, %rdx
	jb    L(less_than_16)

	/* ── [A] Fast byte broadcast: VMOVD → VPBROADCASTB ───────────────────
	 * Uses %esi (already zero-extended above); no IMUL needed on this path.
	 * VMOVD with a 32-bit register avoids the REX.W prefix required by
	 * VMOVQ, saving 1 byte of encoding.
	 * -------------------------------------------------------------------- */
	vmovd  %esi, %xmm0            /* fill byte → xmm0[7:0], zero-extended */
	vpbroadcastb %xmm0, %ymm0     /* replicate byte to all 32 positions   */

	cmpq  $32, %rdx
	jbe   L(16_31bytes)

	/* ── 32–64 B: two overlapping 32-byte YMM stores ──────────────────── */
	vmovdqu  %ymm0,         (%rdi)
	vmovdqu  %ymm0,  -32(%rdi, %rdx)
	cmpq  $64, %rdx
	jbe   L(done)

	/* ── 64–128 B: four overlapping 32-byte YMM stores ───────────────── */
	vmovdqu  %ymm0,   32(%rdi)
	vmovdqu  %ymm0,  -64(%rdi, %rdx)
	cmpq  $128, %rdx
	jbe   L(done)

	/* ── 128–256 B: eight overlapping 32-byte YMM stores ─────────────── */
	vmovdqu  %ymm0,   64(%rdi)
	vmovdqu  %ymm0,   96(%rdi)
	vmovdqu  %ymm0, -128(%rdi, %rdx)
	vmovdqu  %ymm0,  -96(%rdi, %rdx)
	cmpq  $256, %rdx
	jbe   L(done)

	/* ── ≥ 256 B: aligned main loop setup ────────────────────────────────
	 * After the cascading stores above:
	 *   prefix [rdi, rdi+128)       — already written
	 *   suffix [rdi+n-128, rdi+n)   — already written
	 *
	 * Now set up a 128-byte-aligned pointer range [rcx, rdx) covering
	 * the middle region, then dispatch to temporal or NT store loop.
	 *
	 *   rcx = first 128-B-aligned address ≥ rdi+128
	 *   rdx = last  128-B-aligned address ≤ rdi+n
	 *   r8  = original byte count (for LLC-size comparison)
	 * -------------------------------------------------------------------- */
	ALIGN(4)
	leaq  128(%rdi), %rcx
	andq  $-128, %rcx             /* align up to 128-byte boundary */
	movq  %rdx, %r8               /* r8 = original n */
	addq  %rdi, %rdx              /* rdx = end-of-dst pointer */
	andq  $-128, %rdx             /* align down to 128-byte boundary */

	cmpq  %rcx, %rdx
	je    L(done)                 /* middle region is empty */

	cmp   __x86_shared_cache_size(%rip), %r8
	ja    L(nt_peel_check)        /* > LLC: bypass cache with NT stores */

	/* ── [D] Temporal store path ─────────────────────────────────────────
	 * For L1-resident buffers (n ≤ L1D size) use a 128 B/iter loop: all
	 * store offsets fit in disp8 (≤ +127), avoiding the disp32 encoding
	 * overhead that the 256 B loop incurs for offsets 128–224.  This
	 * eliminates the ~8% regression measured at 16 KB on Lion Cove.
	 *
	 * For larger buffers (L1D < n ≤ LLC) use the 256 B/iter loop: halved
	 * loop-control overhead amortises well when store latency is dominated
	 * by L2/L3 access time rather than the disp32 AGU penalty.
	 *
	 * Fixed 48 KB L1D per core on all SKUs; use the constant
	 * directly (immediate compare, no memory load) to keep the 128 B hot
	 * path free of extra loads that would otherwise cost ~1-3% at 8 KB.
	 *
	 * Peel one 128 B block when the loop range is an odd multiple of 128 B
	 * so the 256 B body always processes an even number of 128 B blocks.
	 * -------------------------------------------------------------------- */
	cmpq  $(48 * 1024), %r8
	ja    L(large_peel_check)     /* > 48 KB L1D: use 256 B/iter loop */

	/* [C] 128 B / iteration loop for L1-resident buffers (all disp8) */
	ALIGN(6)
L(normal_loop_128):
	vmovdqa  %ymm0,   (%rcx)
	vmovdqa  %ymm0,  32(%rcx)
	vmovdqa  %ymm0,  64(%rcx)
	vmovdqa  %ymm0,  96(%rcx)
	addq  $128, %rcx
	cmpq  %rcx, %rdx
	jne   L(normal_loop_128)
	jmp   L(done)

	/* [D] 256 B / iteration loop for L2/L3-resident buffers */
L(large_peel_check):
	movq  %rdx, %r9
	subq  %rcx, %r9               /* r9 = loop-range byte count */
	testq $128, %r9               /* bit 7 set ↔ odd multiple of 128 */
	jz    L(normal_loop_256)

	/* Peel: one 128 B aligned block */
	vmovdqa  %ymm0,   (%rcx)
	vmovdqa  %ymm0,  32(%rcx)
	vmovdqa  %ymm0,  64(%rcx)
	vmovdqa  %ymm0,  96(%rcx)
	addq  $128, %rcx
	cmpq  %rcx, %rdx
	je    L(done)

	/* [C][D] 256 B / iteration aligned store loop */
	ALIGN(6)
L(normal_loop_256):
	vmovdqa  %ymm0,    (%rcx)
	vmovdqa  %ymm0,  32(%rcx)
	vmovdqa  %ymm0,  64(%rcx)
	vmovdqa  %ymm0,  96(%rcx)
	vmovdqa  %ymm0, 128(%rcx)
	vmovdqa  %ymm0, 160(%rcx)
	vmovdqa  %ymm0, 192(%rcx)
	vmovdqa  %ymm0, 224(%rcx)
	addq  $256, %rcx
	cmpq  %rcx, %rdx
	jne   L(normal_loop_256)
	jmp   L(done)

	/* ── [E] Non-temporal store path (size > LLC ~12 MB) ─────────────────
	 * Same 128 B peel + 256 B loop structure, bypasses cache hierarchy.
	 * sfence ensures visibility before function return.
	 * -------------------------------------------------------------------- */
L(nt_peel_check):
	movq  %rdx, %r9
	subq  %rcx, %r9
	testq $128, %r9
	jz    L(non_temporal_loop)

	/* Peel: one 128 B NT block */
	vmovntdq %ymm0,   (%rcx)
	vmovntdq %ymm0,  32(%rcx)
	vmovntdq %ymm0,  64(%rcx)
	vmovntdq %ymm0,  96(%rcx)
	addq  $128, %rcx
	cmpq  %rcx, %rdx
	je    L(nt_fence)

	ALIGN(6)
L(non_temporal_loop):
	vmovntdq %ymm0,    (%rcx)
	vmovntdq %ymm0,  32(%rcx)
	vmovntdq %ymm0,  64(%rcx)
	vmovntdq %ymm0,  96(%rcx)
	vmovntdq %ymm0, 128(%rcx)
	vmovntdq %ymm0, 160(%rcx)
	vmovntdq %ymm0, 192(%rcx)
	vmovntdq %ymm0, 224(%rcx)
	addq  $256, %rcx
	cmpq  %rcx, %rdx
	jne   L(non_temporal_loop)
L(nt_fence):
	sfence
	jmp   L(done)

	/* ── 16–32 B: two overlapping 16-byte stores ─────────────────────── */
L(16_31bytes):
	vmovdqu  %xmm0,         (%rdi)
	vmovdqu  %xmm0,  -16(%rdi, %rdx)
L(done):
	/* Transition back to SSE mode: clears the upper YMM bits to avoid
	 * AVX↔SSE domain penalties in subsequent SSE code.                   */
	vzeroupper
	ret

	/* ── Cold path: < 16 B ───────────────────────────────────────────────
	 * GP-register overlapping stores use rcx = replicated fill byte,
	 * already computed by the speculative IMUL in the function preamble.
	 * -------------------------------------------------------------------- */
L(less_than_16):
	testb  $8, %dl
	jnz   L(8_15bytes)
	testb  $4, %dl
	jnz   L(4_7bytes)
	testb  $2, %dl
	jnz   L(2_3bytes)
	testb  $1, %dl
	jz    1f
	movb   %cl, (%rdi)
1:	ret

L(8_15bytes):
	movq   %rcx,        (%rdi)
	movq   %rcx,  -8(%rdi, %rdx)
	ret

L(4_7bytes):
	movl   %ecx,        (%rdi)
	movl   %ecx,  -4(%rdi, %rdx)
	ret

L(2_3bytes):
	movw   %cx,         (%rdi)
	movw   %cx,  -2(%rdi, %rdx)
	ret

END(memset_avx2)
