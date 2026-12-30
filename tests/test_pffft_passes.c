// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
 */

/*
  White-box tests of the pass codelets, their drivers and the plan setup
  (src/pffft_passes_impl.h), and of the compile-time switches of
  src/pffft_pass_config.h.

  This file includes pffft_impl.h to call the static kernels. CMake compiles it
  with the PFFFT target's definitions, options and include directories and
  does not link the library.

  The tests that call codelets are in test_pffft_passes_impl.h, included
  once per backend:

    - the native backend of this build (4 lanes, or 1 for the scalar
      build), always;
    - the 8-lane AVX2 float backend, when it is built into pffft.c's
      translation unit (PFFFT_WIDE, GCC and Clang). Its tests run only when
      the CPU can execute it. With MSVC the backend is a translation unit of
      its own (pffft_wide_tu.c, PFFFT_WIDE_SEPARATE); its codelets are not
      visible here, and it is covered through the public API only.

  Without the 8-lane tests (backend not in this translation unit, or a CPU
  that cannot run it) the float test skips them, unless the environment
  has PFFFT_TEST_REQUIRE_WIDE=1, which requires them to run. The round trips of the public API at the end of this file
  run on every backend the build has, the misaligned in-place test on the
  8-lane one.

  Test code indexes buffers as float arrays (T_LANES floats per vector)
  and does not use VLD/VST/VADD or the other vector macros: after the
  8-lane inclusion those are the 256-bit ones. Every buffer comes from
  pffft_aligned_malloc() and is freed after use.

  Prints one line per failing check and exits with a non-zero status if
  any check failed.
*/

/* as pffft.c: the Arm CPU probe of Linux AArch64 builds needs it */
#if defined(__linux__) && defined(__aarch64__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#include <fenv.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Record which switches use the defaults before the implementation sets them. */
#ifndef PFFFT_TERMINAL_RADIX8
#define T_DEFAULT_TERMINAL_RADIX8
#endif
#ifndef PFFFT_INPLACE_FIRST_PASS
#define T_DEFAULT_INPLACE_FIRST_PASS
#endif

/* whether the build keeps the default split limits (it defines none of
   them), for test_a53_split_limits() */
#if !defined(PFFFT_SPLIT_MAX_BYTES_REAL) && !defined(PFFFT_SPLIT_MAX_BYTES_REAL_ARM_A53)                               \
    && !defined(PFFFT_SPLIT_MAX_BYTES_COMPLEX) && !defined(PFFFT_SPLIT_MAX_BYTES_COMPLEX_ARM_A53)
#define T_DEFAULT_SPLIT_LIMITS 1
#else
#define T_DEFAULT_SPLIT_LIMITS 0
#endif

/* the cosines that the library's code compiled here evaluates are counted:
   test_setup_evaluations() */
static int t_cosines = 0;
#undef cos
#undef cosl
#define cos(x)  (++t_cosines, (cos)(x))
#define cosl(x) (++t_cosines, (cosl)(x))
#include "pffft_impl.h"
#undef cos
#undef cosl

#if (PFFFT_TERMINAL_RADIX8 != 0 && PFFFT_TERMINAL_RADIX8 != 1)                                                         \
    || (PFFFT_INPLACE_FIRST_PASS != 0 && PFFFT_INPLACE_FIRST_PASS != 1)
#error "Pass schedule switches must be 0 or 1"
#endif
#if defined(T_DEFAULT_TERMINAL_RADIX8) && PFFFT_TERMINAL_RADIX8 != (SIMD_SZ != 1)
#error "Only the single-lane backend defaults to disabling terminal radix 8"
#endif
#if defined(T_DEFAULT_INPLACE_FIRST_PASS) && PFFFT_INPLACE_FIRST_PASS != 1
#error "The in-place first pass must be enabled by default"
#endif

#define T_EPS         FLT_EPSILON

/* 1 and a report line when cond is false, else 0: fails += T_CHECK(...) */
#define T_CHECK(cond) t_check((cond) != 0, #cond, __FILE__, __LINE__)

static int
t_check(int ok, const char* what, const char* file, int line) {
    if (ok) {
        return 0;
    }
    printf("FAIL %s:%d: %s\n", file, line, what);
    return 1;
}

/* n floats, aligned for every backend; NULL
   when out of memory */
static float*
t_alloc(size_t n) {
    return (float*)pffft_aligned_malloc(n * sizeof(float));
}

static void
t_free(float* p) {
    if (p) {
        pffft_aligned_free(p);
    }
}

