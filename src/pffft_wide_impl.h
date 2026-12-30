// SPDX-License-Identifier: GPL-2.0-or-later AND LicenseRef-PFFFT
/*
 * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
 *
 * The FFTPACK pass codelets reused here keep their original FFTPACK license,
 * see pffft_passes_impl.h.
 */

/*
  8-lane AVX2 float backend for pffft.c.

  The 4-lane implementation splits an N-point transform into 4 interleaved
  sub-sequences x[4t+j], runs the FFTPACK passes on all of them at once
  (one per SIMD lane) and combines them with a radix-4 step across lanes.
  This backend uses the same algorithm with 8 lanes:

    A_j(k) = DFT_M{ x[8t+j] }_t          lane j, M = N/8 (complex)
    X[k + M*r] = sum_j A_j(k) W_N^(jk) W_8^(jr),   r < 8, k < M

  The pass codelets (pffft_passes_impl.h) are width-agnostic and are
  included again here under new names. Only the steps that move data
  between lanes are 8-lane specific: the (un)interleaving of the input,
  the 8x8 transposes and radix-8 combinations (finalize / preprocess),
  the spectrum reordering and the real-transform boundary terms.

  Spectrum layouts produced by this backend:

  - time-domain complex data in the passes: lane l of vector t holds
    x[8t + sigma(l)], sigma = [0 1 4 5 2 3 6 7] (see W8_TD_INTERLEAVE2).

  - complex, unordered: bins in natural order, as blocks of 8 bins with
    the 8 real parts followed by the 8 imaginary parts. Ordered output is
    the same with each block interleaved.

  - real, unordered: per block b of 8 sub-transform bins k = 8b+t,
    L = N/8, four vector pairs Y_m holding X[k + L*m] (m = 0..3) followed by
    four pairs Z_m holding X[(L-k) + L*m]. Lane 0 of block 0 is special:
    the first pair holds F(0) + i*F(N/2) as in the 4-lane layout, and the
    Z_m lanes hold X[L/2 + L*m]. Every bin 0..N/2 appears exactly once.

  The public API promises only 16-byte aligned buffers. All vector memory
  accesses therefore use VLD/VST, explicit unaligned AVX loads and stores;
  on 32-byte aligned data that costs nothing. With GCC and Clang the vector
  type is also declared 16-byte aligned.

  Requires x86-64 with GCC, Clang or MSVC; pffft.c includes this file only
  then. With GCC and Clang every function between the target pragmas below
  is compiled for AVX2 (+FMA), even ones that use no vector code: a compiler
  may still emit VEX instructions there (e.g. vzeroupper, or vzeroall with
  -fzero-call-used-regs). MSVC compiles them for the TU's target and
  VEX-encodes the AVX intrinsics. They are named pffft_w8_* or w8_*, which
  tests/check_isa_baseline.py exempts, and may only run after
  pffft_wide_cpu_class_of() found the CPU able to. Code that runs before that
  check, such as pffft_wide_supports() (pffft_wide_select.h), is outside.
*/

#ifndef PFFFT_WIDE_IMPL_H
#define PFFFT_WIDE_IMPL_H

#include <immintrin.h>

#define W8_SIMD_SZ 8

/* The functions pffft.c calls: external when the backend is its own
   translation unit (MSVC: pffft_wide_tu.c, see pffft_wide_api.h), else static. */
#if defined(PFFFT_WIDE_SEPARATE)
#include "pffft_wide_api.h"
#define W8_ENTRY(return_type) NEVER_INLINE(return_type)
#else
#define W8_ENTRY(return_type) static NEVER_INLINE(return_type)
#endif

#if defined(_MSC_VER) && !defined(__clang__)
/* compiled with /arch:AVX2 (pffft_wide_tu.c, or the whole library) */
#elif defined(__clang__)
#if defined(PFFFT_DISABLE_FMA)
#pragma clang attribute push(__attribute__((target("avx2"))), apply_to = function)
#else
#pragma clang attribute push(__attribute__((target("avx2,fma"))), apply_to = function)
#endif
#else
#pragma GCC push_options
#if defined(PFFFT_DISABLE_FMA)
#pragma GCC target("avx2")
#else
#pragma GCC target("avx2,fma")
#endif
#endif

#if defined(_MSC_VER) && !defined(__clang__)
typedef __m256 pffft_v8sf;
#else
typedef __m256 pffft_v8sf __attribute__((aligned(16)));
#endif
/* The callers in pffft.c may be compiled with legacy SSE encodings: clear
   the upper halves of the ymm registers before returning to them. Clang does
   that by itself, GCC only where it optimizes for speed (-O2 and above). */
#if (defined(_MSC_VER) && !defined(__clang__)) || (defined(__OPTIMIZE_SIZE__) && !defined(__clang__))
#define W8_ZEROUPPER() _mm256_zeroupper()
#else
#define W8_ZEROUPPER() ((void)0)
#endif

/* the pass codelets and everything below use these names */
#define v4sf pffft_v8sf
#undef VZERO
#undef VMUL
#undef VADD
#undef VSUB
#undef VMADD
#undef VMSUB
#undef VMSUBR
#undef LD_PS1
#undef SVMUL
#undef SVMADD
#undef SVMSUB
#define VZERO()    _mm256_setzero_ps()
#define VMUL(a, b) _mm256_mul_ps(a, b)
#define VADD(a, b) _mm256_add_ps(a, b)
#define VSUB(a, b) _mm256_sub_ps(a, b)
#define LD_PS1(p)  _mm256_set1_ps(p)
#if defined(PFFFT_DISABLE_FMA)
#define VMADD(a, b, c)  _mm256_add_ps(_mm256_mul_ps(a, b), c)
#define VMSUB(a, b, c)  _mm256_sub_ps(c, _mm256_mul_ps(a, b))
#define VMSUBR(a, b, c) _mm256_sub_ps(_mm256_mul_ps(a, b), c)
#else
#define VMADD(a, b, c)  _mm256_fmadd_ps(a, b, c)
#define VMSUB(a, b, c)  _mm256_fnmadd_ps(a, b, c)
#define VMSUBR(a, b, c) _mm256_fmsub_ps(a, b, c)
#endif
#define SVMUL(f, v)     VMUL(LD_PS1(f), v)
#define SVMADD(f, v, c) VMADD(LD_PS1(f), v, c)
#define SVMSUB(f, v, c) VMSUB(LD_PS1(f), v, c)
#undef VLD
#undef VST
/* p[i]: the API promises 16-byte aligned buffers only */
#define VLD(p, i)      _mm256_loadu_ps((const float*)((p) + (i)))
#define VST(p, i, v)   _mm256_storeu_ps((float*)((p) + (i)), (v))

#define PF_PASS_PREFIX pffft_w8_
#include "pffft_pass_names.h"

/* [r0 i0 r1 i1 r2 i2 r3 i3], [r4 i4 .. r7 i7] <-> [r0 .. r7], [i0 .. i7] */
#define W8_INTERLEAVE2(in1, in2, out1, out2)                                                                           \
    {                                                                                                                  \
        __m256 lo__ = _mm256_unpacklo_ps(in1, in2);                                                                    \
        __m256 hi__ = _mm256_unpackhi_ps(in1, in2);                                                                    \
        (out1) = _mm256_permute2f128_ps(lo__, hi__, 0x20);                                                             \
        (out2) = _mm256_permute2f128_ps(lo__, hi__, 0x31);                                                             \
    }
#define W8_UNINTERLEAVE2(in1, in2, out1, out2)                                                                         \
    {                                                                                                                  \
        __m256 re__ = _mm256_shuffle_ps(in1, in2, _MM_SHUFFLE(2, 0, 2, 0));                                            \
        __m256 im__ = _mm256_shuffle_ps(in1, in2, _MM_SHUFFLE(3, 1, 3, 1));                                            \
        (out1) = _mm256_castpd_ps(_mm256_permute4x64_pd(_mm256_castps_pd(re__), _MM_SHUFFLE(3, 1, 2, 0)));             \
        (out2) = _mm256_castpd_ps(_mm256_permute4x64_pd(_mm256_castps_pd(im__), _MM_SHUFFLE(3, 1, 2, 0)));             \
    }

/* Time-domain complex data uses the lane order sigma = [0 1 4 5 2 3 6 7]:
   lane l of vector t holds x[8t + sigma(l)]. Converting between that and
   interleaved complex only needs in-lane shuffles. The finalize and
   preprocess steps account for sigma (an involution) when they pick the
   lanes. The spectra use the natural lane order (W8_(UN)INTERLEAVE2). */
#define W8_TD_INTERLEAVE2(in1, in2, out1, out2)                                                                        \
    {                                                                                                                  \
        __m256 lo__ = _mm256_unpacklo_ps(in1, in2);                                                                    \
        (out2) = _mm256_unpackhi_ps(in1, in2);                                                                         \
        (out1) = lo__;                                                                                                 \
    }
#define W8_TD_UNINTERLEAVE2(in1, in2, out1, out2)                                                                      \
    {                                                                                                                  \
        __m256 re__ = _mm256_shuffle_ps(in1, in2, _MM_SHUFFLE(2, 0, 2, 0));                                            \
        (out2) = _mm256_shuffle_ps(in1, in2, _MM_SHUFFLE(3, 1, 3, 1));                                                 \
        (out1) = re__;                                                                                                 \
    }
/* MAC (one of the (UN)INTERLEAVE2 macros) with its outputs stored in p[i1], p[i2] */
#define W8_STORE2(MAC, in1, in2, p, i1, i2)                                                                            \
    {                                                                                                                  \
        v4sf o1__, o2__;                                                                                               \
        MAC(in1, in2, o1__, o2__);                                                                                     \
        VST(p, i1, o1__);                                                                                              \
        VST(p, i2, o2__);                                                                                              \
    }
/* before a loop of a few steps over vectors on the stack, whose index a
   compiler must fold away. GCC and Clang do at -O3; GCC's -O2 and -Os and
   Clang's -Os leave the vectors in memory, or look the index up in a table */
#if defined(__clang__)
#define W8_UNROLL _Pragma("clang loop unroll(full)")
#elif defined(__GNUC__) && __GNUC__ >= 8
#define W8_UNROLL _Pragma("GCC unroll 8")
#else
#define W8_UNROLL
#endif

/* A helper of the steps below, inlined. Not in a build without optimization,
   where every inlined copy would keep stack space of its own for each of its
   vectors: 150 KB in a step, with Clang. Such a function has no profiling
   hooks, like those of ALWAYS_INLINE: they would run with the upper ymm
   halves in use. ALWAYS_INLINE remains for small helpers that take vectors by
   value: Clang would pass those in memory, with aligned accesses that the
   instruction audit cannot prove. */
#if (defined(__GNUC__) || defined(__clang__)) && !defined(__OPTIMIZE__)
#define W8_INLINE(return_type) inline return_type __attribute__((no_instrument_function))
#else
#define W8_INLINE(return_type) ALWAYS_INLINE(return_type)
#endif

