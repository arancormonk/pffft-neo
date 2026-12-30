// SPDX-License-Identifier: GPL-2.0-or-later AND LicenseRef-PFFFT
/*
 * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
 */

/* The parameters of the steps are derived from src/pffft_priv_impl.h of PFFFT
   (https://github.com/marton78/pffft).
   Copyright (c) 2013  Julien Pommier ( pommier@modartt.com )
   Copyright (c) 2020  Hayati Ayguen ( h_ayguen@web.de )
   Copyright (c) 2020  Dario Mambro ( dario.mambro@gmail.com )
   Copyright (c) 2004 the University Corporation for Atmospheric
   Research ("UCAR"). All rights reserved.
   License terms and disclaimer: third_party/pffft/LicenseRef-PFFFT.txt */

/*
  The transforms of the shortest 4-lane lengths, each in a function of its
  own per direction (PFFFT_SHORT: pffft_impl.h), which pffft.c's transform
  functions run for a setup that has the number of one in 'kind'
  (PFFFT_SETUP_SHORT). They take the steps of the general code, its codelets
  and its finalize and preprocess, compiled here once more: inlined, with
  the counts of their loops as constants. So the results have the same bits,
  but for the sign and payload of a NaN, and where the compiler contracts
  across expressions, reorders sums or evaluates scalars in excess precision
  (docs/cpu-selection.md, "Rounding and reproducibility"). The idea and the
  nine lengths are those of PFFFT's src/fft/short_lengths.hpp by Marton
  Danoczy (https://github.com/marton78/pffft).

  A translation unit of its own, so that pffft.c compiles the code of a build
  without them. Baseline instruction set: compile it with the flags of
  pffft.c, and define PFFFT_SHORT_TU for both (CMakeLists.txt does). Without
  PFFFT_SHORT this file has only a function that nothing calls.

  A length is worth it where the general code's calls, loop set-up and choice
  of buffers show. On a Ryzen 9 5950X (SSE code, means of the eight modes, GCC
  16 and Clang 23) the functions take 24 to 37% less time than the general
  code at complex 16, 32 and 48, 27 to 41% less at real 32, 64 and 96, 20 to
  22% at complex 64, 26 to 32% at real 128 and 16 to 17% at real 256; on a
  Cortex-A53 (GCC 14) 22 to 38%, 26 to 39%, 14%, 11% and 13%.
*/

#define PFFFT_SHORT_TU_PART 1
#include "pffft_impl.h"

#if PFFFT_SHORT

/* the steps between the passes and the spectrum, in the order asked for:
   inlined, but functions without optimization, like the passes (NEVER_INLINE,
   pffft_impl.h) */
static NEVER_INLINE(void) short_cplx_finalize(int n, const v4sf* in, v4sf* out, const v4sf* e, int ordered) {
    if (ordered) {
        pffft_cplx_finalize_ordered(n, in, out, e);
    } else {
        pffft_cplx_finalize(n, in, out, e);
    }
}

static NEVER_INLINE(void) short_cplx_preprocess(int n, const v4sf* in, v4sf* out, const v4sf* e, int ordered) {
    if (ordered) {
        pffft_cplx_preprocess_ordered(n, in, out, e);
    } else {
        pffft_cplx_preprocess(n, in, out, e);
    }
}

static NEVER_INLINE(void) short_real_finalize(int n, const v4sf* in, v4sf* out, const v4sf* e, int ordered) {
    if (ordered) {
        pffft_real_finalize_ordered(n, in, out, e);
    } else {
        pffft_real_finalize(n, in, out, e);
    }
}

static NEVER_INLINE(void) short_real_preprocess(int n, const v4sf* in, v4sf* out, const v4sf* e, int ordered) {
    if (ordered) {
        pffft_real_preprocess_ordered(n, in, out, e);
    } else {
        pffft_real_preprocess(n, in, out, e);
    }
}

/*
  The functions: short_<complex or real><N>_<forward or backward>. wa are the
  setup's twiddles, whose offsets are those of its passes (cffti1_ps,
  rffti1_ps), e those between the lanes; the first argument of the steps is
  Ncvec. The arrays a and b take the place of the scratch buffer, and of the
  output until the last step, so that input and output may be the same buffer.
*/
#define SHORT_FUNCTION(name) static void name(const float* wa, const v4sf* e, const v4sf* in, v4sf* out, int ordered)