/* the larger of two errors; a NaN or an infinity in either is kept (e > err
   alone would drop a NaN e), so that the maximum is not within a tolerance */
static double
t_max_err(double err, double e) {
    if (!isfinite(err)) {
        return err;
    }
    return !(e <= err) ? e : err;
}

/* an error within its tolerance: finite and at most limit */
static int
t_within(double err, double limit) {
    return isfinite(err) && err <= limit;
}

/* An infinity and a NaN made at run time, for test_tolerance(). NAN and
   INFINITY are constant expressions that overflow in MSVC's <math.h>;
   folded into t_max_err() and t_within(), they stop the build with warning
   C4756 (overflow in constant arithmetic) as an error. A volatile value
   cannot be folded: DBL_MAX times 2 is an infinity, and an infinity minus
   itself is a NaN (no division by zero, which is warning C4723). The two
   reads of the volatile are separate statements: in one expression their
   order is unsequenced, which the clang of Emscripten 7.0.1 reports
   (-Wunsequenced-volatile). */
static double
t_inf(void) {
    volatile double big = DBL_MAX;
    return big * 2.0;
}

static double
t_nan(void) {
    volatile double inf = t_inf();
    const double a = inf;
    const double b = inf;
    return a - b;
}

/* t_max_err() and t_within(): an error that is NaN or infinite, anywhere
   in a maximum, is never within a tolerance */
static int
test_tolerance(void) {
    const double nan_v = t_nan(), inf_v = t_inf();
    int fails = 0;
    fails += T_CHECK(isnan(nan_v) && isinf(inf_v) && inf_v > 0);
    fails += T_CHECK(!t_within(t_max_err(0.0, nan_v), 1.0));
    fails += T_CHECK(!t_within(t_max_err(t_max_err(0.0, nan_v), 0.5), 1.0));
    fails += T_CHECK(!t_within(t_max_err(t_max_err(0.0, inf_v), 0.5), 1.0));
    fails += T_CHECK(!t_within(nan_v, 1.0) && !t_within(inf_v, 1.0));
    fails += T_CHECK(t_within(t_max_err(0.25, 0.5), 1.0) && !t_within(t_max_err(0.25, 2.0), 1.0));
    return fails;
}

/* n reproducible pseudo-random values in [-1, 1) */
static void
t_fill(float* p, size_t n) {
    static unsigned long state = 1;
    size_t i;
    for (i = 0; i < n; ++i) {
        state = (state * 1103515245UL + 12345UL) & 0xffffffffUL;
        p[i] = (float)((double)(state >> 8) / 8388608.0 - 1.0);
    }
}

/* n == 2^a 3^b 5^c */
static int
t_is_235(int n) {
    while (n % 2 == 0) {
        n /= 2;
    }
    while (n % 3 == 0) {
        n /= 3;
    }
    while (n % 5 == 0) {
        n /= 5;
    }
    return n == 1;
}

#if PFFFT_TERMINAL_RADIX8
/* n == 4^a 3^b 5^c */
static int
t_is_435(int n) {
    while (n % 4 == 0) {
        n /= 4;
    }
    while (n % 3 == 0) {
        n /= 3;
    }
    while (n % 5 == 0) {
        n /= 5;
    }
    return n == 1;
}
#endif

/* PFFFT_TEST_REQUIRE_WIDE=1 in the environment: the 8-lane backend must be
   tested, a build or CPU without it fails instead of skipping */
static int
t_require_wide(void) {
    const char* v = getenv("PFFFT_TEST_REQUIRE_WIDE");
    return v != NULL && strcmp(v, "1") == 0;
}

/* the bits of a float: equal floats of different signs (+0, -0) differ */
static uint32_t
t_bits(float x) {
    uint32_t u;
    memcpy(&u, &x, sizeof(u));
    return u;
}

/* cos and sin of 2*pi*m/n as twiddle_cos_sin() evaluated them before
   PF_TWIDDLE_DOUBLE: the angle reduced in integers, then long double */
static void
t_twiddle_ld(int m, int n, float* c, float* s) {
    const long double pi_2 = 1.570796326794896619231321691639751442L;
    long q = (4L * m) / n, r = 4L * m - q * n;
    long double x, cx, sx, t;
    if (2 * r <= n) {
        x = pi_2 * (long double)r / n;
        cx = cosl(x);
        sx = sinl(x);
    } else {
        x = pi_2 * (long double)(n - r) / n;
        cx = sinl(x);
        sx = cosl(x);
    }
    switch (q & 3) {
        case 1:
            t = cx;
            cx = -sx;
            sx = t;
            break;
        case 2:
            cx = -cx;
            sx = -sx;
            break;
        case 3:
            t = cx;
            cx = sx;
            sx = -t;
            break;
        default: break;
    }
    *c = (float)cx;
    *s = (float)sx;
}

