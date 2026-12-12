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
/* the pass schedule switches of the build for the depth-first checks:
   those of the 4-lane backends and of the 8-lane one, which is built next
   to the 4-lane SSE one. pffft_pass_config.h wants a SIMD_SZ, which a
   definition of the build may use, so they are read while it is defined. */
#define SIMD_SZ 4
#include "pffft_pass_config.h"
static const int t_depth_first = PFFFT_DEPTH_FIRST;
static const int t_terminal_radix8 = PFFFT_TERMINAL_RADIX8;
static const unsigned long long t_df_min_bytes_wide = (unsigned long long)(PFFFT_DEPTH_FIRST_MIN_BYTES_WIDE);
static const int t_split = PFFFT_SPLIT;
/* the real split limits of every CPU kind, the Arm class included
   (pffft_pass_config.h; PFFFT_SPLIT_NEVER is none), for the check of the
   default limits; their minimum is taken at run time (t_split_min_real) */
static const long long t_split_real_limits[] = {
    (long long)(PFFFT_SPLIT_MAX_BYTES_REAL), (long long)(PFFFT_SPLIT_MAX_BYTES_REAL_INTEL),
    (long long)(PFFFT_SPLIT_MAX_BYTES_REAL_AMD), (long long)(PFFFT_SPLIT_MAX_BYTES_REAL_ARM_A53)};
#undef SIMD_SZ
#include "test_size_arg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <float.h>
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
        fputs("Could not allocate FFT test buffer\n", stderr);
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
        const int backend =
            g_backend
            & ~(PFFFT_BACKEND_DEPTH_FIRST | PFFFT_BACKEND_BREADTH_FIRST | PFFFT_BACKEND_PREFETCH
                | PFFFT_BACKEND_NO_PREFETCH | PFFFT_BACKEND_SPLIT | PFFFT_BACKEND_NO_SPLIT | PFFFT_BACKEND_LINES
                | PFFFT_BACKEND_NO_LINES | PFFFT_BACKEND_V3 | PFFFT_BACKEND_NO_V3);
        const int lanes = pffft_setup_simd_size(s);
        if ((backend == PFFFT_BACKEND_NATIVE && lanes != pffft_simd_size())
            || (backend == PFFFT_BACKEND_W8 && lanes != 8)) {
            report_failure("setup uses an unexpected backend", N, cplx, (double)lanes);
        }
        if (((g_backend & PFFFT_BACKEND_V3) && !pffft_internal_v3_passes(s))
            || ((g_backend & PFFFT_BACKEND_NO_V3) && pffft_internal_v3_passes(s))) {
            report_failure("setup runs the wrong 4-lane transforms", N, cplx, pffft_internal_v3_passes(s));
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
        static const int backends[] = {PFFFT_BACKEND_AUTO, PFFFT_BACKEND_NATIVE, PFFFT_BACKEND_W8,
                                       PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_SPLIT,
                                       PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_DEPTH_FIRST};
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
    bf = pffft_internal_new_setup(N, PFFFT_COMPLEX, backend | PFFFT_BACKEND_BREADTH_FIRST);
    if (!bf || pffft_internal_depth_first_levels(bf)) {
        report_failure("no breadth-first setup for a depth-first size", N, 1, 1);
    } else if (pffft_internal_v3_passes(bf) != pffft_internal_v3_passes(df)) {
        /* the schedule must not change the arithmetic (PFFFT_BACKEND_V3) */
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
        && ((backend & ~(PFFFT_BACKEND_V3 | PFFFT_BACKEND_NO_V3)) == PFFFT_BACKEND_W8 || pffft_simd_size() >= 4)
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
    PFFFT_Setup* s[2] = {pffft_internal_new_setup(N, tt, PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_V3 | sched),
                         pffft_internal_new_setup(N, tt, PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_V3 | sched)};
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
                report_failure(mode == 0   ? "4-lane FMA forward results equal the native ones"
                               : mode == 1 ? "4-lane FMA backward results equal the native ones"
                               : mode == 2 ? "4-lane FMA ordered forward results equal the native ones"
                                           : "4-lane FMA ordered backward results equal the native ones",
                               N, cplx, 0);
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
   without a check, which fails where the build has them. Both with the native code (PFFFT_BACKEND_NO_V3): the 4-lane FMA
   transforms do not prefetch. */
static int
test_prefetch_size(int N, int cplx) {
    const pffft_transform_t tt = cplx ? PFFFT_COMPLEX : PFFFT_REAL;
    const int bf = PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_BREADTH_FIRST | PFFFT_BACKEND_NO_V3;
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
        off = pffft_internal_new_setup_split(N, tt, PFFFT_BACKEND_NATIVE | sched | PFFFT_BACKEND_NO_LINES, 0);
    } else {
        on = pffft_internal_new_setup(N, tt, PFFFT_BACKEND_NATIVE | sched | PFFFT_BACKEND_LINES);
        off = pffft_internal_new_setup(N, tt, PFFFT_BACKEND_NATIVE | sched | PFFFT_BACKEND_NO_LINES);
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
                                float *x = xb + 4 * oi, *y = yb + 4 * oo, *w = nullwork ? NULL : wb + 4 * ow;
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
        ok = pffft_internal_depth_first_levels(s) ? 0 : count > 3 ? 2 : 1;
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
    PFFFT_Setup* bf =
        pffft_internal_new_setup(N, tt, backend | PFFFT_BACKEND_BREADTH_FIRST | PFFFT_BACKEND_NO_SPLIT | extra);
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

/* the smallest real split limit of any CPU kind, ~0 when none splits */
static unsigned long long
t_split_min_real(void) {
    unsigned long long min = ~0ull;
    size_t i;
    for (i = 0; i < sizeof(t_split_real_limits) / sizeof(t_split_real_limits[0]); ++i) {
        const long long v = t_split_real_limits[i];
        if (v != (long long)PFFFT_SPLIT_NEVER && (unsigned long long)v < min) {
            min = (unsigned long long)v;
        }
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
    check_split_rule("limit = array", 4096, 0, nat, 1, 4 * 4096, 0, 0);
    check_split_rule("limit = array - 1", 4096, 0, nat, 1, 4 * 4096 - 1, s4, 0);
    check_split_rule("limit = block", 4096, 0, nat, 1, 4096, s4, 0);
    check_split_rule("limit = block - 1", 4096, 0, nat, 1, 4096 - 1, 2 * s4, 0);
    check_split_rule("no limit", 4096, 0, nat, 1, ~0ull, 0, 0);
    if (t_split_min_real() >= 4 * 4096) { /* (a build may set lower limits) */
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
    check_split_rule("limit = array", 576, 1, nat, 1, 8 * 576, 0, 0);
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
        check_split_rule("8 lanes, limit = array", 2048, 0, w8, 1, 4 * 2048, 0, 0);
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

/* 1 in test_pffft_accuracy_lines (T_LINES_ONLY), which runs only the
   line-store checks, on the instrumented library */
#if defined(T_LINES_ONLY)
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
    if (!test_reference()) {
        printf("FAIL: reference DFT disagrees with the naive DFT\n");
        return 1;
    }
    test_size_helpers();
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
            static const int modes[][3] = {{1024, 0, PFFFT_BACKEND_BREADTH_FIRST},
                                           {960, 1, PFFFT_BACKEND_BREADTH_FIRST},
                                           {4096, 1, PFFFT_BACKEND_DEPTH_FIRST}};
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
