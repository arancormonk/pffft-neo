// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
 */

/*
  Whether the passes of real transforms in src/pffft_prefetch_tu.c prefetch
  the lines that they store to, and go over their output once. A prefetch of
  a wrong line and a second sweep change no result, and no other test can
  see them: the passes of short rows once prefetched lines that they had
  written already, or made two sweeps, and stored to most lines without a
  prefetch.

  This file compiles that unit itself, with macros that record its stores
  and prefetches, and runs its transforms: at every real length from 2048,
  the shortest that pffft_new_setup() can give to the unit (with a level-1
  data cache of 16 KiB), to 24576, and at the lengths of t_more. A pass
  stores to one array and the next pass to another. The test compares three
  numbers with what the shapes of the passes ask for (t_expect()): for each
  pass the 64-byte lines of the output that no prefetch had named before the
  first store to them, and the stores that come back to a line after two
  blocks or more, as those of a second sweep do; and for the transform the
  prefetches, whose number tells the ways to prefetch apart.

  Exits 77 (skipped) where the build has no prefetching passes.
*/

/* as pffft.c: the Arm CPU probe of Linux AArch64 builds needs it */
#if defined(__linux__) && defined(__aarch64__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { LINE = 64, MIN_N = 2048, MAX_N = 24576, MAX_MORE = 40000, MAX_PASSES = 32 };

/* what is known of a line of an array since the last pass that stored to it */
enum { UNSEEN = 0, PREFETCHED = 1, STORED = 2 };

/* an array that passes store to: the output or the work array */
typedef struct {
    const char* start;
    size_t bytes;
    unsigned char lines[MAX_MORE * sizeof(float) / LINE + 1];
    int last[MAX_MORE * sizeof(float) / LINE + 1]; /* the number of the last store to a line in its pass */
} t_array;

/* a pass: its radix p, its l1 groups and rows of ido vectors, by the plan;
   its stores, the lines stored to without a prefetch, and the stores to a
   line two blocks (2 * p * ido stores) or more after the last one to it */
typedef struct {
    int p, ido, l1, stores, late, again;
} t_pass;

static t_array t_arrays[2];
static int t_current = -1; /* the array of the running pass */
static t_pass t_passes[MAX_PASSES];
static size_t t_count;   /* the passes of this transform that have ended */
static int t_prefetches; /* and its prefetches */

/* the line of p in the arrays: its number, its array in *array; -1 outside */
static int
t_line(const void* p, int* array) {
    int i;
    for (i = 0; i < 2; ++i) {
        const uintptr_t start = (uintptr_t)t_arrays[i].start;
        if ((uintptr_t)p >= start && (uintptr_t)p < start + t_arrays[i].bytes) {
            *array = i;
            return (int)(((uintptr_t)p - start) / LINE);
        }
    }
    return -1;
}

/* ends the running pass. The other array keeps its state: the next pass may
   have prefetched lines of it already. */
static void
t_pass_end(void) {
    if (t_current >= 0) {
        ++t_count;
        memset(t_arrays[t_current].lines, UNSEEN, sizeof t_arrays[t_current].lines);
    }
    t_current = -1;
}

static void
t_store(const void* p) {
    int array = 0;
    const int line = t_line(p, &array);
    t_pass* pass;
    if (line < 0) {
        return;
    }
    if (array != t_current) {
        t_pass_end();
        t_current = array;
    }
    pass = &t_passes[t_count < MAX_PASSES ? t_count : MAX_PASSES - 1];
    ++pass->stores;
    if (t_arrays[array].lines[line] != STORED) {
        pass->late += t_arrays[array].lines[line] == UNSEEN;
        t_arrays[array].lines[line] = STORED;
    } else {
        pass->again += pass->stores - t_arrays[array].last[line] >= 2 * pass->p * pass->ido;
    }
    t_arrays[array].last[line] = pass->stores;
}

static void
t_prefetch(const void* p) {
    int array = 0;
    const int line = t_line(p, &array);
    ++t_prefetches;
    if (line >= 0 && t_arrays[array].lines[line] == UNSEEN) {
        t_arrays[array].lines[line] = PREFETCHED;
    }
}