/* the rounding modes of the twiddle tests: the default (-1) and, only in
   the build with strict floating-point semantics (T_STRICT_FP:
   -frounding-math, /fp:strict), where the compiler keeps the rounding
   mode of run time, the directed ones the C library has. Only this list
   differs between test_pffft_passes_float and test_pffft_twiddles_strict:
   their functions are the same, with the same calls, so that a tool that
   reads both targets together sees one t_test_twiddles(). */
static const int t_twiddle_modes[] = {
    -1,
#if defined(T_STRICT_FP)
#ifdef FE_UPWARD
    FE_UPWARD,
#endif
#ifdef FE_DOWNWARD
    FE_DOWNWARD,
#endif
#ifdef FE_TOWARDZERO
    FE_TOWARDZERO,
#endif
#ifdef FE_TONEAREST
    FE_TONEAREST,
#endif
#endif
};
static const size_t t_twiddle_mode_count = sizeof(t_twiddle_modes) / sizeof(t_twiddle_modes[0]);

/* a backend's twiddle_cos_sin() against t_twiddle_ld(), bit for bit, in
   each mode of t_twiddle_modes, at angles
   where a shortcut would show: plain double differs from long double at
   the first case (m = 3504925, n = 56687040 = 2^6 3^11 5), the axes and
   pi/4 have exact or symmetric values, the long double values of the
   near-midpoint cases lie within 2e-14 (the ones the double path hands
   back to long double) to 1e-11 (the ones it keeps) of a value at which
   the rounding to float changes, next to 1 and to 0.5, and under directed
   rounding a sign applied after the rounding to float changes the result
   in every quadrant but the first (m = 6, n = 16: cosine -sqrt(1/2)) */
static int
t_test_twiddles(void (*fn)(int, int, float*, float*)) {
    static const int cases[][2] = {
        {3504925, 56687040},
        {10666835, 56687040}, /* plain double gives other floats */
        {769, 960000},
        {239231, 960000},     /* cos, sin just below 1, near a midpoint */
        {56683225, 56687040}, /* the same, farther from it */
        {175027, 524880},
        {218633, 524880}, /* sin, cos just above 0.5 */
        {70682, 390625},  /* near a midpoint elsewhere */
        {0, 1024},
        {256, 1024},
        {512, 1024},
        {768, 1024}, /* the axes */
        {128, 1024},
        {127, 1024},
        {129, 1024}, /* pi/4 and both sides */
        {125, 1000},
        {1, 1 << 26},
        {(1 << 24) - 1, 1 << 26}, /* the smallest reduced angles */
        {5, 96},
        {1, 3},
        {2, 5},
        {7, 15}, /* ordinary ones */
        {2, 16},
        {6, 16},
        {10, 16},
        {14, 16}, /* pi/4 in each quadrant */
        {5, 16},
        {9, 16},
        {13, 16}, /* other quadrants */
    };
    const int saved = fegetround();
    int fails = 0;
    size_t i, k;
    for (k = 0; k < t_twiddle_mode_count; ++k) {
        const int mode = t_twiddle_modes[k];
        if (mode >= 0 && fesetround(mode) != 0) {
            continue; /* not supported here */
        }
        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            const int m = cases[i][0], n = cases[i][1];
            float c, s, rc, rs;
            fn(m, n, &c, &s);
            t_twiddle_ld(m, n, &rc, &rs);
            if (t_bits(c) != t_bits(rc) || t_bits(s) != t_bits(rs)) {
                printf("  (rounding mode %d: twiddle_cos_sin(%d, %d): %a %a, long double %a %a)\n", mode, m, n,
                       (double)c, (double)s, (double)rc, (double)rs);
                ++fails;
            }
        }
        (void)fesetround(saved);
    }
    return fails;
}