/* The steps between the passes and the spectrum (finalize, preprocess) combine
   16 vectors per block, as many as there are registers. They are written so
   that few of them wait at a time: a part of the results is finished and
   stored before the next one begins. For GCC that is enough. Clang (seen with
   14 to 23) orders the instructions so that most vectors go to the stack and
   back. W8_CLANG selects what its code needs besides; GCC's code was slower
   with each of these somewhere:
   - the vectors that wait for the second half of a backward step do so in
     memory (w8_wait);
   - the forward steps read the halves of their vectors separately (w8_input);
   - the reordering to the ordered real layout goes pair by pair, with block 0
     apart.
   All of this depends on the compiler: measure it again with a new one. */
#if defined(__clang__)
#define W8_CLANG 1
#else
#define W8_CLANG 0
#endif

#define PF_FUSED_LAYOUT                          1
#define PF_UNINTERLEAVE2                         W8_TD_UNINTERLEAVE2
#define PF_INTERLEAVE2                           W8_TD_INTERLEAVE2
#define PF_UNINTERLEAVE2_ST(in1, in2, p, i1, i2) W8_STORE2(W8_TD_UNINTERLEAVE2, in1, in2, p, i1, i2)
#define PF_INTERLEAVE2_ST(in1, in2, p, i1, i2)   W8_STORE2(W8_TD_INTERLEAVE2, in1, in2, p, i1, i2)
#define PF_PREFETCH_PASSES                       0 /* no prefetching (pffft_passes_impl.h) */
#include "pffft_passes_impl.h"
#undef PF_PREFETCH_PASSES
#undef PF_FUSED_LAYOUT
#undef PF_UNINTERLEAVE2
#undef PF_INTERLEAVE2

#define W8_ALIGNED16(p)    ((((uintptr_t)(p)) & 0xF) == 0)

/* replace lane 0 of a with lane 0 of b */
#define W8_SET_LANE0(a, b) _mm256_blend_ps(a, b, 0x01)

static ALWAYS_INLINE(float) w8_lane0(v4sf v) { return _mm_cvtss_f32(_mm256_castps256_ps128(v)); }

/* 4x4 transposes within both 128-bit lanes: r0..r3 from a0..a3 */
static ALWAYS_INLINE(void) w8_transpose4(v4sf a0, v4sf a1, v4sf a2, v4sf a3, v4sf* r0, v4sf* r1, v4sf* r2, v4sf* r3) {
    const v4sf t0 = _mm256_unpacklo_ps(a0, a1), t1 = _mm256_unpackhi_ps(a0, a1);
    const v4sf t2 = _mm256_unpacklo_ps(a2, a3), t3 = _mm256_unpackhi_ps(a2, a3);
    *r0 = _mm256_shuffle_ps(t0, t2, _MM_SHUFFLE(1, 0, 1, 0));
    *r1 = _mm256_shuffle_ps(t0, t2, _MM_SHUFFLE(3, 2, 3, 2));
    *r2 = _mm256_shuffle_ps(t1, t3, _MM_SHUFFLE(1, 0, 1, 0));
    *r3 = _mm256_shuffle_ps(t1, t3, _MM_SHUFFLE(3, 2, 3, 2));
}

/* An input vector of a forward step. With Clang the two halves of a block's
   vectors are read separately, so that the second ones wait where they are
   and not on the stack. Else the vectors are read whole: halves take more
   instructions and registers while the block waits for the L3 cache, and
   GCC's transforms of 2^17 and 2^18 points were up to 9% slower with them. */
#if W8_CLANG
typedef const v4sf* w8_input;

static W8_INLINE(w8_input) w8_read(const v4sf* p) { return p; }

/* the 16 bytes at offset 'at' of two vectors in one */
static W8_INLINE(v4sf) w8_halves(w8_input a, w8_input b, int at) {
    return _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_loadu_ps((const float*)((const char*)a + at))),
                                _mm_loadu_ps((const float*)((const char*)b + at)), 1);
}

static W8_INLINE(v4sf) w8_low_halves(w8_input a, w8_input b) { return w8_halves(a, b, 0); }

static W8_INLINE(v4sf) w8_high_halves(w8_input a, w8_input b) { return w8_halves(a, b, 16); }
#else
typedef v4sf w8_input;

static W8_INLINE(w8_input) w8_read(const v4sf* p) { return VLD(p, 0); }

static W8_INLINE(v4sf) w8_low_halves(w8_input a, w8_input b) { return _mm256_permute2f128_ps(a, b, 0x20); }

static W8_INLINE(v4sf) w8_high_halves(w8_input a, w8_input b) { return _mm256_permute2f128_ps(a, b, 0x31); }
#endif

/* rows 0..3 of the transpose of a[0..7], and rows 4..7 */
static W8_INLINE(void) w8_low_rows(const w8_input* a, v4sf* r0, v4sf* r1, v4sf* r2, v4sf* r3) {
    w8_transpose4(w8_low_halves(a[0], a[4]), w8_low_halves(a[1], a[5]), w8_low_halves(a[2], a[6]),
                  w8_low_halves(a[3], a[7]), r0, r1, r2, r3);
}

static W8_INLINE(void) w8_high_rows(const w8_input* a, v4sf* r4, v4sf* r5, v4sf* r6, v4sf* r7) {
    w8_transpose4(w8_high_halves(a[0], a[4]), w8_high_halves(a[1], a[5]), w8_high_halves(a[2], a[6]),
                  w8_high_halves(a[3], a[7]), r4, r5, r6, r7);
}

/* x[k] times its twiddles in a block (e + 14 * block) */
static W8_INLINE(void) w8_twiddle(v4sf* xr, v4sf* xi, const v4sf* e, int k) {
    VCPLXMUL(xr[k], xi[k], VLD(e, 2 * k - 2), VLD(e, 2 * k - 1));
}

/* x[j] times the conjugate twiddles of bin k */
static W8_INLINE(void) w8_twiddle_conj(v4sf* xr, v4sf* xi, int j, const v4sf* e, int k) {
    VCPLXMULCONJ(xr[j], xi[j], VLD(e, 2 * k - 2), VLD(e, 2 * k - 1));
}

/* The 8-point DFT across the vectors x[0..7] (same arithmetic as passf8_ps),
   fsign = -1 forward, +1 backward, unscaled, in three parts, so that the
   callers can store the results of one before they compute the next. The
   callers pass fsign as a constant: VADD_FSIGN, VSUB_FSIGN and
   VCPLXMUL_FSIGN (see simd/pf_float.h) then are the operations of that
   direction, with the bits of the multiplications by fsign and without
   them. */

/* x[j], x[j + 4] = x[j] + x[j + 4], x[j] - x[j + 4], for j = 0..3 */
static W8_INLINE(void) w8_dft8_sum(v4sf* xr, v4sf* xi, int j) {
    const v4sf r = xr[j], i = xi[j];
    xr[j] = VADD(r, xr[j + 4]);
    xi[j] = VADD(i, xi[j + 4]);
    xr[j + 4] = VSUB(r, xr[j + 4]);
    xi[j + 4] = VSUB(i, xi[j + 4]);
}

/* bins 0, 2, 4, 6 from the sums x[0..3], in that order in their place */
static W8_INLINE(void) w8_dft8_even(v4sf* xr, v4sf* xi, float fsign) {
    const v4sf t1r = VSUB(xr[0], xr[2]), t1i = VSUB(xi[0], xi[2]);
    const v4sf t2r = VADD(xr[0], xr[2]), t2i = VADD(xi[0], xi[2]);
    const v4sf t3r = VADD(xr[1], xr[3]), t3i = VADD(xi[1], xi[3]);
    const v4sf t4i = VSUB(xr[1], xr[3]), t4r = VSUB(xi[3], xi[1]); /* to be multiplied by fsign */
    xr[0] = VADD(t2r, t3r);
    xi[0] = VADD(t2i, t3i);
    xr[2] = VSUB(t2r, t3r);
    xi[2] = VSUB(t2i, t3i);
    xr[1] = VADD_FSIGN(t1r, t4r, fsign);
    xi[1] = VADD_FSIGN(t1i, t4i, fsign);
    xr[3] = VSUB_FSIGN(t1r, t4r, fsign);
    xi[3] = VSUB_FSIGN(t1i, t4i, fsign);
}

/* bins 1, 3, 5, 7 from the differences d[0..3], in that order in their place */
static W8_INLINE(void) w8_dft8_odd(v4sf* dr, v4sf* di, float fsign) {
    static const float K8 = (float)M_SQRT1_2;
    const float nK8 = -K8;
    v4sf t1r, t1i, t2r, t2i, t3r, t3i, t4r, t4i;
    VCPLXMUL_FSIGN(dr[1], di[1], K8, K8, fsign); /* * W8^1 = (K8, fsign*K8) */
    /* d[2] * W8^2 = (0, fsign) is (-fsign*di, fsign*dr): the sums and
       differences take di[2] and dr[2] with those signs */
    VCPLXMUL_FSIGN(dr[3], di[3], nK8, K8, fsign); /* * W8^3 = (-K8, fsign*K8) */
    t1r = VADD_FSIGN(dr[0], di[2], fsign);
    t1i = VSUB_FSIGN(di[0], dr[2], fsign);
    t2r = VSUB_FSIGN(dr[0], di[2], fsign);
    t2i = VADD_FSIGN(di[0], dr[2], fsign);
    t4i = VSUB(dr[1], dr[3]);
    t4r = VSUB(di[3], di[1]);
    t3r = VADD(dr[1], dr[3]);
    t3i = VADD(di[1], di[3]);
    dr[0] = VADD(t2r, t3r);
    di[0] = VADD(t2i, t3i);
    dr[2] = VSUB(t2r, t3r);
    di[2] = VSUB(t2i, t3i);
    dr[1] = VADD_FSIGN(t1r, t4r, fsign);
    di[1] = VADD_FSIGN(t1i, t4i, fsign);
    dr[3] = VSUB_FSIGN(t1r, t4r, fsign);
    di[3] = VSUB_FSIGN(t1i, t4i, fsign);
}

/* The forward steps up to the first butterflies: transposes the vectors
   ar[0..7], ai[0..7], multiplies the sub-sequences by their twiddles and
   leaves the sums in x[0..3] and the differences in x[4..7]. Row k of the
   transpose is lane k, which holds sub-sequence sigma(k) in complex
   transforms (see W8_TD_INTERLEAVE2) and k in real ones. */
