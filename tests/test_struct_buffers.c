// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
 */

/*
  Buffers that are members of the caller's structs, with the library compiled
  together with the caller (T_UNITY: this file includes the implementation;
  otherwise the build links it with link-time optimization). Written after the
  test of the same name by Marton Danoczy in PFFFT
  (https://github.com/marton78/pffft).

  The library reads and writes float buffers through its vector type and
  through v4sf_union. Where those are structs or unions that may not alias
  the caller's struct, GCC concluded that a call neither read nor wrote a
  buffer held in such a struct: it removed the caller's copy into an input as
  a dead store, and read back an output's old values after the call. Each
  case here hands every public buffer function a member of a struct of the
  caller's own -- a copy made just before the call (input side), a
  zero-filled one read at fixed indices after it (output side), and one used
  for input and output (in place) -- and compares the bits with the same
  call on separately allocated buffers. Outputs are read one value at a time
  at constant indices, where the compiler can forward a stale value.

  Setups: small ones (real 128, complex 64) and scheduled ones (real 512,
  complex 1024 and 2048) on every backend the build has: split, depth first
  and prefetching native setups with the native code (not the 4-lane FMA
  transforms, which are compiled apart from the caller), 8-lane ones, and
  4-lane FMA ones. Each setup's lane count, arithmetic and schedule are
  checked against the requested backend and what the build and the plan
  allow, and a lane store and load through v4sf_union (the library's vector
  headers, also in the LTO builds) are checked on their own.

  PFFFT_TEST_REQUIRE_WIDE=1 makes a missing 8-lane backend a failure, and
  PFFFT_TEST_REQUIRE_V3=1 missing 4-lane FMA transforms, except in builds
  of the scalar code (T_FORCED_SCALAR).
*/

/* as pffft.c: the Arm CPU identification of Linux AArch64 builds needs it */
#if defined(__linux__) && defined(__aarch64__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef T_UNITY
#include "pffft_impl.h"
#else
#include "pffft.h"
#include "pffft_internal.h"
/* the vector types and the schedule switches of the build, as pffft.c sees
   them (its definitions are the test's) */
#define ALWAYS_INLINE(return_type) inline return_type
#include "simd/pf_float.h"
#include "pffft_pass_config.h"
#include "pffft_wide_config.h"
#endif

/* the attribute itself, where the compiler can tell (GCC 9 and later, and
   any compiler with __builtin_has_attribute): a build without strict
   aliasing (Debug, -fno-strict-aliasing) passes the cases below without it */
#ifdef __has_builtin
#if __has_builtin(__builtin_has_attribute)
#define T_HAS_ATTRIBUTE 1
#endif
#endif
#if !defined(T_HAS_ATTRIBUTE) && defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 9
#define T_HAS_ATTRIBUTE 1
#endif
#ifdef T_HAS_ATTRIBUTE
typedef char t_union_may_alias[__builtin_has_attribute(v4sf_union, __may_alias__) ? 1 : -1];
#if defined(PFFFT_SIMD_DISABLE) && SIMD_SZ == 4 /* four scalar lanes: the vector is a struct */
typedef char t_vector_may_alias[__builtin_has_attribute(v4sf, __may_alias__) ? 1 : -1];
#endif
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#define T_NOINLINE __declspec(noinline)
#define T_ALIGN16  __declspec(align(16))
#elif defined(__GNUC__) || defined(__clang__)
#define T_NOINLINE __attribute__((noinline))
#define T_ALIGN16  __attribute__((aligned(16)))
#else
#define T_NOINLINE
#define T_ALIGN16
#endif

#define T_SMALL 128  /* floats: real 128, complex 64 */
#define T_LARGE 4096 /* floats: real 512, complex 2048 */

/* the caller's structs; aligned as the API asks of every buffer */
typedef struct {
    T_ALIGN16 float x[T_SMALL];
} t_small;

typedef struct {
    T_ALIGN16 float x[T_LARGE];
} t_large;