/*
  The backend sections of test_pffft_passes_impl.h. Each inclusion needs:
    T_LANES      floats per vector
    T_V          the vector type
    T_FN(name)   the static function `name` of that backend
    T_FUSED      1 when the backend has the fused layout passes
                 (PF_FUSED_LAYOUT: passf*_il_ps, passf4_ol_ps, ...)
    T_NAME(name) the name of a test function for that backend
  and undefines them at its end.
*/
#define T_LANES      SIMD_SZ
#define T_V          v4sf
#define T_FN(name)   name
#define T_FUSED      (SIMD_SZ == 4)
#define T_NAME(name) name##_native
#include "test_pffft_passes_impl.h"

#if defined(PFFFT_WIDE) && PFFFT_WIDE && !defined(PFFFT_WIDE_SEPARATE)
#define T_TEST_W8    1
#define T_LANES      8
#define T_V          pffft_v8sf
#define T_FN(name)   pffft_w8_##name
#define T_FUSED      1
#define T_NAME(name) name##_w8
#include "test_pffft_passes_impl.h"
#else
#define T_TEST_W8 0
#endif

/* The twiddles of a whole setup against t_twiddle_ld(), bit for bit: those
   between the lanes, exp(-2 pi i (m + 1) k / N) for the lanes m + 1 of the
   vector pairs k, and those of every pass, by the plan the setup has. The
   passes of a real transform start their legs at the second element and
   leave the last one or two values of a leg unset, as FFTPACK does; the
   complex ones have every element (and one more pair, which nothing
   reads). */
static int
t_check_setup_twiddles(const PFFFT_Setup* s, const char* backend) {
    const int N = s->N, lanes = pffft_setup_simd_size(s), n = N / lanes, cplx = s->transform == PFFFT_COMPLEX;
    const float* wa = s->twiddle;
    int fails = 0, k, m, j, f, i, l1 = 1, bad = 0;
    float c, sn;
    for (k = 0; lanes > 1 && k < s->Ncvec; ++k) {
        for (m = 0; m < lanes - 1; ++m) {
            const float* e = s->e + (size_t)(2 * (k / lanes * (lanes - 1) + m)) * lanes + k % lanes;
            t_twiddle_ld((m + 1) * k, N, &c, &sn);
            bad += t_bits(e[0]) != t_bits(c) || t_bits(e[lanes]) != t_bits(-sn);
        }
    }
    for (f = 0; f < s->ifac[1] - (cplx ? 0 : 1); ++f) {
        const int ip = s->ifac[2 + f], ido = n / (l1 * ip);
        for (j = 1; j < ip; ++j) {
            const int first = cplx ? 0 : 1, count = cplx ? ido : (ido - 1) / 2;
            for (i = 0; i < count; ++i) {
                t_twiddle_ld((first + i) * j * l1, n, &c, &sn);
                bad += t_bits(wa[(ptrdiff_t)(2 * i)]) != t_bits(c) || t_bits(wa[2 * i + 1]) != t_bits(sn);
            }
            wa += cplx ? 2 * ido : ido;
        }
        l1 *= ip;
    }
    if (bad) {
        printf("  (%s %s N = %d: %d twiddles differ)\n", backend, cplx ? "complex" : "real", N, bad);
    }
    fails += T_CHECK(bad == 0);
    return fails;
}

/* Whole setups in each mode of t_twiddle_modes, to 2048 points and some
   larger ones, in the others than the default to 512. Every valid size must
   have its native setup and, where the CPU has the 8-lane backend, every one
   that is a multiple of 64 (complex) or 128 (real) its 8-lane one, which is
   checked in the other modes only where it is compiled here, with the same
   strict semantics. */
static int
test_setup_twiddles(void) {
    static const int large[] = {65536, 98304, 122880, 1 << 20};
    const int saved = fegetround();
    PFFFT_Setup* s = pffft_internal_new_setup(64, PFFFT_COMPLEX, PFFFT_BACKEND_W8);
    const int wide = s != NULL;
    int fails = T_CHECK(wide || !t_require_wide()), t, b, i;
    size_t k;
    if (s) {
        pffft_destroy_setup(s);
    }
    for (k = 0; k < t_twiddle_mode_count; ++k) {
        const int mode = t_twiddle_modes[k], all = mode < 0;
        const int below = all ? 2048 : 512, sizes = below + (all ? (int)(sizeof(large) / sizeof(large[0])) : 0);
        if (mode >= 0 && fesetround(mode) != 0) {
            continue; /* not supported here */
        }
        for (t = 0; t < 2; ++t) {
            const pffft_transform_t type = t ? PFFFT_REAL : PFFFT_COMPLEX;
            for (b = 0; b < (all || T_TEST_W8 ? 2 : 1); ++b) {
                for (i = 0; i < sizes; ++i) {
                    const int n = i < below ? i + 1 : large[i - below];
                    if (!pffft_is_valid_size(n, type) || (b && (!wide || n % (t ? 128 : 64) != 0))) {
                        continue;
                    }
                    s = pffft_internal_new_setup(n, type, b ? PFFFT_BACKEND_W8 : PFFFT_BACKEND_NATIVE);
                    fails += T_CHECK(s && pffft_setup_simd_size(s) == (b ? 8 : SIMD_SZ));
                    if (s) {
                        fails += t_check_setup_twiddles(s, b ? "8-lane" : "native");
                        pffft_destroy_setup(s);
                    }
                }
            }
        }
        (void)fesetround(saved);
    }
    return fails;
}