/* complex 16: 4 */
SHORT_FUNCTION(short_complex16_forward) {
    v4sf a[8];
    passf4_il_ps(2, in, a, wa, wa + 2, wa + 4, -1.f);
    short_cplx_finalize(4, a, out, e, ordered);
}

SHORT_FUNCTION(short_complex16_backward) {
    v4sf a[8];
    (void)wa;
    short_cplx_preprocess(4, in, a, e, ordered);
    passf4_ol_ps(1, a, out, +1.f);
}

/* complex 32: 8 */
SHORT_FUNCTION(short_complex32_forward) {
    v4sf a[16], b[16];
    int k;
    (void)wa;
    for (k = 0; k < 16; k += 2) {
        UNINTERLEAVE2(in[k], in[k + 1], a[k], a[k + 1]);
    }
    passf8_ps(2, 1, a, b, -1.f);
    short_cplx_finalize(8, b, out, e, ordered);
}

SHORT_FUNCTION(short_complex32_backward) {
    v4sf a[16];
    (void)wa;
    short_cplx_preprocess(8, in, a, e, ordered);
    passf8_ol_ps(1, a, out, +1.f);
}

/* complex 48: 3, 4 */
SHORT_FUNCTION(short_complex48_forward) {
    v4sf a[24], b[24];
    passf3_il_ps(8, in, a, wa, wa + 8, -1.f);
    passf4_ps(2, 3, a, b, wa + 16, wa + 18, wa + 20, -1.f);
    short_cplx_finalize(12, b, out, e, ordered);
}

SHORT_FUNCTION(short_complex48_backward) {
    v4sf a[24], b[24];
    short_cplx_preprocess(12, in, a, e, ordered);
    passf3_ps(8, 1, a, b, wa, wa + 8, +1.f);
    passf4_ol_ps(3, b, out, +1.f);
}

/* complex 64: 4, 4 */
SHORT_FUNCTION(short_complex64_forward) {
    v4sf a[32], b[32];
    passf4_il_ps(8, in, a, wa, wa + 8, wa + 16, -1.f);
    passf4_ps(2, 4, a, b, wa + 24, wa + 26, wa + 28, -1.f);
    short_cplx_finalize(16, b, out, e, ordered);
}

SHORT_FUNCTION(short_complex64_backward) {
    v4sf a[32], b[32];
    short_cplx_preprocess(16, in, a, e, ordered);
    passf4_ps(8, 1, a, b, wa, wa + 8, wa + 16, +1.f);
    passf4_ol_ps(4, b, out, +1.f);
}

/* real 32: 8 */
SHORT_FUNCTION(short_real32_forward) {
    v4sf a[8];
    (void)wa;
    radf8_ps(1, 1, in, a);
    short_real_finalize(4, a, out, e, ordered);
}

SHORT_FUNCTION(short_real32_backward) {
    v4sf a[8];
    (void)wa;
    short_real_preprocess(4, in, a, e, ordered);
    radb8_ps(1, 1, a, out);
}

/* real 64: 4, 4 (the forward passes run from the last factor to the first) */
SHORT_FUNCTION(short_real64_forward) {
    v4sf a[16], b[16];
    radf4_ps(1, 4, in, a, wa + 12, wa + 13, wa + 14);
    radf4_ps(4, 1, a, b, wa, wa + 4, wa + 8);
    short_real_finalize(8, b, out, e, ordered);
}

SHORT_FUNCTION(short_real64_backward) {
    v4sf a[16], b[16];
    short_real_preprocess(8, in, a, e, ordered);
    radb4_ps(4, 1, a, b, wa, wa + 4, wa + 8);
    radb4_ps(1, 4, b, out, wa + 12, wa + 13, wa + 14);
}

/* real 96: 4, 6 */
SHORT_FUNCTION(short_real96_forward) {
    v4sf a[24], b[24];
    radf6_ps(1, 4, in, a);
    radf4_ps(6, 1, a, b, wa, wa + 6, wa + 12);
    short_real_finalize(12, b, out, e, ordered);
}

SHORT_FUNCTION(short_real96_backward) {
    v4sf a[24], b[24];
    short_real_preprocess(12, in, a, e, ordered);
    radb4_ps(6, 1, a, b, wa, wa + 6, wa + 12);
    radb6_ps(1, 4, b, out);
}