static W8_INLINE(void)
    w8_forward_rows(const w8_input* ar, const w8_input* ai, const v4sf* e, int cplx, v4sf* xr, v4sf* xi) {
    if (cplx) {
        w8_low_rows(ar, &xr[0], &xr[1], &xr[4], &xr[5]);
        w8_low_rows(ai, &xi[0], &xi[1], &xi[4], &xi[5]);
        w8_twiddle(xr, xi, e, 4);
        w8_dft8_sum(xr, xi, 0);
        w8_twiddle(xr, xi, e, 1);
        w8_twiddle(xr, xi, e, 5);
        w8_dft8_sum(xr, xi, 1);
        w8_high_rows(ar, &xr[2], &xr[3], &xr[6], &xr[7]);
        w8_high_rows(ai, &xi[2], &xi[3], &xi[6], &xi[7]);
        w8_twiddle(xr, xi, e, 2);
        w8_twiddle(xr, xi, e, 6);
        w8_dft8_sum(xr, xi, 2);
        w8_twiddle(xr, xi, e, 3);
        w8_twiddle(xr, xi, e, 7);
        w8_dft8_sum(xr, xi, 3);
    } else {
        w8_low_rows(ar, &xr[0], &xr[1], &xr[2], &xr[3]);
        w8_low_rows(ai, &xi[0], &xi[1], &xi[2], &xi[3]);
        w8_twiddle(xr, xi, e, 1);
        w8_twiddle(xr, xi, e, 2);
        w8_twiddle(xr, xi, e, 3);
        w8_high_rows(ar, &xr[4], &xr[5], &xr[6], &xr[7]);
        w8_high_rows(ai, &xi[4], &xi[5], &xi[6], &xi[7]);
        w8_twiddle(xr, xi, e, 4);
        w8_dft8_sum(xr, xi, 0);
        w8_twiddle(xr, xi, e, 5);
        w8_dft8_sum(xr, xi, 1);
        w8_twiddle(xr, xi, e, 6);
        w8_dft8_sum(xr, xi, 2);
        w8_twiddle(xr, xi, e, 7);
        w8_dft8_sum(xr, xi, 3);
    }
}

/* The lane-crossing step of the backward transpose. It joins rows k and
   k + 4, which are two even bins or two odd ones: x[0..3] are the bins 0, 2,
   4, 6 or 1, 3, 5, 7, and bin j is row sigma(j) in complex transforms, row j
   in real ones. The low halves of the two pairs of rows (k = 0, 2 or 1, 3)
   go to lo[0..1], the high ones to hi[0..1]. */
static W8_INLINE(void) w8_cross_lanes(const v4sf* x, int cplx, v4sf* lo, v4sf* hi) {
    const v4sf x1 = cplx ? x[1] : x[2], x2 = cplx ? x[2] : x[1];
    lo[0] = _mm256_permute2f128_ps(x[0], x1, 0x20);
    hi[0] = _mm256_permute2f128_ps(x[0], x1, 0x31);
    lo[1] = _mm256_permute2f128_ps(x2, x[3], 0x20);
    hi[1] = _mm256_permute2f128_ps(x2, x[3], 0x31);
}

/* The last part of the backward transpose, for the low or the high halves:
   from the two pairs of even bins (er, ei) and of odd ones (odr, odi) to
   four pairs of results, stored in order: at q0, q1, q1 + step and
   q1 + 2 * step, each the real vector and then the imaginary one. */
static W8_INLINE(void)
    w8_backward_store(const v4sf* er, const v4sf* ei, const v4sf* odr, const v4sf* odi, v4sf* q0, v4sf* q1, int step) {
    v4sf r[4], i[4];
    w8_transpose4(er[0], odr[0], er[1], odr[1], &r[0], &r[1], &r[2], &r[3]);
    w8_transpose4(ei[0], odi[0], ei[1], odi[1], &i[0], &i[1], &i[2], &i[3]);
    VST(q0, 0, r[0]);
    VST(q0, 1, i[0]);
    VST(q1, 0, r[1]);
    VST(q1, 1, i[1]);
    VST(q1, step, r[2]);
    VST(q1, step + 1, i[2]);
    VST(q1, (ptrdiff_t)(2 * step), r[3]);
    VST(q1, 2 * step + 1, i[3]);
}

/* The differences x[4..7] of a backward step wait until the sums x[0..3] are
   finished: w8_wait() after they are computed, w8_resume() before they are
   needed. With Clang they wait in memory (volatile makes the compiler store
   and load them where the code says so), else where the compiler keeps them. */
#if W8_CLANG
typedef volatile v4sf w8_waiting;

static W8_INLINE(void) w8_wait(w8_waiting* w, const v4sf* xr, const v4sf* xi, int j) {
    w[(ptrdiff_t)(2 * j)] = xr[j];
    w[2 * j + 1] = xi[j];
}

static W8_INLINE(void) w8_resume(const w8_waiting* w, v4sf* xr, v4sf* xi, int j) {
    xr[j] = w[(ptrdiff_t)(2 * j)];
    xi[j] = w[2 * j + 1];
}
#else
typedef char w8_waiting;

static W8_INLINE(void) w8_wait(w8_waiting* w, const v4sf* xr, const v4sf* xi, int j) {
    (void)w;
    (void)xr;
    (void)xi;
    (void)j;
}

static W8_INLINE(void) w8_resume(const w8_waiting* w, v4sf* xr, v4sf* xi, int j) {
    (void)w;
    (void)xr;
    (void)xi;
    (void)j;
}
#endif

/* The backward steps after the loads: the DFT of x[0..7], the conjugate
   twiddles, and the transpose to eight pairs of vectors. Pair j is at
   q + (j % 4) * step + (j / 4) * half; q0 and q1 are the places of the first
   two, as that of pair 0 is another one in block 0 of real transforms. (With
   an array of pointers MSVC computes them in vectors, by way of memory.) The
   parts of the DFT leave bins 0, 2, 4, 6 in x[0..3] and bins 1, 3, 5, 7 in
   x[4..7], in that order. The lanes cross first in the transpose, between
   rows k and k + 4, which are both even bins or both odd ones: so the even
   bins are finished before the odd ones begin. The results are stored in
   order: in another one complex transforms of 2^13 points and more were 3 to
   6% slower in the mean. */
static W8_INLINE(void)
    w8_backward_rows(v4sf* xr, v4sf* xi, const v4sf* e, int cplx, v4sf* q0, v4sf* q1, int step, int half) {
    /* two vectors with the low halves of the pairs of rows, two with the high ones */
    v4sf er_lo[2], er_hi[2], ei_lo[2], ei_hi[2], or_lo[2], or_hi[2], oi_lo[2], oi_hi[2];
    w8_waiting waiting[8];
    w8_dft8_sum(xr, xi, 0);
    w8_wait(waiting, xr + 4, xi + 4, 0);
    w8_dft8_sum(xr, xi, 1);
    w8_wait(waiting, xr + 4, xi + 4, 1);
    w8_dft8_sum(xr, xi, 2);
    w8_wait(waiting, xr + 4, xi + 4, 2);
    w8_dft8_sum(xr, xi, 3);
    w8_wait(waiting, xr + 4, xi + 4, 3);
    w8_dft8_even(xr, xi, +1.f);
    w8_twiddle_conj(xr, xi, 1, e, 2);
    w8_twiddle_conj(xr, xi, 2, e, 4);
    w8_twiddle_conj(xr, xi, 3, e, 6);
    w8_cross_lanes(xr, cplx, er_lo, er_hi);
    w8_cross_lanes(xi, cplx, ei_lo, ei_hi);
    w8_resume(waiting, xr + 4, xi + 4, 0);
    w8_resume(waiting, xr + 4, xi + 4, 1);
    w8_resume(waiting, xr + 4, xi + 4, 2);
    w8_resume(waiting, xr + 4, xi + 4, 3);
    w8_dft8_odd(xr + 4, xi + 4, +1.f);
    w8_twiddle_conj(xr, xi, 4, e, 1);
    w8_twiddle_conj(xr, xi, 5, e, 3);
    w8_twiddle_conj(xr, xi, 6, e, 5);
    w8_twiddle_conj(xr, xi, 7, e, 7);
    w8_cross_lanes(xr + 4, cplx, or_lo, or_hi);
    w8_cross_lanes(xi + 4, cplx, oi_lo, oi_hi);
    w8_backward_store(er_lo, ei_lo, or_lo, oi_lo, q0, q1, step);
    w8_backward_store(er_hi, ei_hi, or_hi, oi_hi, q1 + (half - step), q1 + half, step);
}

/* ---------------------------------------------------------------------- */
/* complex transforms                                                     */

/* Depth-first setups (pffft_passes_impl.h): the passes leave the lanes'
   transforms as 16 slices, and the element pairs of a block are one in
   each of 8 of them, 8 streams: pair j of block b is pair b / 2 of the
   slice (j % 4) * 4 + 2 * (b % 2) + j / 4. In vectors, relative to pair
   b / 2 of slice 0: */
static ALWAYS_INLINE(int) w8_df_stream(int Ncvec, int b, int j) {
    return 2 * (((j % 4) * 4 + 2 * (b % 2) + j / 4) * (Ncvec / 16));
}

/* a block of 8 bins of the complex spectrum: interleaved when ordered, else
   the real parts and then the imaginary ones */
static ALWAYS_INLINE(void) w8_cplx_store(v4sf* o, int ordered, v4sf re, v4sf im) {
    if (ordered) {
        W8_STORE2(W8_INTERLEAVE2, re, im, o, 0, 1);
    } else {
        VST(o, 0, re);
        VST(o, 1, im);
    }
}

static W8_INLINE(void) w8_cplx_load(const v4sf* i, int ordered, v4sf* re, v4sf* im) {
    if (ordered) {
        W8_UNINTERLEAVE2(VLD(i, 0), VLD(i, 1), *re, *im);
    } else {
        *re = VLD(i, 0);
        *im = VLD(i, 1);
    }
}

/* Combine the 8 lanes after the passes: block b holds A_j(k) for
   k = 8b..8b+7 (sub-sequence j in lane sigma(j)) and produces the bins
   8b+t + M*m at block position b + nb*m, interleaved when 'ordered'.
   With 'streams' the blocks are in the streams of a depth-first setup. */
static W8_INLINE(void)
    w8_cplx_finalize_impl(int Ncvec, const v4sf* in, v4sf* out, const v4sf* e, int ordered, int streams) {
    int b, j, nb = Ncvec / W8_SIMD_SZ;
    assert(in != out);
    for (b = 0; b < nb; ++b, in += streams ? 0 : 16, e += 14) {
        w8_input ar[8], ai[8];
        v4sf xr[8], xi[8];
        W8_UNROLL
        for (j = 0; j < 8; ++j) {
            const v4sf* p =
                streams ? in + (ptrdiff_t)(2 * (b / 2)) + w8_df_stream(Ncvec, b, j) : in + (ptrdiff_t)(2 * j);
            ar[j] = w8_read(p);
            ai[j] = w8_read(p + 1);
        }
        w8_forward_rows(ar, ai, e, 1, xr, xi);
        w8_dft8_even(xr, xi, -1.f);
        w8_cplx_store(out + (ptrdiff_t)(2 * b), ordered, xr[0], xi[0]);
        w8_cplx_store(out + (ptrdiff_t)(2 * (b + nb * 4)), ordered, xr[2], xi[2]);
        w8_cplx_store(out + (ptrdiff_t)(2 * (b + nb * 2)), ordered, xr[1], xi[1]);
        w8_cplx_store(out + (ptrdiff_t)(2 * (b + nb * 6)), ordered, xr[3], xi[3]);
        w8_dft8_odd(xr + 4, xi + 4, -1.f);
        w8_cplx_store(out + (ptrdiff_t)(2 * (b + nb)), ordered, xr[4], xi[4]);
        w8_cplx_store(out + (ptrdiff_t)(2 * (b + nb * 5)), ordered, xr[6], xi[6]);
        w8_cplx_store(out + (ptrdiff_t)(2 * (b + nb * 3)), ordered, xr[5], xi[5]);
        w8_cplx_store(out + (ptrdiff_t)(2 * (b + nb * 7)), ordered, xr[7], xi[7]);
    }
}

