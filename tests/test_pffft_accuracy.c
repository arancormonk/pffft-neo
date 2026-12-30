// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
 */

/*
  Accuracy and contract test for pffft.

  Every valid transform size up to a limit is checked against an
  independent reference DFT computed in long double (fft_reference.h):

    forward:  X[k] = sum_n x[n] exp(-2*pi*i*n*k/N)
    backward: x[n] = sum_k X[k] exp(+2*pi*i*n*k/N)   (unnormalized)

  for PFFFT_REAL and PFFFT_COMPLEX, ordered and unordered, together with
  the identities the API documents: zreorder() round trips, in-place
  operation, work == NULL, the zconvolve family as circular convolution,
  the zero-phase path, and the size helpers. Complex sizes whose plan
  allows the depth-first pass schedule (PFFFT_DEPTH_FIRST) are checked
  again with it, and it must give the forward results of the other
  schedule bit for bit. Sizes whose plan allows the split schedule
  (PFFFT_SPLIT) are checked again with it, and it must give the results of
  the breadth-first schedule bit for bit in every mode; the rules that
  choose it are checked too.

  Error criterion: the relative L2 error of a backward-stable FFT is
  O(eps * log2 N); a defect (wrong twiddle, layout, sign, scaling) shows
  up as an O(1) error.  Sizes fail above TOL_FFT * eps * log2 N.

  usage: test_pffft_accuracy_float [max_N]
*/

/* tests/private_definitions gives the library a private definition,
   T_PARENT_PRIVATE_DEFINITION, and this test T_EXPECT_PARENT_PRIVATE_DEFINITION:
   the library's private definitions must reach this test's sources */
#if defined(T_EXPECT_PARENT_PRIVATE_DEFINITION) && !defined(T_PARENT_PRIVATE_DEFINITION)
#error "the library's private definitions did not reach this test"
#endif

#include "pffft/pffft.h"
#include "pffft_internal.h"
#include "pffft_setup.h"
#include "fft_reference.h"
/* the library's pass schedule switches and its 8-lane depth-first
   threshold, as it was compiled (pffft_internal_pass_config(),
   pffft_internal_pass_limit(), set in main()): a parent's options can give
   it others than this file would see in pffft_pass_config.h */
static int t_depth_first, t_terminal_radix8, t_inplace_first_pass, t_split;
static unsigned long long t_df_min_bytes_wide;
#include "test_size_arg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <float.h>
#include <fenv.h>
#include <limits.h>
#include <stdint.h>

/* accepted relative L2 error, in units of eps * log2(N) */
#define TOL_FFT               2.0
/* default largest N; the suite stays within a few seconds */
#define DEFAULT_MAX_N         8192
/* sizes up to this get the impulse-at-every-position check */
#define IMPULSE_MAX_N         64
#define MAX_REPORTED_FAILURES 50

static int num_failures = 0;

static void
report_failure(const char* what, int N, int cplx, double err) {
    ++num_failures;
    if (num_failures <= MAX_REPORTED_FAILURES) {
        printf("FAIL: %s %s N=%d rel_err=%g (%.2f eps*log2N)\n", what, cplx ? "COMPLEX" : "REAL", N, err,
               err / (FLT_EPSILON * (N > 1 ? log2((double)N) : 1.0)));
    }
}

static unsigned long long rng_state = 0x9E3779B97F4A7C15ull;

static double
urand(void) {
    return xorshift_urand(&rng_state);
}

/* circular convolution a (*) b via the reference DFT */
static void
ref_cconv(int N, const cld* a, const cld* b, cld* out) {
    cld *A = alloc_reference(N), *B = alloc_reference(N);
    int k;
    ref_dft(N, a, A, -1);
    ref_dft(N, b, B, -1);
    for (k = 0; k < N; ++k) {
        A[k] = cmul(A[k], B[k]);
    }
    ref_dft(N, A, out, +1);
    for (k = 0; k < N; ++k) {
        out[k].re /= N;
        out[k].im /= N;
    }
    free(A);
    free(B);
}

/* ---------------- helpers ---------------- */

static double
log2N(int N) {
    return N > 1 ? log2((double)N) : 1.0;
}

/* relative L2 error; y holds n complex values interleaved (cplx) or n reals */
static double
rel_err(int n, const float* y, const cld* ref, int cplx) {
    ldouble num = 0, den = 0;
    add_err_sums(n, y, ref, cplx, &num, &den);
    return (double)(den > 0 ? sqrtl(num / den) : sqrtl(num));
}

static void
scale_add(int N, cld* acc, const cld* v, ldouble s) {
    int k;
    for (k = 0; k < N; ++k) {
        acc[k].re += s * v[k].re;
        acc[k].im += s * v[k].im;
    }
}

static int
same_bits(const float* a, const float* b, int n) {
    return memcmp(a, b, sizeof(float) * n) == 0;
}

static float*
alloc_buf(int n) {
    float* buffer = pffft_aligned_malloc(sizeof(float) * (size_t)n);
    if (!buffer) {
        (void)fputs("Could not allocate FFT test buffer\n", stderr);
        exit(EXIT_FAILURE);
    }
    return buffer;
}

static int
is_smooth(int m) {
    while (m % 2 == 0) {
        m /= 2;
    }
    while (m % 3 == 0) {
        m /= 3;
    }
    while (m % 5 == 0) {
        m /= 5;
    }
    return m == 1;
}

/* ---------------- per-size checks ---------------- */

typedef void (*transform_fn)(const PFFFT_Setup*, const float*, float*, float*, pffft_direction_t);

static double worst_fwd = 0, worst_bwd = 0, worst_conv = 0;

static void
check_err(const char* what, int N, int cplx, double err, double tol_mult, double* worst) {
    double norm = err / (FLT_EPSILON * log2N(N));
    if (worst && norm > *worst) {
        *worst = norm;
    }
    if (!(norm <= tol_mult * TOL_FFT)) {
        report_failure(what, N, cplx, err);
    }
}

/* which implementation test_size() exercises (PFFFT_BACKEND_*), and with
   g_split_limit set the split limit of pffft_internal_new_setup_split() */
static int g_backend = PFFFT_BACKEND_AUTO;
static int g_split_limit = 0;

static PFFFT_Setup*
new_test_setup(int N, int cplx) {
    pffft_transform_t tt = cplx ? PFFFT_COMPLEX : PFFFT_REAL;
    PFFFT_Setup* s = g_split_limit ? pffft_internal_new_setup_split(N, tt, g_backend, 0)
                                   : pffft_internal_new_setup(N, tt, g_backend);
    if (s) {
        const int backend = g_backend
                            & ~(PFFFT_BACKEND_DEPTH_FIRST | PFFFT_BACKEND_BREADTH_FIRST | PFFFT_BACKEND_PREFETCH
                                | PFFFT_BACKEND_NO_PREFETCH | PFFFT_BACKEND_SPLIT | PFFFT_BACKEND_NO_SPLIT
                                | PFFFT_BACKEND_LINES | PFFFT_BACKEND_NO_LINES | PFFFT_BACKEND_V3 | PFFFT_BACKEND_NO_V3
                                | PFFFT_BACKEND_RI | PFFFT_BACKEND_NO_RI | PFFFT_BACKEND_NO_SHORT);
        const int lanes = pffft_setup_simd_size(s);
        if ((backend == PFFFT_BACKEND_NATIVE && lanes != pffft_simd_size())
            || (backend == PFFFT_BACKEND_W8 && lanes != 8)) {
            report_failure("setup uses an unexpected backend", N, cplx, (double)lanes);
        }
        if (((g_backend & (PFFFT_BACKEND_V3 | PFFFT_BACKEND_RI)) && !pffft_internal_v3_passes(s))
            || ((g_backend & PFFFT_BACKEND_NO_V3) && pffft_internal_v3_passes(s))) {
            report_failure("setup runs the wrong 4-lane transforms", N, cplx, pffft_internal_v3_passes(s));
        }
        if (((g_backend & PFFFT_BACKEND_RI) && !pffft_internal_v3_ri(s))
            || ((g_backend & PFFFT_BACKEND_NO_RI) && pffft_internal_v3_ri(s))) {
            report_failure("setup takes the wrong last-pass kernels", N, cplx, pffft_internal_v3_ri(s));
        }
        if ((g_backend & PFFFT_BACKEND_BREADTH_FIRST) && pffft_internal_depth_first_levels(s)) {
            report_failure("breadth-first setup is depth first", N, cplx, 1);
        }
        if ((g_backend & PFFFT_BACKEND_NO_SPLIT) && pffft_internal_split_levels(s)) {
            report_failure("unsplit setup is split", N, cplx, 1);
        }
    }
    return s;
}

static void
test_size(int N, int cplx) {
    if (N <= 0 || N > PFFFT_MAX_N || (!cplx && N % 2 != 0)) {
        report_failure("invalid reference FFT size", N, cplx, 1);
        return;
    }
    PFFFT_Setup* s = new_test_setup(N, cplx);
    const int nf = cplx ? 2 * N : N; /* scalars per buffer */
    const int ns = cplx ? N : N / 2; /* complex slots in the ordered layout */
    float *x = alloc_buf(nf), *u = alloc_buf(nf), *y = alloc_buf(nf), *z = alloc_buf(nf);
    float *w = alloc_buf(nf), *work = alloc_buf(nf);
    float *a = alloc_buf(nf), *b = alloc_buf(nf), *d = alloc_buf(nf);
    float *A = alloc_buf(nf), *B = alloc_buf(nf);
    cld *xc = alloc_reference(N), *Fc = alloc_reference(N);
    cld* ref = alloc_reference(N);
    cld *ac = alloc_reference(N), *bc = alloc_reference(N);
    cld *dc = alloc_reference(N), *cv = alloc_reference(N);
    int k, j, ord, dir, variant;

    if (!s) {
        report_failure("new_setup() returned NULL for a valid size", N, cplx, 1.0);
        goto done;
    }

    for (k = 0; k < nf; ++k) {
        x[k] = (float)urand();
        u[k] = (float)urand();
        a[k] = (float)urand();
        b[k] = (float)urand();
        d[k] = (float)urand();
    }

    /* forward, ordered */
    to_cld(N, x, cplx, xc);
    ref_dft(N, xc, Fc, -1);
    pffft_transform_ordered(s, x, y, work, PFFFT_FORWARD);
    if (cplx) {
        check_err("forward", N, cplx, rel_err(N, y, Fc, 1), 1, &worst_fwd);
    } else {
        real_spectrum_to_ordered(N, Fc, ref);
        check_err("forward", N, cplx, rel_err(ns, y, ref, 1), 1, &worst_fwd);
    }

    /* backward, ordered, from an arbitrary spectrum */
    if (cplx) {
        to_cld(N, u, 1, Fc);
    } else {
        ordered_to_real_spectrum(N, u, Fc);
    }
    ref_dft(N, Fc, ref, +1);
    pffft_transform_ordered(s, u, y, work, PFFFT_BACKWARD);
    check_err("backward", N, cplx, rel_err(N, y, ref, cplx), 1, &worst_bwd);

    /* unordered + zreorder must reproduce the ordered transforms bit for bit */
    pffft_transform_ordered(s, x, y, work, PFFFT_FORWARD);
    pffft_transform(s, x, z, work, PFFFT_FORWARD);
    pffft_zreorder(s, z, w, PFFFT_FORWARD);
    if (!same_bits(y, w, nf)) {
        report_failure("zreorder(transform) != transform_ordered (forward)", N, cplx, 1);
    }
    pffft_zreorder(s, w, A, PFFFT_BACKWARD);
    if (!same_bits(A, z, nf)) {
        report_failure("zreorder backward does not invert zreorder forward", N, cplx, 1);
    }
    /* the reordering moves bits: each of these values, in each place, comes
       back as it was from either order */
    for (j = 0; j < 7; ++j) {
        static const float special[7] = {-0.0f, 0.0f, FLT_MIN / 4, -FLT_MIN / 4, INFINITY, -INFINITY, 1.0f};
        for (k = 0; k < nf; ++k) {
            w[k] = special[(k + k / 7 + j) % 7];
        }
        for (dir = 0; dir < 2; ++dir) {
            pffft_zreorder(s, w, A, dir ? PFFFT_BACKWARD : PFFFT_FORWARD);
            pffft_zreorder(s, A, y, dir ? PFFFT_FORWARD : PFFFT_BACKWARD);
            if (!same_bits(w, y, nf)) {
                report_failure("zreorder changes special values", N, cplx, dir);
            }
        }
    }
    /* nor do the transforms change a zero's sign where they reorder by
       themselves: ordered ones in place, some of them with a copy of the
       function that pffft_zreorder() does not reach */
    for (j = 0; j < 4; ++j) {
        const pffft_direction_t direction = j % 2 ? PFFFT_BACKWARD : PFFFT_FORWARD;
        for (k = 0; k < nf; ++k) {
            w[k] = j < 2 && k % 2 ? 0.0f : -0.0f; /* both signs, or negative ones alone */
        }
        pffft_transform_ordered(s, w, y, work, direction);
        memcpy(z, w, sizeof(float) * nf);
        pffft_transform_ordered(s, z, z, work, direction);
        if (!same_bits(y, z, nf)) {
            report_failure("in-place transform_ordered of zeros", N, cplx, j);
        }
    }
    pffft_transform_ordered(s, u, y, work, PFFFT_BACKWARD);
    pffft_zreorder(s, u, w, PFFFT_BACKWARD);
    pffft_transform(s, w, z, work, PFFFT_BACKWARD);
    if (!same_bits(y, z, nf)) {
        report_failure("transform(zreorder) != transform_ordered (backward)", N, cplx, 1);
    }

    /* in-place, work == NULL, garbage in work, input left untouched */
    for (ord = 0; ord < 2; ++ord) {
        for (dir = 0; dir < 2; ++dir) {
            transform_fn fn = ord ? pffft_transform_ordered : pffft_transform;
            pffft_direction_t direction = dir ? PFFFT_BACKWARD : PFFFT_FORWARD;
            const float* src = dir ? u : x;
            fn(s, src, y, work, direction);
            memcpy(z, src, sizeof(float) * nf);
            fn(s, z, z, work, direction);
            if (!same_bits(y, z, nf)) {
                report_failure(ord ? "in-place transform_ordered" : "in-place transform", N, cplx, 1);
            }
            memcpy(z, src, sizeof(float) * nf);
            fn(s, z, z, NULL, direction);
            if (!same_bits(y, z, nf)) {
                report_failure("in-place with work == NULL", N, cplx, 1);
            }
            fn(s, src, z, NULL, direction);
            if (!same_bits(y, z, nf)) {
                report_failure("work == NULL", N, cplx, 1);
            }
            for (k = 0; k < nf; ++k) {
                work[k] = (float)1e30;
            }
            memcpy(w, src, sizeof(float) * nf);
            fn(s, w, z, work, direction);
            if (!same_bits(y, z, nf)) {
                report_failure("result depends on work contents", N, cplx, 1);
            }
            if (!same_bits(w, src, nf)) {
                report_failure("out-of-place transform modified its input", N, cplx, 1);
            }
        }
    }

    /* backward(forward(x)) == N * x */
    pffft_transform(s, x, z, work, PFFFT_FORWARD);
    pffft_transform(s, z, y, work, PFFFT_BACKWARD);
    to_cld(N, x, cplx, ref);
    for (k = 0; k < N; ++k) {
        ref[k].re *= N;
        ref[k].im *= N;
    }
    check_err("round trip", N, cplx, rel_err(N, y, ref, cplx), 2, NULL);

    /* zconvolve family: backward(D + s*A*B) == N*d + s*N*(a (*) b) */
    to_cld(N, a, cplx, ac);
    to_cld(N, b, cplx, bc);
    to_cld(N, d, cplx, dc);
    ref_cconv(N, ac, bc, cv);
    pffft_transform(s, a, A, work, PFFFT_FORWARD);
    pffft_transform(s, b, B, work, PFFFT_FORWARD);
    for (variant = 0; variant < 7; ++variant) {
        const float sc = (float)0.75;
        const cld* base = NULL; /* signal whose spectrum is accumulated onto */
        const char* what;
        ldouble prod_scale = 1;
        switch (variant) {
            case 0:
                what = "zconvolve_scale";
                pffft_zconvolve_scale(s, A, B, w, sc);
                prod_scale = sc;
                break;
            case 1:
                what = "zconvolve";
                pffft_zconvolve(s, A, B, w);
                break;
            case 2:
                what = "zconvolve_accumulate";
                pffft_transform(s, d, w, work, PFFFT_FORWARD);
                pffft_zconvolve_accumulate(s, A, B, w, sc);
                prod_scale = sc;
                base = dc;
                break;
            case 3:
                what = "zconvolve_scale, ab == a";
                memcpy(w, A, sizeof(float) * nf);
                pffft_zconvolve_scale(s, w, B, w, sc);
                prod_scale = sc;
                break;
            case 4:
                what = "zconvolve_accumulate, ab == b";
                memcpy(w, B, sizeof(float) * nf);
                pffft_zconvolve_accumulate(s, A, w, w, sc);
                prod_scale = sc;
                base = bc;
                break;
            case 5:
                what = "zconvolve, ab == a";
                memcpy(w, A, sizeof(float) * nf);
                pffft_zconvolve(s, w, B, w);
                break;
            default:
                what = "zconvolve_scale, a == b == ab";
                memcpy(w, A, sizeof(float) * nf);
                pffft_zconvolve_scale(s, w, w, w, sc);
                prod_scale = sc;
                break;
        }
        pffft_transform(s, w, y, work, PFFFT_BACKWARD);
        memset(ref, 0, sizeof(cld) * N);
        if (base) {
            scale_add(N, ref, base, (ldouble)N);
        }
        if (variant == 6) {
            cld* sq = alloc_reference(N);
            ref_cconv(N, ac, ac, sq);
            scale_add(N, ref, sq, prod_scale * N);
            free(sq);
        } else {
            scale_add(N, ref, cv, prod_scale * N);
        }
        check_err(what, N, cplx, rel_err(N, y, ref, cplx), 3, &worst_conv);
    }

    /* zero-phase path: filter h = b reduced to its even part
     h_e[n] = (h[n] + h[-n]) / 2, applied with gain g */
    if (!cplx) {
        const float g = (float)1.5;
        int inplace;
        cld* he = alloc_reference(N);
        for (k = 0; k < N; ++k) {
            he[k].re = ((ldouble)b[k] + (ldouble)b[(N - k) % N]) / 2;
            he[k].im = 0;
        }
        ref_cconv(N, ac, he, ref);
        for (k = 0; k < N; ++k) {
            ref[k].re *= g;
            ref[k].im = 0;
        }
        for (inplace = 0; inplace < 2; ++inplace) {
            int r1, r2;
            pffft_transform(s, b, B, work, PFFFT_FORWARD);
            pffft_transform(s, a, A, work, PFFFT_FORWARD);
            if (inplace) {
                r1 = pffft_zconvert_zp(s, B, B, g);
                r2 = pffft_zconvolve_zp(s, A, B, A);
                memcpy(w, A, sizeof(float) * nf);
            } else {
                r1 = pffft_zconvert_zp(s, B, z, g);
                r2 = pffft_zconvolve_zp(s, A, z, w);
            }
            if (r1 || r2) {
                report_failure("zero-phase functions rejected a REAL setup", N, cplx, 1);
            }
            pffft_transform(s, w, y, work, PFFFT_BACKWARD);
            check_err(inplace ? "zero-phase, in-place" : "zero-phase", N, cplx, rel_err(N, y, ref, 0), 3, &worst_conv);
        }
        free(he);
    } else {
        if (pffft_zconvert_zp(s, A, w, 1) == 0 || pffft_zconvolve_zp(s, A, B, w) == 0) {
            report_failure("zero-phase functions accepted a COMPLEX setup", N, cplx, 1);
        }
    }

    /* impulses: every output depends on exactly one input */
    if (N <= IMPULSE_MAX_N) {
        for (j = 0; j < N; ++j) {
            memset(x, 0, sizeof(float) * nf);
            x[cplx ? 2 * j : j] = 1;
            to_cld(N, x, cplx, xc);
            ref_dft(N, xc, Fc, -1);
            pffft_transform_ordered(s, x, y, work, PFFFT_FORWARD);
            if (cplx) {
                check_err("impulse forward", N, cplx, rel_err(N, y, Fc, 1), 1, NULL);
            } else {
                real_spectrum_to_ordered(N, Fc, ref);
                check_err("impulse forward", N, cplx, rel_err(ns, y, ref, 1), 1, NULL);
            }
        }
    }

done:
    if (s) {
        pffft_destroy_setup(s);
    }
    pffft_aligned_free(x);
    pffft_aligned_free(u);
    pffft_aligned_free(y);
    pffft_aligned_free(z);
    pffft_aligned_free(w);
    pffft_aligned_free(work);
    pffft_aligned_free(a);
    pffft_aligned_free(b);
    pffft_aligned_free(d);
    pffft_aligned_free(A);
    pffft_aligned_free(B);
    free(xc);
    free(Fc);
    free(ref);
    free(ac);
    free(bc);
    free(dc);
    free(cv);
}