/* a setup evaluates each angle of the first octant at most once: 33 for 256
   complex points, which need 255 roots between the lanes and more in the
   passes */
static int
test_setup_evaluations(void) {
    int fails = 0, b;
    for (b = 0; b < (T_TEST_W8 ? 2 : 1); ++b) {
        PFFFT_Setup* s;
        t_cosines = 0;
        s = pffft_internal_new_setup(256, PFFFT_COMPLEX, b ? PFFFT_BACKEND_W8 : PFFFT_BACKEND_NATIVE);
        if (s) { /* (an 8-lane one where the CPU has it) */
            fails += T_CHECK(t_cosines > 0 && t_cosines <= 256 / 8 + 1);
            pffft_destroy_setup(s);
        }
    }
    return fails;
}

#if PFFFT_SHORT
/* The setups of the shortest lengths run their functions in every mode, with
   and without a work buffer, not the general code, whose results would be
   the same: the functions do not read the plan, so without its passes (and
   without its length, by which the general code goes too) such a setup gives
   what it gave before. */
static int
test_short_runs(void) {
    static const int lengths[][2] = {{16, 1}, {32, 1}, {48, 1}, {64, 1}, {32, 0}, {64, 0}, {96, 0}, {128, 0}, {256, 0}};
    float *x = t_alloc(256), *y = t_alloc(256), *z = t_alloc(256), *work = t_alloc(256);
    int fails = T_CHECK(x && y && z && work), i, mode;
    for (i = 0; !fails && i < (int)(sizeof(lengths) / sizeof(lengths[0])); ++i) {
        const int N = lengths[i][0], cplx = lengths[i][1], len = cplx ? 2 * N : N;
        PFFFT_Setup* s = pffft_internal_new_setup(N, cplx ? PFFFT_COMPLEX : PFFFT_REAL,
                                                  PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_V3 | PFFFT_BACKEND_NO_PREFETCH
                                                      | PFFFT_BACKEND_NO_LINES | PFFFT_BACKEND_BREADTH_FIRST);
        if (s && s->ifac[1] == 2 && s->ifac[2] == 3 && !cplx) {
            /* (real 96 is 3, 8 with a lower PFFFT_REAL_RADIX6_MAX_BYTES) */
            fails += T_CHECK(N == 96 && 4ull * 96 > (unsigned long long)(PFFFT_REAL_RADIX6_MAX_BYTES)
                             && pffft_internal_short(s) == 0);
            pffft_destroy_setup(s);
            continue;
        }
        fails += T_CHECK(s && pffft_internal_short(s) == i + 1);
        if (s) {
            /* a function is for its plan alone: not for one with another
               first or last factor, one pass less or one more */
            const int passes = s->ifac[1], first = s->ifac[2], last = s->ifac[1 + passes];
            fails += T_CHECK(pffft_short_number(s) == i + 1);
            s->ifac[2] = first == 3 ? 4 : 3;
            fails += T_CHECK(pffft_short_number(s) == 0);
            s->ifac[2] = first;
            s->ifac[1 + passes] = last == 5 ? 4 : 5;
            fails += T_CHECK(pffft_short_number(s) == 0);
            s->ifac[1 + passes] = last;
            s->ifac[1] = passes - 1;
            fails += T_CHECK(pffft_short_number(s) == 0);
            s->ifac[1] = passes + 1;
            s->ifac[2 + passes] = 2;
            fails += T_CHECK(pffft_short_number(s) == 0);
            s->ifac[2 + passes] = 0;
            s->ifac[1] = passes;
        }
        for (mode = 0; s && mode < 16; ++mode) {
            const pffft_direction_t d = mode & 1 ? PFFFT_BACKWARD : PFFFT_FORWARD;
            void (*fn)(const PFFFT_Setup*, const float*, float*, float*, pffft_direction_t) =
                mode & 2 ? pffft_transform_ordered : pffft_transform;
            float* w = mode & 8 ? NULL : work;
            const int passes = s->ifac[1], ncvec = s->Ncvec;
            int same;
            t_fill(x, len);
            memcpy(y, x, (size_t)len * sizeof(float));
            memcpy(z, x, (size_t)len * sizeof(float));
            fn(s, mode & 4 ? y : x, y, w, d);
            s->ifac[1] = 0;
            s->Ncvec = 0;
            fn(s, mode & 4 ? z : x, z, w, d);
            s->ifac[1] = passes;
            s->Ncvec = ncvec;
            same = memcmp(y, z, (size_t)len * sizeof(float)) == 0;
            if (!same) {
                printf("  (%s N = %d, mode %d: not the function of its own)\n", cplx ? "complex" : "real", N, mode);
            }
            fails += T_CHECK(same);
        }
        pffft_destroy_setup(s);
    }
    pffft_aligned_free(x);
    pffft_aligned_free(y);
    pffft_aligned_free(z);
    pffft_aligned_free(work);
    return fails;
}
#endif