static W8_INLINE(void)
    w8_cplx_preprocess_impl(int Ncvec, const v4sf* in, v4sf* out, const v4sf* e, int ordered, int streams) {
    /* pair j of a block is (j % 4) * step + (j / 4) * half behind the first one */
    const int step = streams ? w8_df_stream(Ncvec, 0, 1) : 2, half = streams ? w8_df_stream(Ncvec, 0, 4) : 8;
    int b, j, nb = Ncvec / W8_SIMD_SZ;
    assert(in != out);
    for (b = 0; b < nb; ++b, e += 14) {
        v4sf* q = out + (streams ? 2 * (b / 2) + w8_df_stream(Ncvec, b, 0) : 16 * b);
        v4sf xr[8], xi[8];
        W8_UNROLL
        for (j = 0; j < 8; ++j) {
            w8_cplx_load(in + (ptrdiff_t)(2 * (b + nb * j)), ordered, &xr[j], &xi[j]);
        }
        w8_backward_rows(xr, xi, e, 1, q, q + step, step, half);
    }
}

static NEVER_INLINE(void) w8_cplx_finalize(int Ncvec, const v4sf* in, v4sf* out, const v4sf* e) {
    w8_cplx_finalize_impl(Ncvec, in, out, e, 0, 0);
}

static NEVER_INLINE(void) w8_cplx_finalize_ordered(int Ncvec, const v4sf* in, v4sf* out, const v4sf* e) {
    w8_cplx_finalize_impl(Ncvec, in, out, e, 1, 0);
}

static NEVER_INLINE(void) w8_cplx_preprocess(int Ncvec, const v4sf* in, v4sf* out, const v4sf* e) {
    w8_cplx_preprocess_impl(Ncvec, in, out, e, 0, 0);
}

static NEVER_INLINE(void) w8_cplx_preprocess_ordered(int Ncvec, const v4sf* in, v4sf* out, const v4sf* e) {
    w8_cplx_preprocess_impl(Ncvec, in, out, e, 1, 0);
}

#if PFFFT_DEPTH_FIRST
/* the same for the depth-first transforms */
static NEVER_INLINE(void) w8_cplx_finalize_df(int Ncvec, const v4sf* in, v4sf* out, const v4sf* e) {
    w8_cplx_finalize_impl(Ncvec, in, out, e, 0, 1);
}

static NEVER_INLINE(void) w8_cplx_finalize_df_ordered(int Ncvec, const v4sf* in, v4sf* out, const v4sf* e) {
    w8_cplx_finalize_impl(Ncvec, in, out, e, 1, 1);
}

static NEVER_INLINE(void) w8_cplx_preprocess_df(int Ncvec, const v4sf* in, v4sf* out, const v4sf* e) {
    w8_cplx_preprocess_impl(Ncvec, in, out, e, 0, 1);
}

static NEVER_INLINE(void) w8_cplx_preprocess_df_ordered(int Ncvec, const v4sf* in, v4sf* out, const v4sf* e) {
    w8_cplx_preprocess_impl(Ncvec, in, out, e, 1, 1);
}
#endif

/* ---------------------------------------------------------------------- */
/* real transforms                                                        */

/* X_m = sum_j b_j W16^(j(2m+1)): row j holds cos(pi j(2m+1)/8) for m = 0..3, then -sin(pi j(2m+1)/8) */
static const float w8_nyq_fwd[8][8] = {
    {1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f},
    {0.92387953251128673848f, 0.38268343236508983729f, -0.38268343236508972627f, -0.92387953251128673848f,
     -0.38268343236508978178f, -0.92387953251128673848f, -0.92387953251128673848f, -0.3826834323650898928f},
    {0.70710678118654757274f, -0.70710678118654746172f, -0.70710678118654768376f, 0.70710678118654735069f,
     -0.70710678118654746172f, -0.70710678118654757274f, 0.70710678118654746172f, 0.70710678118654768376f},
    {0.38268343236508983729f, -0.92387953251128684951f, 0.92387953251128651644f, -0.3826834323650898928f,
     -0.92387953251128673848f, 0.38268343236508967076f, 0.3826834323650903924f, -0.92387953251128673848f},
    {0.0f, 0.0f, 0.0f, 0.0f, -1.0f, 1.0f, -1.0f, 1.0f},
    {-0.38268343236508972627f, 0.92387953251128651644f, -0.92387953251128673848f, 0.38268343236509066996f,
     -0.92387953251128673848f, 0.3826834323650903924f, 0.38268343236508983729f, -0.92387953251128640542f},
    {-0.70710678118654746172f, 0.70710678118654768376f, 0.70710678118654657354f, -0.70710678118654735069f,
     -0.70710678118654757274f, -0.70710678118654735069f, 0.70710678118654846092f, 0.70710678118654768376f},
    {-0.92387953251128673848f, -0.3826834323650898928f, 0.38268343236509066996f, 0.92387953251128751564f,
     -0.3826834323650898928f, -0.92387953251128673848f, -0.92387953251128640542f, -0.38268343236508783889f},
};

/* B_j = sum_m Re(X_m) 2cos(pi j(2m+1)/8) - Im(X_m) 2sin(pi j(2m+1)/8): row m, lane j */
static const float w8_nyq_bwd_c[4][8] = {
    {2.0f, 1.84775906502257347697f, 1.41421356237309514547f, 0.76536686473017967458f, 0.0f, -0.76536686473017945254f,
     -1.41421356237309492343f, -1.84775906502257347697f},
    {2.0f, 0.76536686473017967458f, -1.41421356237309492343f, -1.84775906502257369901f, 0.0f, 1.84775906502257303288f,
     1.41421356237309536752f, -0.7653668647301797856f},
    {2.0f, -0.76536686473017945254f, -1.41421356237309536752f, 1.84775906502257303288f, 0.0f, -1.84775906502257347697f,
     1.41421356237309314707f, 0.76536686473018133992f},
    {2.0f, -1.84775906502257347697f, 1.41421356237309470139f, -0.7653668647301797856f, 0.0f, 0.76536686473018133992f,
     -1.41421356237309470139f, 1.84775906502257503128f},
};
/* see w8_nyq_bwd_c */
static const float w8_nyq_bwd_s[4][8] = {
    {0.0f, 0.76536686473017956356f, 1.41421356237309492343f, 1.84775906502257347697f, 2.0f, 1.84775906502257347697f,
     1.41421356237309514547f, 0.7653668647301797856f},
    {0.0f, 1.84775906502257347697f, 1.41421356237309514547f, -0.76536686473017934151f, -2.0f, -0.7653668647301807848f,
     1.41421356237309470139f, 1.84775906502257347697f},
    {0.0f, 1.84775906502257347697f, -1.41421356237309492343f, -0.7653668647301807848f, 2.0f, -0.76536686473017967458f,
     -1.41421356237309692183f, 1.84775906502257281083f},
    {0.0f, 0.7653668647301797856f, -1.41421356237309536752f, 1.84775906502257347697f, -2.0f, 1.84775906502257281083f,
     -1.41421356237309536752f, 0.76536686473017567778f},
};

/* Bins X_m = X[L/2 + L*m], m = 0..3, from the sub-transforms' Nyquist terms
   b_j (lanes of bv): X_m = sum_j b_j W16^(j(2m+1)), the real parts in lanes
   0..3 and the imaginary ones in lanes 4..7 */
static ALWAYS_INLINE(v4sf) w8_real_subnyquist_fwd(v4sf bv) {
    v4sf acc = VMUL(_mm256_permutevar8x32_ps(bv, _mm256_set1_epi32(0)), _mm256_loadu_ps(w8_nyq_fwd[0]));
    int j;
    for (j = 1; j < 8; ++j) {
        acc = VMADD(_mm256_permutevar8x32_ps(bv, _mm256_set1_epi32(j)), _mm256_loadu_ps(w8_nyq_fwd[j]), acc);
    }
    return acc;
}

/* Inverse: the sub-transforms' Nyquist terms B_j = 2 sum_m Re(X_m W16^(-j(2m+1))),
   with X_m in lane 0 of re[m], im[m]. */
static ALWAYS_INLINE(v4sf) w8_real_subnyquist_bwd(const v4sf* re, const v4sf* im) {
    v4sf acc = VZERO();
    int m;
    for (m = 0; m < 4; ++m) {
        acc = VMADD(_mm256_broadcast_ss((const float*)&re[m]), _mm256_loadu_ps(w8_nyq_bwd_c[m]), acc);
        acc = VMSUB(_mm256_broadcast_ss((const float*)&im[m]), _mm256_loadu_ps(w8_nyq_bwd_s[m]), acc);
    }
    return acc;
}

/* Ordered real layout: bin j at floats 2j, 2j+1 (bin 0 holds F(0), F(N/2)).
   Y_m of block b holds the bins 8b+t + L*m: one interleaved chunk. The Z_m
   bins (L-8b-t) + L*m run backwards and are offset by one bin: the chunk
   C(b) at bin L*(m+1) - 8(b+1) is [Z^(b+1) lane 0, Z^b lanes 7..1], where
   Z^(dk) lane 0 stands for the X[L/2 + L*m] that the unordered layout keeps
   in block 0's lane 0. The stores below write C(b) with Z^b lane 0 in its
   first bin, which the next block (or w8_real_store_ordered_finish)
   overwrites with a 64-bit store; the loads read that bin as scalars. */
static ALWAYS_INLINE(__m256i) w8_rev_rot(void) { return _mm256_setr_epi32(0, 7, 6, 5, 4, 3, 2, 1); }

static ALWAYS_INLINE(void) w8_store_pair(float* p, v4sf interleaved) {
    /* the first complex value, as 64 bits; p is 8-byte aligned */
    _mm_storel_epi64((__m128i*)p, _mm_castps_si128(_mm256_castps256_ps128(interleaved)));
}

/* pair s of the spectrum's block b: Y_s for s < 4, else Z_(s-4) */
static W8_INLINE(void) w8_real_store(float* out, int L, int b, int ordered, int s, const v4sf* re, const v4sf* im) {
    if (!ordered) {
        VST((v4sf*)out, 16 * b + 2 * s, *re);
        VST((v4sf*)out, 16 * b + 2 * s + 1, *im);
    } else if (s < 4) {
        v4sf* o = (v4sf*)(out + (ptrdiff_t)(2 * (8 * b + L * s)));
        W8_STORE2(W8_INTERLEAVE2, *re, *im, o, 0, 1);
    } else {
        float* c = out + (ptrdiff_t)(2 * (L * (s - 3) - 8 * (b + 1))); /* chunk C(b) */
        const v4sf r = _mm256_permutevar8x32_ps(*re, w8_rev_rot()), i = _mm256_permutevar8x32_ps(*im, w8_rev_rot());
        v4sf o0, o1;
        W8_INTERLEAVE2(r, i, o0, o1);
        VST((v4sf*)c, 0, o0);
        VST((v4sf*)c, 1, o1);
        if (b) {
            w8_store_pair(c + 16, o0); /* Z^b lane 0: first bin of C(b-1) */
        }
    }
}