/* the operations, each called on (in, out) */
enum {
    OP_FORWARD,
    OP_FORWARD_WORK,
    OP_BACKWARD,
    OP_ORDERED_FORWARD,
    OP_ORDERED_BACKWARD,
    OP_REORDER_FORWARD,
    OP_REORDER_BACKWARD,
    OP_ZCONVOLVE_ACCUMULATE,
    OP_ZCONVOLVE_SCALE,
    OP_ZCONVOLVE,
    OP_ZCONVERT_ZP,
    OP_ZCONVOLVE_ZP,
    OP_COUNT,
};

static const char* const op_names[OP_COUNT] = {
    "transform forward",  "transform forward (work)",
    "transform backward", "ordered forward",
    "ordered backward",   "zreorder forward",
    "zreorder backward",  "zconvolve_accumulate",
    "zconvolve_scale",    "zconvolve",
    "zconvert_zp",        "zconvolve_zp",
};

/* the inputs of a setup: a signal, its unordered and ordered spectra, and a
   zero-phase spectrum (real setups), as structs of both sizes, so that the
   cases copy them by struct assignment, as callers do (a memcpy is not a
   store of the struct's type) */
enum { SRC_SIGNAL, SRC_SPEC, SRC_OSPEC, SRC_ZP, SRC_COUNT };

static t_large g_large[SRC_COUNT];
static t_small g_small[SRC_COUNT];
static float* g_work;

static int
op_in_place(int op) {
    return op != OP_REORDER_FORWARD && op != OP_REORDER_BACKWARD;
}

static int
op_source(int op) {
    switch (op) {
        case OP_FORWARD:
        case OP_FORWARD_WORK:
        case OP_ORDERED_FORWARD: return SRC_SIGNAL;
        case OP_ORDERED_BACKWARD:
        case OP_REORDER_BACKWARD: return SRC_OSPEC;
        case OP_ZCONVOLVE_ZP: return SRC_ZP;
        default: return SRC_SPEC;
    }
}

/* the call itself; inlined into each case, so that the caller's struct and
   the library's accesses meet in one function */
#if defined(_MSC_VER) && !defined(__clang__)
#define T_ALWAYS_INLINE static __forceinline
#elif defined(__GNUC__) || defined(__clang__)
#define T_ALWAYS_INLINE static inline __attribute__((always_inline))
#else
#define T_ALWAYS_INLINE static
#endif

T_ALWAYS_INLINE void
run_op(const PFFFT_Setup* s, int op, const float* in, float* out) {
    switch (op) {
        case OP_FORWARD: pffft_transform(s, in, out, NULL, PFFFT_FORWARD); break;
        case OP_FORWARD_WORK: pffft_transform(s, in, out, g_work, PFFFT_FORWARD); break;
        case OP_BACKWARD: pffft_transform(s, in, out, NULL, PFFFT_BACKWARD); break;
        case OP_ORDERED_FORWARD: pffft_transform_ordered(s, in, out, NULL, PFFFT_FORWARD); break;
        case OP_ORDERED_BACKWARD: pffft_transform_ordered(s, in, out, NULL, PFFFT_BACKWARD); break;
        case OP_REORDER_FORWARD: pffft_zreorder(s, in, out, PFFFT_FORWARD); break;
        case OP_REORDER_BACKWARD: pffft_zreorder(s, in, out, PFFFT_BACKWARD); break;
        case OP_ZCONVOLVE_ACCUMULATE: pffft_zconvolve_accumulate(s, in, in, out, 1.0f); break;
        case OP_ZCONVOLVE_SCALE: pffft_zconvolve_scale(s, in, in, out, 0.5f); break;
        case OP_ZCONVOLVE: pffft_zconvolve(s, in, in, out); break;
        case OP_ZCONVERT_ZP: (void)pffft_zconvert_zp(s, in, out, 1.0f); break;
        default: (void)pffft_zconvolve_zp(s, in, in, out); break;
    }
}