/* the public API, each backend */
#define T_SETUP             PFFFT_Setup
#define T_DESTROY           pffft_destroy_setup
#define T_TRANSFORM         pffft_transform
#define T_TRANSFORM_ORDERED pffft_transform_ordered

/* forward then backward, and in place against out of place, for setup s */
static int
t_round_trip(const T_SETUP* s, int N, pffft_transform_t t, const char* backend) {
    const int len = t == PFFFT_COMPLEX ? 2 * N : N;
    const char* what = t == PFFFT_COMPLEX ? "complex" : "real";
    float *x = t_alloc(len), *y = t_alloc(len), *z = t_alloc(len);
    float *ref = t_alloc(len), *buf = t_alloc(len), *work = t_alloc(len);
    int fails = 0, i, ordered, dir;
    double num = 0, den = 0, err, limit = 4 * T_EPS * (log((double)N) / log(2.0));
    if (!x || !y || !z || !ref || !buf || !work) {
        fails += T_CHECK(x && y && z && ref && buf && work);
        goto done;
    }
    t_fill(x, len);
    T_TRANSFORM(s, x, y, work, PFFFT_FORWARD);
    T_TRANSFORM(s, y, z, work, PFFFT_BACKWARD);
    for (i = 0; i < len; ++i) {
        double d = (double)z[i] / N - (double)x[i];
        num += d * d;
        den += (double)x[i] * (double)x[i];
    }
    err = sqrt(num / den);
    if (!t_within(err, limit)) {
        printf("  (%s %s N = %d: round-trip error %g > %g)\n", backend, what, N, err, limit);
    }
    fails += T_CHECK(t_within(err, limit));
    for (ordered = 0; ordered < 2; ++ordered) {
        for (dir = 0; dir < 2; ++dir) {
            const pffft_direction_t d = dir ? PFFFT_BACKWARD : PFFFT_FORWARD;
            const float* in = dir ? y : x;
            int same;
            memcpy(buf, in, len * sizeof(float));
            if (ordered) {
                T_TRANSFORM_ORDERED(s, in, ref, work, d);
                T_TRANSFORM_ORDERED(s, buf, buf, work, d);
            } else {
                T_TRANSFORM(s, in, ref, work, d);
                T_TRANSFORM(s, buf, buf, work, d);
            }
            same = memcmp(buf, ref, len * sizeof(float)) == 0;
            if (!same) {
                printf("  (%s %s N = %d, %s %s: in place differs from out of place)\n", backend, what, N,
                       ordered ? "ordered" : "unordered", dir ? "backward" : "forward");
            }
            fails += T_CHECK(same);
        }
    }
done:
    t_free(x);
    t_free(y);
    t_free(z);
    t_free(ref);
    t_free(buf);
    t_free(work);
    return fails;
}