/* the first bin of C(dk-1): X[L/2 + L*m] */
static ALWAYS_INLINE(void) w8_real_store_ordered_finish(float* out, int L, const float* sr, const float* si) {
    int m;
    for (m = 0; m < 4; ++m) {
        out[(ptrdiff_t)(2 * (L / 2 + L * m))] = sr[m];
        out[2 * (L / 2 + L * m) + 1] = si[m];
    }
}

/* the inverse of w8_real_store; lane 0 of the Z_m comes from the next chunk, in block 0 X[L/2 + L*m] */
static W8_INLINE(void) w8_real_load(const float* in, int L, int b, int ordered, int s, v4sf* re, v4sf* im) {
    if (!ordered) {
        *re = VLD((const v4sf*)in, 16 * b + 2 * s);
        *im = VLD((const v4sf*)in, 16 * b + 2 * s + 1);
    } else if (s < 4) {
        const v4sf* i = (const v4sf*)(in + (ptrdiff_t)(2 * (8 * b + L * s)));
        W8_UNINTERLEAVE2(VLD(i, 0), VLD(i, 1), *re, *im);
    } else {
        /* undo the deinterleaving shuffle's lane order and reverse lanes 1..7 at once */
        const __m256i idx = _mm256_setr_epi32(0, 7, 6, 3, 2, 5, 4, 1);
        const float* c = in + (ptrdiff_t)(2 * (L * (s - 3) - 8 * (b + 1)));         /* chunk C(b) */
        const float* z0 = b ? c + 16 : in + (ptrdiff_t)(2 * (L / 2 + L * (s - 4))); /* lane 0 */
        const v4sf c0 = VLD((const v4sf*)c, 0), c1 = VLD((const v4sf*)c, 1);
        const v4sf r = _mm256_shuffle_ps(c0, c1, _MM_SHUFFLE(2, 0, 2, 0));
        const v4sf i = _mm256_shuffle_ps(c0, c1, _MM_SHUFFLE(3, 1, 3, 1));
        *re = W8_SET_LANE0(_mm256_permutevar8x32_ps(r, idx), _mm256_broadcast_ss(z0));
        *im = W8_SET_LANE0(_mm256_permutevar8x32_ps(i, idx), _mm256_broadcast_ss(z0 + 1));
    }
}

/* Forward combination of real block b. FFTPACK leaves each lane's
   half-complex spectrum as f0r f1r f1i ... f(L/2-1)i f(L/2)r, so the pair
   (fkr, fki) of k = 8b+t sits at in[16b-1+2t], in[16b+2t]. The results are
   Y_0..Y_3 and Z_m = conj(Y_(7-m)) = X[(L-k) + L*m]. Block 0's lane 0 is
   special: k = 0 has no imaginary part, F(N/2) goes next to F(0), and the
   caller stores the X[L/2 + L*m]. before: in + 16b - 1 (in for block 0), or
   in place a copy of that vector, which the block before has overwritten. */
static W8_INLINE(void)
    w8_real_finalize_block(const v4sf* in, const v4sf* before, float* out, int L, int b, const v4sf* e, int ordered) {
    const v4sf zero = VZERO();
    w8_input ar[8], ai[8];
    v4sf xr[8], xi[8];
    int t;
    ar[0] = w8_read(before);
    ai[0] = w8_read(b ? in + (ptrdiff_t)(16 * b) : &zero);
    W8_UNROLL
    for (t = 1; t < 8; ++t) {
        ar[t] = w8_read(in + (ptrdiff_t)(16 * b) + (ptrdiff_t)(2 * t) - 1);
        ai[t] = w8_read(in + (ptrdiff_t)(16 * b) + (ptrdiff_t)(2 * t));
    }
    w8_forward_rows(ar, ai, e + (ptrdiff_t)(14 * b), 0, xr, xi);
    w8_dft8_even(xr, xi, -1.f); /* bins 0, 2, 4, 6: Y_0, Y_2, conj(Z_3), conj(Z_1) */
    if (b == 0) {
        xi[0] = W8_SET_LANE0(xi[0], xr[2]); /* F(N/2) */
    }
    w8_real_store(out, L, b, ordered, 0, &xr[0], &xi[0]);
    xi[2] = VSUB(VZERO(), xi[2]);
    w8_real_store(out, L, b, ordered, 7, &xr[2], &xi[2]);
    w8_real_store(out, L, b, ordered, 2, &xr[1], &xi[1]);
    xi[3] = VSUB(VZERO(), xi[3]);
    w8_real_store(out, L, b, ordered, 5, &xr[3], &xi[3]);
    w8_dft8_odd(xr + 4, xi + 4, -1.f); /* bins 1, 3, 5, 7: Y_1, Y_3, conj(Z_2), conj(Z_0) */
    w8_real_store(out, L, b, ordered, 1, &xr[4], &xi[4]);
    xi[6] = VSUB(VZERO(), xi[6]);
    w8_real_store(out, L, b, ordered, 6, &xr[6], &xi[6]);
    w8_real_store(out, L, b, ordered, 3, &xr[5], &xi[5]);
    xi[7] = VSUB(VZERO(), xi[7]);
    w8_real_store(out, L, b, ordered, 4, &xr[7], &xi[7]);
}

/* Inverse of w8_real_finalize_block: writes the half-complex pairs of
   k = 8b..8b+7. Block 0 also leaves X[L/2 + L*m] in lane 0 of zr[m], zi[m]. */
static W8_INLINE(void)
    w8_real_preprocess_block(const float* in, v4sf* out, int L, int b, const v4sf* e, int ordered, v4sf* zr, v4sf* zi) {
    v4sf xr[8], xi[8], first[2]; /* block 0's first pair: f0i does not exist */
    int j;
    W8_UNROLL
    for (j = 0; j < 4; ++j) { /* Y_j, and Z_(3-j) = conj(Y_(4+j)) */
        w8_real_load(in, L, b, ordered, j, &xr[j], &xi[j]);
        w8_real_load(in, L, b, ordered, 7 - j, &xr[j + 4], &xi[j + 4]);
    }
    if (b == 0) {
        const v4sf nyq = LD_PS1(w8_lane0(xi[0]));
        W8_UNROLL
        for (j = 0; j < 4; ++j) {
            zr[3 - j] = xr[j + 4];
            zi[3 - j] = xi[j + 4];
        }
        /* lane 0: unpack F(0), F(N/2) and complete Y_4..Y_7 = conj(Y_4..Y_1) */
        xi[0] = W8_SET_LANE0(xi[0], VZERO());
        xr[4] = W8_SET_LANE0(xr[4], nyq);
        xi[4] = W8_SET_LANE0(xi[4], VZERO());
        W8_UNROLL
        for (j = 1; j < 4; ++j) {
            xr[8 - j] = W8_SET_LANE0(xr[8 - j], xr[j]);
            xi[8 - j] = W8_SET_LANE0(xi[8 - j], xi[j]);
        }
    }
    W8_UNROLL
    for (j = 0; j < 4; ++j) {
        xi[j + 4] = VSUB(VZERO(), xi[j + 4]);
    }
    w8_backward_rows(xr, xi, e + (ptrdiff_t)(14 * b), 0, b ? out + (ptrdiff_t)(16 * b) - 1 : first,
                     out + (ptrdiff_t)(16 * b) + 1, 2, 8);
    if (b == 0) {
        VST(out, 0, first[0]);
    }
}

/* inplace: out is in, unordered */
static W8_INLINE(void)
    w8_real_finalize_impl(int Ncvec, const v4sf* in, v4sf* out, const v4sf* e, int ordered, int inplace) {
    float *fout = (float*)out, sub[W8_SIMD_SZ]; /* X[L/2 + L*m]: 4 real parts, 4 imaginary ones */
    int b, m, dk = Ncvec / W8_SIMD_SZ, L = 2 * Ncvec;
    _mm256_storeu_ps(sub, w8_real_subnyquist_fwd(VLD(in, 2 * Ncvec - 1)));
    /* block 0 apart, for a loop without tests of b; there always is one (pffft_wide_supports()) */
    if (inplace) {
        /* a block reads the last vector of the block before it */
        v4sf last = VLD(in, 15);
        assert(in == out && !ordered);
        w8_real_finalize_block(in, in, fout, L, 0, e, 0);
        for (b = 1; b < dk; ++b) {
            const v4sf next = VLD(in, 16 * b + 15);
            w8_real_finalize_block(in, &last, fout, L, b, e, 0);
            last = next;
        }
    } else {
        assert(in != out);
        w8_real_finalize_block(in, in, fout, L, 0, e, ordered);
        for (b = 1; b < dk; ++b) {
            w8_real_finalize_block(in, in + (ptrdiff_t)(16 * b) - 1, fout, L, b, e, ordered);
        }
    }
    W8_ZEROUPPER();
    /* The X[L/2 + L*m] take lane 0 of block 0's Z_m, which only duplicates
       Y_1..Y_4: in the ordered layout the first bin of the chunks C(dk-1) */
    if (ordered) {
        w8_real_store_ordered_finish(fout, L, sub, sub + 4);
    } else {
        for (m = 0; m < 4; ++m) {
            *(float*)(out + 8 + (ptrdiff_t)(2 * m)) = sub[m];
            *(float*)(out + 9 + (ptrdiff_t)(2 * m)) = sub[4 + m];
        }
    }
}

/* unordered also in place: a block reads its input before it writes, and the
   vector it writes in front of its own place is one that the block before it
   has read */
static W8_INLINE(void) w8_real_preprocess_impl(int Ncvec, const v4sf* in, v4sf* out, const v4sf* e, int ordered) {
    int b, dk = Ncvec / W8_SIMD_SZ, L = 2 * Ncvec;
    v4sf zr[4], zi[4];
    assert(in != out || !ordered);
    /* block 0, which sets zr and zi, apart as in w8_real_finalize_impl */
    w8_real_preprocess_block((const float*)in, out, L, 0, e, ordered, zr, zi);
    for (b = 1; b < dk; ++b) {
        w8_real_preprocess_block((const float*)in, out, L, b, e, ordered, zr, zi);
    }
    VST(out, 2 * Ncvec - 1, w8_real_subnyquist_bwd(zr, zi));
}

static NEVER_INLINE(void) w8_real_finalize(int Ncvec, const v4sf* in, v4sf* out, const v4sf* e) {
    w8_real_finalize_impl(Ncvec, in, out, e, 0, 0);
}

static NEVER_INLINE(void) w8_real_finalize_ip(int Ncvec, v4sf* data, const v4sf* e) {
    w8_real_finalize_impl(Ncvec, data, data, e, 0, 1);
}

static NEVER_INLINE(void) w8_real_finalize_ordered(int Ncvec, const v4sf* in, v4sf* out, const v4sf* e) {
    w8_real_finalize_impl(Ncvec, in, out, e, 1, 0);
}

static NEVER_INLINE(void) w8_real_preprocess(int Ncvec, const v4sf* in, v4sf* out, const v4sf* e) {
    w8_real_preprocess_impl(Ncvec, in, out, e, 0);
}