/* real 128: 4, 8 */
SHORT_FUNCTION(short_real128_forward) {
    v4sf a[32], b[32];
    radf8_ps(1, 4, in, a);
    radf4_ps(8, 1, a, b, wa, wa + 8, wa + 16);
    short_real_finalize(16, b, out, e, ordered);
}

SHORT_FUNCTION(short_real128_backward) {
    v4sf a[32], b[32];
    short_real_preprocess(16, in, a, e, ordered);
    radb4_ps(8, 1, a, b, wa, wa + 8, wa + 16);
    radb8_ps(1, 4, b, out);
}

/* real 256: 4, 4, 4 */
SHORT_FUNCTION(short_real256_forward) {
    v4sf a[64], b[64];
    radf4_ps(1, 16, in, a, wa + 60, wa + 61, wa + 62);
    radf4_ps(4, 4, a, b, wa + 48, wa + 52, wa + 56);
    radf4_ps(16, 1, b, a, wa, wa + 16, wa + 32);
    short_real_finalize(32, a, out, e, ordered);
}

SHORT_FUNCTION(short_real256_backward) {
    v4sf a[64], b[64];
    short_real_preprocess(32, in, a, e, ordered);
    radb4_ps(16, 1, a, b, wa, wa + 16, wa + 32);
    radb4_ps(4, 4, b, a, wa + 48, wa + 52, wa + 56);
    radb4_ps(1, 16, a, out, wa + 60, wa + 61, wa + 62);
}

#undef SHORT_FUNCTION

typedef void (*short_function)(const float* wa, const v4sf* e, const v4sf* in, v4sf* out, int ordered);

/* the lengths, the plans that their functions follow, and the functions,
   forward and backward: PFFFT_SETUP_SHORT holds the place in this table,
   counted from 1 */
static const struct {
    int N;
    pffft_transform_t transform;
    int factors[4]; /* 0 after the last */
    short_function run[2];
} short_transforms[] = {
    {16, PFFFT_COMPLEX, {4}, {short_complex16_forward, short_complex16_backward}},
    {32, PFFFT_COMPLEX, {8}, {short_complex32_forward, short_complex32_backward}},
    {48, PFFFT_COMPLEX, {3, 4}, {short_complex48_forward, short_complex48_backward}},
    {64, PFFFT_COMPLEX, {4, 4}, {short_complex64_forward, short_complex64_backward}},
    {32, PFFFT_REAL, {8}, {short_real32_forward, short_real32_backward}},
    {64, PFFFT_REAL, {4, 4}, {short_real64_forward, short_real64_backward}},
    {96, PFFFT_REAL, {4, 6}, {short_real96_forward, short_real96_backward}},
    {128, PFFFT_REAL, {4, 8}, {short_real128_forward, short_real128_backward}},
    {256, PFFFT_REAL, {4, 4, 4}, {short_real256_forward, short_real256_backward}},
};

int
pffft_short_number(const PFFFT_Setup* setup) {
    const int count = (int)(sizeof(short_transforms) / sizeof(short_transforms[0]));
    int i, k;
    for (i = 0; i < count; ++i) {
        if (setup->N == short_transforms[i].N && setup->transform == short_transforms[i].transform) {
            for (k = 0; k < setup->ifac[1] && k < 3 && setup->ifac[2 + k] == short_transforms[i].factors[k]; ++k) {}
            return k == setup->ifac[1] && short_transforms[i].factors[k] == 0 ? i + 1 : 0;
        }
    }
    return 0;
}

void
pffft_short_transform(const PFFFT_Setup* setup, const float* input, float* output, const float* work,
                      pffft_direction_t direction, int ordered) {
    const int i = (setup->kind & PFFFT_SETUP_SHORT) / PFFFT_SETUP_SHORT_1 - 1;
    assert(PFFFT_API_ALIGNED(input));
    assert(PFFFT_API_ALIGNED(output));
    assert(work == NULL || PFFFT_API_ALIGNED(work)); /* not used */
    (void)work;
    short_transforms[i].run[direction != PFFFT_FORWARD](setup->twiddle, (const v4sf*)setup->e, (const v4sf*)input,
                                                        (v4sf*)output, ordered);
}

#else
/* not empty, as ISO C asks; with instructions, as the instruction audit of
   MSVC objects (tests/isa_audit.cmake) does */
void pffft_short_tu_unused(void);

void
pffft_short_tu_unused(void) {}
#endif