/* sizes above the range of the accuracy test, powers of two and mixed radix */
static int
test_public_round_trip(void) {
    static const int sizes[] = {1 << 20, 1 << 21, 921600}; /* 921600 = 2^12 3^2 5^2 */
    int fails = 0, is, it;
    int w8_missing = 0;
    for (is = 0; is < (int)(sizeof(sizes) / sizeof(sizes[0])); ++is) {
        for (it = 0; it < 2; ++it) {
            const int N = sizes[is];
            const pffft_transform_t t = it ? PFFFT_REAL : PFFFT_COMPLEX;
            T_SETUP* s;
            s = pffft_internal_new_setup(N, t, PFFFT_BACKEND_NATIVE);
            fails += T_CHECK(s != NULL);
            if (s) {
                fails += t_round_trip(s, N, t, "native");
                T_DESTROY(s);
            }
            /* NULL: the 8-lane backend is not in this build or not supported by
         this CPU */
            s = pffft_internal_new_setup(N, t, PFFFT_BACKEND_W8);
            if (s) {
                fails += t_round_trip(s, N, t, "8-lane");
                T_DESTROY(s);
            } else {
                ++w8_missing;
            }
        }
    }
    if (w8_missing && t_require_wide()) {
        printf("FAIL: public round trip: no 8-lane setup, which PFFFT_TEST_REQUIRE_WIDE=1 requires\n");
        ++fails;
    } else if (w8_missing) {
        printf("8-lane backend: not available, its public round trips are skipped\n");
    }
    return fails;
}

#if defined(PFFFT_WIDE) && PFFFT_WIDE
/* 8-lane complex transforms in place at even pass counts (N / 8 = 24, 40,
   192, 512: plans 3,8 / 5,8 / 3,4,4,4 / 4,4,4,8 with the default
   switches), with work == NULL and the buffer 16 bytes past a 64-byte
   boundary, the least alignment the API allows: the bits of the aligned
   out-of-place transform with a work buffer */
static int
test_public_inplace_misaligned(void) {
    static const int sizes[] = {192, 320, 1536, 4096};
    int fails = 0, is;
    for (is = 0; is < (int)(sizeof(sizes) / sizeof(sizes[0])); ++is) {
        const int N = sizes[is], len = 2 * N;
        PFFFT_Setup* s = pffft_internal_new_setup(N, PFFFT_COMPLEX, PFFFT_BACKEND_W8);
        float *x, *ref, *work, *base, *buf;
        int ordered, dir;
        if (!s) {
            continue; /* the CPU cannot run the 8-lane backend */
        }
        x = t_alloc(len);
        ref = t_alloc(len);
        work = t_alloc(len);
        base = t_alloc(len + 16 / sizeof(float));
        if (!x || !ref || !work || !base) {
            fails += T_CHECK(x && ref && work && base);
            goto next;
        }
        buf = (float*)((char*)base + 16);
        t_fill(x, len);
        for (ordered = 0; ordered < 2; ++ordered) {
            for (dir = 0; dir < 2; ++dir) {
                const pffft_direction_t d = dir ? PFFFT_BACKWARD : PFFFT_FORWARD;
                int same;
                memcpy(buf, x, len * sizeof(float));
                if (ordered) {
                    pffft_transform_ordered(s, x, ref, work, d);
                    pffft_transform_ordered(s, buf, buf, NULL, d);
                } else {
                    pffft_transform(s, x, ref, work, d);
                    pffft_transform(s, buf, buf, NULL, d);
                }
                same = memcmp(buf, ref, len * sizeof(float)) == 0;
                if (!same) {
                    printf("  (8-lane complex N = %d, %s %s: in place at 16 mod 64 bytes differs)\n", N,
                           ordered ? "ordered" : "unordered", dir ? "backward" : "forward");
                }
                fails += T_CHECK(same);
            }
        }
    next:
        t_free(x);
        t_free(ref);
        t_free(work);
        t_free(base);
        pffft_destroy_setup(s);
    }
    return fails;
}
#endif

#if PFFFT_SPLIT && (SIMD_SZ == 4) && T_DEFAULT_SPLIT_LIMITS
/* the split limits of the Cortex-A53 class as measured (none, written out
   here), through the plan and split-depth logic of the setups
   (pffft_split_plan(), pffft_split_depth()), which allocate nothing: real
   and complex sizes up to 16 and 30.5 MiB that a limit near the L2 size,
   such as 279936 bytes (one candidate of the measurement, an example of a
   finite limit here), would split once or twice are not split with the
   class's limits */