static NEVER_INLINE(void) w8_real_preprocess_ordered(int Ncvec, const v4sf* in, v4sf* out, const v4sf* e) {
    w8_real_preprocess_impl(Ncvec, in, out, e, 1);
}

/* ---------------------------------------------------------------------- */
/* reordering and transform drivers (same buffer logic as the 4-lane code) */

/* Block b of the real spectrum from one layout to the other. To the ordered
   one GCC's code reads the whole block before it stores anything: pair by
   pair it took longer, 2 to 7% in the mean with GCC 16 and 15 to 47% with
   GCC 13. Clang's goes pair by pair, which was 8 to 12% faster. */
static W8_INLINE(void) w8_real_reorder_block(const float* in, float* out, int L, int b, int to_ordered) {
    v4sf re[8], im[8];
    int s;
    if (to_ordered && !W8_CLANG) {
        W8_UNROLL
        for (s = 0; s < 8; ++s) {
            w8_real_load(in, L, b, 0, s, &re[s], &im[s]);
        }
        W8_UNROLL
        for (s = 0; s < 8; ++s) {
            w8_real_store(out, L, b, 1, s, &re[s], &im[s]);
        }
    } else {
        W8_UNROLL
        for (s = 0; s < 8; ++s) {
            w8_real_load(in, L, b, !to_ordered, s, &re[s], &im[s]);
            w8_real_store(out, L, b, to_ordered, s, &re[s], &im[s]);
        }
    }
}

/* A pair [re | im] of a complex spectrum, the vectors i and i + 1, from one
   layout to the other, and the pair 'half' vectors after it: with a pair from
   each half of the spectrum in turn there are two streams each way, not one.
   That took 1 to 8% less time with GCC 16 and 4 to 22% less with Clang 23 to
   the ordered layout, up to 5 and 17% less from it (Ryzen 9 5950X, 64 to
   345600 points). Both loads come before the stores: at many lengths the
   halves lie a multiple of 4 KiB apart, and a load after a store with the
   same low address bits waits for it. */
#define W8_REORDER_HALVES(MAC, in, out, i, half)                                                                       \
    {                                                                                                                  \
        v4sf a0__ = VLD(in, i), a1__ = VLD(in, (i) + 1);                                                               \
        v4sf b0__ = VLD(in, (half) + (i)), b1__ = VLD(in, (half) + (i) + 1);                                           \
        MAC(a0__, a1__, a0__, a1__);                                                                                   \
        MAC(b0__, b1__, b0__, b1__);                                                                                   \
        VST(out, i, a0__);                                                                                             \
        VST(out, (i) + 1, a1__);                                                                                       \
        VST(out, (half) + (i), b0__);                                                                                  \
        VST(out, (half) + (i) + 1, b1__);                                                                              \
    }

W8_ENTRY(void) pffft_w8_zreorder(const PFFFT_Setup* setup, const float* in, float* out, pffft_direction_t direction) {
    assert(PFFFT_API_ALIGNED(in));
    assert(PFFFT_API_ALIGNED(out));
    int k, m, Ncvec = setup->Ncvec;
    const v4sf* vin = (const v4sf*)in;
    v4sf* vout = (v4sf*)out;
    assert(in != out);
    if (setup->transform == PFFFT_REAL) {
        int dk = Ncvec / W8_SIMD_SZ, L = 2 * Ncvec;
        if (direction == PFFFT_FORWARD) {
            float sr[4], si[4];
            for (m = 0; m < 4; ++m) { /* block 0's Z lanes 0: X[L/2 + L*m] */
                sr[m] = in[(ptrdiff_t)((8 + 2 * m) * W8_SIMD_SZ)];
                si[m] = in[(ptrdiff_t)((9 + 2 * m) * W8_SIMD_SZ)];
            }
            if (W8_CLANG) {
                w8_real_reorder_block(in, out, L, 0, 1);
            }
            for (k = W8_CLANG; k < dk; ++k) {
                w8_real_reorder_block(in, out, L, k, 1);
            }
            W8_ZEROUPPER();
            w8_real_store_ordered_finish(out, L, sr, si);
        } else {
            w8_real_reorder_block(in, out, L, 0, 0);
            for (k = 1; k < dk; ++k) {
                w8_real_reorder_block(in, out, L, k, 0);
            }
        }
    } else {
        ptrdiff_t i;
        assert(Ncvec % 4 == 0); /* pffft_wide_supports() */
        if (direction == PFFFT_FORWARD) {
            for (i = 0; i < Ncvec; i += 4) {
                W8_REORDER_HALVES(W8_INTERLEAVE2, vin, vout, i, Ncvec);
                W8_REORDER_HALVES(W8_INTERLEAVE2, vin, vout, i + 2, Ncvec);
            }
        } else {
            for (i = 0; i < Ncvec; i += 4) {
                W8_REORDER_HALVES(W8_UNINTERLEAVE2, vin, vout, i, Ncvec);
                W8_REORDER_HALVES(W8_UNINTERLEAVE2, vin, vout, i + 2, Ncvec);
            }
        }
    }
    W8_ZEROUPPER();
}

static NEVER_INLINE(void) pffft_w8_transform_internal(const PFFFT_Setup* setup, const float* finput, float* foutput,
                                                      v4sf* scratch, pffft_direction_t direction, int ordered) {
    int Ncvec = setup->Ncvec;
    int nf_odd = (setup->ifac[1] & 1);
    const v4sf* e = (const v4sf*)setup->e;

    /* temporary buffer is allocated on the stack if the scratch pointer is NULL */
    int stack_allocate = (scratch == 0 ? Ncvec * 2 : 1);
    VLA_ARRAY_ON_STACK(v4sf, scratch_on_stack, stack_allocate);

    const v4sf* vinput = (const v4sf*)finput;
    v4sf* voutput = (v4sf*)foutput;
    v4sf* buff[2] = {voutput, scratch ? scratch : scratch_on_stack};
    int ib = (nf_odd ^ ordered ? 1 : 0);

    assert(W8_ALIGNED16(finput) && W8_ALIGNED16(foutput));

    if (direction == PFFFT_FORWARD) {
        ib = !ib;
        if (setup->transform == PFFFT_REAL) {
            ib =
                (rfftf1_ps(Ncvec * 2, vinput, buff[ib], buff[!ib], setup->twiddle, &setup->ifac[0]) == buff[0] ? 0 : 1);
            w8_real_finalize(Ncvec, buff[ib], buff[!ib], e);
        } else {
            ib = (cfftf1_il_ps(Ncvec, vinput, buff[!ib], buff[ib], setup->twiddle, &setup->ifac[0], -1) == buff[0] ? 0
                                                                                                                   : 1);
            w8_cplx_finalize(Ncvec, buff[ib], buff[!ib], e);
        }
        if (ordered) {
            pffft_w8_zreorder(setup, (float*)buff[!ib], (float*)buff[ib], PFFFT_FORWARD);
        } else {
            ib = !ib;
        }
    } else {
        if (vinput == buff[ib]) {
            ib = !ib; /* may happen when finput == foutput */
        }
        if (ordered) {
            pffft_w8_zreorder(setup, (const float*)vinput, (float*)buff[ib], PFFFT_BACKWARD);
            vinput = buff[ib];
            ib = !ib;
        }
        if (setup->transform == PFFFT_REAL) {
            w8_real_preprocess(Ncvec, vinput, buff[ib], e);
            ib = (rfftb1_ps(Ncvec * 2, buff[ib], buff[0], buff[1], setup->twiddle, &setup->ifac[0]) == buff[0] ? 0 : 1);
        } else {
            w8_cplx_preprocess(Ncvec, vinput, buff[ib], e);
            cfftf1_tail_ol_ps(Ncvec, buff[ib], buff[!ib], 2, 1, 0, setup->twiddle, &setup->ifac[0], +1, voutput);
            ib = 0;
        }
    }

    assert(buff[ib] == voutput);
}

/* unordered real transforms in place with an even number of passes: as
   pffft_transform_real_inplace of the 4-lane code */
static NEVER_INLINE(void)
    pffft_w8_transform_real_inplace(const PFFFT_Setup* setup, float* data, v4sf* scratch, pffft_direction_t direction) {
    int Ncvec = setup->Ncvec;
    int stack_allocate = scratch ? 1 : Ncvec * 2;
    VLA_ARRAY_ON_STACK(v4sf, scratch_on_stack, stack_allocate);
    const v4sf* e = (const v4sf*)setup->e;
    v4sf* vdata = (v4sf*)data;
    v4sf* work = scratch ? scratch : scratch_on_stack;
    const v4sf* res;

    assert(W8_ALIGNED16(data) && !(setup->ifac[1] & 1));
    if (direction == PFFFT_FORWARD) {
        res = rfftf1_ps(Ncvec * 2, vdata, work, vdata, setup->twiddle, setup->ifac);
        w8_real_finalize_ip(Ncvec, vdata, e);
    } else {
        w8_real_preprocess(Ncvec, vdata, vdata, e);
        res = rfftb1_ps(Ncvec * 2, vdata, work, vdata, setup->twiddle, setup->ifac);
    }
    assert(res == vdata);
    (void)res; /* otherwise unused when assertions are disabled */
}

/* ordered real transforms with the reorder fused into finalize/preprocess */
static NEVER_INLINE(void) pffft_w8_transform_real_ordered(const PFFFT_Setup* setup, const float* input, float* output,
                                                          v4sf* scratch, pffft_direction_t direction) {
    int Ncvec = setup->Ncvec;
    int ib = setup->ifac[1] & 1;
    int stack_allocate = scratch ? 1 : Ncvec * 2;
    VLA_ARRAY_ON_STACK(v4sf, scratch_on_stack, stack_allocate);
    const v4sf* vinput = (const v4sf*)input;
    const v4sf* e = (const v4sf*)setup->e;
    v4sf* voutput = (v4sf*)output;
    v4sf* buff[2] = {voutput, scratch ? scratch : scratch_on_stack};

    assert(W8_ALIGNED16(input) && W8_ALIGNED16(output));
    if (direction == PFFFT_FORWARD) {
        ib = !ib;
        ib = (rfftf1_ps(Ncvec * 2, vinput, buff[ib], buff[!ib], setup->twiddle, setup->ifac) == buff[0] ? 0 : 1);
        w8_real_finalize_ordered(Ncvec, buff[ib], buff[!ib], e);
        ib = !ib;
    } else {
        if (vinput == buff[ib]) {
            ib = !ib;
        }
        w8_real_preprocess_ordered(Ncvec, vinput, buff[ib], e);
        ib = (rfftb1_ps(Ncvec * 2, buff[ib], buff[0], buff[1], setup->twiddle, setup->ifac) == buff[0] ? 0 : 1);
    }
    assert(buff[ib] == voutput);
    (void)ib;
}