/* the fixed indices read after a call */
#define T_PICK_COUNT 32
#define T_PICK_HEAD(r, o)                                                                                              \
    do {                                                                                                               \
        (r)[0] = (o)[0];                                                                                               \
        (r)[1] = (o)[1];                                                                                               \
        (r)[2] = (o)[2];                                                                                               \
        (r)[3] = (o)[3];                                                                                               \
        (r)[4] = (o)[4];                                                                                               \
        (r)[5] = (o)[5];                                                                                               \
        (r)[6] = (o)[6];                                                                                               \
        (r)[7] = (o)[7];                                                                                               \
        (r)[8] = (o)[8];                                                                                               \
        (r)[9] = (o)[9];                                                                                               \
        (r)[10] = (o)[12];                                                                                             \
        (r)[11] = (o)[15];                                                                                             \
        (r)[12] = (o)[16];                                                                                             \
        (r)[13] = (o)[31];                                                                                             \
        (r)[14] = (o)[32];                                                                                             \
        (r)[15] = (o)[33];                                                                                             \
        (r)[16] = (o)[48];                                                                                             \
        (r)[17] = (o)[63];                                                                                             \
        (r)[18] = (o)[64];                                                                                             \
        (r)[19] = (o)[65];                                                                                             \
        (r)[20] = (o)[80];                                                                                             \
        (r)[21] = (o)[95];                                                                                             \
        (r)[22] = (o)[96];                                                                                             \
    } while (0)
/* and the last nine of a small buffer, or nine near the end of real 512 */
#define T_PICK_SMALL(r, o)                                                                                             \
    do {                                                                                                               \
        T_PICK_HEAD(r, o);                                                                                             \
        (r)[23] = (o)[119];                                                                                            \
        (r)[24] = (o)[120];                                                                                            \
        (r)[25] = (o)[121];                                                                                            \
        (r)[26] = (o)[122];                                                                                            \
        (r)[27] = (o)[123];                                                                                            \
        (r)[28] = (o)[124];                                                                                            \
        (r)[29] = (o)[125];                                                                                            \
        (r)[30] = (o)[126];                                                                                            \
        (r)[31] = (o)[127];                                                                                            \
    } while (0)
#define T_PICK_LARGE(r, o)                                                                                             \
    do {                                                                                                               \
        T_PICK_HEAD(r, o);                                                                                             \
        (r)[23] = (o)[255];                                                                                            \
        (r)[24] = (o)[256];                                                                                            \
        (r)[25] = (o)[503];                                                                                            \
        (r)[26] = (o)[506];                                                                                            \
        (r)[27] = (o)[507];                                                                                            \
        (r)[28] = (o)[508];                                                                                            \
        (r)[29] = (o)[509];                                                                                            \
        (r)[30] = (o)[510];                                                                                            \
        (r)[31] = (o)[511];                                                                                            \
    } while (0)

/* the six cases of an operation, with the operation a constant in each:
   the input side (a copy of the caller's struct, dead after the call), the
   output side (a zero-filled struct read at fixed indices) and in place (one
   struct for input and output), on small and large structs */
T_ALWAYS_INLINE void
small_input(const PFFFT_Setup* s, int op, float* out) {
    t_small in = g_small[op_source(op)];
    run_op(s, op, in.x, out);
}

T_ALWAYS_INLINE void
large_input(const PFFFT_Setup* s, int op, float* out) {
    t_large in = g_large[op_source(op)];
    run_op(s, op, in.x, out);
}

T_ALWAYS_INLINE void
small_output(const PFFFT_Setup* s, int op, float* r) {
    t_small out = {{0}};
    run_op(s, op, g_small[op_source(op)].x, out.x);
    T_PICK_SMALL(r, out.x);
}

T_ALWAYS_INLINE void
large_output(const PFFFT_Setup* s, int op, float* r) {
    t_large out = {{0}};
    run_op(s, op, g_large[op_source(op)].x, out.x);
    T_PICK_LARGE(r, out.x);
}