/* ---------------- size helpers ---------------- */

static void
test_size_helpers(void) {
    int cplx, N;
    for (cplx = 0; cplx < 2; ++cplx) {
        pffft_transform_t tt = cplx ? PFFFT_COMPLEX : PFFFT_REAL;
        const int simd = pffft_simd_size();
        const int nmin = pffft_min_fft_size(tt);
        if (nmin != (cplx ? simd * simd : 2 * simd * simd)) {
            report_failure("min_fft_size", nmin, cplx, 1);
        }
        /* Once the SIMD lane factor is removed, only factors of 2, 3 and 5 are allowed. */
        for (N = -3; N <= 20000; ++N) {
            const int valid = N > 0 && N % nmin == 0 && is_smooth(N / nmin);
            if (pffft_is_valid_size(N, tt) != valid) {
                report_failure("is_valid_size", N, cplx, 1);
            }
            if (N <= 4096) {
                PFFFT_Setup* s = pffft_new_setup(N, tt);
                if ((s != NULL) != valid) {
                    report_failure(s ? "new_setup accepted an invalid size" : "new_setup rejected a valid size", N,
                                   cplx, 1);
                }
                if (s) {
                    pffft_destroy_setup(s);
                }
            }
            if (N >= 1 && N <= 4096) {
                /* Search both ways one size at a time for an independent nearest-size reference. */
                int hi = N, lo = N;
                while (!(hi % nmin == 0 && is_smooth(hi / nmin))) {
                    ++hi;
                }
                while (lo > nmin && !(lo % nmin == 0 && is_smooth(lo / nmin))) {
                    --lo;
                }
                if (lo < nmin) {
                    lo = nmin;
                }
                if (pffft_nearest_transform_size(N, tt, 1) != hi) {
                    report_failure("nearest_transform_size(higher)", N, cplx, 1);
                }
                if (pffft_nearest_transform_size(N, tt, 0) != lo) {
                    report_failure("nearest_transform_size(lower)", N, cplx, 1);
                }
            }
        }
    }
    /* the helpers agree with new_setup() above its 2^26 limit, and invalid
     arguments make new_setup() / aligned_malloc() fail without asserting */
    for (cplx = 0; cplx < 2; ++cplx) {
        pffft_transform_t tt = cplx ? PFFFT_COMPLEX : PFFFT_REAL;
        static const int too_big[] = {(1 << 26) + (1 << 20), 3 << 25, 1 << 27, 1 << 30, INT_MAX};
        int i;
        if (!pffft_is_valid_size(1 << 26, tt)) {
            report_failure("is_valid_size(2^26)", 1 << 26, cplx, 1);
        }
        for (i = 0; i < (int)(sizeof(too_big) / sizeof(too_big[0])); ++i) {
            PFFFT_Setup* s = pffft_new_setup(too_big[i], tt);
            if (pffft_is_valid_size(too_big[i], tt)) {
                report_failure("is_valid_size accepted N > 2^26", too_big[i], cplx, 1);
            }
            if (s) {
                report_failure("new_setup accepted N > 2^26", too_big[i], cplx, 1);
                pffft_destroy_setup(s);
            }
            if (pffft_nearest_transform_size(too_big[i], tt, 1) != (1 << 26)) {
                report_failure("nearest_transform_size(higher) above 2^26", too_big[i], cplx, 1);
            }
            if (pffft_nearest_transform_size(too_big[i], tt, 0) != (1 << 26)) {
                report_failure("nearest_transform_size(lower) above 2^26", too_big[i], cplx, 1);
            }
        }
        if (pffft_nearest_transform_size((1 << 26) - 1, tt, 1) != (1 << 26)) {
            report_failure("nearest_transform_size(higher) below 2^26", (1 << 26) - 1, cplx, 1);
        }
    }
    /* an invalid transform type fails before the setup factors a plan or
       asks the CPU, with every backend and split mode (the CI build with a
       zero complex limit for one vendor takes the split lookup to a size
       of one point) */
    {
        static const int bad[] = {2, 3, -1};
        static const int backends[] = {
            PFFFT_BACKEND_AUTO,
            PFFFT_BACKEND_NATIVE,
            PFFFT_BACKEND_W8,
            PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_SPLIT,
            PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_DEPTH_FIRST,
        };
        size_t b, t;
        for (t = 0; t < sizeof(bad) / sizeof(bad[0]); ++t) {
            const pffft_transform_t tt = (pffft_transform_t)bad[t];
            for (N = -1; N <= 1088; N += N < 64 ? 1 : 64) {
                PFFFT_Setup* s = pffft_new_setup(N, tt);
                if (s) {
                    report_failure("new_setup accepted an invalid transform type", N, 0, 1);
                    pffft_destroy_setup(s);
                }
                for (b = 0; b < sizeof(backends) / sizeof(backends[0]); ++b) {
                    s = pffft_internal_new_setup(N, tt, backends[b]);
                    if (!s) {
                        s = pffft_internal_new_setup_split(N, tt, backends[b], 0);
                    }
                    if (s) {
                        report_failure("internal_new_setup accepted an invalid transform type", N, 0, 1);
                        pffft_destroy_setup(s);
                    }
                }
            }
        }
    }
    {
        void* p = pffft_aligned_malloc(SIZE_MAX - 8);
        if (p) {
            report_failure("aligned_malloc(SIZE_MAX - 8) did not return NULL", 0, 0, 1);
            pffft_aligned_free(p);
        }
    }

    if (pffft_is_power_of_two(INT_MIN)) {
        report_failure("is_power_of_two", INT_MIN, 0, 1);
    }
    /* Repeated doubling gives the expected ceiling, including exact powers of two. */
    for (N = 1; N <= (1 << 20); ++N) {
        int p = 1;
        while (p < N) {
            p <<= 1;
        }
        if (pffft_next_power_of_two(N) != p) {
            report_failure("next_power_of_two", N, 0, 1);
            break;
        }
        if (pffft_is_power_of_two(N) != (p == N)) {
            report_failure("is_power_of_two", N, 0, 1);
            break;
        }
    }
}

/* The depth-first schedule of the complex transform of N on 'backend'
   (PFFFT_BACKEND_NATIVE or _W8): forced, with the smallest leaves, or as
   pffft_new_setup() schedules the size, which is depth first from a size
   of pffft_pass_config.h on. The checks of test_size(), and the forward
   spectra must have the bits of the breadth-first schedule's. Returns 1
   if the setup is depth first, else 0 without a check. */
static int
test_depth_first_size(int backend, int N, int forced) {
    const int flags = backend | (forced ? PFFFT_BACKEND_DEPTH_FIRST : 0);
    PFFFT_Setup* df = pffft_internal_new_setup(N, PFFFT_COMPLEX, flags);
    PFFFT_Setup* bf;
    if (!df || !pffft_internal_depth_first_levels(df)) {
        pffft_destroy_setup(df);
        return 0;
    }
    bf = pffft_internal_new_setup(N, PFFFT_COMPLEX, backend | PFFFT_BACKEND_BREADTH_FIRST | PFFFT_BACKEND_NO_SHORT);
    if (!bf || pffft_internal_depth_first_levels(bf)) {
        report_failure("no breadth-first setup for a depth-first size", N, 1, 1);
    } else if (pffft_internal_v3_passes(bf) != pffft_internal_v3_passes(df) && !pffft_internal_baseline_fma()) {
        /* the schedule must not change the arithmetic (PFFFT_BACKEND_V3),
           which is the same in both where the native code is fused */
        report_failure("depth-first and breadth-first setups run different 4-lane transforms", N, 1,
                       pffft_internal_v3_passes(df));
    } else {
        float *x = alloc_buf(2 * N), *work = alloc_buf(2 * N);
        float *y = alloc_buf(2 * N), *z = alloc_buf(2 * N);
        int k, ord;
        for (k = 0; k < 2 * N; ++k) {
            x[k] = (float)urand();
        }
        for (ord = 0; ord < 2; ++ord) {
            transform_fn fn = ord ? pffft_transform_ordered : pffft_transform;
            fn(df, x, y, work, PFFFT_FORWARD);
            fn(bf, x, z, work, PFFFT_FORWARD);
            if (!same_bits(y, z, 2 * N)) {
                report_failure(ord ? "depth-first transform_ordered != breadth-first (forward)"
                                   : "depth-first transform != breadth-first (forward)",
                               N, 1, 1);
            }
        }
        pffft_aligned_free(x);
        pffft_aligned_free(work);
        pffft_aligned_free(y);
        pffft_aligned_free(z);
    }
    pffft_destroy_setup(bf);
    pffft_destroy_setup(df);
    g_backend = flags;
    test_size(N, 1);
    g_backend = PFFFT_BACKEND_AUTO;
    return 1;
}

/* The same for a length whose scratch may not fit on every system's stack:
   every transform has a work buffer. The forward spectra have the bits of
   the breadth-first schedule's; the results of both directions are compared
   with the reference DFT up to 2^17 points, above with the breadth-first
   ones. */
static int
test_depth_first_long(int backend, int N, int forced) {
    PFFFT_Setup* df = pffft_internal_new_setup(N, PFFFT_COMPLEX, backend | (forced ? PFFFT_BACKEND_DEPTH_FIRST : 0));
    PFFFT_Setup* bf = pffft_internal_new_setup(N, PFFFT_COMPLEX, backend | PFFFT_BACKEND_BREADTH_FIRST);
    const int runs = df && pffft_internal_depth_first_levels(df);
    if (runs && (!bf || pffft_internal_depth_first_levels(bf))) {
        report_failure("no breadth-first setup for a depth-first size", N, 1, 1);
    } else if (runs) {
        float *x = alloc_buf(2 * N), *y = alloc_buf(2 * N), *z = alloc_buf(2 * N), *work = alloc_buf(2 * N);
        const int dft = N <= 1 << 17;
        cld *in = dft ? alloc_reference(N) : NULL, *ref = alloc_reference(N);
        int k, dir;
        for (k = 0; k < 2 * N; ++k) {
            x[k] = (float)urand();
        }
        for (dir = 0; dir < 2; ++dir) {
            const pffft_direction_t direction = dir ? PFFFT_BACKWARD : PFFFT_FORWARD;
            pffft_transform_ordered(df, x, y, work, direction);
            pffft_transform_ordered(bf, x, z, work, direction);
            if (dft) {
                to_cld(N, x, 1, in);
                ref_dft(N, in, ref, dir ? +1 : -1);
            } else {
                to_cld(N, z, 1, ref);
            }
            check_err(dir ? "backward, depth first" : "forward, depth first", N, 1, rel_err(N, y, ref, 1), 1,
                      dir ? &worst_bwd : &worst_fwd);
            if (!dir && !same_bits(y, z, 2 * N)) {
                report_failure("depth-first transform_ordered != breadth-first (forward)", N, 1, 1);
            }
        }
        pffft_aligned_free(x);
        pffft_aligned_free(y);
        pffft_aligned_free(z);
        pffft_aligned_free(work);
        free(in);
        free(ref);
    }
    pffft_destroy_setup(df);
    pffft_destroy_setup(bf);
    return runs;
}

/* whether the complex plan of N on 'backend' allows the depth-first
   schedule: its first 'top' passes (1 with 4 lanes, 2 with 8) radix 4,
   and two more after them */