/* ordered complex transforms with the reorder fused into finalize/preprocess */
static NEVER_INLINE(void)
    pffft_w8_transform_complex_ordered(const PFFFT_Setup* setup, const float* input, float* output, v4sf* scratch,
                                       pffft_direction_t direction) {
    int Ncvec = setup->Ncvec;
    int ib = setup->ifac[1] & 1;
    int stack_allocate = scratch ? 1 : Ncvec * 2;
    VLA_ARRAY_ON_STACK(v4sf, scratch_on_stack, stack_allocate);
    const v4sf* vinput = (const v4sf*)input;
    const v4sf* e = (const v4sf*)setup->e;
    v4sf* voutput = (v4sf*)output;
    v4sf* buff[2] = {voutput, scratch ? scratch : scratch_on_stack};

    assert(W8_ALIGNED16(input) && W8_ALIGNED16(output));
    if (direction == PFFFT_FORWARD) {
        ib = !ib;
        ib = (cfftf1_il_ps(Ncvec, vinput, buff[!ib], buff[ib], setup->twiddle, setup->ifac, -1) == buff[0] ? 0 : 1);
        w8_cplx_finalize_ordered(Ncvec, buff[ib], buff[!ib], e);
        ib = !ib;
    } else {
        if (vinput == buff[ib]) {
            ib = !ib;
        }
        w8_cplx_preprocess_ordered(Ncvec, vinput, buff[ib], e);
        cfftf1_tail_ol_ps(Ncvec, buff[ib], buff[!ib], 2, 1, 0, setup->twiddle, setup->ifac, +1, voutput);
        ib = 0;
    }
    assert(buff[ib] == voutput);
    (void)ib;
}

#if PFFFT_DEPTH_FIRST
/* the depth-first passes that come before the slices (pffft_passes_impl.h):
   two passes make the eight streams of a block of eight lanes */
#define W8_DF_TOP 2

/* a depth-first setup: the order of the regions of a slice, 4^(df_levels
   - 1) entries after the twiddles when df_levels > 1 */
static ALWAYS_INLINE(int*) w8_df_rev(const PFFFT_Setup* s) {
    return (int*)(s->e + (ptrdiff_t)(2 * s->Ncvec * W8_SIMD_SZ));
}

/* complex transforms of a depth-first setup: as pffft_transform_complex_df
   of the 4-lane code */
static NEVER_INLINE(void) pffft_w8_transform_complex_df(const PFFFT_Setup* setup, const float* input, float* output,
                                                        v4sf* scratch, pffft_direction_t direction, int ordered) {
    const int Ncvec = setup->Ncvec, deep = setup->df_levels - 1;
    int stack_allocate = scratch ? 1 : Ncvec * 2;
    VLA_ARRAY_ON_STACK(v4sf, scratch_on_stack, stack_allocate);
    const v4sf* vinput = (const v4sf*)input;
    const v4sf* e = (const v4sf*)setup->e;
    const int* rev = w8_df_rev(setup);
    v4sf* voutput = (v4sf*)output;
    v4sf* work = scratch ? scratch : scratch_on_stack;

    assert(W8_ALIGNED16(input) && W8_ALIGNED16(output));
    if (direction == PFFFT_FORWARD) {
        cfftf1_df_ps(Ncvec, vinput, work, voutput, setup->twiddle, setup->ifac, W8_DF_TOP, deep, rev);
        if (ordered) {
            w8_cplx_finalize_df_ordered(Ncvec, work, voutput, e);
        } else {
            w8_cplx_finalize_df(Ncvec, work, voutput, e);
        }
    } else {
        if (ordered) {
            w8_cplx_preprocess_df_ordered(Ncvec, vinput, work, e);
        } else {
            w8_cplx_preprocess_df(Ncvec, vinput, work, e);
        }
        cfftb1_df_ps(Ncvec, work, voutput, voutput, setup->twiddle, setup->ifac, W8_DF_TOP, deep, rev);
    }
}
#endif

#if PFFFT_SPLIT
/* real transforms of a split setup: as pffft_transform_real_split of the
   4-lane code */
static NEVER_INLINE(void) pffft_w8_transform_real_split(const PFFFT_Setup* setup, const float* input, float* output,
                                                        v4sf* scratch, pffft_direction_t direction, int ordered) {
    const int Ncvec = setup->Ncvec, n = 2 * Ncvec, levels = -setup->df_levels;
    const int odd = (setup->ifac[1] + levels) & 1; /* the parity of the steps */
    int k, stack_allocate = scratch ? 1 : Ncvec * 2;
    VLA_ARRAY_ON_STACK(v4sf, scratch_on_stack, stack_allocate);
    const v4sf* vin = (const v4sf*)input;
    const v4sf* e = (const v4sf*)setup->e;
    v4sf* out = (v4sf*)output;
    v4sf* work = scratch ? scratch : scratch_on_stack;
    v4sf* a = (!odd && (vin != out || (direction == PFFFT_BACKWARD && !ordered))) ? out : work;
    v4sf* b = a == out ? work : out;
    v4sf *res, *dst;

    assert(W8_ALIGNED16(input) && W8_ALIGNED16(output));
    if (direction == PFFFT_FORWARD) {
        res = rfftf_split_ps(n, vin, a, b, setup->twiddle, setup->ifac, levels);
        dst = ordered && res == out ? work : out;
        if (ordered) {
            w8_real_finalize_ordered(Ncvec, res, dst, e);
        } else if (res == out) {
            w8_real_finalize_ip(Ncvec, out, e);
        } else {
            w8_real_finalize(Ncvec, res, dst, e);
        }
    } else {
        if (ordered) {
            w8_real_preprocess_ordered(Ncvec, vin, a, e);
        } else {
            w8_real_preprocess(Ncvec, vin, a, e);
        }
        dst = rfftb_split_ps(n, a, b, setup->twiddle, setup->ifac, levels);
    }
    assert(ordered || dst == out);
    if (dst != out) {
        for (k = 0; k < 2 * Ncvec; ++k) {
            VST(out, k, VLD(dst, k));
        }
    }
}
#endif

#if PFFFT_DEPTH_FIRST || PFFFT_SPLIT
/* transforms of a setup with another schedule than the breadth-first one
   (df_levels nonzero): as pffft_transform_scheduled of the 4-lane code */
static NEVER_INLINE(void) pffft_w8_transform_scheduled(const PFFFT_Setup* setup, const float* input, float* output,
                                                       v4sf* scratch, pffft_direction_t direction, int ordered) {
#if PFFFT_DEPTH_FIRST
    if (setup->df_levels > 0) {
        pffft_w8_transform_complex_df(setup, input, output, scratch, direction, ordered);
        return;
    }
#endif
#if PFFFT_SPLIT
    pffft_w8_transform_real_split(setup, input, output, scratch, direction, ordered); /* complex: not split */
#endif
}
#endif

W8_ENTRY(void)

pffft_w8_transform(const PFFFT_Setup* setup, const float* input, float* output, float* work,
                   pffft_direction_t direction) {
    assert(PFFFT_API_ALIGNED(input));
    assert(PFFFT_API_ALIGNED(output));
    assert(work == NULL || PFFFT_API_ALIGNED(work));
#if PFFFT_DEPTH_FIRST || PFFFT_SPLIT
    if (setup->df_levels) {
        pffft_w8_transform_scheduled(setup, input, output, (v4sf*)work, direction, 0);
        W8_ZEROUPPER();
        return;
    }
#endif
    if (input == output && setup->transform == PFFFT_REAL && !(setup->ifac[1] & 1)) {
        pffft_w8_transform_real_inplace(setup, output, (v4sf*)work, direction);
    } else {
        pffft_w8_transform_internal(setup, input, output, (v4sf*)work, direction, 0);
    }
    W8_ZEROUPPER();
}

W8_ENTRY(void)

pffft_w8_transform_ordered(const PFFFT_Setup* setup, const float* input, float* output, float* work,
                           pffft_direction_t direction) {
    assert(PFFFT_API_ALIGNED(input));
    assert(PFFFT_API_ALIGNED(output));
    assert(work == NULL || PFFFT_API_ALIGNED(work));
#if PFFFT_DEPTH_FIRST || PFFFT_SPLIT
    if (setup->df_levels) {
        pffft_w8_transform_scheduled(setup, input, output, (v4sf*)work, direction, 1);
        W8_ZEROUPPER();
        return;
    }
#endif
    if (setup->transform == PFFFT_COMPLEX) {
        pffft_w8_transform_complex_ordered(setup, input, output, (v4sf*)work, direction);
    } else if (input == output && !(setup->ifac[1] & 1)) {
        pffft_w8_transform_internal(setup, input, output, (v4sf*)work, direction, 1);
    } else {
        pffft_w8_transform_real_ordered(setup, input, output, (v4sf*)work, direction);
    }
    W8_ZEROUPPER();
}

/* ---------------------------------------------------------------------- */
/* spectral operations: as in the 4-lane code, with the real transforms'
   F(0), F(N/2) in lane 0 of the first two vectors, i.e. floats 0 and 8 */

W8_ENTRY(void)

pffft_w8_zconvolve_accumulate(const PFFFT_Setup* s, const float* a, const float* b, float* ab, float scaling) {
    assert(PFFFT_API_ALIGNED(a));
    assert(PFFFT_API_ALIGNED(b));
    assert(PFFFT_API_ALIGNED(ab));
    int i, Ncvec = s->Ncvec;
    const v4sf* va = (const v4sf*)a;
    const v4sf* vb = (const v4sf*)b;
    v4sf* vab = (v4sf*)ab;
    v4sf vscal = LD_PS1(scaling);
    const float ar0 = a[0], ai0 = a[W8_SIMD_SZ], br0 = b[0], bi0 = b[W8_SIMD_SZ];
    const float abr0 = ab[0], abi0 = ab[W8_SIMD_SZ];

    for (i = 0; i < Ncvec; i += 2) {
        v4sf ar, ai, br, bi;
        ar = VLD(va, 2 * i + 0);
        ai = VLD(va, 2 * i + 1);
        br = VLD(vb, 2 * i + 0);
        bi = VLD(vb, 2 * i + 1);
        VCPLXMUL(ar, ai, br, bi);
        VST(vab, 2 * i + 0, VMADD(ar, vscal, VLD(vab, 2 * i + 0)));
        VST(vab, 2 * i + 1, VMADD(ai, vscal, VLD(vab, 2 * i + 1)));
        ar = VLD(va, 2 * i + 2);
        ai = VLD(va, 2 * i + 3);
        br = VLD(vb, 2 * i + 2);
        bi = VLD(vb, 2 * i + 3);
        VCPLXMUL(ar, ai, br, bi);
        VST(vab, 2 * i + 2, VMADD(ar, vscal, VLD(vab, 2 * i + 2)));
        VST(vab, 2 * i + 3, VMADD(ai, vscal, VLD(vab, 2 * i + 3)));
    }
    W8_ZEROUPPER();
    if (s->transform == PFFFT_REAL) {
        ab[0] = abr0 + ar0 * br0 * scaling;
        ab[W8_SIMD_SZ] = abi0 + ai0 * bi0 * scaling;
    }
}

W8_ENTRY(void)