T_ALWAYS_INLINE void
small_in_place(const PFFFT_Setup* s, int op, float* r) {
    t_small io = g_small[op_source(op)];
    run_op(s, op, io.x, io.x);
    T_PICK_SMALL(r, io.x);
}

T_ALWAYS_INLINE void
large_in_place(const PFFFT_Setup* s, int op, float* r) {
    t_large io = g_large[op_source(op)];
    run_op(s, op, io.x, io.x);
    T_PICK_LARGE(r, io.x);
}

typedef void (*t_side_fn)(const PFFFT_Setup* s, float* r);

typedef struct {
    t_side_fn small_input, large_input, small_output, large_output, small_in_place, large_in_place;
} t_sides;

/* the six cases of operation OP as functions of their own, NAME_* */
#define T_SIDES(NAME, OP)                                                                                              \
    static T_NOINLINE void NAME##_small_input(const PFFFT_Setup* s, float* r) { small_input(s, OP, r); }               \
    static T_NOINLINE void NAME##_large_input(const PFFFT_Setup* s, float* r) { large_input(s, OP, r); }               \
    static T_NOINLINE void NAME##_small_output(const PFFFT_Setup* s, float* r) { small_output(s, OP, r); }             \
    static T_NOINLINE void NAME##_large_output(const PFFFT_Setup* s, float* r) { large_output(s, OP, r); }             \
    static T_NOINLINE void NAME##_small_in_place(const PFFFT_Setup* s, float* r) { small_in_place(s, OP, r); }         \
    static T_NOINLINE void NAME##_large_in_place(const PFFFT_Setup* s, float* r) { large_in_place(s, OP, r); }