static int
depth_first_plan(int backend, int N) {
    PFFFT_Setup* s = pffft_internal_new_setup(N, PFFFT_COMPLEX, backend | PFFFT_BACKEND_BREADTH_FIRST);
    int count = 0, top, k, ok;
    const int* f;
    if (!s) {
        return 0;
    }
    f = pffft_internal_plan(s, &count);
    top = pffft_setup_simd_size(s) == 8 ? 2 : 1;
    ok = count >= top + 2;
    for (k = 0; ok && k < top; ++k) {
        ok = f[k] == 4;
    }
    pffft_destroy_setup(s);
    return ok;
}

/* every complex size up to max_n whose plan allows the depth-first
   schedule, forced; returns their number. Where the build has the
   schedule (PFFFT_DEPTH_FIRST, on a backend with 4 or 8 lanes), every
   plan that allows it must take it. */
static int
test_depth_first(int backend, int nmin, int max_n) {
    int N, tested = 0, missed = 0, first_missed = 0;
    for (N = nmin; N <= max_n; N += nmin) {
        if (is_smooth(N / nmin)) {
            const int t = test_depth_first_size(backend, N, 1);
            tested += t;
            if (!t && depth_first_plan(backend, N)) {
                if (!missed) {
                    first_missed = N;
                }
                ++missed;
            }
        }
    }
    if (t_depth_first
        && ((backend & ~(PFFFT_BACKEND_V3 | PFFFT_BACKEND_NO_V3 | PFFFT_BACKEND_RI | PFFFT_BACKEND_NO_RI))
                == PFFFT_BACKEND_W8
            || pffft_simd_size() >= 4)
        && missed) {
        printf("FAIL: %d COMPLEX plans that allow the depth-first schedule did not take it, the first N=%d\n", missed,
               first_missed);
        ++num_failures;
    }
    return tested;
}

/* The 4-lane FMA transforms and the native ones with the same schedule
   (sched: PFFFT_BACKEND_BREADTH_FIRST or _DEPTH_FIRST) give different bits
   in every mode, forward and backward, unordered and ordered: each runs its
   own arithmetic. Returns 1 if compared, 0 where a setup is missing (no
   FMA transforms, or a plan that does not allow the schedule). */
static int
test_v3_modes(int N, int cplx, int sched) {
    const pffft_transform_t tt = cplx ? PFFFT_COMPLEX : PFFFT_REAL;
    const int nf = cplx ? 2 * N : N;
    PFFFT_Setup* s[2] = {
        pffft_internal_new_setup(N, tt, PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_V3 | sched),
        pffft_internal_new_setup(N, tt, PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_V3 | sched),
    };
    float *x = alloc_buf(nf), *work = alloc_buf(nf), *y[2] = {alloc_buf(nf), alloc_buf(nf)};
    int k, mode, done = 0;
    for (k = 0; k < 2; ++k) {
        if (s[k] && (sched & PFFFT_BACKEND_DEPTH_FIRST) && !pffft_internal_depth_first_levels(s[k])) {
            pffft_destroy_setup(s[k]);
            s[k] = NULL;
        }
    }
    /* (a baseline that fuses already, by flags the build does not see, has
       the same arithmetic in both: pffft_internal_baseline_fma()) */
    if (s[0] && s[1] && !pffft_internal_baseline_fma()) {
        for (k = 0; k < nf; ++k) {
            x[k] = (float)((k * 7919) % 1000) / 997.0f - 0.5f;
        }
        for (mode = 0; mode < 4; ++mode) {
            const pffft_direction_t dir = mode & 1 ? PFFFT_BACKWARD : PFFFT_FORWARD;
            for (k = 0; k < 2; ++k) {
                if (mode & 2) {
                    pffft_transform_ordered(s[k], x, y[k], work, dir);
                } else {
                    pffft_transform(s[k], x, y[k], work, dir);
                }
            }
            if (memcmp(y[0], y[1], sizeof(float) * (size_t)nf) == 0) {
                static const char* const what[4] = {
                    "4-lane FMA forward results equal the native ones",
                    "4-lane FMA backward results equal the native ones",
                    "4-lane FMA ordered forward results equal the native ones",
                    "4-lane FMA ordered backward results equal the native ones",
                };
                report_failure(what[mode], N, cplx, 0);
            }
        }
        done = 1;
    }
    pffft_destroy_setup(s[0]);
    pffft_destroy_setup(s[1]);
    pffft_aligned_free(x);
    pffft_aligned_free(work);
    pffft_aligned_free(y[0]);
    pffft_aligned_free(y[1]);
    return done;
}

/* The passes that prefetch the lines they write (PFFFT_BACKEND_PREFETCH,
   pffft_prefetch_tu.c) against those that do not: every transform mode,
   out of place and in place, with scratch on the stack (work NULL) or not,
   must give the same bits. Returns 1 if the setup runs them, else 0
   without a check, which fails where the build has them. Both with the
   general native code: the 4-lane FMA transforms do not prefetch
   (PFFFT_BACKEND_NO_V3), and the functions of the shortest lengths have a
   comparison of their own (PFFFT_BACKEND_NO_SHORT, test_short_lengths()). */
static int
test_prefetch_size(int N, int cplx) {
    const pffft_transform_t tt = cplx ? PFFFT_COMPLEX : PFFFT_REAL;
    const int bf = PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_BREADTH_FIRST | PFFFT_BACKEND_NO_V3 | PFFFT_BACKEND_NO_SHORT;
    PFFFT_Setup* off = pffft_internal_new_setup(N, tt, bf | PFFFT_BACKEND_NO_PREFETCH);
    PFFFT_Setup* on = pffft_internal_new_setup(N, tt, bf | PFFFT_BACKEND_PREFETCH);
    const int nf = cplx ? 2 * N : N;
    float *x = alloc_buf(nf), *work = alloc_buf(nf), *y = alloc_buf(nf), *z = alloc_buf(nf);
    int built = 0, k, ord, dir, inplace;
    if (!on || !off) {
        report_failure("prefetch: new_setup() returned NULL", N, cplx, 1);
        goto done;
    }
    if (pffft_internal_prefetch_passes(off) != 0) {
        report_failure("prefetch: forced off, but prefetching", N, cplx, 1);
    }
    if (pffft_internal_prefetch_passes(on) == 0) {
        /* none in this build; where it has them, the forced setup runs them */
        if (pffft_internal_has_prefetch() && pffft_simd_size() == 4) {
            report_failure("prefetch: forced on in a build with them, but not prefetching", N, cplx, 1);
        }
        goto done;
    }
    built = 1;
    if (cplx) {
        /* a depth-first setup runs other passes: no flags */
        PFFFT_Setup* df = pffft_internal_new_setup(
            N, tt, PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_DEPTH_FIRST | PFFFT_BACKEND_PREFETCH | PFFFT_BACKEND_NO_V3);
        if (df && pffft_internal_depth_first_levels(df) && pffft_internal_prefetch_passes(df) != 0) {
            report_failure("prefetch: flags on a depth-first setup", N, cplx, 1);
        }
        pffft_destroy_setup(df);
    }
    for (k = 0; k < nf; ++k) {
        x[k] = (float)urand();
    }
    for (ord = 0; ord < 2; ++ord) {
        transform_fn fn = ord ? pffft_transform_ordered : pffft_transform;
        for (dir = 0; dir < 2; ++dir) {
            const pffft_direction_t d = dir ? PFFFT_BACKWARD : PFFFT_FORWARD;
            /* the prefetching side with the caller's work buffer and (where
               that is small) with scratch on the stack; in place and not */
            const int variants = nf <= 16384 ? 4 : 2;
            for (inplace = 0; inplace < variants; ++inplace) {
                float* won = (inplace & 2) ? NULL : work;
                if (inplace & 1) {
                    memcpy(y, x, sizeof(float) * (size_t)nf);
                    memcpy(z, x, sizeof(float) * (size_t)nf);
                    fn(on, y, y, won, d);
                    fn(off, z, z, work, d);
                } else {
                    fn(on, x, y, won, d);
                    fn(off, x, z, work, d);
                }
                if (!same_bits(y, z, nf)) {
                    report_failure("prefetching passes change the bits", N, cplx, 8 * ord + 4 * dir + inplace);
                }
            }
        }
    }
done:
    pffft_aligned_free(x);
    pffft_aligned_free(work);
    pffft_aligned_free(y);
    pffft_aligned_free(z);
    pffft_destroy_setup(on);
    pffft_destroy_setup(off);
    return built;
}

/* the calls of the four line-store forms so far (0 where not counted) */
static unsigned long
lines_form_calls(void) {
    return pffft_internal_line_store_calls(PFFFT_LINES_COUNT_RADF4)
           + pffft_internal_line_store_calls(PFFFT_LINES_COUNT_RADB4)
           + pffft_internal_line_store_calls(PFFFT_LINES_COUNT_PASSF4)
           + pffft_internal_line_store_calls(PFFFT_LINES_COUNT_FINALIZE);
}

/* The passes that store whole lines (PFFFT_BACKEND_LINES, pffft_lines_tu.c)
   against the others, on setups of the schedule 'sched' (backend
   modifiers; with split_two, split twice where the plan allows): every
   transform mode, out of place and in place, with scratch given or on the
   stack (work NULL), must give the same bits. Where the build has them, a
   setup forced to them must have them and run them for buffers that start
   on 64-byte lines, with a 64-byte-aligned scratch buffer, and must not
   run them when the output or the work buffer is 16, 32 or 48 bytes off
   (offsets: every combination of output and work offset; an input off the
   lines does not matter). Where the library counts, the line-store forms
   must have run in some mode exactly where pffft_internal_lines_eligible()
   says the setup's plan and schedule have one, the condition of the
   default setups. Without them only the forced modifiers are checked,
   and nothing is allocated. Returns 1 if compared (in builds with them). */