pffft_w8_zconvolve_scale(const PFFFT_Setup* s, const float* a, const float* b, float* ab, float scaling) {
    assert(PFFFT_API_ALIGNED(a));
    assert(PFFFT_API_ALIGNED(b));
    assert(PFFFT_API_ALIGNED(ab));
    int k, NcvecMulTwo = 2 * s->Ncvec;
    const v4sf* va = (const v4sf*)a;
    const v4sf* vb = (const v4sf*)b;
    v4sf* vab = (v4sf*)ab;
    v4sf vscal = LD_PS1(scaling);
    const float sar = a[0], sai = a[W8_SIMD_SZ], sbr = b[0], sbi = b[W8_SIMD_SZ];

    for (k = 0; k < NcvecMulTwo; k += 4) {
        v4sf var, vai, vbr, vbi;
        var = VLD(va, k + 0);
        vai = VLD(va, k + 1);
        vbr = VLD(vb, k + 0);
        vbi = VLD(vb, k + 1);
        VCPLXMUL(var, vai, vbr, vbi);
        VST(vab, k + 0, VMUL(var, vscal));
        VST(vab, k + 1, VMUL(vai, vscal));
        var = VLD(va, k + 2);
        vai = VLD(va, k + 3);
        vbr = VLD(vb, k + 2);
        vbi = VLD(vb, k + 3);
        VCPLXMUL(var, vai, vbr, vbi);
        VST(vab, k + 2, VMUL(var, vscal));
        VST(vab, k + 3, VMUL(vai, vscal));
    }
    W8_ZEROUPPER();
    if (s->transform == PFFFT_REAL) {
        ab[0] = sar * sbr * scaling;
        ab[W8_SIMD_SZ] = sai * sbi * scaling;
    }
}

W8_ENTRY(void) pffft_w8_zconvolve(const PFFFT_Setup* s, const float* a, const float* b, float* ab) {
    assert(PFFFT_API_ALIGNED(a));
    assert(PFFFT_API_ALIGNED(b));
    assert(PFFFT_API_ALIGNED(ab));
    int k, NcvecMulTwo = 2 * s->Ncvec;
    const v4sf* va = (const v4sf*)a;
    const v4sf* vb = (const v4sf*)b;
    v4sf* vab = (v4sf*)ab;
    const float sar = a[0], sai = a[W8_SIMD_SZ], sbr = b[0], sbi = b[W8_SIMD_SZ];

    for (k = 0; k < NcvecMulTwo; k += 4) {
        v4sf var, vai, vbr, vbi;
        var = VLD(va, k + 0);
        vai = VLD(va, k + 1);
        vbr = VLD(vb, k + 0);
        vbi = VLD(vb, k + 1);
        VCPLXMUL(var, vai, vbr, vbi);
        VST(vab, k + 0, var);
        VST(vab, k + 1, vai);
        var = VLD(va, k + 2);
        vai = VLD(va, k + 3);
        vbr = VLD(vb, k + 2);
        vbi = VLD(vb, k + 3);
        VCPLXMUL(var, vai, vbr, vbi);
        VST(vab, k + 2, var);
        VST(vab, k + 3, vai);
    }
    W8_ZEROUPPER();
    if (s->transform == PFFFT_REAL) {
        ab[0] = sar * sbr;
        ab[W8_SIMD_SZ] = sai * sbi;
    }
}

W8_ENTRY(int) pffft_w8_zconvert_zp(const PFFFT_Setup* s, const float* in, float* out, float scaling) {
    assert(PFFFT_API_ALIGNED(in));
    assert(PFFFT_API_ALIGNED(out));
    int j, nv = s->Ncvec * 2;
    const v4sf* vin = (const v4sf*)in;
    v4sf* vout = (v4sf*)out;
    const float nscaling = scaling / (float)s->N;
    if (s->transform != PFFFT_REAL) {
        return -1;
    }
    {
        const v4sf vs = LD_PS1(nscaling);
        /* latch the scaled Nyquist coefficient before zeroing (in may be out);
       it is stored after the vector code, which does not touch float 8 */
        const float nyquist = in[W8_SIMD_SZ] * nscaling;
        const v4sf vz = VZERO();
        VST(vout, 0, VMUL(VLD(vin, 0), vs));
        VST(vout, 1, vz);
        for (j = 2; j < nv; j += 2) {
            VST(vout, j, VMUL(VLD(vin, j), vs));
            VST(vout, j + 1, vz);
        }
        W8_ZEROUPPER();
        out[W8_SIMD_SZ] = nyquist;
    }
    return 0;
}

W8_ENTRY(int) pffft_w8_zconvolve_zp(const PFFFT_Setup* s, const float* x, const float* hzp, float* ab) {
    assert(PFFFT_API_ALIGNED(x));
    assert(PFFFT_API_ALIGNED(hzp));
    assert(PFFFT_API_ALIGNED(ab));
    int j, np = s->Ncvec;
    const v4sf* vx = (const v4sf*)x;
    const v4sf* vh = (const v4sf*)hzp;
    v4sf* vab = (v4sf*)ab;
    if (s->transform != PFFFT_REAL) {
        return -1;
    }
    {
        /* first pair: lane 0 of the imaginary vector is the Nyquist term,
       which multiplies the filter's Nyquist term, not its DC term. It is
       read before and stored after the vector code, which does not touch
       float 8 again (ab may be x or hzp). */
        const float nyquist = x[W8_SIMD_SZ] * hzp[W8_SIMD_SZ];
        const v4sf x0 = VLD(vx, 0), x1 = VLD(vx, 1), h0 = VLD(vh, 0);
        VST(vab, 0, VMUL(x0, h0));
        VST(vab, 1, VMUL(x1, h0));
        for (j = 1; j < np; ++j) {
            v4sf hr = VLD(vh, (ptrdiff_t)(2 * j));
            VST(vab, (ptrdiff_t)(2 * j), VMUL(VLD(vx, (ptrdiff_t)(2 * j)), hr));
            VST(vab, 2 * j + 1, VMUL(VLD(vx, 2 * j + 1), hr));
        }
        W8_ZEROUPPER();
        ab[W8_SIMD_SZ] = nyquist;
    }
    return 0;
}

/* ---------------------------------------------------------------------- */
/* setup                                                                  */

/* requires pffft_wide_supports(N, transform); NULL only when an allocation
   fails. depth_first: PFFFT_DF_*, split: PFFFT_SPLIT_* (pffft_setup.h),
   split_max_bytes the split limit of PFFFT_SPLIT_AUTO for a second level */
W8_ENTRY(PFFFT_Setup*)

pffft_w8_new_setup(int N, pffft_transform_t transform, int depth_first, int split, unsigned long long split_max_bytes) {
    PFFFT_Setup* s;
    twiddle_roots roots;
    int k, m;
#if !defined(PFFFT_WIDE_SEPARATE)
    assert(pffft_wide_supports(N, transform)); /* checked by the caller */
#endif
    s = (PFFFT_Setup*)malloc(sizeof(PFFFT_Setup));
    if (!s) {
        return NULL;
    }
    s->N = N;
    s->transform = transform;
    s->kind = PFFFT_SETUP_KIND_W8;
    s->Ncvec = (transform == PFFFT_REAL ? N / 2 : N) / W8_SIMD_SZ;
    s->df_levels = 0;
    k = 0; /* the entries of w8_df_rev */
#if PFFFT_DEPTH_FIRST
    /* as pffft_df_levels of the 4-lane code: pffft_internal_new_setup() has
       checked the size for PFFFT_DF_AUTO */
    if (transform == PFFFT_COMPLEX && depth_first != PFFFT_DF_OFF) {
        int ifac[IFAC_MAX_SIZE];
        cffti1_factors(N / W8_SIMD_SZ, W8_SIMD_SZ, ifac);
        if (cfft_df_top(ifac, W8_DF_TOP)) {
            s->df_levels = 1
                           + cfft_df_deep(ifac, N / W8_SIMD_SZ / 16, W8_DF_TOP,
                                          depth_first == PFFFT_DF_ON ? 0 : (size_t)(PFFFT_DEPTH_FIRST_LEAF_BYTES));
            if (s->df_levels > 1) {
                k = 1 << (2 * (s->df_levels - 1));
            }
        }
    }
#else
    (void)depth_first;
#endif
    s->data = pffft_aligned_malloc(2 * (size_t)s->Ncvec * sizeof(pffft_v8sf) + (size_t)k * sizeof(int));
    if (!s->data) {
        free(s);
        return NULL;
    }
    s->e = (float*)s->data;
    s->twiddle = s->e + (ptrdiff_t)(2 * s->Ncvec * (W8_SIMD_SZ - 1));
#if PFFFT_DEPTH_FIRST
    if (k) {
        cfft_df_rev(w8_df_rev(s), k);
    }
#endif

    twiddle_roots_begin(&roots, N);
    for (k = 0; k < s->Ncvec; ++k) {
        int i = k / W8_SIMD_SZ;
        int j = k % W8_SIMD_SZ;
        for (m = 0; m < W8_SIMD_SZ - 1; ++m) {
            /* exp(-2*pi*i*(m+1)*k/N), with (m+1)*k < N */
            float c, sn;
            twiddle_root(&roots, (m + 1) * k, &c, &sn);
            s->e[(2 * (i * (W8_SIMD_SZ - 1) + m) + 0) * W8_SIMD_SZ + j] = c;
            s->e[(2 * (i * (W8_SIMD_SZ - 1) + m) + 1) * W8_SIMD_SZ + j] = -sn;
        }
    }

    if (transform == PFFFT_REAL) {
        rffti1_ps(N / W8_SIMD_SZ, s->twiddle, s->ifac, &roots);
    } else {
        cffti1_ps(N / W8_SIMD_SZ, s->twiddle, s->ifac, &roots);
    }
    W8_ZEROUPPER(); /* free() */
    twiddle_roots_end(&roots);

    /* pffft_wide_supports() guarantees the decomposition */
    for (k = 0, m = 1; k < s->ifac[1]; ++k) {
        m *= s->ifac[2 + k];
    }
    assert(m == N / W8_SIMD_SZ);
    (void)m;
#if PFFFT_SPLIT
    /* as pffft_split_levels of the 4-lane code, real setups only:
       pffft_internal_new_setup() has checked the size for PFFFT_SPLIT_AUTO */
    if (transform == PFFFT_REAL && split != PFFFT_SPLIT_OFF && s->ifac[1] > 2) {
        s->df_levels = split == PFFFT_SPLIT_AUTO && s->ifac[1] > 3
                               && 4ull * (unsigned long long)N / (unsigned)s->ifac[2] > split_max_bytes
                           ? -2
                           : -1;
    }
#else
    (void)split;
    (void)split_max_bytes;
#endif
    return s;
}

#include "pffft_pass_names_end.h"
#undef PF_RI_OF
#undef PF_RI_ARG
#undef PF_RI_PARAM
#undef PF_RI_TAIL
#undef PF_RI_TAIL_OL
#undef PF_RI_RUNS
#undef v4sf

#undef W8_CLANG
#undef W8_INLINE
#undef W8_ZEROUPPER
#undef W8_ENTRY

#if defined(_MSC_VER) && !defined(__clang__)
#elif defined(__clang__)
#pragma clang attribute pop
#else
#pragma GCC pop_options
#endif

#endif /* PFFFT_WIDE_IMPL_H */