#define T_SIDES_ENTRY(NAME)                                                                                            \
    {NAME##_small_input,  NAME##_large_input,    NAME##_small_output,                                                  \
     NAME##_large_output, NAME##_small_in_place, NAME##_large_in_place}

T_SIDES(forward, OP_FORWARD)
T_SIDES(forward_work, OP_FORWARD_WORK)
T_SIDES(backward, OP_BACKWARD)
T_SIDES(ordered_forward, OP_ORDERED_FORWARD)
T_SIDES(ordered_backward, OP_ORDERED_BACKWARD)
T_SIDES(reorder_forward, OP_REORDER_FORWARD)
T_SIDES(reorder_backward, OP_REORDER_BACKWARD)
T_SIDES(zconvolve_accumulate, OP_ZCONVOLVE_ACCUMULATE)
T_SIDES(zconvolve_scale, OP_ZCONVOLVE_SCALE)
T_SIDES(zconvolve, OP_ZCONVOLVE)
T_SIDES(zconvert_zp, OP_ZCONVERT_ZP)
T_SIDES(zconvolve_zp, OP_ZCONVOLVE_ZP)

static const t_sides g_sides[OP_COUNT] = {
    T_SIDES_ENTRY(forward),          T_SIDES_ENTRY(forward_work),         T_SIDES_ENTRY(backward),
    T_SIDES_ENTRY(ordered_forward),  T_SIDES_ENTRY(ordered_backward),     T_SIDES_ENTRY(reorder_forward),
    T_SIDES_ENTRY(reorder_backward), T_SIDES_ENTRY(zconvolve_accumulate), T_SIDES_ENTRY(zconvolve_scale),
    T_SIDES_ENTRY(zconvolve),        T_SIDES_ENTRY(zconvert_zp),          T_SIDES_ENTRY(zconvolve_zp),
};

static int
same_bits(const float* a, const float* b, int n) {
    return memcmp(a, b, sizeof(float) * (size_t)n) == 0;
}

static int g_fails;

static void
report(const char* label, int op, const char* side) {
    printf("FAIL: %s: %s, %s\n", label, op_names[op], side);
    ++g_fails;
}

/* every operation on every side, for a setup whose buffers have n floats */
static void
check_setup(const PFFFT_Setup* s, const char* label, int n, float* ref, float* got) {
    const int large = n > T_SMALL;
    float want[T_PICK_COUNT], have[T_PICK_COUNT];
    int op;
    for (op = 0; op < OP_COUNT; ++op) {
        const float* src = g_large[op_source(op)].x;
        if ((op == OP_ZCONVERT_ZP || op == OP_ZCONVOLVE_ZP) && pffft_zconvert_zp(s, src, ref, 1.0f) != 0) {
            continue; /* complex setups have no zero-phase spectrum */
        }
        memset(ref, 0, sizeof(float) * (size_t)n);
        run_op(s, op, src, ref);

        memset(got, 0, sizeof(float) * (size_t)n);
        (large ? g_sides[op].large_input : g_sides[op].small_input)(s, got);
        if (!same_bits(got, ref, n)) {
            report(label, op, "input in the caller's struct");
        }

        if (large) {
            T_PICK_LARGE(want, ref);
            g_sides[op].large_output(s, have);
        } else {
            T_PICK_SMALL(want, ref);
            g_sides[op].small_output(s, have);
        }
        if (!same_bits(have, want, T_PICK_COUNT)) {
            report(label, op, "output in the caller's struct");
        }

        if (op_in_place(op)) {
            memcpy(ref, src, sizeof(float) * (size_t)n);
            run_op(s, op, ref, ref);
            if (large) {
                T_PICK_LARGE(want, ref);
                g_sides[op].large_in_place(s, have);
            } else {
                T_PICK_SMALL(want, ref);
                g_sides[op].small_in_place(s, have);
            }
            if (!same_bits(have, want, T_PICK_COUNT)) {
                report(label, op, "in place in the caller's struct");
            }
        }
    }
}

/* a lane of the vector holding float 6, through v4sf_union, as the library's
   finalize and convolution code reach the first lanes of a caller's buffer */
static T_NOINLINE void
union_store(v4sf_union* u, float v) {
    u[6 / SIMD_SZ].f[6 % SIMD_SZ] = v;
}

static T_NOINLINE float
union_load(const float* p) {
    return ((const v4sf_union*)p)[6 / SIMD_SZ].f[6 % SIMD_SZ];
}

static T_NOINLINE int
union_output(void) {
    t_small out = {{0}};
    const float want = 5.0f;
    union_store((v4sf_union*)out.x, want);
    return same_bits(&out.x[6], &want, 1);
}

static T_NOINLINE int
union_input(void) {
    t_small in = g_small[SRC_SIGNAL];
    const float got = union_load(in.x);
    return same_bits(&got, &g_small[SRC_SIGNAL].x[6], 1);
}

/* the schedule the build and the plan allow for a setup */
static int
plan_count(const PFFFT_Setup* s, int* first, int* second) {
    int count = 0;
    const int* f = pffft_internal_plan(s, &count);
    *first = count > 0 ? f[0] : 0;
    *second = count > 1 ? f[1] : 0;
    return count;
}

static int
expect_split(const PFFFT_Setup* s, pffft_transform_t t) {
    int a, b;
    const int lanes = pffft_setup_simd_size(s), count = plan_count(s, &a, &b);
    return PFFFT_SPLIT && count > 2 && (lanes == 4 || (lanes == 8 && t == PFFFT_REAL));
}

static int
expect_depth_first(const PFFFT_Setup* s) {
    int a, b;
    const int lanes = pffft_setup_simd_size(s), count = plan_count(s, &a, &b);
    const int top = lanes == 8 ? 2 : 1;
    return PFFFT_DEPTH_FIRST && lanes > 1 && count >= top + 2 && a == 4 && (top == 1 || b == 4);
}

static int
require_env(const char* name) {
#ifdef T_FORCED_SCALAR
    (void)name;
    return 0;
#else
    const char* v = getenv(name);
    return v != NULL && strcmp(v, "1") == 0;
#endif
}

/* SCHED_SHORT: breadth first as SCHED_NONE, by the functions that the length
   has of its own */
enum { SCHED_NONE, SCHED_SHORT, SCHED_SPLIT, SCHED_DEPTH_FIRST, SCHED_PREFETCH };

typedef struct {
    const char* label;
    int n;
    pffft_transform_t t;
    int backend;
    int schedule;
} t_case;

/* the setup of a case, or NULL (then counted as missing or as a failure) */
static PFFFT_Setup*
case_setup(const t_case* c, int* w8_missing, int* v3_missing) {
    PFFFT_Setup* s = pffft_internal_new_setup(c->n, c->t, c->backend);
    const int w8 = (c->backend & 0xff) == PFFFT_BACKEND_W8, v3 = (c->backend & PFFFT_BACKEND_V3) != 0;
    if (!s) {
        if (w8) {
            ++*w8_missing;
        } else if (v3) {
            ++*v3_missing;
        } else {
            printf("FAIL: %s: no setup\n", c->label);
            ++g_fails;
        }
        return NULL;
    }
    if (pffft_setup_simd_size(s) != (w8 ? 8 : pffft_simd_size())) {
        printf("FAIL: %s: %d lanes, not those of the requested backend\n", c->label, pffft_setup_simd_size(s));
        ++g_fails;
    }
    if (pffft_internal_v3_passes(s) != v3) {
        printf("FAIL: %s: 4-lane FMA transforms %d, expected %d\n", c->label, pffft_internal_v3_passes(s), v3);
        ++g_fails;
    }
    {
        int want_split = 0, want_df = 0, want_pf = 0;
        if (c->schedule == SCHED_SPLIT) {
            want_split = expect_split(s, c->t);
        } else if (c->schedule == SCHED_DEPTH_FIRST) {
            want_df = expect_depth_first(s);
        } else if (c->schedule == SCHED_PREFETCH) {
            want_pf = PFFFT_PREFETCH && pffft_setup_simd_size(s) == 4;
        }
        if ((pffft_internal_split_levels(s) > 0) != want_split || (pffft_internal_depth_first_levels(s) > 0) != want_df
            || pffft_internal_prefetch_passes(s) != want_pf) {
            printf("FAIL: %s: schedule split %d depth first %d prefetch %d, expected %d %d %d\n", c->label,
                   pffft_internal_split_levels(s), pffft_internal_depth_first_levels(s),
                   pffft_internal_prefetch_passes(s), want_split, want_df, want_pf);
            ++g_fails;
        }
        if ((pffft_internal_short(s) != 0) != (c->schedule == SCHED_SHORT && pffft_internal_has_short())) {
            printf("FAIL: %s: function of its own %d, not the code asked for\n", c->label, pffft_internal_short(s));
            ++g_fails;
        }
    }
    return s;
}

int
main(void) {
    /* the native cases with the native code (PFFFT_BACKEND_NO_V3), which
       this test compiles together with the caller; the 4-lane FMA
       transforms are in their own translation unit (pffft_v3_tu.c), and
       have cases of their own, as have the functions of the shortest
       lengths (pffft_short_tu.c; the general code of these lengths:
       PFFFT_BACKEND_NO_SHORT) */
    enum {
        NATIVE = PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_V3,
        NATIVE_BF = NATIVE | PFFFT_BACKEND_BREADTH_FIRST | PFFFT_BACKEND_NO_PREFETCH,
        V3 = PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_V3,
    };

    static const t_case cases[] = {
        {"native real 128", 128, PFFFT_REAL, NATIVE_BF | PFFFT_BACKEND_NO_SHORT, SCHED_NONE},
        {"native complex 64", 64, PFFFT_COMPLEX, NATIVE_BF | PFFFT_BACKEND_NO_SHORT, SCHED_NONE},
        {"native real 128, its own functions", 128, PFFFT_REAL, NATIVE_BF | PFFFT_BACKEND_NO_LINES, SCHED_SHORT},
        {"native complex 64, its own functions", 64, PFFFT_COMPLEX, NATIVE_BF | PFFFT_BACKEND_NO_LINES, SCHED_SHORT},
        {"native real 512", 512, PFFFT_REAL, NATIVE_BF, SCHED_NONE},
        {"native complex 2048", 2048, PFFFT_COMPLEX, NATIVE_BF, SCHED_NONE},
        {
            "native real 512 split",
            512,
            PFFFT_REAL,
            NATIVE | PFFFT_BACKEND_SPLIT | PFFFT_BACKEND_NO_PREFETCH,
            SCHED_SPLIT,
        },
        {
            "native complex 2048 split",
            2048,
            PFFFT_COMPLEX,
            NATIVE | PFFFT_BACKEND_SPLIT | PFFFT_BACKEND_NO_PREFETCH,
            SCHED_SPLIT,
        },
        /* 1024: the plan starts with radix 4 with and without
           PFFFT_TERMINAL_RADIX8; no split, which could replace a schedule
           the build leaves out */
        {
            "native complex 1024 depth first",
            1024,
            PFFFT_COMPLEX,
            NATIVE | PFFFT_BACKEND_DEPTH_FIRST | PFFFT_BACKEND_NO_SPLIT | PFFFT_BACKEND_NO_PREFETCH,
            SCHED_DEPTH_FIRST,
        },
        {
            "native real 512 prefetch",
            512,
            PFFFT_REAL,
            NATIVE | PFFFT_BACKEND_BREADTH_FIRST | PFFFT_BACKEND_NO_SPLIT | PFFFT_BACKEND_PREFETCH,
            SCHED_PREFETCH,
        },
        {
            "native complex 2048 prefetch",
            2048,
            PFFFT_COMPLEX,
            NATIVE | PFFFT_BACKEND_BREADTH_FIRST | PFFFT_BACKEND_NO_SPLIT | PFFFT_BACKEND_PREFETCH,
            SCHED_PREFETCH,
        },
        {"4-lane FMA real 128", 128, PFFFT_REAL, V3 | PFFFT_BACKEND_BREADTH_FIRST, SCHED_NONE},
        {"4-lane FMA complex 64", 64, PFFFT_COMPLEX, V3 | PFFFT_BACKEND_BREADTH_FIRST, SCHED_NONE},
        {
            "4-lane FMA complex 256, 256-bit last pass",
            256,
            PFFFT_COMPLEX,
            V3 | PFFFT_BACKEND_RI | PFFFT_BACKEND_BREADTH_FIRST,
            SCHED_NONE,
        },
        {"4-lane FMA real 512 split", 512, PFFFT_REAL, V3 | PFFFT_BACKEND_SPLIT, SCHED_SPLIT},
        {"4-lane FMA complex 2048 split", 2048, PFFFT_COMPLEX, V3 | PFFFT_BACKEND_SPLIT, SCHED_SPLIT},
        {
            "4-lane FMA complex 1024 depth first",
            1024,
            PFFFT_COMPLEX,
            V3 | PFFFT_BACKEND_DEPTH_FIRST | PFFFT_BACKEND_NO_SPLIT,
            SCHED_DEPTH_FIRST,
        },
        {"8-lane real 128", 128, PFFFT_REAL, PFFFT_BACKEND_W8 | PFFFT_BACKEND_NO_SPLIT, SCHED_NONE},
        {"8-lane complex 64", 64, PFFFT_COMPLEX, PFFFT_BACKEND_W8 | PFFFT_BACKEND_BREADTH_FIRST, SCHED_NONE},
        {"8-lane real 512 split", 512, PFFFT_REAL, PFFFT_BACKEND_W8 | PFFFT_BACKEND_SPLIT, SCHED_SPLIT},
        {
            "8-lane complex 2048 depth first",
            2048,
            PFFFT_COMPLEX,
            PFFFT_BACKEND_W8 | PFFFT_BACKEND_DEPTH_FIRST | PFFFT_BACKEND_NO_SPLIT,
            SCHED_DEPTH_FIRST,
        },
    };
    float* buffers[3];
    int i, k, w8_missing = 0, w8_cases = 0, v3_missing = 0, v3_cases = 0;
    for (i = 0; i < 3; ++i) {
        buffers[i] = (float*)pffft_aligned_malloc(sizeof(float) * T_LARGE);
        if (!buffers[i]) {
            printf("FAIL: allocation\n");
            return 1;
        }
    }
    g_work = buffers[0];
    for (k = 0; k < T_LARGE; ++k) {
        g_large[SRC_SIGNAL].x[k] = (float)((k * 7) % 5) - 1.5f + 0.25f * (float)(k % 3);
    }

    for (i = 0; i < (int)(sizeof(cases) / sizeof(cases[0])); ++i) {
        const t_case* c = &cases[i];
        const int n = c->t == PFFFT_COMPLEX ? 2 * c->n : c->n;
        PFFFT_Setup* s;
        if ((c->backend & 0xff) == PFFFT_BACKEND_W8) {
            ++w8_cases;
        }
        if (c->backend & PFFFT_BACKEND_V3) {
            ++v3_cases;
        }
        s = case_setup(c, &w8_missing, &v3_missing);
        if (!s) {
            continue;
        }
        memset(&g_large[SRC_SPEC], 0, sizeof g_large[SRC_SPEC]);
        memset(&g_large[SRC_OSPEC], 0, sizeof g_large[SRC_OSPEC]);
        memset(&g_large[SRC_ZP], 0, sizeof g_large[SRC_ZP]);
        pffft_transform(s, g_large[SRC_SIGNAL].x, g_large[SRC_SPEC].x, NULL, PFFFT_FORWARD);
        pffft_transform_ordered(s, g_large[SRC_SIGNAL].x, g_large[SRC_OSPEC].x, NULL, PFFFT_FORWARD);
        if (pffft_zconvert_zp(s, g_large[SRC_SPEC].x, g_large[SRC_ZP].x, 1.0f) != 0) {
            g_large[SRC_ZP] = g_large[SRC_SPEC];
        }
        for (k = 0; k < SRC_COUNT; ++k) {
            memcpy(g_small[k].x, g_large[k].x, sizeof g_small[k].x);
        }
        check_setup(s, c->label, n, buffers[1], buffers[2]);
        pffft_destroy_setup(s);
    }

    if (!union_output()) {
        printf("FAIL: a lane store through v4sf_union into the caller's struct was not seen\n");
        ++g_fails;
    }
    if (!union_input()) {
        printf("FAIL: a lane load through v4sf_union from the caller's struct read another value\n");
        ++g_fails;
    }

    if (w8_missing) {
        printf("8-lane backend: not available, %d of %d cases skipped\n", w8_missing, w8_cases);
        if (require_env("PFFFT_TEST_REQUIRE_WIDE")) {
            printf("FAIL: PFFFT_TEST_REQUIRE_WIDE=1 requires the 8-lane backend\n");
            ++g_fails;
        }
    } else {
        printf("8-lane backend: tested\n");
    }
    if (v3_missing) {
        printf("4-lane FMA transforms: not available, %d of %d cases skipped\n", v3_missing, v3_cases);
        if (require_env("PFFFT_TEST_REQUIRE_V3")) {
            printf("FAIL: PFFFT_TEST_REQUIRE_V3=1 requires the 4-lane FMA transforms\n");
            ++g_fails;
        }
    } else {
        printf("4-lane FMA transforms: tested\n");
    }
    for (i = 0; i < 3; ++i) {
        pffft_aligned_free(buffers[i]);
    }
    printf("%s (%s)\n", g_fails ? "FAILED" : "passed", pffft_simd_arch());
    return g_fails != 0;
}