static int
test_lines_size(int N, int cplx, int sched, int split_two, int offsets) {
    const pffft_transform_t tt = cplx ? PFFFT_COMPLEX : PFFFT_REAL;
    const int has = pffft_internal_has_line_stores();
    PFFFT_Setup *on, *off;
    const int nf = cplx ? 2 * N : N, pad = 16; /* 64 bytes */
    float *xb = NULL, *wb = NULL, *yb = NULL, *z = NULL, *zw = NULL;
    int k, ord, dir, inplace, nullwork, oo, ow, oi, tested = 0;
    unsigned long forms;
    if (split_two) {
        on = pffft_internal_new_setup_split(N, tt, PFFFT_BACKEND_NATIVE | sched | PFFFT_BACKEND_LINES, 0);
        off = pffft_internal_new_setup_split(
            N, tt, PFFFT_BACKEND_NATIVE | sched | PFFFT_BACKEND_NO_LINES | PFFFT_BACKEND_NO_SHORT, 0);
    } else {
        on = pffft_internal_new_setup(N, tt, PFFFT_BACKEND_NATIVE | sched | PFFFT_BACKEND_LINES);
        off = pffft_internal_new_setup(N, tt,
                                       PFFFT_BACKEND_NATIVE | sched | PFFFT_BACKEND_NO_LINES | PFFFT_BACKEND_NO_SHORT);
    }
    if (!on || !off) {
        /* the callers give valid sizes of the native backend */
        report_failure("lines: new_setup() returned NULL", N, cplx, sched);
        goto done;
    }
    if (pffft_internal_line_stores(off) || pffft_internal_line_stores(on) != has) {
        report_failure("lines: the setup does not have what was forced", N, cplx, sched);
        goto done;
    }
    if (pffft_internal_depth_first_levels(on) != pffft_internal_depth_first_levels(off)
        || pffft_internal_split_levels(on) != pffft_internal_split_levels(off)) {
        report_failure("lines: the schedules differ", N, cplx, sched);
        goto done;
    }
    if (!has) {
        goto done; /* the same passes on both sides */
    }
    xb = alloc_buf(nf + pad);
    wb = alloc_buf(nf + pad);
    yb = alloc_buf(nf + pad);
    z = alloc_buf(nf);
    zw = alloc_buf(nf);
    tested = 1;
    for (k = 0; k < nf + pad; ++k) {
        xb[k] = (float)urand();
    }
    forms = lines_form_calls();
    for (ord = 0; ord < 2; ++ord) {
        transform_fn fn = ord ? pffft_transform_ordered : pffft_transform;
        for (dir = 0; dir < 2; ++dir) {
            const pffft_direction_t d = dir ? PFFFT_BACKWARD : PFFFT_FORWARD;
            for (inplace = 0; inplace < 2; ++inplace) {
                for (nullwork = 0; nullwork < (nf <= 16384 ? 2 : 1); ++nullwork) {
                    for (oo = 0; oo < (offsets ? 4 : 1); ++oo) {
                        for (ow = 0; ow < (offsets && !nullwork ? 4 : 1); ++ow) {
                            for (oi = 0; oi < (offsets && !inplace && !oo && !ow ? 2 : 1); ++oi) {
                                /* offsets in floats: 4 per 16 bytes */
                                float *x = xb + (ptrdiff_t)(4 * oi), *y = yb + (ptrdiff_t)(4 * oo),
                                      *w = nullwork ? NULL : wb + (ptrdiff_t)(4 * ow);
                                const int aligned = !oo && !ow;
                                const unsigned long before = pffft_internal_line_store_calls(PFFFT_LINES_COUNT_CALLS);
                                if (inplace) {
                                    memcpy(y, x, sizeof(float) * (size_t)nf);
                                    memcpy(z, x, sizeof(float) * (size_t)nf);
                                    fn(on, y, y, w, d);
                                    fn(off, z, z, zw, d);
                                } else {
                                    fn(on, x, y, w, d);
                                    fn(off, x, z, zw, d);
                                }
                                if (!same_bits(y, z, nf)) {
                                    report_failure("lines: the line-store passes change the bits", N, cplx,
                                                   1000 * sched + 100 * oo + 10 * ow + 8 * nullwork + 4 * ord + 2 * dir
                                                       + inplace);
                                }
                                if (pffft_internal_line_store_hooks()
                                    && pffft_internal_line_store_calls(PFFFT_LINES_COUNT_CALLS)
                                           != before + (unsigned long)aligned) {
                                    report_failure("lines: taken where they must not be, or not where they must", N,
                                                   cplx, 100 * oo + 10 * ow + nullwork);
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    if (pffft_internal_line_store_calls(PFFFT_LINES_COUNT_MISALIGNED) != 0) {
        report_failure("lines: a scratch buffer off the lines", N, cplx, 1);
    }
    if (pffft_internal_line_store_hooks()
        && (lines_form_calls() != forms) != (pffft_internal_lines_eligible(on) == 1)) {
        printf("  (depth-first levels %d, split levels %d, eligible %d)\n", pffft_internal_depth_first_levels(on),
               pffft_internal_split_levels(on), pffft_internal_lines_eligible(on));
        report_failure("lines: the line-store forms ran where the setup is not eligible, or not where it is", N, cplx,
                       sched + split_two);
    }
done:
    pffft_aligned_free(xb);
    pffft_aligned_free(wb);
    pffft_aligned_free(yb);
    pffft_aligned_free(z);
    pffft_aligned_free(zw);
    pffft_destroy_setup(on);
    pffft_destroy_setup(off);
    return tested;
}

/* the split levels the plan of N on 'backend' (PFFFT_BACKEND_NATIVE or
   _W8) allows where the build has the split: 1 for more than two passes,
   2 for more than three and 'levels' 2, on real transforms with 4 or 8
   lanes and complex ones with 4 (with 'levels' 2, the automatic rule, not
   those that the depth-first schedule takes at another size); else 0 */
static int
split_plan(int backend, int N, int cplx, int levels) {
    PFFFT_Setup* s = pffft_internal_new_setup(N, cplx ? PFFFT_COMPLEX : PFFFT_REAL,
                                              backend | PFFFT_BACKEND_NO_SPLIT | PFFFT_BACKEND_DEPTH_FIRST);
    int count = 0, lanes, ok;
    if (!s) {
        return 0;
    }
    (void)pffft_internal_plan(s, &count);
    lanes = pffft_setup_simd_size(s);
    ok = t_split && count > 2 && (lanes == 4 || (lanes == 8 && !cplx));
    if (ok && levels > 1) {
        const int most = count > 3 ? 2 : 1;
        ok = pffft_internal_depth_first_levels(s) ? 0 : most;
    }
    pffft_destroy_setup(s);
    return ok;
}

/* The split schedule of the transform of N on 'backend' (PFFFT_BACKEND_NATIVE
   or _W8, with 'extra' flags), one level (forced, PFFFT_BACKEND_SPLIT with
   PFFFT_BACKEND_BREADTH_FIRST) or,
   with 'levels' 2, as deep as the plan allows (the automatic rule with the
   split limit 0): the setup must have the split levels the plan allows,
   and in every mode (forward and backward, ordered or not, out of place
   and in place, with work supplied and NULL) give the bits of a
   breadth-first setup with the same flags, leaving an input that is not
   the output as it was; with the prefetching passes forced, where the
   build has them, the split setup must run them. Then the checks of
   test_size() under it. Returns 1 if the setup is split, else 0. */
static int
test_split_size(int backend, int N, int cplx, int extra, int levels) {
    const pffft_transform_t tt = cplx ? PFFFT_COMPLEX : PFFFT_REAL;
    /* forced: without the depth-first schedule, which a build may make the
       default at any size */
    const int flags = backend | (levels > 1 ? 0 : PFFFT_BACKEND_SPLIT | PFFFT_BACKEND_BREADTH_FIRST) | extra;
    const int nf = cplx ? 2 * N : N;
    const int want = split_plan(backend, N, cplx, levels);
    PFFFT_Setup* sp =
        levels > 1 ? pffft_internal_new_setup_split(N, tt, flags, 0) : pffft_internal_new_setup(N, tt, flags);
    PFFFT_Setup* bf = pffft_internal_new_setup(
        N, tt, backend | PFFFT_BACKEND_BREADTH_FIRST | PFFFT_BACKEND_NO_SPLIT | PFFFT_BACKEND_NO_SHORT | extra);
    float *x, *x0, *y, *z, *work;
    int k, mode, ok;
    if (!sp || !bf) {
        report_failure("split: new_setup() returned NULL", N, cplx, 1);
        pffft_destroy_setup(sp);
        pffft_destroy_setup(bf);
        return 0;
    }
    ok = pffft_internal_split_levels(sp) == want;
    if (!ok || pffft_internal_split_levels(bf) || pffft_internal_depth_first_levels(bf)
        || pffft_setup_simd_size(sp) != pffft_setup_simd_size(bf)) {
        report_failure(ok ? "split: the reference setup is not breadth first" : "split: split levels", N, cplx,
                       pffft_internal_split_levels(sp));
    }
    if ((extra & PFFFT_BACKEND_PREFETCH)
        && (pffft_internal_prefetch_passes(bf) != pffft_internal_prefetch_passes(sp)
            || pffft_internal_prefetch_passes(bf)
                   != (pffft_internal_has_prefetch() && pffft_setup_simd_size(bf) == 4))) {
        report_failure("split: forced prefetching passes not run", N, cplx, 1);
    }
    if (!want || !ok) {
        pffft_destroy_setup(sp);
        pffft_destroy_setup(bf);
        return 0;
    }
    x = alloc_buf(nf);
    x0 = alloc_buf(nf);
    y = alloc_buf(nf);
    z = alloc_buf(nf);
    work = alloc_buf(nf);
    for (k = 0; k < nf; ++k) {
        x0[k] = (float)urand();
    }
    for (mode = 0; mode < 8; ++mode) {
        const transform_fn fn = (mode & 2) ? pffft_transform_ordered : pffft_transform;
        const pffft_direction_t d = (mode & 1) ? PFFFT_BACKWARD : PFFFT_FORWARD;
        const int inplace = mode & 4;
        int null_work;
        fn(bf, x0, z, work, d);
        for (null_work = 0; null_work < 1 + (nf <= 16384); ++null_work) {
            memcpy(x, x0, sizeof(float) * (size_t)nf);
            if (inplace) {
                fn(sp, x, x, null_work ? NULL : work, d);
                memcpy(y, x, sizeof(float) * (size_t)nf);
            } else {
                fn(sp, x, y, null_work ? NULL : work, d);
                if (!same_bits(x, x0, nf)) {
                    report_failure("split: out-of-place transform modified its input", N, cplx, mode);
                }
            }
            if (!same_bits(y, z, nf)) {
                report_failure("split: results differ from breadth first", N, cplx, 2 * mode + null_work);
            }
        }
    }
    pffft_aligned_free(x);
    pffft_aligned_free(x0);
    pffft_aligned_free(y);
    pffft_aligned_free(z);
    pffft_aligned_free(work);
    pffft_destroy_setup(sp);
    pffft_destroy_setup(bf);
    g_backend = flags;
    g_split_limit = levels > 1;
    test_size(N, cplx);
    g_backend = PFFFT_BACKEND_AUTO;
    g_split_limit = 0;
    return 1;
}

/* every size up to max_n on 'backend' whose plan allows the split, forced
   one level or (levels 2) as deep as the plan allows (with 'extra'
   flags); returns their number */
static int
test_split(int backend, int real_min, int complex_min, int max_n, int extra, int levels) {
    int cplx, N, tested = 0;
    for (cplx = 0; cplx < 2; ++cplx) {
        const int nmin = cplx ? complex_min : real_min;
        for (N = nmin; N <= max_n; N += nmin) {
            if (is_smooth(N / nmin)) {
                tested += test_split_size(backend, N, cplx, extra, levels);
            }
        }
    }
    return tested;
}

/* the split levels and whether the setup of N with these flags is depth
   first, with the default limits (given 0) or the split limit max_bytes */
static void
check_split_rule(const char* what, int N, int cplx, int backend, int given, unsigned long long max_bytes, int split,
                 int df) {
    const pffft_transform_t tt = cplx ? PFFFT_COMPLEX : PFFFT_REAL;
    PFFFT_Setup* s =
        given ? pffft_internal_new_setup_split(N, tt, backend, max_bytes) : pffft_internal_new_setup(N, tt, backend);
    const int got_split = s ? pffft_internal_split_levels(s) : -1;
    const int got_df = s ? pffft_internal_depth_first_levels(s) > 0 : -1;
    if (got_split != split || got_df != df) {
        printf("FAIL: split rule: %s, %s N=%d: split %d depth first %d, expected %d %d\n", what,
               cplx ? "COMPLEX" : "REAL", N, got_split, got_df, split, df);
        ++num_failures;
    }
    pffft_destroy_setup(s);
}

/* the smallest real split limit of any CPU kind, the Arm class included,
   as the library has them (all ones: that kind never splits); ~0 when
   none splits */
static unsigned long long
t_split_min_real(void) {
    unsigned long long min = ~0ull;
    int i;
    for (i = 0; i < PFFFT_PASS_LIMIT_SPLIT_MAX_BYTES_COMPLEX - PFFFT_PASS_LIMIT_SPLIT_MAX_BYTES_REAL; ++i) {
        const unsigned long long v = pffft_internal_pass_limit(PFFFT_PASS_LIMIT_SPLIT_MAX_BYTES_REAL + i);
        min = v < min ? v : min;
    }
    return min;
}

/* The rules that choose the split (pffft_internal.h): the flags in their
   order, the limit of pffft_internal_new_setup_split() with equality
   unsplit (also for the second level: a block of a quarter of the array),
   plans of two passes, and depth-first plans, which the
   automatic rule leaves to that schedule even below its threshold. The
   sizes: real 4096 (4 lanes: 4, 4, 4, 4, 4), complex 576 (3, 3, 4, 4) and
   1024 (4, 4, 4, 4: depth first where the build has it), real and
   complex 64 (4, 4); with 8 lanes real 2048 and complex 1024. */
static void
test_split_rules(void) {
    const int four = pffft_simd_size() == 4, s4 = t_split && four, df4 = t_depth_first && four;
    const int nat = PFFFT_BACKEND_NATIVE;
    PFFFT_Setup* probe = pffft_internal_new_setup(128, PFFFT_REAL, PFFFT_BACKEND_W8);
    check_split_rule("limit 0", 4096, 0, nat, 1, 0, 2 * s4, 0);
    check_split_rule("limit = array", 4096, 0, nat, 1, 4ull * 4096, 0, 0);
    check_split_rule("limit = array - 1", 4096, 0, nat, 1, 4 * 4096 - 1, s4, 0);
    check_split_rule("limit = block", 4096, 0, nat, 1, 4096, s4, 0);
    check_split_rule("limit = block - 1", 4096, 0, nat, 1, 4096 - 1, 2 * s4, 0);
    check_split_rule("no limit", 4096, 0, nat, 1, ~0ull, 0, 0);
    if (t_split_min_real() >= 4ull * 4096) { /* (a build may set lower limits) */
        check_split_rule("default limits", 4096, 0, nat, 0, 0, 0, 0);
    }
    check_split_rule("NO_SPLIT, limit 0", 4096, 0, nat | PFFFT_BACKEND_NO_SPLIT, 1, 0, 0, 0);
    check_split_rule("BREADTH_FIRST, limit 0", 4096, 0, nat | PFFFT_BACKEND_BREADTH_FIRST, 1, 0, 0, 0);
    check_split_rule("SPLIT", 4096, 0, nat | PFFFT_BACKEND_SPLIT, 0, 0, s4, 0);
    check_split_rule("SPLIT, NO_SPLIT, no limit", 4096, 0, nat | PFFFT_BACKEND_SPLIT | PFFFT_BACKEND_NO_SPLIT, 1, ~0ull,
                     s4, 0);
    check_split_rule("SPLIT, BREADTH_FIRST", 4096, 0, nat | PFFFT_BACKEND_SPLIT | PFFFT_BACKEND_BREADTH_FIRST, 0, 0, s4,
                     0);
    check_split_rule("SPLIT, two passes", 64, 0, nat | PFFFT_BACKEND_SPLIT, 0, 0, 0, 0);
    check_split_rule("SPLIT, two passes", 64, 1, nat | PFFFT_BACKEND_SPLIT, 0, 0, 0, 0);
    /* complex plans that do not start with radix 4 */
    check_split_rule("limit 0", 576, 1, nat, 1, 0, 2 * s4, 0);
    check_split_rule("limit = array", 576, 1, nat, 1, 8ull * 576, 0, 0);
    check_split_rule("DEPTH_FIRST, limit 0", 576, 1, nat | PFFFT_BACKEND_DEPTH_FIRST, 1, 0, 2 * s4, 0);
    check_split_rule("DEPTH_FIRST, SPLIT", 576, 1, nat | PFFFT_BACKEND_DEPTH_FIRST | PFFFT_BACKEND_SPLIT, 0, 0, s4, 0);
    /* radix-4-led ones: depth first wins where the build has it */
    {
        /* depth first by its size, where a build puts the threshold that low */
        PFFFT_Setup* d = pffft_internal_new_setup(1024, PFFFT_COMPLEX, nat);
        const int by_size = d && pffft_internal_depth_first_levels(d) > 0;
        pffft_destroy_setup(d);
        check_split_rule("limit 0", 1024, 1, nat, 1, 0, 2 * (s4 && !df4), by_size);
        /* a forced split comes before the depth-first choice by size */
        check_split_rule("SPLIT", 1024, 1, nat | PFFFT_BACKEND_SPLIT, 0, 0, s4, 0);
    }
    {
        /* the same where the default threshold of every CPU makes the
           size depth first: 2^21 points, 16 MiB */
        PFFFT_Setup* d = pffft_internal_new_setup(1 << 21, PFFFT_COMPLEX, nat);
        const int by_size = d && pffft_internal_depth_first_levels(d) > 0;
        pffft_destroy_setup(d);
        if (by_size) {
            check_split_rule("SPLIT where the size is depth first", 1 << 21, 1, nat | PFFFT_BACKEND_SPLIT, 0, 0, s4, 0);
            check_split_rule("DEPTH_FIRST, SPLIT where the size is depth first", 1 << 21, 1,
                             nat | PFFFT_BACKEND_DEPTH_FIRST | PFFFT_BACKEND_SPLIT, 0, 0, 0, 1);
        }
    }
    check_split_rule("DEPTH_FIRST, SPLIT", 1024, 1, nat | PFFFT_BACKEND_DEPTH_FIRST | PFFFT_BACKEND_SPLIT, 0, 0,
                     s4 && !df4, df4);
    check_split_rule("DEPTH_FIRST, limit 0", 1024, 1, nat | PFFFT_BACKEND_DEPTH_FIRST, 1, 0, 2 * (s4 && !df4), df4);
    check_split_rule("SPLIT, BREADTH_FIRST", 1024, 1, nat | PFFFT_BACKEND_SPLIT | PFFFT_BACKEND_BREADTH_FIRST, 0, 0, s4,
                     0);
    if (probe) {
        const int w8 = PFFFT_BACKEND_W8;
        pffft_destroy_setup(probe);
        check_split_rule("8 lanes, limit 0", 2048, 0, w8, 1, 0, 2 * t_split, 0);
        check_split_rule("8 lanes, limit = block", 2048, 0, w8, 1, 2048, t_split, 0);
        check_split_rule("8 lanes, limit = array", 2048, 0, w8, 1, 4ull * 2048, 0, 0);
        check_split_rule("8 lanes, SPLIT", 2048, 0, w8 | PFFFT_BACKEND_SPLIT, 0, 0, t_split, 0);
        check_split_rule("8 lanes, NO_SPLIT, limit 0", 2048, 0, w8 | PFFFT_BACKEND_NO_SPLIT, 1, 0, 0, 0);
        check_split_rule("8 lanes, complex SPLIT", 1024, 1, w8 | PFFFT_BACKEND_SPLIT | PFFFT_BACKEND_BREADTH_FIRST, 0,
                         0, 0, 0);
    }
}

static int
test_reference(void) {
    /* the reference must agree with the defining O(N^2) sum */
    const double worst = reference_self_check(&rng_state);
    printf("reference DFT self-check: max rel err %.3g (long double epsilon %.3g)\n", worst, (double)LDBL_EPSILON);
    return worst <= 64 * LDBL_EPSILON * log2(200.0);
}

/* the result of the run */
static int
finish(void) {
    if (num_failures) {
        printf("%d FAILURES\n", num_failures);
        return 1;
    }
    printf("all checks passed\n");
    return 0;
}

/* the split depth of the native setup of N with the given modifiers
   (two levels: pffft_internal_new_setup_split() with a limit of 0), or -1
   without a setup */
static int
lines_split_depth(int N, int cplx, int backend, int two) {
    const pffft_transform_t tt = cplx ? PFFFT_COMPLEX : PFFFT_REAL;
    PFFFT_Setup* s = two ? pffft_internal_new_setup_split(N, tt, PFFFT_BACKEND_NATIVE | backend, 0)
                         : pffft_internal_new_setup(N, tt, PFFFT_BACKEND_NATIVE | backend);
    int depth = -1;
    if (s) {
        depth = pffft_internal_split_levels(s);
        pffft_destroy_setup(s);
    }
    return depth;
}

/* the smallest complex size of the library whose ordered finalize the
   line-store transforms store two blocks at a time: an array of at least
   PFFFT_LINES_FINALIZE_MIN_BYTES and an even number of 4x4 blocks (N a
   multiple of 32); 0 if there is none, as for a threshold above the
   largest array. The threshold is the library's, as it was built. */
static int
lines_finalize_size(void) {
    const unsigned long long min_bytes = pffft_internal_lines_finalize_min_bytes();
    unsigned long long n;
    if (min_bytes > 8ull * PFFFT_MAX_N) {
        return 0;
    }
    /* 8 bytes a point, rounded up to a multiple of 32 points */
    for (n = (min_bytes + 255) / 256 * 32; n <= PFFFT_MAX_N; n += 32) {
        if (n >= 32 && pffft_is_valid_size((int)n, PFFFT_COMPLEX)) {
            return (int)n;
        }
    }
    return 0;
}

/* 1 in test_pffft_accuracy_v3ri (T_V3_RI_ONLY), which runs only the checks
   of the [re | im] kernels, on the instrumented copy that counts them */
#ifdef T_V3_RI_ONLY
static const int t_v3_ri_only = 1;
#else
static const int t_v3_ri_only = 0;
#endif

/* tests/private_definitions gives the library PFFFT_V3_RI_MIN_BYTES among
   its private definitions: there (only), the library must report the
   value this test reads, which shows that the definitions reached both.
   Everywhere else the tests take the threshold from the library
   (pffft_internal_v3_ri_min_bytes()), whatever definitions reached it. */
#ifdef T_EXPECT_PARENT_PRIVATE_DEFINITION
#define SIMD_SZ 4
static const unsigned long long t_parent_ri_min_bytes = (unsigned long long)(PFFFT_V3_RI_MIN_BYTES);
#undef SIMD_SZ
#endif

/* the schedules of the [re | im] checks */
enum { RI_BF, RI_DF, RI_SPLIT1, RI_SPLIT0, RI_DEFAULT, RI_SCHEDULES };

static const char* const ri_schedule_names[RI_SCHEDULES] = {
    "breadth first", "depth first", "split one level", "split limit 0", "default",
};

static PFFFT_Setup*
ri_setup(int N, int schedule, int arith) {
    const int b = PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_V3 | arith;
    switch (schedule) {
        case RI_BF: return pffft_internal_new_setup(N, PFFFT_COMPLEX, b | PFFFT_BACKEND_BREADTH_FIRST);
        case RI_DF: return pffft_internal_new_setup(N, PFFFT_COMPLEX, b | PFFFT_BACKEND_DEPTH_FIRST);
        case RI_SPLIT1:
            return pffft_internal_new_setup(N, PFFFT_COMPLEX, b | PFFFT_BACKEND_SPLIT | PFFFT_BACKEND_BREADTH_FIRST);
        case RI_SPLIT0: return pffft_internal_new_setup_split(N, PFFFT_COMPLEX, b, 0);
        default: return pffft_internal_new_setup(N, PFFFT_COMPLEX, b);
    }
}

/* the kernel calls of one transform of s, a complex setup of N, worked out
   here from its plan and schedule, apart from the library's
   pffft_internal_v3_ri_kernels(): its last pass runs once per local
   sub-transform (the whole transform, each split block, each depth-first
   leaf: 4^levels of them) and takes a kernel where s has PFFFT_SETUP_RI,
   the radix has one (4; 8 and 6 with the terminal merge) and the local
   array has more than the library's PFFFT_V3_RI_MIN_BYTES (32 bytes per
   element). A forward plan of one radix-4 pass deinterleaves in that pass
   and takes none. *ip: the radix of the last pass; *nf: the passes. */
static int
ri_expected(const PFFFT_Setup* s, int N, int forward, int* ip, int* nf) {
    int count, k, blocks = 1;
    const int* plan = pffft_internal_plan(s, &count);
    const int levels = pffft_internal_split_levels(s), df = pffft_internal_depth_first_levels(s);
    unsigned long long nlocal;
    *ip = count > 0 ? plan[count - 1] : 0;
    *nf = count;
    if (df > 0) {
        blocks = 1 << (2 * df);
    } else {
        for (k = 0; k < levels; ++k) {
            blocks *= plan[k];
        }
    }
    nlocal = (unsigned long long)(N / 4 / blocks);
    if (!pffft_internal_v3_ri(s) || !(*ip == 4 || (t_terminal_radix8 && (*ip == 8 || *ip == 6)))
        || !(nlocal * 32u > pffft_internal_v3_ri_min_bytes()) || (forward && count == 1 && *ip == 4)) {
        return 0;
    }
    return blocks;
}

/* the counter of radix ip's kernel of a form: 0 forward, 1 backward, 2
   backward interleaving (the order of pffft_internal.h); -1 for a radix
   without one */
static int
ri_counter(int ip, int form) {
    switch (ip) {
        case 4: return PFFFT_V3_RI_COUNT_F4 + form;
        case 6: return PFFFT_V3_RI_COUNT_F6 + form;
        case 8: return PFFFT_V3_RI_COUNT_F8 + form;
        default: return -1;
    }
}

static unsigned long
ri_calls(int counter) {
    return counter < 0 ? 0 : pffft_internal_v3_ri_calls(counter);
}

static void
ri_snapshot(unsigned long* c) {
    int k;
    for (k = 0; k < PFFFT_V3_RI_COUNTERS; ++k) {
        c[k] = pffft_internal_v3_ri_calls(k);
    }
}

/* The form a backward transform's last pass takes: interleaving (2), the
   _ol kernel storing into the output, or plain (1) followed by an
   interleaving sweep. Split and depth-first setups end in their blocks'
   and leaves' plain passes. Breadth-first ones interleave, as the drivers
   choose their buffers so that the last pass does not read the output:
   but an ordered transform in place with an even number of passes reads
   it there unless its first pass runs in place
   (PFFFT_INPLACE_FIRST_PASS). */
static int
ri_backward_form(const PFFFT_Setup* s, int nf, int ordered, int inplace) {
    if (pffft_internal_split_levels(s) || pffft_internal_depth_first_levels(s) > 0) {
        return 1;
    }
    return ordered && inplace && nf % 2 == 0 && !t_inplace_first_pass ? 1 : 2;
}

/* complex N on 'schedule' with the kernels forced (PFFFT_BACKEND_RI) and
   without (PFFFT_BACKEND_NO_RI): both the same schedule and the 4-lane FMA
   transforms; in every mode (forward and backward, ordered and not, out
   of place and in place, work given and NULL within the stack bound of
   test_split_size()) the same bits; the library's report of the kernel
   calls (pffft_internal_v3_ri_kernels()) is ri_expected()'s, and, where
   the library counts, those calls ran in the form ri_backward_form()
   gives, each counter on its own, with RI and none without. Returns the
   kernel calls per forward transform, or -1 where the schedule does not
   apply to N's plan. */
static int
test_v3_ri_size(int N, int schedule) {
    const int nf = 2 * N, hooks = pffft_internal_v3_ri_hooks();
    PFFFT_Setup* a = ri_setup(N, schedule, PFFFT_BACKEND_RI);
    PFFFT_Setup* b = ri_setup(N, schedule, PFFFT_BACKEND_NO_RI);
    float *x, *x0, *y, *z, *work;
    int k, mode, ip, passes, per_forward = -1;
    if (!a || !b) {
        report_failure("[re | im]: setup returned NULL", N, 1, schedule);
        goto done;
    }
    if (!pffft_internal_v3_ri(a) || pffft_internal_v3_ri(b) || !pffft_internal_v3_passes(a)
        || !pffft_internal_v3_passes(b) || pffft_internal_split_levels(a) != pffft_internal_split_levels(b)
        || pffft_internal_depth_first_levels(a) != pffft_internal_depth_first_levels(b)) {
        report_failure("[re | im]: the setups differ in more than the kernels", N, 1, schedule);
        goto done;
    }
    if ((schedule == RI_DF && pffft_internal_depth_first_levels(a) <= 0)
        || ((schedule == RI_SPLIT1 || schedule == RI_SPLIT0) && pffft_internal_split_levels(a) == 0)) {
        goto done; /* the plan does not take the schedule */
    }
    per_forward = ri_expected(a, N, 1, &ip, &passes);
    for (k = 0; k < 2; ++k) {
        const pffft_direction_t d = k ? PFFFT_BACKWARD : PFFFT_FORWARD;
        if (pffft_internal_v3_ri_kernels(a, d) != ri_expected(a, N, !k, &ip, &passes)
            || pffft_internal_v3_ri_kernels(b, d) != 0) {
            printf("FAIL: [re | im] %s N=%d %s: the library reports %d kernel calls (%d without), expected %d\n",
                   ri_schedule_names[schedule], N, k ? "backward" : "forward", pffft_internal_v3_ri_kernels(a, d),
                   pffft_internal_v3_ri_kernels(b, d), ri_expected(a, N, !k, &ip, &passes));
            ++num_failures;
        }
    }
    x = alloc_buf(nf);
    x0 = alloc_buf(nf);
    y = alloc_buf(nf);
    z = alloc_buf(nf);
    work = alloc_buf(nf);
    for (k = 0; k < nf; ++k) {
        x0[k] = (float)urand();
    }
    for (mode = 0; mode < 8; ++mode) {
        const transform_fn fn = (mode & 2) ? pffft_transform_ordered : pffft_transform;
        const pffft_direction_t d = (mode & 1) ? PFFFT_BACKWARD : PFFFT_FORWARD;
        const int inplace = mode & 4, forward = d == PFFFT_FORWARD;
        const int want = ri_expected(a, N, forward, &ip, &passes);
        const int form = forward ? 0 : ri_backward_form(a, passes, (mode & 2) != 0, inplace);
        int null_work;
        for (null_work = 0; null_work < 1 + (nf <= 16384); ++null_work) {
            float* w = null_work ? NULL : work;
            unsigned long before[PFFFT_V3_RI_COUNTERS], after[PFFFT_V3_RI_COUNTERS];
            memcpy(x, x0, sizeof(float) * (size_t)nf);
            ri_snapshot(before);
            if (inplace) {
                fn(b, x, x, w, d);
                memcpy(z, x, sizeof(float) * (size_t)nf);
            } else {
                fn(b, x, z, w, d);
            }
            ri_snapshot(after);
            if (hooks && memcmp(before, after, sizeof before) != 0) {
                report_failure("[re | im]: kernels ran without PFFFT_BACKEND_RI", N, 1, mode);
            }
            memcpy(x, x0, sizeof(float) * (size_t)nf);
            ri_snapshot(before);
            if (inplace) {
                fn(a, x, x, w, d);
                memcpy(y, x, sizeof(float) * (size_t)nf);
            } else {
                fn(a, x, y, w, d);
            }
            ri_snapshot(after);
            for (k = 0; hooks && k < PFFFT_V3_RI_COUNTERS; ++k) {
                const unsigned long expect = k == ri_counter(ip, form) ? (unsigned long)want : 0;
                if (after[k] - before[k] != expect) {
                    printf("FAIL: [re | im] %s N=%d mode %d: counter %d ran %lu times, expected %lu\n",
                           ri_schedule_names[schedule], N, mode, k, after[k] - before[k], expect);
                    ++num_failures;
                }
            }
            if (!same_bits(y, z, nf)) {
                report_failure("[re | im]: results differ from the 4-lane loops", N, 1, 2 * mode + null_work);
            }
        }
    }
    pffft_aligned_free(x);
    pffft_aligned_free(x0);
    pffft_aligned_free(y);
    pffft_aligned_free(z);
    pffft_aligned_free(work);
done:
    pffft_destroy_setup(a);
    pffft_destroy_setup(b);
    return per_forward;
}

/* the rounding modes of the [re | im] checks that the platform has */
static const int ri_roundings[] = {
    FE_TONEAREST,
#ifdef FE_UPWARD
    FE_UPWARD,
#endif
#ifdef FE_DOWNWARD
    FE_DOWNWARD,
#endif
#ifdef FE_TOWARDZERO
    FE_TOWARDZERO,
#endif
};

/* the bits of a float, with every NaN one value: the kernels promise the
   stored results of the 4-lane loops except the sign and payload of a
   NaN */
static unsigned
canonical_bits(float v) {
    unsigned u;
    memcpy(&u, &v, sizeof u);
    return v != v ? 0x7fc00000u : u;
}

/* 1 in test_direct_short and test_direct_short_gnu (T_SHORT_ONLY), which run
   only the checks of the functions of the shortest lengths, on a library built
   from the source files alone (tests/direct_source) */
#ifdef T_SHORT_ONLY
static const int t_short_only = 1;
#else
static const int t_short_only = 0;
#endif

/* PFFFT_TEST_REQUIRE_SHORT=present: the build must have those functions (1);
   PFFFT_TEST_REQUIRE_SHORT=1: and they the bits of the general code (2).
   Without that other bits are only counted: a compiler that contracts across
   expressions rounds inlined code otherwise (T_SHORT_OTHER_BITS: always, in
   test_direct_short_gnu). */
static int
short_required(void) {
    const char* require = getenv("PFFFT_TEST_REQUIRE_SHORT");
#ifdef T_SHORT_OTHER_BITS
    const int equal_bits = 1;
#else
    const int equal_bits = 2;
#endif
    if (!require) {
        return 0;
    }
    return strcmp(require, "1") == 0 ? equal_bits : strcmp(require, "present") == 0;
}

/* whether the build can have them: with SSE or NEON, not four scalar lanes,
   and the plans of the terminal radix-8 passes */
static int
short_possible(void) {
    return pffft_simd_size() == 4 && strstr(pffft_simd_arch(), "Scalar") == NULL && t_terminal_radix8;
}

/* whether s runs the native code breadth first without prefetching or line
   stores: only such setups can have a function of their own */
static int
plain_native(const PFFFT_Setup* s) {
    return pffft_setup_simd_size(s) == pffft_simd_size() && !pffft_internal_v3_passes(s)
           && !pffft_internal_split_levels(s) && !pffft_internal_depth_first_levels(s)
           && !pffft_internal_prefetch_passes(s) && !pffft_internal_line_stores(s);
}

/* whether two setups have the same lanes, arithmetic and schedule */
static int
same_choice(const PFFFT_Setup* a, const PFFFT_Setup* b) {
    return pffft_setup_simd_size(a) == pffft_setup_simd_size(b)
           && pffft_internal_v3_passes(a) == pffft_internal_v3_passes(b)
           && pffft_internal_v3_ri(a) == pffft_internal_v3_ri(b)
           && pffft_internal_split_levels(a) == pffft_internal_split_levels(b)
           && pffft_internal_depth_first_levels(a) == pffft_internal_depth_first_levels(b)
           && pffft_internal_prefetch_passes(a) == pffft_internal_prefetch_passes(b)
           && pffft_internal_line_stores(a) == pffft_internal_line_stores(b);
}

/* element k of the inputs of test_short_lengths(): 0 random, 1 zeros of both
   signs, 2 negative zeros, 3 random with infinities */
static float
short_input(int input, int mode, int k) {
    if (input == 1) {
        return k % 3 ? 0.0f : -0.0f;
    }
    if (input == 2) {
        return -0.0f;
    }
    if (input == 3 && (k * 7 + mode) % 11 < 2) {
        return k % 2 ? INFINITY : -INFINITY;
    }
    return (float)urand();
}

/* The functions that the shortest 4-lane transforms have of their own
   (PFFFT_SHORT): every plain native setup to 512 points has one exactly if
   its length is in this list and the build has them, and none with
   PFFFT_BACKEND_NO_SHORT; whatever schedule is asked for, from each of the
   constructors, and also where pffft_new_setup() makes such a setup. Both
   setups give the same bits (short_required()) in
   all eight modes, with a work buffer and without, on random data, zeros of
   both signs, and data with infinities (whose results may differ in the
   sign and payload of a NaN); and both go through test_size(), which compares
   them with the exact transform. */
static void
test_short_lengths(void) {
    static const int lengths[][2] = {{16, 1}, {32, 1}, {48, 1}, {64, 1}, {32, 0}, {64, 0}, {96, 0}, {128, 0}, {256, 0}};
    const int backend = PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_V3 | PFFFT_BACKEND_NO_PREFETCH | PFFFT_BACKEND_NO_LINES
                        | PFFFT_BACKEND_BREADTH_FIRST;
    /* the automatic choice (8 lanes, the FMA copy, prefetching or line
       stores on some CPUs), and native setups with each schedule asked for */
    static const int others[] = {
        PFFFT_BACKEND_AUTO,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_V3,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_V3 | PFFFT_BACKEND_SPLIT,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_V3 | PFFFT_BACKEND_DEPTH_FIRST,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_V3 | PFFFT_BACKEND_PREFETCH,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_V3 | PFFFT_BACKEND_LINES,
    };
    const int has = pffft_internal_has_short(), strict = short_required() == 2;
    float *x = alloc_buf(1024), *y = alloc_buf(1024), *z = alloc_buf(1024), *work = alloc_buf(1024);
    int cplx, N, i, k, mode, input, compared = 0, other_bits = 0;
    if (has ? !short_possible() : short_required()) {
        report_failure("functions of the shortest lengths: in the build", has, 0, 0);
    }
    for (cplx = 0; cplx < 2; ++cplx) {
        const pffft_transform_t tt = cplx ? PFFFT_COMPLEX : PFFFT_REAL;
        for (N = 1; N <= 512; ++N) {
            PFFFT_Setup *s, *g;
            int listed = 0;
            for (i = 0; i < (int)(sizeof lengths / sizeof lengths[0]); ++i) {
                listed = listed || (N == lengths[i][0] && cplx == lengths[i][1]);
            }
            /* (real 96: 4, 6 with the default limit of the radix-6 pass) */
            listed =
                listed
                && (cplx || N != 96 || 4ull * 96 <= pffft_internal_pass_limit(PFFFT_PASS_LIMIT_REAL_RADIX6_MAX_BYTES));
            if (!pffft_is_valid_size(N, tt)) {
                continue;
            }
            s = pffft_internal_new_setup(N, tt, backend);
            g = pffft_internal_new_setup(N, tt, backend | PFFFT_BACKEND_NO_SHORT);
            if (!s || !g || (pffft_internal_short(s) != 0) != (has && listed) || pffft_internal_short(g)) {
                report_failure("function of its own", N, cplx, s ? pffft_internal_short(s) : -1);
            }
            for (i = 0; i < (int)(sizeof others / sizeof others[0]); ++i) {
                /* r: what the request gives without the functions, which
                   decides whether there is one, and is not changed by it */
                PFFFT_Setup* r = pffft_internal_new_setup(N, tt, others[i] | PFFFT_BACKEND_NO_SHORT);
                PFFFT_Setup* d = others[i] == PFFFT_BACKEND_AUTO ? pffft_new_setup(N, tt)
                                                                 : pffft_internal_new_setup(N, tt, others[i]);
                if (!d || !r || !same_choice(d, r) || pffft_internal_short(r)
                    || (pffft_internal_short(d) != 0) != (has && listed && plain_native(r))) {
                    report_failure("function of its own with other schedules", N, cplx, i);
                }
                pffft_destroy_setup(d);
                pffft_destroy_setup(r);
            }
            for (i = 0; i < 4; ++i) { /* the constructors with a split limit (none) and with a CPU (this one) */
                const int request = backend | (i & 1 ? PFFFT_BACKEND_NO_SHORT : 0);
                PFFFT_Setup* d = i & 2 ? pffft_internal_new_setup_split(N, tt, request, ~0ull)
                                       : pffft_internal_new_setup_cpu(N, tt, request, NULL);
                if (!d || (pffft_internal_short(d) != 0) != (has && listed && !(i & 1))) {
                    report_failure("function of its own by the other constructors", N, cplx, i);
                }
                pffft_destroy_setup(d);
            }
            for (mode = 0; s && g && pffft_internal_short(s) && mode < 16; ++mode) {
                const pffft_direction_t d = mode & 1 ? PFFFT_BACKWARD : PFFFT_FORWARD;
                const int nf = cplx ? 2 * N : N, in_place = mode & 4;
                transform_fn fn = mode & 2 ? pffft_transform_ordered : pffft_transform;
                float* w = mode & 8 ? NULL : work;
                for (input = 0; input < 4; ++input) {
                    for (k = 0; k < nf; ++k) {
                        x[k] = short_input(input, mode, k);
                    }
                    memcpy(y, x, sizeof(float) * (size_t)nf);
                    memcpy(z, x, sizeof(float) * (size_t)nf);
                    fn(s, in_place ? y : x, y, w, d);
                    fn(g, in_place ? z : x, z, w, d);
                    for (k = 0; k < nf && canonical_bits(y[k]) == canonical_bits(z[k]); ++k) {}
                    if (k < nf && strict) {
                        report_failure("function of its own: other bits than the general code", N, cplx, mode);
                    }
                    other_bits += k < nf;
                    ++compared;
                }
            }
            if (s && g && pffft_internal_short(s)) {
                g_backend = backend;
                test_size(N, cplx);
                g_backend = backend | PFFFT_BACKEND_NO_SHORT;
                test_size(N, cplx);
                g_backend = PFFFT_BACKEND_AUTO;
            }
            pffft_destroy_setup(s);
            pffft_destroy_setup(g);
        }
    }
    printf("functions of the shortest lengths: compared %d transforms, %d with other bits than the general code%s\n",
           compared, other_bits, strict || !compared ? "" : " (a failure with PFFFT_TEST_REQUIRE_SHORT=1)");
    pffft_aligned_free(x);
    pffft_aligned_free(y);
    pffft_aligned_free(z);
    pffft_aligned_free(work);
}

/* inputs of the special cases: 0 values of every size, subnormals and
   signed zeros among them; 1 signed zeros and subnormals alone; 2 some
   NaNs of either sign among finite values; 3 -FLT_MAX and FLT_MAX among
   small values, whose sums overflow (with exception flags the 4-lane
   loops may not raise: only the stored results are compared) */
static void
ri_special_input(float* x, int nf, int kind) {
    int k;
    for (k = 0; k < nf; ++k) {
        const double r = urand();
        float v = (float)r;
        switch (kind) {
            case 0: v = (float)ldexp(r, (int)(urand() * 250.0) - 140); break;
            case 1: v = k % 3 == 0 ? (float)ldexp(1.0 + k % 5, -149) : 0.0f; break;
            case 2: v = k % 17 == 3 ? (float)NAN : v; break;
            default:
                if (k % 7 == 0) {
                    v = FLT_MAX;
                } else if (k % 7 == 3) {
                    v = -FLT_MAX;
                }
                break;
        }
        x[k] = (k % 2 == 0) == (r < 0.5) ? -v : v;
    }
}

/* Every kernel and form against the 4-lane loops on special inputs, under
   each rounding mode the platform supports: complex 80 (radix 4), 96
   (radix 6) and 160 (radix 8) breadth first forward (the forward kernels)
   and backward (the interleaving ones); 576 split at one level (radix 4),
   384 and 512 depth first (radix 6 and 8) backward (the plain backward
   kernels): nine paths. Where the library counts, each path must have run
   (radix 8 and 6 with the merged terminal passes; split and depth first
   where the build has those schedules). Returns the cases compared. */
static int
test_v3_ri_special(void) {
    static const int cases[][3] = {
        /* N, schedule, form: 0 forward, 2 backward interleaving, 1 backward */
        {80, RI_BF, 0},  {80, RI_BF, 2},      {96, RI_BF, 0},  {96, RI_BF, 2},  {160, RI_BF, 0},
        {160, RI_BF, 2}, {576, RI_SPLIT1, 1}, {384, RI_DF, 1}, {512, RI_DF, 1},
    };
    const int hooks = pffft_internal_v3_ri_hooks(), saved = fegetround();
    int compared = 0, c, r, kind, k;
    for (c = 0; c < (int)(sizeof cases / sizeof cases[0]); ++c) {
        const int N = cases[c][0], nf = 2 * N, form = cases[c][2];
        const pffft_direction_t d = form ? PFFFT_BACKWARD : PFFFT_FORWARD;
        PFFFT_Setup* a = ri_setup(N, cases[c][1], PFFFT_BACKEND_RI);
        PFFFT_Setup* b = ri_setup(N, cases[c][1], PFFFT_BACKEND_NO_RI);
        float *x = alloc_buf(nf), *y = alloc_buf(nf), *z = alloc_buf(nf);
        int ip = 0, passes = 0, transforms = 0;
        const int want = a ? ri_expected(a, N, form == 0, &ip, &passes) : 0;
        /* the form this build's plan and schedule take: the one named where
           the build has the schedule */
        const int taken = (a && form != 0) ? ri_backward_form(a, passes, 0, 0) : form;
        const int counter = ri_counter(ip, taken);
        const unsigned long before = ri_calls(counter);
        /* with the default threshold and the merged terminal passes, each
           named path runs where the build has its schedule */
        const int named_path = pffft_internal_v3_ri_min_bytes() == 512 && t_terminal_radix8
                               && (cases[c][1] != RI_SPLIT1 || t_split) && (cases[c][1] != RI_DF || t_depth_first);
        if (!a || !b) {
            report_failure("[re | im] special: setup returned NULL", N, 1, form);
        }
        for (r = 0; a && b && r < (int)(sizeof ri_roundings / sizeof ri_roundings[0]); ++r) {
            if (fesetround(ri_roundings[r]) != 0) {
                continue; /* not supported here */
            }
            for (kind = 0; kind < 4; ++kind) {
                ri_special_input(x, nf, kind);
                pffft_transform(a, x, y, NULL, d);
                pffft_transform(b, x, z, NULL, d);
                ++transforms;
                for (k = 0; k < nf && canonical_bits(y[k]) == canonical_bits(z[k]); ++k) {}
                if (k < nf) {
                    printf("FAIL: [re | im] special N=%d %s form %d, rounding %d, input %d: index %d %08x, 4-lane "
                           "loop %08x\n",
                           N, ri_schedule_names[cases[c][1]], form, r, kind, k, canonical_bits(y[k]),
                           canonical_bits(z[k]));
                    ++num_failures;
                }
                ++compared;
            }
        }
        (void)fesetround(saved);
        if ((named_path && (want <= 0 || taken != form))
            || (hooks && ri_calls(counter) - before != (unsigned long)want * (unsigned long)transforms)) {
            printf("FAIL: [re | im] special N=%d %s form %d: the kernel of form %d ran %lu times, %d per transform "
                   "expected\n",
                   N, ri_schedule_names[cases[c][1]], form, taken, ri_calls(counter) - before, want);
            ++num_failures;
        }
        pffft_aligned_free(x);
        pffft_aligned_free(y);
        pffft_aligned_free(z);
        pffft_destroy_setup(a);
        pffft_destroy_setup(b);
    }
    return compared;
}

/* pffft_internal_v3_ri_pass(), which only the instrumented copy of
   test_pffft_accuracy_v3ri has (T_V3_RI_HOOKS); NULL in the other targets
   compiled from this file. Only this pointer differs between them: their
   functions are the same, with the same calls, so that a tool that reads
   the targets together sees one test_v3_ri_direct(), called from one
   test_v3_ri(). */
typedef int (*t_ri_pass_fn)(int ip, int l1, int form, const float* in, float* ri, float* loop);
#ifdef T_V3_RI_HOOKS
static const t_ri_pass_fn t_v3_ri_pass = pffft_internal_v3_ri_pass;
#else
static const t_ri_pass_fn t_v3_ri_pass = NULL;
#endif

/* one pass of the kernel and the 4-lane loop on x (pass, t_v3_ri_pass)
   compared: 1 if the stored results are the same but for NaN sign and
   payload, with *finite set where every result is finite */
static int
ri_pass_same(t_ri_pass_fn pass, int ip, int form, const float* x, float* r, float* o, int n, int* finite) {
    int k;
    *finite = 1;
    (void)pass(ip, 1, form, x, r, o);
    for (k = 0; k < n; ++k) {
        if (canonical_bits(r[k]) != canonical_bits(o[k])) {
            return 0;
        }
        *finite &= isfinite(r[k]) != 0;
    }
    return 1;
}

/* The nine kernel paths one pass at a time against the 4-lane loop
   (pffft_internal_v3_ri_pass(), in the instrumented copy only), on
   controlled inputs: zeros but for two values, at every pair of
   positions, from -FLT_MAX, FLT_MAX, 1, -0, 1/3 (inexact products), the
   smallest subnormal, infinity and NaN, in every rounding mode; the
   stored results compared (not the exception flags). That covers an
   overflow in the half of a register that the kernel computes and
   discards: radix 4 with x1r = -FLT_MAX and x3r = 1 in one lane, rounding
   upward, which overflows only in x3r - x1r, the part the loop never
   computes; there the results must be finite and the same, checked by
   name. Every path must also have cases whose results are all finite.
   Returns the cases compared, or -1 where the library has no such
   entry (t_v3_ri_pass NULL) or it runs no pass. */
static int
test_v3_ri_direct(void) {
    static const int radix[3] = {4, 8, 6};
    const t_ri_pass_fn pass = t_v3_ri_pass;
    float values[8];
    float *x, *r, *o;
    int saved, compared = 0, finite_total = 0, i, form, m, p, q, a, b, fin;
    if (!pass) {
        return -1;
    }
    saved = fegetround();
    x = alloc_buf(64);
    r = alloc_buf(64);
    o = alloc_buf(64);
    values[0] = -FLT_MAX;
    values[1] = FLT_MAX;
    values[2] = 1.0f;
    values[3] = -0.0f;
    values[4] = 1.0f / 3.0f;
    values[5] = (float)ldexp(1.0, -149);
    values[6] = (float)INFINITY;
    values[7] = (float)NAN;
    memset(x, 0, 64 * sizeof(float));
    if (pass(4, 1, 0, x, r, o) < 0) {
        compared = -1;
        goto done;
    }
    for (i = 0; i < 3; ++i) {
        const int ip = radix[i], n = 8 * ip;
        for (form = 0; form < 3; ++form) {
            int path_finite = 0, reported = 0;
            if (pass(ip, 1, form, x, r, o) == 0) {
                if (ip == 4 || t_terminal_radix8) {
                    printf("FAIL: [re | im] pass radix %d form %d: no kernel\n", ip, form);
                    ++num_failures;
                }
                continue;
            }
            for (m = 0; m < (int)(sizeof ri_roundings / sizeof ri_roundings[0]); ++m) {
                if (fesetround(ri_roundings[m]) != 0) {
                    continue;
                }
                for (p = 0; p < n; ++p) {
                    for (q = p; q < n; ++q) {
                        for (a = 0; a < 8; ++a) {
                            for (b = 0; b < 8; ++b) {
                                x[p] = values[a];
                                x[q] = values[b];
                                if (!ri_pass_same(pass, ip, form, x, r, o, n, &fin) && reported++ < 3) {
                                    printf("FAIL: [re | im] pass radix %d form %d rounding %d: x[%d] = %g, x[%d] = "
                                           "%g\n",
                                           ip, form, m, p, (double)values[a], q, (double)values[b]);
                                    ++num_failures;
                                }
                                path_finite += fin;
                                ++compared;
                                x[p] = 0.0f;
                                x[q] = 0.0f;
                            }
                        }
                    }
                }
            }
            (void)fesetround(saved);
            if (reported > 3) {
                printf("FAIL: [re | im] pass radix %d form %d: %d differing cases\n", ip, form, reported);
                ++num_failures;
            }
            if (path_finite == 0) {
                printf("FAIL: [re | im] pass radix %d form %d: no case with finite results\n", ip, form);
                ++num_failures;
            }
            finite_total += path_finite;
        }
    }
#ifdef FE_UPWARD
    /* the case by name: leg j's real part in lane 0 is x[8 j] */
    for (form = 0; form < 3 && fesetround(FE_UPWARD) == 0; ++form) {
        int same;
        x[8] = -FLT_MAX;
        x[24] = 1.0f;
        same = ri_pass_same(pass, 4, form, x, r, o, 32, &fin);
        (void)fesetround(saved);
        if (!same || !fin) {
            printf("FAIL: [re | im] pass radix 4 form %d, x1r = -FLT_MAX, x3r = 1, rounding upward: %s\n", form,
                   same ? "results not finite" : "results differ");
            ++num_failures;
        }
        x[8] = 0.0f;
        x[24] = 0.0f;
    }
#endif
    printf("[re | im] passes: compared %d cases, %d with finite results\n", compared, finite_total);
done:
    (void)fesetround(saved);
    pffft_aligned_free(x);
    pffft_aligned_free(r);
    pffft_aligned_free(o);
    return compared;
}

/* PFFFT_TEST_REQUIRE_V3=1: the build and the CPU must have the 4-lane FMA
   transforms */
static int
v3_required(void) {
    const char* require = getenv("PFFFT_TEST_REQUIRE_V3");
    return require && strcmp(require, "1") == 0;
}

/* The kernel calls of a forward and a backward complex transform of N, where
   the library counts them, with the setup of a request, or of
   pffft_new_setup() (request -1, compared with PFFFT_BACKEND_AUTO): they
   must be as many as pffft_internal_v3_ri_kernels() says for the setup of
   the request, whose choice test_pffft_wide checks against the rules, and
   none where 'none' says so. Returns the calls. */
static int
ri_automatic_calls(int N, int request, int none) {
    PFFFT_Setup* asked = pffft_internal_new_setup(N, PFFFT_COMPLEX, request == -1 ? PFFFT_BACKEND_AUTO : request);
    PFFFT_Setup* s = request == -1 ? pffft_new_setup(N, PFFFT_COMPLEX) : asked;
    float *x = alloc_buf(2 * N), *y = alloc_buf(2 * N);
    int calls = 0, k, c;
    if (!s || !asked || pffft_setup_simd_size(s) != 4) {
        report_failure("[re | im]: no automatic 4-lane setup", N, 1, request);
    }
    for (k = 0; k < 2 * N; ++k) {
        x[k] = (float)urand();
    }
    for (k = 0; s && asked && k < 2; ++k) {
        const pffft_direction_t d = k ? PFFFT_BACKWARD : PFFFT_FORWARD;
        const int want = pffft_internal_v3_ri_kernels(asked, d);
        unsigned long before[PFFFT_V3_RI_COUNTERS], after[PFFFT_V3_RI_COUNTERS], ran = 0;
        ri_snapshot(before);
        pffft_transform(s, x, y, NULL, d);
        ri_snapshot(after);
        for (c = 0; c < PFFFT_V3_RI_COUNTERS; ++c) {
            ran += after[c] - before[c];
        }
        if (ran != (unsigned long)want || (none && want)) {
            printf("FAIL: [re | im] automatic N=%d request %d %s: %lu kernel calls, expected %d\n", N, request,
                   k ? "backward" : "forward", ran, none ? 0 : want);
            ++num_failures;
        }
        calls += want;
    }
    pffft_aligned_free(x);
    pffft_aligned_free(y);
    if (s != asked) {
        pffft_destroy_setup(asked);
    }
    pffft_destroy_setup(s);
    return calls;
}

/* The kernels of setups without a request for them: breadth first at sizes no
   8-lane setup takes (complex 80 to 480: a last radix of 4, 6 and 8) and
   below the smallest pass (48); depth first and split, with blocks that take
   a kernel and blocks that are too small; none with PFFFT_BACKEND_NO_RI or
   PFFFT_BACKEND_NO_V3. Returns the calls. */
static int
test_v3_ri_automatic(void) {
    static const int sizes[] = {48, 80, 96, 160, 240, 480};
    static const int scheduled[] = {256, 480, 512, 1024, 1920, 2000, 4096};
    int calls = 0, i;
    for (i = 0; i < (int)(sizeof sizes / sizeof sizes[0]); ++i) {
        calls += ri_automatic_calls(sizes[i], -1, 0);
        calls += ri_automatic_calls(sizes[i], PFFFT_BACKEND_AUTO | PFFFT_BACKEND_NO_RI, 1);
        calls += ri_automatic_calls(sizes[i], PFFFT_BACKEND_AUTO | PFFFT_BACKEND_NO_V3, 1);
    }
    for (i = 0; i < (int)(sizeof scheduled / sizeof scheduled[0]); ++i) {
        calls += ri_automatic_calls(scheduled[i], PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_DEPTH_FIRST, 0);
        calls += ri_automatic_calls(scheduled[i], PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_SPLIT, 0);
    }
    return calls;
}

/* The [re | im] kernels of the last complex pass of the 4-lane FMA
   transforms (PFFFT_BACKEND_RI), where the build and the CPU have those:
   the same bits as the 4-lane loops in every schedule and mode, also on
   special inputs under every rounding mode (test_v3_ri_special()), and in
   test_pffft_accuracy_v3ri, whose instrumented copy counts them, exactly
   the calls the plan and the library's threshold ask for, in the form
   the schedule asks for. That test runs every complex size up to max_n in
   every schedule; the other only the named cases, whose calls are also
   checked against these numbers where the library's threshold is the
   default 512 bytes (and the merged terminal passes are built): unsplit
   80 (radix 4), 96 (radix 6) and 160 (radix 8), one each; depth first 256
   (512-byte leaves) none, 384 four of radix 6, 512 four of radix 8;
   complex 576 split one level three of radix 4, at two levels (512-byte
   blocks) none. Returns the number of setups compared. */
static int
test_v3_ri(int max_n) {
    static const int named[][3] = {
        {80, RI_BF, 1},  {96, RI_BF, 1},  {160, RI_BF, 1},     {256, RI_DF, 0},
        {384, RI_DF, 4}, {512, RI_DF, 4}, {576, RI_SPLIT1, 3}, {576, RI_SPLIT0, 0},
    };
    const int hooks = pffft_internal_v3_ri_hooks();
    const unsigned long long min_bytes = pffft_internal_v3_ri_min_bytes();
    int compared = 0, special, direct, N, s, i;
    if (!pffft_internal_v3_available()) {
        PFFFT_Setup* none = pffft_internal_new_setup(1024, PFFFT_COMPLEX, PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_RI);
        if (none) {
            report_failure("[re | im] kernels where the 4-lane FMA transforms are not available", 1024, 1, 0);
            pffft_destroy_setup(none);
        }
        printf("[re | im] kernels: no 4-lane FMA transforms in this build or on this CPU\n");
        return 0;
    }
#ifdef T_EXPECT_PARENT_PRIVATE_DEFINITION
    if (min_bytes != t_parent_ri_min_bytes) {
        printf("FAIL: the library's PFFFT_V3_RI_MIN_BYTES is %llu, the parent's definition %llu\n", min_bytes,
               t_parent_ri_min_bytes);
        ++num_failures;
    }
#endif
    if (t_v3_ri_only) {
        for (N = 16; N <= max_n; N += 16) {
            if (is_smooth(N / 16)) {
                for (s = 0; s < RI_SCHEDULES; ++s) {
                    compared += test_v3_ri_size(N, s) >= 0;
                }
            }
        }
    }
    for (i = 0; i < (int)(sizeof named / sizeof named[0]); ++i) {
        const int n = named[i][0], schedule = named[i][1];
        const int got = test_v3_ri_size(n, schedule);
        /* (the depth-first cases are plans of the merged terminal passes:
           384 is 4, 4, 6 and 512 is 4, 4, 8 there) */
        const int applies = schedule == RI_DF ? t_depth_first && t_terminal_radix8 : (schedule == RI_BF || t_split);
        compared += got >= 0;
        if (applies && got < 0) {
            printf("FAIL: [re | im] %s N=%d: the plan did not take the schedule\n", ri_schedule_names[schedule], n);
            ++num_failures;
        }
        if (applies && min_bytes == 512 && t_terminal_radix8 && got != named[i][2]) {
            printf("FAIL: [re | im] %s N=%d: %d kernel calls per transform, expected %d\n", ri_schedule_names[schedule],
                   n, got, named[i][2]);
            ++num_failures;
        }
    }
    /* the size checks with the kernels forced, through new_test_setup(),
       which checks the requested arithmetic and kernels */
    g_backend = PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_RI;
    for (i = 0; i < (int)(sizeof named / sizeof named[0]); ++i) {
        if (named[i][1] == RI_BF) {
            test_size(named[i][0], 1);
        }
    }
    g_backend = PFFFT_BACKEND_AUTO;
    special = test_v3_ri_special();
    direct = test_v3_ri_direct();
    if (hooks && direct < 0) {
        printf("FAIL: test_pffft_accuracy_v3ri does not run single [re | im] passes on its instrumented copy\n");
        ++num_failures;
    }
    printf("[re | im] kernels: compared %d setups and %d special cases (%s)\n", compared, special,
           hooks ? "counted" : "not counted");
    if (hooks) {
        printf("  automatic setups: %d calls\n", test_v3_ri_automatic());
        printf("  calls: forward %lu %lu %lu, backward %lu %lu %lu, interleaving %lu %lu %lu (radix 4, 8, 6)\n",
               pffft_internal_v3_ri_calls(PFFFT_V3_RI_COUNT_F4), pffft_internal_v3_ri_calls(PFFFT_V3_RI_COUNT_F8),
               pffft_internal_v3_ri_calls(PFFFT_V3_RI_COUNT_F6), pffft_internal_v3_ri_calls(PFFFT_V3_RI_COUNT_B4),
               pffft_internal_v3_ri_calls(PFFFT_V3_RI_COUNT_B8), pffft_internal_v3_ri_calls(PFFFT_V3_RI_COUNT_B6),
               pffft_internal_v3_ri_calls(PFFFT_V3_RI_COUNT_OL4), pffft_internal_v3_ri_calls(PFFFT_V3_RI_COUNT_OL8),
               pffft_internal_v3_ri_calls(PFFFT_V3_RI_COUNT_OL6));
    }
    if (t_v3_ri_only && !hooks) {
        printf("FAIL: the library of test_pffft_accuracy_v3ri does not count the [re | im] kernels\n");
        ++num_failures;
    }
    return compared;
}

/* 1 in test_pffft_accuracy_lines (T_LINES_ONLY), which runs only the
   line-store checks, on the instrumented library */
#ifdef T_LINES_ONLY
static const int t_lines_only = 1;
#else
static const int t_lines_only = 0;
#endif

/* PFFFT_TEST_REQUIRE_LINES=1: the build must have the line stores */
static int
lines_required(void) {
    const char* require = getenv("PFFFT_TEST_REQUIRE_LINES");
    return require && strcmp(require, "1") == 0;
}

/* The line-store passes, where the build has them (test_lines_size()):
   the same bits on every size up to max_n and schedule, and only for
   buffers on the lines; whatever max_n, also on sizes where each form
   runs: real 2048 (radix 4, 4, 4, 8), complex 256 (4, 4, 4) and the
   smallest size of the ordered finalize's (lines_finalize_size()).
   Without them, only the forced modifiers at those small sizes.
   PFFFT_TEST_REQUIRE_LINES=1 (the Linux Arm64 CI jobs): the build must
   have them, and where the library counts (the instrumented one of
   test_pffft_accuracy_lines, which must count), each of the four
   line-store forms must have run: the real radix-4 passes both ways, the
   complex one and, unless no size of the library reaches the finalize's
   threshold, the ordered complex finalize. The library of
   test_pffft_accuracy_float does not count: there only the first is
   checked. */
static void
test_lines(int max_n) {
    const int has = pffft_internal_has_line_stores(), hooks = pffft_internal_line_store_hooks();
    int counts[2] = {0, 0}, cplx, N, i;
    const int nfin = has ? lines_finalize_size() : 0;
    for (cplx = 0; has && cplx < 2; ++cplx) {
        const int nmin = pffft_min_fft_size(cplx ? PFFFT_COMPLEX : PFFFT_REAL);
        for (N = nmin; N <= max_n; N += nmin) {
            if (is_smooth(N / nmin)) {
                counts[cplx] += test_lines_size(N, cplx, PFFFT_BACKEND_BREADTH_FIRST, 0, N <= 4 * nmin || N == 2048);
                (void)test_lines_size(N, cplx, 0, 0, 0);
                (void)test_lines_size(N, cplx, PFFFT_BACKEND_SPLIT, 0, 0);
                (void)test_lines_size(N, cplx, 0, 1, 0);
                if (cplx) {
                    (void)test_lines_size(N, cplx, PFFFT_BACKEND_DEPTH_FIRST, 0, 0);
                }
            }
        }
    }
    /* the sizes where each form runs, if the sizes above left them out */
    if (!has || max_n < 2048) {
        counts[0] += test_lines_size(2048, 0, PFFFT_BACKEND_BREADTH_FIRST, 0, 0);
    }
    if (!has || max_n < 256) {
        counts[1] += test_lines_size(256, 1, PFFFT_BACKEND_BREADTH_FIRST, 0, 0);
    }
    /* the offsets on both split depths: real 2048 (4, 4, 4, 8) and
       complex 576 (3, 3, 4, 4), split at one level and at two */
    {
        static const int split_sizes[][2] = {{2048, 0}, {576, 1}};
        for (i = 0; i < 2; ++i) {
            const int n = split_sizes[i][0], c = split_sizes[i][1];
            if (n > max_n || pffft_simd_size() != 4 || !t_split) {
                continue;
            }
            if (lines_split_depth(n, c, PFFFT_BACKEND_SPLIT | PFFFT_BACKEND_LINES, 0) != 1
                || lines_split_depth(n, c, PFFFT_BACKEND_LINES, 1) != 2) {
                report_failure("lines: not split at one and two levels", n, c, 1);
            }
            (void)test_lines_size(n, c, PFFFT_BACKEND_SPLIT, 0, 1);
            (void)test_lines_size(n, c, 0, 1, 1);
        }
    }
    /* the offsets depth first: complex 1024 (4, 4, 4, 4, with or without
       the terminal radix-8 pass), whose plan the schedule takes */
    if (has && t_depth_first && pffft_simd_size() == 4) {
        PFFFT_Setup* s = pffft_internal_new_setup(
            1024, PFFFT_COMPLEX, PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_DEPTH_FIRST | PFFFT_BACKEND_LINES);
        if (!s || pffft_internal_depth_first_levels(s) <= 0) {
            report_failure("lines: not depth first", 1024, 1, 1);
        }
        pffft_destroy_setup(s);
        (void)test_lines_size(1024, 1, PFFFT_BACKEND_DEPTH_FIRST, 0, 1);
    }
    /* the ordered finalize's smallest size, breadth first and as the size
       picks the schedule */
    if (nfin > 0 && nfin > max_n) {
        counts[1] += test_lines_size(nfin, 1, PFFFT_BACKEND_BREADTH_FIRST, 0, 0);
        counts[1] += test_lines_size(nfin, 1, 0, 0, 0);
    }
    printf("line-store passes: compared %d REAL and %d COMPLEX sizes (%s; %s)\n", counts[0], counts[1],
           has ? "in this build" : "not in this build", hooks ? "counted" : "not counted");
    if (hooks) {
        printf("  line-store transforms %lu, radf4 %lu, radb4 %lu, passf4 %lu, ordered finalize %lu (from %d points)\n",
               pffft_internal_line_store_calls(PFFFT_LINES_COUNT_CALLS),
               pffft_internal_line_store_calls(PFFFT_LINES_COUNT_RADF4),
               pffft_internal_line_store_calls(PFFFT_LINES_COUNT_RADB4),
               pffft_internal_line_store_calls(PFFFT_LINES_COUNT_PASSF4),
               pffft_internal_line_store_calls(PFFFT_LINES_COUNT_FINALIZE), nfin);
    }
    /* test_pffft_accuracy_lines exists to count: a library without the
       counters cannot show what ran */
    if (t_lines_only && has && !hooks) {
        printf("FAIL: the library of test_pffft_accuracy_lines does not count the line-store forms\n");
        ++num_failures;
    }
    if (lines_required()) {
        int ran = has;
        if (has && hooks) {
            ran = pffft_internal_line_store_calls(PFFFT_LINES_COUNT_RADF4) > 0
                  && pffft_internal_line_store_calls(PFFFT_LINES_COUNT_RADB4) > 0
                  && pffft_internal_line_store_calls(PFFFT_LINES_COUNT_PASSF4) > 0
                  && (nfin == 0 || pffft_internal_line_store_calls(PFFFT_LINES_COUNT_FINALIZE) > 0);
        } else if (has && !t_lines_only) {
            printf("PFFFT_TEST_REQUIRE_LINES=1: the build has the line-store passes (this library does not "
                   "count them: test_pffft_accuracy_lines checks that each form runs)\n");
        }
        if (!ran) {
            printf("FAIL: PFFFT_TEST_REQUIRE_LINES=1, but %s\n",
                   has ? "the line-store forms did not all run" : "the build does not have the line-store passes");
            ++num_failures;
        }
    }
}

int
main(int argc, char** argv) {
    const int max_n = argc > 1 ? parse_test_size(argv[1], PFFFT_MAX_N) : DEFAULT_MAX_N;
    int cplx, N, counts[2] = {0, 0};

    if (max_n < pffft_min_fft_size(PFFFT_REAL)) {
        printf("usage: %s [max_N >= %d]\n", argv[0], pffft_min_fft_size(PFFFT_REAL));
        return 2;
    }
    t_terminal_radix8 = pffft_internal_pass_config(PFFFT_PASS_CONFIG_TERMINAL_RADIX8);
    t_inplace_first_pass = pffft_internal_pass_config(PFFFT_PASS_CONFIG_INPLACE_FIRST_PASS);
    t_depth_first = pffft_internal_pass_config(PFFFT_PASS_CONFIG_DEPTH_FIRST);
    t_split = pffft_internal_pass_config(PFFFT_PASS_CONFIG_SPLIT);
    t_df_min_bytes_wide = pffft_internal_pass_limit(PFFFT_PASS_LIMIT_DEPTH_FIRST_MIN_BYTES_WIDE);
    printf("pffft accuracy test: simd_size %d (%s), sizes up to %d\n", pffft_simd_size(), pffft_simd_arch(), max_n);
    if (t_lines_only && !pffft_internal_has_line_stores()) {
        /* test_pffft_accuracy_lines in a build without the line stores:
           skipped (77) at once, unless they are required */
        if (!lines_required()) {
            printf("line-store passes: not in this build (skipped)\n");
            return 77;
        }
        printf("FAIL: PFFFT_TEST_REQUIRE_LINES=1, but the build does not have the line-store passes\n");
        return 1;
    }
    if (t_short_only && !pffft_internal_has_short()) {
        /* test_direct_short in a build that cannot have them: skipped (77),
           unless they are required */
        if (!short_possible() && !short_required()) {
            printf("functions of the shortest lengths: not with these lanes and plans (skipped)\n");
            return 77;
        }
        printf("FAIL: the build does not have the functions of the shortest lengths\n");
        return 1;
    }
    if (t_v3_ri_only && !pffft_internal_v3_available()) {
        /* test_pffft_accuracy_v3ri without the 4-lane FMA transforms (the
           build, a fused baseline, or the CPU): skipped (77) at once,
           unless they are required */
        if (!v3_required()) {
            printf("[re | im] kernels: no 4-lane FMA transforms in this build or on this CPU (skipped)\n");
            return 77;
        }
        printf("FAIL: PFFFT_TEST_REQUIRE_V3=1, but the build or the CPU does not have the 4-lane FMA transforms\n");
        return 1;
    }
    if (!test_reference()) {
        printf("FAIL: reference DFT disagrees with the naive DFT\n");
        return 1;
    }
    test_size_helpers();
    if (t_v3_ri_only) {
        /* test_pffft_accuracy_v3ri: only the [re | im] checks, on the
           instrumented copy that counts the kernels */
        (void)test_v3_ri(max_n);
        release_twiddles();
        return finish();
    }
    if (t_short_only) {
        /* test_direct_short: only the functions of the shortest lengths */
        test_short_lengths();
        release_twiddles();
        return finish();
    }
    if (t_lines_only) {
        /* test_pffft_accuracy_lines: only the line-store checks, on the
           instrumented library that counts them */
        test_lines(max_n);
        release_twiddles();
        return finish();
    }

    g_backend = PFFFT_BACKEND_NATIVE;
    for (cplx = 0; cplx < 2; ++cplx) {
        const int nmin = pffft_min_fft_size(cplx ? PFFFT_COMPLEX : PFFFT_REAL);
        for (N = nmin; N <= max_n; N += nmin) {
            if (!is_smooth(N / nmin)) {
                continue;
            }
            test_size(N, cplx);
            ++counts[cplx];
        }
    }
    printf("tested %d REAL and %d COMPLEX sizes\n", counts[0], counts[1]);
    printf("worst rel. L2 error in eps*log2(N): forward %.3f, backward %.3f, convolution %.3f (limit %.1f)\n",
           worst_fwd, worst_bwd, worst_conv, TOL_FFT);

    test_short_lengths();

    /* the prefetching passes, where the build has them: the same bits */
    counts[0] = counts[1] = 0;
    for (cplx = 0; cplx < 2; ++cplx) {
        const int nmin = pffft_min_fft_size(cplx ? PFFFT_COMPLEX : PFFFT_REAL);
        for (N = nmin; N <= max_n; N += nmin) {
            if (is_smooth(N / nmin)) {
                counts[cplx] += test_prefetch_size(N, cplx);
            }
        }
    }
    {
        /* longer ones, with rows of 125 vectors in radix 3 (4, 4, 3, 5, 5, 5)
           and radix 5 (4, 4, 5, 5, 5, 5): loops that no shorter length runs */
        static const int longer[] = {24000, 40000};
        size_t i;
        for (i = 0; i < sizeof longer / sizeof longer[0]; ++i) {
            if (longer[i] > max_n) {
                counts[0] += test_prefetch_size(longer[i], 0);
            }
        }
    }
    printf("prefetching passes: compared %d REAL and %d COMPLEX sizes\n", counts[0], counts[1]);
    /* a build that has them compares some: the forced setups run them */
    if (pffft_internal_has_prefetch() && pffft_simd_size() == 4 && (!counts[0] || !counts[1])) {
        printf("FAIL: the build has the prefetching passes, but no forced setup ran them\n");
        ++num_failures;
    }

    test_lines(max_n);

    /* the depth-first schedule: none where the build has it off, or
     without lanes; pffft_new_setup() uses it for larger sizes than the
     default max_N with these lanes */
    worst_fwd = worst_bwd = worst_conv = 0;
    N = test_depth_first(PFFFT_BACKEND_NATIVE, pffft_min_fft_size(PFFFT_COMPLEX), max_n);
    printf("depth-first schedule: tested %d COMPLEX sizes\n", N);
    if (N) {
        printf("worst rel. L2 error in eps*log2(N): forward %.3f, backward %.3f, convolution %.3f (limit %.1f)\n",
               worst_fwd, worst_bwd, worst_conv, TOL_FFT);
    }

    /* the split schedule, forced at every size whose plan allows it, also
     with the prefetching passes forced (where the build has them, the
     setups must run them) and, complex ones, with the depth-first
     schedule forced, which keeps the plans that it takes */
    test_split_rules();
    worst_fwd = worst_bwd = worst_conv = 0;
    N = test_split(PFFFT_BACKEND_NATIVE, pffft_min_fft_size(PFFFT_REAL), pffft_min_fft_size(PFFFT_COMPLEX), max_n, 0,
                   1);
    printf("split schedule: tested %d sizes\n", N);
    N = test_split(PFFFT_BACKEND_NATIVE, pffft_min_fft_size(PFFFT_REAL), pffft_min_fft_size(PFFFT_COMPLEX), max_n, 0,
                   2);
    printf("split schedule, split limit 0 (two levels where the plan allows): tested %d sizes\n", N);
    if (N) {
        printf("worst rel. L2 error in eps*log2(N): forward %.3f, backward %.3f, convolution %.3f (limit %.1f)\n",
               worst_fwd, worst_bwd, worst_conv, TOL_FFT);
    }
    N = test_split(PFFFT_BACKEND_NATIVE, pffft_min_fft_size(PFFFT_REAL), pffft_min_fft_size(PFFFT_COMPLEX),
                   max_n < 2048 ? max_n : 2048, PFFFT_BACKEND_PREFETCH | PFFFT_BACKEND_NO_V3, 1);
    printf("split schedule, prefetching passes forced: tested %d sizes\n", N);
    /* two levels with the prefetching passes forced, which run the second
       level's code of pffft_prefetch_tu.c: real 2048 (4, 4, 4, 8),
       complex 1920 (5, 4, 4, 6) and 576 (3, 3, 4, 4); test_split_size()
       checks the levels and that the split setup prefetches where the
       breadth-first one does */
    {
        static const int two_levels[][2] = {{2048, 0}, {1920, 1}, {576, 1}};
        size_t i;
        N = 0;
        for (i = 0; i < sizeof two_levels / sizeof two_levels[0]; ++i) {
            const int n = two_levels[i][0], c = two_levels[i][1];
            if (pffft_simd_size() == 4 && split_plan(PFFFT_BACKEND_NATIVE, n, c, 2) != 2 * t_split) {
                report_failure("split: no two-level plan", n, c, 2);
            }
            N += test_split_size(PFFFT_BACKEND_NATIVE, n, c, PFFFT_BACKEND_PREFETCH | PFFFT_BACKEND_NO_V3, 2);
        }
        printf("split schedule, two levels, prefetching passes forced: tested %d sizes\n", N);
    }

    /* the 4-lane transforms compiled for AVX2 and FMA, where the build and
     the CPU have them (pffft_new_setup() picks them by size, above), and
     the native ones forced: every size, the depth-first and split
     schedules, which must keep each its arithmetic */
    {
        const int have_v3 = pffft_internal_v3_available();
        const char* require = getenv("PFFFT_TEST_REQUIRE_V3");
        int v3_counts[2] = {0, 0}, arith, schedules = 0;
        if (!have_v3 && require && strcmp(require, "1") == 0) {
            report_failure("the 4-lane FMA transforms are required (PFFFT_TEST_REQUIRE_V3=1)", 0, 0, 0);
        }
        for (arith = 0; arith < 2; ++arith) {
            const int flag = arith ? PFFFT_BACKEND_V3 : PFFFT_BACKEND_NO_V3;
            if (arith && !have_v3) {
                PFFFT_Setup* none = pffft_internal_new_setup(1024, PFFFT_REAL, PFFFT_BACKEND_NATIVE | flag);
                if (none) {
                    report_failure("4-lane FMA transforms where they are not available", 1024, 0, 1);
                    pffft_destroy_setup(none);
                }
                continue;
            }
            g_backend = PFFFT_BACKEND_NATIVE | flag;
            worst_fwd = worst_bwd = worst_conv = 0;
            for (cplx = 0; cplx < 2; ++cplx) {
                const int nmin = pffft_min_fft_size(cplx ? PFFFT_COMPLEX : PFFFT_REAL);
                for (N = nmin; N <= max_n; N += nmin) {
                    if (is_smooth(N / nmin)) {
                        test_size(N, cplx);
                        v3_counts[cplx] += arith;
                    }
                }
            }
            schedules += test_depth_first(PFFFT_BACKEND_NATIVE | flag, pffft_min_fft_size(PFFFT_COMPLEX), max_n);
            schedules += test_split(PFFFT_BACKEND_NATIVE, pffft_min_fft_size(PFFFT_REAL),
                                    pffft_min_fft_size(PFFFT_COMPLEX), max_n, flag, 1);
            schedules += test_split(PFFFT_BACKEND_NATIVE, pffft_min_fft_size(PFFFT_REAL),
                                    pffft_min_fft_size(PFFFT_COMPLEX), max_n, flag, 2);
            printf("4-lane %s transforms forced: worst rel. L2 error in eps*log2(N): forward %.3f, backward %.3f, "
                   "convolution %.3f (limit %.1f)\n",
                   arith ? "FMA" : "native", worst_fwd, worst_bwd, worst_conv, TOL_FFT);
        }
        g_backend = PFFFT_BACKEND_AUTO;
        if (have_v3) {
            /* each mode with its own arithmetic: breadth first, and depth
               first (complex 4096: radix-4 passes from the start) */
            static const int modes[][3] = {
                {1024, 0, PFFFT_BACKEND_BREADTH_FIRST},
                {960, 1, PFFFT_BACKEND_BREADTH_FIRST},
                {4096, 1, PFFFT_BACKEND_DEPTH_FIRST},
            };
            int m, compared = 0;
            for (m = 0; m < 3; ++m) {
                compared += test_v3_modes(modes[m][0], modes[m][1], modes[m][2]);
            }
            if (!pffft_internal_baseline_fma() && compared < 2 + (t_depth_first && pffft_simd_size() == 4)) {
                report_failure("4-lane FMA transforms: modes not compared", 0, 0, compared);
            }
            printf("4-lane FMA transforms: tested %d REAL and %d COMPLEX sizes, %d depth-first and split setups of "
                   "both arithmetics, each mode against the native one in %d setups\n",
                   v3_counts[0], v3_counts[1], schedules, compared);
        } else {
            printf("4-lane FMA transforms: not available in this build or on this CPU\n");
        }
    }

    /* the [re | im] kernels of their last complex pass: the named cases
       here, every size and schedule in test_pffft_accuracy_v3ri */
    (void)test_v3_ri(max_n);

    /* the 8-lane backend, where the build and the CPU have it: N must be a
     multiple of 64 (complex) or 128 (real) with N/8 = 2^a 3^b 5^c */
    {
        PFFFT_Setup* probe = pffft_internal_new_setup(128, PFFFT_REAL, PFFFT_BACKEND_W8);
        if (probe) {
            int wide_counts[2] = {0, 0};
            pffft_destroy_setup(probe);
            g_backend = PFFFT_BACKEND_W8;
            worst_fwd = worst_bwd = worst_conv = 0;
            for (cplx = 0; cplx < 2; ++cplx) {
                const int nmin = cplx ? 64 : 128;
                for (N = nmin; N <= max_n; N += nmin) {
                    if (!is_smooth(N / nmin)) {
                        continue;
                    }
                    test_size(N, cplx);
                    ++wide_counts[cplx];
                }
            }
            printf("8-lane backend: tested %d REAL and %d COMPLEX sizes\n", wide_counts[0], wide_counts[1]);
            printf("worst rel. L2 error in eps*log2(N): forward %.3f, backward %.3f, convolution %.3f (limit %.1f)\n",
                   worst_fwd, worst_bwd, worst_conv, TOL_FFT);
            worst_fwd = worst_bwd = worst_conv = 0;
            N = test_split(PFFFT_BACKEND_W8, 128, 64, max_n, 0, 1);
            N += test_split(PFFFT_BACKEND_W8, 128, 64, max_n, 0, 2);
            printf("8-lane backend, split schedule (one and two levels): tested %d sizes\n", N);
            if (N) {
                printf("worst rel. L2 error in eps*log2(N): forward %.3f, backward %.3f, convolution %.3f (limit "
                       "%.1f)\n",
                       worst_fwd, worst_bwd, worst_conv, TOL_FFT);
            }
            {
                /* with 8 lanes and the default settings pffft_new_setup()
                 schedules these depth first from 32 KiB (4096 points) on:
                 slices that are leaves, deeper ones, and a plan that ends
                 with radix 6 (4, 4, 4, 4, 4, 6); 2048 points stay below
                 the threshold */
                static const int auto_sizes[] = {2048, 4096, 16384, 65536, 49152};
                int k;
                worst_fwd = worst_bwd = worst_conv = 0;
                N = test_depth_first(PFFFT_BACKEND_W8, 64, max_n);
                for (k = 0; k < (int)(sizeof(auto_sizes) / sizeof(auto_sizes[0])); ++k) {
                    const int t = test_depth_first_size(PFFFT_BACKEND_W8, auto_sizes[k], 0);
                    const int from_thr = 8ULL * auto_sizes[k] + 1 > t_df_min_bytes_wide;
                    N += t;
                    /* the threshold test of pffft_internal_new_setup(); the
                       plans start with radix-4 passes with
                       PFFFT_TERMINAL_RADIX8 */
                    if (t_depth_first && t_terminal_radix8 && !t && from_thr) {
                        report_failure("8 lanes: not scheduled depth first", auto_sizes[k], 1, 0);
                    }
                    if (t && !from_thr) {
                        report_failure("8 lanes: scheduled depth first below the threshold", auto_sizes[k], 1, 0);
                    }
                }
                /* 3 4^k points per lane, by the threshold and with the
                   smallest leaves: by the threshold the leaves of the
                   first are 4, 3, 4; the last one, whose leaves of 192
                   elements come in an order of 64 regions, only by the
                   threshold. Which of them have a plan that starts with
                   radix 4 is up to pffft_pass_config.h (test_pffft_wide
                   checks it) */
                for (k = 0; k < 8 && max_n >= 4096; ++k) {
                    static const int three_sizes[] = {6144, 24576, 98304, 1572864};
                    const int n = three_sizes[k / 2], forced = k % 2;
                    const int from_thr = 8ULL * n + 1 > t_df_min_bytes_wide;
                    int t;
                    if (n > 1 << 20 && forced) {
                        continue;
                    }
                    t = n < 1 << 16 ? test_depth_first_size(PFFFT_BACKEND_W8, n, forced)
                                    : test_depth_first_long(PFFFT_BACKEND_W8, n, forced);
                    N += t;
                    if (t_depth_first && !t && (forced || from_thr) && depth_first_plan(PFFFT_BACKEND_W8, n)) {
                        report_failure("8 lanes: not scheduled depth first", n, 1, forced);
                    }
                }
                printf("8-lane backend, depth-first schedule: tested %d COMPLEX sizes\n", N);
                if (N) {
                    printf("worst rel. L2 error in eps*log2(N): forward %.3f, backward %.3f, convolution %.3f (limit "
                           "%.1f)\n",
                           worst_fwd, worst_bwd, worst_conv, TOL_FFT);
                }
            }
        } else {
            printf("8-lane backend: not available in this build or on this CPU\n");
        }
        g_backend = PFFFT_BACKEND_AUTO;
    }
    release_twiddles();
    return finish();
}