/* The unit's stores (the passes store with VST) and prefetches. The headers
   that declare _mm_prefetch come before the macro of that name. */
#if (defined(__x86_64__) || defined(_M_X64)) && !defined(_M_ARM64EC)
#ifdef _MSC_VER
#include <intrin.h>
#endif
#include <immintrin.h>
#undef _mm_prefetch
#define _mm_prefetch(p, hint) t_prefetch(p)
#endif
#define VLD(p, i)              ((p)[i])
#define VST(p, i, v)           (t_store(&(p)[i]), (void)((p)[i] = (v)))

#define PFFFT_PREFETCH_TU_PART 1
#include "pffft_impl.h"
#include "pffft_internal.h"

#if PFFFT_PREFETCH

/* lengths of passes that the others have not: 64 (4, 4), 96 (4, 6) and 160
   (5, 8) end forward with a pass of one short block, and 40000 (4, 4, 5, 5,
   5, 5) has rows of 125 vectors in radix 5 */
static const int t_more[] = {64, 96, 160, MAX_MORE};

/* what the shape of a pass asks for: its prefetches, from 'late' (or, where
   that depends on where the rows start in a line, 0) to 'most' lines stored to
   without one, and at most 'again' stores that come back */
typedef struct {
    int prefetches, late, most, again;
} t_shape;

/* A stream has no prefetches for its first lines, DIST_LINES (of
   PF_PREFETCH_DIST) and maybe the one that it starts in; it makes one for
   each pair of elements. Backward passes write p streams, of which one can
   start in the line where another ends. Forward ones write one, for ido 1, or
   a block of p rows after the other. Where the blocks prefetch the next one,
   one prefetch for every four vectors that an element or a pair has in the p
   rows, only the first has none; else, as in a single block, every row is a
   stream. */
static t_shape
t_expect(const t_pass* pass, int backward) {
    enum { DIST_LINES = 128 / LINE, VECTORS = LINE / (int)sizeof(v4sf) };

    const int p = pass->p, ido = pass->ido, l1 = pass->l1, pairs = (ido - 1) / 2, block = p * ido;
    t_shape e = {0, 0, 0, 0};
    if (p == 2) { /* none, but no plan with PFFFT_TERMINAL_RADIX8 has it */
        e.most = e.again = pass->stores;
    } else if (backward) {
        e.prefetches = l1 * p * (ido == 1 ? 1 : pairs);
        e.most = p * (DIST_LINES + 1);
        e.again = p - 1;
    } else if (ido == 1) {
        e.prefetches = l1 * ((p + VECTORS - 1) / VECTORS);
        e.late = e.most = DIST_LINES;
    } else if (l1 > 1
               && (unsigned long long)block * sizeof(v4sf) <= (unsigned long long)(PFFFT_PREFETCH_NEXT_MAX_BYTES)) {
        const int element = (p + VECTORS - 1) / VECTORS, pair = (2 * p + VECTORS - 1) / VECTORS;
        e.prefetches = l1 * (element * (ido % 2 ? 1 : 2) + pair * pairs);
        e.late = e.most = block / VECTORS;
    } else {
        e.prefetches = l1 * p * pairs;
        e.most = l1 * p * (DIST_LINES + 1);
        if (l1 == 1 && p == 4) { /* the first lines of each row, or all of a short block */
            e.late = block / VECTORS < p * DIST_LINES ? block / VECTORS : p * DIST_LINES;
        }
    }
    return e;
}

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

/* the passes of a transform, by its plan: forward from the last factor to
   the first */
static void
t_plan(const PFFFT_Setup* setup, int backward) {
    const int nf = setup->ifac[1], n = 2 * setup->Ncvec;
    int k, done = 1;
    memset(t_passes, 0, sizeof t_passes);
    for (k = 0; k < nf; ++k) {
        const int p = setup->ifac[backward ? 2 + k : 1 + nf - k];
        t_passes[k].p = p;
        t_passes[k].ido = backward ? n / (done * p) : done;
        t_passes[k].l1 = backward ? done : n / (done * p);
        done *= p;
    }
}