static int
test_a53_split_limits(void) {
    static const struct {
        int n;
        pffft_transform_t t;
    } cases[] = {
        {81920, PFFFT_REAL},    {393216, PFFFT_REAL},   {1048576, PFFFT_REAL},    {4194304, PFFFT_REAL},
        {49152, PFFFT_COMPLEX}, {96000, PFFFT_COMPLEX}, {1024000, PFFFT_COMPLEX}, {4000000, PFFFT_COMPLEX},
    };

    const unsigned long long near_l2 = 279936;
    int fails = 0;
    size_t i;
    fails += T_CHECK(pffft_split_max_bytes(PFFFT_REAL, PFFFT_SPLIT_CPU_ARM_A53) == ~0ull);
    fails += T_CHECK(pffft_split_max_bytes(PFFFT_COMPLEX, PFFFT_SPLIT_CPU_ARM_A53) == ~0ull);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const pffft_transform_t t = cases[i].t;
        const unsigned long long bytes = pffft_array_bytes(cases[i].n, t);
        int first = 0, eligible = 0;
        const int nf = pffft_split_plan(cases[i].n, t, 4, &first, &eligible);
        /* a split plan, which a finite limit would split */
        fails += T_CHECK(nf > 2 && eligible && pffft_split_depth(bytes, nf, first, eligible, near_l2) > 0);
        fails += T_CHECK(
            pffft_split_depth(bytes, nf, first, eligible, pffft_split_max_bytes(t, PFFFT_SPLIT_CPU_ARM_A53)) == 0);
    }
    return fails;
}
#endif

/* whether the 8-lane codelets of this translation unit can be tested: 1
   if so; else 0, and a failure added to *fails where
   PFFFT_TEST_REQUIRE_WIDE=1 requires them (with PFFFT_WIDE_SEPARATE the
   codelets are in another translation unit; the public round trips cover
   the backend) */
static int
t_wide_testable(int* fails) {
#if T_TEST_W8
    unsigned long long l2;
    int vendor;
    pffft_x86_cpu_ops ops;
    pffft_x86_this_cpu(&ops);
    if (pffft_wide_cpu_class_of(&ops, &l2, &vendor) >= 0) {
        return 1;
    }
    if (t_require_wide()) {
        printf("FAIL: the 8-lane backend is not supported by this CPU, and PFFFT_TEST_REQUIRE_WIDE=1 requires its "
               "tests\n");
        ++*fails;
    } else {
        printf("8-lane backend: not supported by this CPU, its tests are skipped\n");
    }
#elif !defined(PFFFT_WIDE_SEPARATE)
    if (t_require_wide()) {
        printf("FAIL: the 8-lane backend is not in this build, and PFFFT_TEST_REQUIRE_WIDE=1 requires its tests\n");
        ++*fails;
    }
#else
    (void)fails;
#endif
    return 0;
}

/* --twiddles: only twiddle_cos_sin(), twiddle_root() and the twiddles of
   setups against the long double evaluation, for every backend here (all
   rounding modes in the T_STRICT_FP build), with the 8-lane one required as
   by the full test */
static int
test_twiddles_only(void) {
    int fails = t_test_twiddles(twiddle_cos_sin) + test_roots_native();
    if (t_wide_testable(&fails)) {
#if T_TEST_W8
        fails += t_test_twiddles(pffft_w8_twiddle_cos_sin) + test_roots_w8();
#endif
    }
    fails += test_setup_twiddles() + test_setup_evaluations();
    printf("%s\n", fails ? "twiddle check(s) failed" : "all twiddle checks passed");
    return fails ? 1 : 0;
}

int
main(int argc, char** argv) {
    int fails = 0;
    if (argc == 2 && strcmp(argv[1], "--twiddles") == 0) {
        return test_twiddles_only();
    }
    if (argc != 1) {
        printf("usage: %s [--twiddles]\n", argv[0]);
        return 2;
    }
    printf("terminal radix 8: %d, in-place first pass: %d, backend %s x%d\n", PFFFT_TERMINAL_RADIX8,
           PFFFT_INPLACE_FIRST_PASS, VARCH, SIMD_SZ);
    fails += test_tolerance();
#if PFFFT_SPLIT && (SIMD_SZ == 4) && T_DEFAULT_SPLIT_LIMITS
    fails += test_a53_split_limits();
#endif
    fails += run_backend_tests_native();
    if (t_wide_testable(&fails)) {
#if T_TEST_W8
        fails += run_backend_tests_w8();
#endif
    }
    fails += test_setup_twiddles() + test_setup_evaluations();
    fails += test_public_round_trip();
#if PFFFT_SHORT
    fails += test_short_runs();
#endif
#if defined(PFFFT_WIDE) && PFFFT_WIDE
    fails += test_public_inplace_misaligned();
#endif
    if (fails) {
        printf("%d check(s) failed\n", fails);
        return 1;
    }
    printf("all checks passed\n");
    return 0;
}