/* checks the transform that ran; returns the number of failures */
static int
t_check(const PFFFT_Setup* setup, int backward) {
    const char* direction = backward ? "backward" : "forward";
    const int nf = setup->ifac[1];
    int k, prefetches = 0, failures = 0;
    if (t_count != (size_t)nf) {
        printf("FAIL: real %d %s: %d passes seen, not %d\n", setup->N, direction, (int)t_count, nf);
        return 1;
    }
    for (k = 0; k < nf; ++k) {
        const t_pass* pass = &t_passes[k];
        const t_shape e = t_expect(pass, backward);
        prefetches += e.prefetches;
        if (pass->late < e.late || pass->late > e.most || pass->again > e.again) {
            printf("FAIL: real %d %s, radix %d, ido %d, l1 %d: %d lines stored to without a prefetch, not %d to %d; %d "
                   "stores back to a line, not up to %d\n",
                   setup->N, direction, pass->p, pass->ido, pass->l1, pass->late, e.late, e.most, pass->again, e.again);
            ++failures;
        }
    }
    if (t_prefetches != prefetches) {
        printf("FAIL: real %d %s: %d prefetches, not %d\n", setup->N, direction, t_prefetches, prefetches);
        ++failures;
    }
    return failures;
}

/* both directions of a real transform of N; returns the number of failures */
static int
t_run(int N, const float* in, float* out, float* work) {
    int backward, failures = 0;
    PFFFT_Setup* setup =
        pffft_internal_new_setup(N, PFFFT_REAL,
                                 PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_BREADTH_FIRST | PFFFT_BACKEND_NO_SPLIT
                                     | PFFFT_BACKEND_NO_V3 | PFFFT_BACKEND_PREFETCH);
    if (!setup || !pffft_internal_prefetch_passes(setup)) {
        printf("FAIL: real %d: no setup that prefetches\n", N);
        ++failures;
    } else {
        t_arrays[0].start = (const char*)out;
        t_arrays[1].start = (const char*)work;
        t_arrays[0].bytes = t_arrays[1].bytes = (size_t)N * sizeof(float);
        for (backward = 0; backward < 2; ++backward) {
            memset(t_arrays[0].lines, UNSEEN, sizeof t_arrays[0].lines);
            memset(t_arrays[1].lines, UNSEEN, sizeof t_arrays[1].lines);
            t_count = 0;
            t_prefetches = 0;
            t_plan(setup, backward);
            pffft_native_transform_pf(setup, in, out, work, backward ? PFFFT_BACKWARD : PFFFT_FORWARD);
            t_pass_end();
            failures += t_check(setup, backward);
        }
    }
    if (setup) {
        pffft_destroy_setup(setup);
    }
    return failures;
}

int
main(void) {
    /* the three arrays in one block, a page apart: what a pass prefetches
       beyond the end of its array is no line of another one */
    enum { APART = MAX_MORE + 4096 / (int)sizeof(float) };

    float* in = (float*)pffft_aligned_malloc((size_t)3 * APART * sizeof(float));
    int N, sizes = 0, failures = 0;
    size_t i;
    if (in) {
        float *out = in + APART, *work = out + APART;
        memset(in, 0, MAX_MORE * sizeof(float));
        for (N = MIN_N; N <= MAX_N; N += pffft_min_fft_size(PFFFT_REAL)) {
            if (t_is_235(N)) {
                failures += t_run(N, in, out, work);
                ++sizes;
            }
        }
        for (i = 0; i < sizeof t_more / sizeof t_more[0]; ++i) {
            failures += t_run(t_more[i], in, out, work);
            ++sizes;
        }
        printf("tested %d real lengths: %d failures\n", sizes, failures);
    } else {
        printf("FAIL: out of memory\n");
        ++failures;
    }
    pffft_aligned_free(in);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}

#else

int
main(void) {
    (void)t_store; /* used by the unit's macros alone */
    (void)t_prefetch;
    printf("skipped: no prefetching passes in this build\n");
    return t_passes[0].late || t_prefetches ? EXIT_FAILURE : 77;
}

#endif
