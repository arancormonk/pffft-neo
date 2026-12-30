// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
 */

/*
  No function reads or writes outside the buffers it is given: every transform
  mode, the reordering and the spectral operations run on buffers that end
  right before an inaccessible page, and on buffers that start right after
  one, where an access beyond them ends the program. The results must have
  the bits of the same call on ordinary buffers. (test_pffft_wide surrounds
  its buffers with values that a write would change; a read shows only here.)

  All sizes to 512 points, where the loops have the fewest rounds, and a few
  larger ones with other plans, for every backend, variant and schedule that
  the build and the CPU have. (Buffers whose size is no multiple of the API's
  alignment, which one lane has, cannot end at a page: those only start at
  one.) A kind of setup that the library has but that no size gives here, real
  and complex ones apart, is a failure (must_have()), and so is a backend that
  PFFFT_TEST_REQUIRE_WIDE=1, _V3=1 or _LINES=1 in the environment requires
  and the library does not have.

  Needs mmap() and memory protection; elsewhere the test exits 77 (skipped).
*/

#include <stdio.h>

/* (WebAssembly has mprotect(), which protects nothing) */
#if (defined(__unix__) || defined(__APPLE__)) && !defined(__EMSCRIPTEN__) && !defined(__wasi__)

#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <pffft/pffft.h>
#include "pffft_internal.h"

#if !defined(MAP_ANONYMOUS) && defined(MAP_ANON)
#define MAP_ANONYMOUS MAP_ANON
#endif

#define MAX_FLOATS 8192

static size_t page;
static int failures, calls;
static char current[160]; /* the case that runs, for on_fault() */

/* an access to an inaccessible page: names the case and ends the program */
static void
on_fault(int number) {
    static const char text[] = "\nFAIL: access outside a buffer: ";
    int named;
    (void)number;
    named = write(STDOUT_FILENO, text, sizeof text - 1) >= 0 && write(STDOUT_FILENO, current, strlen(current)) >= 0;
    _exit(named ? 3 : 4);
}

/* memory for MAX_FLOATS floats between two inaccessible pages */
typedef struct {
    unsigned char* map;
    size_t size; /* between the two pages */
} fenced;

static fenced
fenced_new(void) {
    fenced f;
    f.size = (MAX_FLOATS * sizeof(float) + page - 1) / page * page;
    f.map = (unsigned char*)mmap(NULL, f.size + 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (f.map == (unsigned char*)MAP_FAILED || mprotect(f.map, page, PROT_NONE) != 0
        || mprotect(f.map + page + f.size, page, PROT_NONE) != 0) {
        perror("mmap, mprotect");
        exit(2);
    }
    return f;
}

/* n floats that end at the upper page (at_end) or start at the lower one */
static float*
fenced_at(const fenced* f, int n, int at_end) {
    return (float*)(void*)(f->map + page + (at_end ? f->size - (size_t)n * sizeof(float) : 0));
}

static void
fill(float* x, int n, unsigned seed) {
    int i;
    for (i = 0; i < n; ++i) {
        seed = seed * 1664525u + 1013904223u;
        x[i] = (float)((int)(seed >> 9) - (1 << 22)) / (float)(1 << 22);
    }
}

/* the operations: bits 0 to 2 of a transform mode are backward, ordered and
   in place; then the others, the last two for real setups only */
enum { OP_TRANSFORMS = 8 };

enum {
    OP_REORDER_FWD = OP_TRANSFORMS,
    OP_REORDER_BWD,
    OP_ZCONV_ACC,
    OP_ZCONV_SCALE,
    OP_ZCONV,
    OP_CONVERT_ZP,
    OP_CONVOLVE_ZP,
    OP_COUNT,
};

/* op on a (and b), to o; 0, or what the zero-phase operations return */
static int
run(const PFFFT_Setup* s, int op, const float* a, const float* b, float* o, float* work) {
    const pffft_direction_t dir = op & 1 ? PFFFT_BACKWARD : PFFFT_FORWARD;
    if (op < OP_TRANSFORMS) {
        if (op & 2) {
            pffft_transform_ordered(s, op & 4 ? o : a, o, work, dir);
        } else {
            pffft_transform(s, op & 4 ? o : a, o, work, dir);
        }
        return 0;
    }
    switch (op) {
        case OP_REORDER_FWD: pffft_zreorder(s, a, o, PFFFT_FORWARD); return 0;
        case OP_REORDER_BWD: pffft_zreorder(s, a, o, PFFFT_BACKWARD); return 0;
        case OP_ZCONV_ACC: pffft_zconvolve_accumulate(s, a, b, o, 0.5f); return 0;
        case OP_ZCONV_SCALE: pffft_zconvolve_scale(s, a, b, o, 0.5f); return 0;
        case OP_ZCONV: pffft_zconvolve(s, a, b, o); return 0;
        case OP_CONVERT_ZP: return pffft_zconvert_zp(s, a, o, 2.0f);
        default: return pffft_zconvolve_zp(s, a, b, o);
    }
}

static void
check_setup(const PFFFT_Setup* s, int N, int real, const char* what, const fenced* f, float* const* plain) {
    const int nf = real ? N : 2 * N;
    const size_t bytes = (size_t)nf * sizeof(float);
    int op, at_end, no_work;
    for (op = 0; op < (real ? OP_COUNT : OP_CONVERT_ZP); ++op) {
        (void)snprintf(current, sizeof current, "%s %s N=%d operation %d, ordinary buffers\n", what,
                       real ? "REAL" : "COMPLEX", N, op);
        fill(plain[0], nf, 1u + (unsigned)N);
        fill(plain[1], nf, 7u + (unsigned)N);
        fill(plain[2], nf, 13u + (unsigned)N);
        if (run(s, op, plain[0], plain[1], plain[2], plain[3]) != 0) {
            ++failures;
            printf("FAIL: %s %s N=%d: operation %d is refused\n", what, real ? "REAL" : "COMPLEX", N, op);
            continue;
        }
        for (at_end = 0; at_end < (nf % 4 == 0 ? 2 : 1); ++at_end) {
            float *a = fenced_at(&f[0], nf, at_end), *b = fenced_at(&f[1], nf, at_end);
            float *o = fenced_at(&f[2], nf, at_end), *w = fenced_at(&f[3], nf, at_end);
            for (no_work = 0; no_work < (op < OP_TRANSFORMS ? 2 : 1); ++no_work) {
                int refused;
                (void)snprintf(current, sizeof current, "%s %s N=%d operation %d%s, buffers at the %s page\n", what,
                               real ? "REAL" : "COMPLEX", N, op, no_work ? " work=NULL" : "",
                               at_end ? "upper" : "lower");
                fill(a, nf, 1u + (unsigned)N);
                fill(b, nf, 7u + (unsigned)N);
                fill(o, nf, 13u + (unsigned)N);
                refused = run(s, op, a, b, o, no_work ? NULL : w) != 0;
                ++calls;
                if (refused || memcmp(o, plain[2], bytes) != 0) {
                    ++failures;
                    printf("FAIL: other results: %s", current);
                }
            }
        }
    }
}

/* the kinds of setups; levels: of a split */
typedef struct {
    int flags, levels;
    const char* what;
} setup_kind;

#define PLAIN  (PFFFT_BACKEND_NO_PREFETCH | PFFFT_BACKEND_NO_LINES)
/* here only: a setup that runs the functions which the shortest lengths have
   of their own */
#define OWN    0x40000000
#define NATIVE (PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_V3)
#define FMA    (PFFFT_BACKEND_V3 | PFFFT_BACKEND_NO_RI)
#define BF     PFFFT_BACKEND_BREADTH_FIRST
#define DF     PFFFT_BACKEND_DEPTH_FIRST

static const setup_kind kinds[] = {
    {PFFFT_BACKEND_AUTO, 0, "default"},
    {NATIVE | PLAIN | BF | PFFFT_BACKEND_NO_SHORT, 0, "native"},
    {NATIVE | PLAIN | BF | OWN, 0, "native, functions of the length"},
    {NATIVE | PLAIN, 1, "native, split"},
    {NATIVE | PLAIN, 2, "native, split twice"},
    {NATIVE | PLAIN | DF, 0, "native, depth first"},
    {NATIVE | PFFFT_BACKEND_PREFETCH | BF, 0, "native, prefetching"},
    {NATIVE | PFFFT_BACKEND_PREFETCH, 1, "native, prefetching, split"},
    {NATIVE | PFFFT_BACKEND_PREFETCH, 2, "native, prefetching, split twice"},
    {NATIVE | PFFFT_BACKEND_LINES | BF, 0, "native, line stores"},
    {NATIVE | PFFFT_BACKEND_LINES, 1, "native, line stores, split"},
    {NATIVE | PFFFT_BACKEND_LINES, 2, "native, line stores, split twice"},
    {NATIVE | PFFFT_BACKEND_LINES | DF, 0, "native, line stores, depth first"},
    {FMA | BF, 0, "4-lane FMA"},
    {FMA, 1, "4-lane FMA, split"},
    {FMA, 2, "4-lane FMA, split twice"},
    {FMA | DF, 0, "4-lane FMA, depth first"},
    {PFFFT_BACKEND_RI | BF, 0, "4-lane FMA, [re | im]"},
    {PFFFT_BACKEND_RI, 1, "4-lane FMA, [re | im], split"},
    {PFFFT_BACKEND_RI, 2, "4-lane FMA, [re | im], split twice"},
    {PFFFT_BACKEND_RI | DF, 0, "4-lane FMA, [re | im], depth first"},
    {PFFFT_BACKEND_W8 | BF, 0, "8-lane"},
    {PFFFT_BACKEND_W8, 1, "8-lane, split"},
    {PFFFT_BACKEND_W8, 2, "8-lane, split twice"},
    {PFFFT_BACKEND_W8 | DF, 0, "8-lane, depth first"},
};

/* a setup of that kind, or NULL: a size, plan, build or CPU without it, or
   a setup that the library made in another way (its own functions tell) */
static PFFFT_Setup*
new_setup(const setup_kind* k, int N, pffft_transform_t t) {
    const int fma = (k->flags & (PFFFT_BACKEND_V3 | PFFFT_BACKEND_RI)) != 0, flags = k->flags & ~OWN;
    PFFFT_Setup* s;
    int ok;
    if (!pffft_is_valid_size(N, t)) {
        return NULL;
    }
    if (k->levels == 2) {
        s = pffft_internal_new_setup_split(N, t, flags, 0);
    } else {
        s = pffft_internal_new_setup(N, t, flags | (k->levels ? PFFFT_BACKEND_SPLIT : 0));
    }
    if (!s || k->flags == PFFFT_BACKEND_AUTO) {
        return s;
    }
    ok = pffft_internal_split_levels(s) == k->levels;
    ok = ok && (pffft_internal_depth_first_levels(s) != 0) == ((k->flags & DF) != 0);
    ok = ok && pffft_setup_simd_size(s) == (k->flags & PFFFT_BACKEND_W8 ? 8 : pffft_simd_size());
    ok = ok && pffft_internal_v3_passes(s) == fma;
    ok = ok && pffft_internal_prefetch_passes(s) == ((k->flags & PFFFT_BACKEND_PREFETCH) != 0);
    ok = ok && pffft_internal_line_stores(s) == ((k->flags & PFFFT_BACKEND_LINES) != 0);
    ok = ok && (pffft_internal_short(s) != 0) == ((k->flags & OWN) != 0);
    /* the kernels run in the last pass of some complex setups */
    ok = ok
         && (pffft_internal_v3_ri_kernels(s, PFFFT_FORWARD) + pffft_internal_v3_ri_kernels(s, PFFFT_BACKWARD) > 0)
                == ((k->flags & PFFFT_BACKEND_RI) != 0);
    if (!ok) {
        pffft_destroy_setup(s);
        s = NULL;
    }
    return s;
}

static int
required(const char* variable) {
    const char* v = getenv(variable);
    return v && strcmp(v, "1") == 0;
}

/* whether some size must give a setup of that kind, real or complex */
static int
must_have(const setup_kind* k, int real) {
    const int lanes = k->flags & PFFFT_BACKEND_W8 ? 8 : pffft_simd_size();
    if (k->flags & PFFFT_BACKEND_W8) {
        PFFFT_Setup* s = pffft_internal_new_setup(64, PFFFT_COMPLEX, PFFFT_BACKEND_W8);
        const int has = s != NULL;
        pffft_destroy_setup(s);
        if (!has && !required("PFFFT_TEST_REQUIRE_WIDE")) {
            return 0;
        }
    }
    if ((k->flags & (PFFFT_BACKEND_V3 | PFFFT_BACKEND_RI)) && !pffft_internal_v3_available()
        && !required("PFFFT_TEST_REQUIRE_V3")) {
        return 0;
    }
    if ((k->flags & PFFFT_BACKEND_LINES) && !pffft_internal_has_line_stores()
        && !required("PFFFT_TEST_REQUIRE_LINES")) {
        return 0;
    }
    if ((k->flags & PFFFT_BACKEND_PREFETCH) && !pffft_internal_has_prefetch()) {
        return 0;
    }
    if (k->flags & OWN) {
        /* (1, or "present" where their bits may differ from the general
           code's: test_pffft_accuracy.c) */
        const char* v = getenv("PFFFT_TEST_REQUIRE_SHORT");
        return pffft_internal_has_short() || (v && strcmp(v, "0") != 0);
    }
    /* the kernels are for complex transforms. With the default limit, or a
       lower one, every schedule has some, but for the depth-first one without
       radix 8, whose leaves of 512 bytes need a lower one; a build with a
       higher limit is not asked for any */
    if ((k->flags & PFFFT_BACKEND_RI)
        && (real || pffft_internal_v3_ri_min_bytes() > 512
            || ((k->flags & DF) && !pffft_internal_pass_config(PFFFT_PASS_CONFIG_TERMINAL_RADIX8)
                && pffft_internal_v3_ri_min_bytes() == 512))) {
        return 0;
    }
    /* one lane has one schedule; only complex transforms run depth first,
       and with 8 lanes only real ones are split */
    if (k->flags & DF) {
        return lanes > 1 && !real && pffft_internal_pass_config(PFFFT_PASS_CONFIG_DEPTH_FIRST);
    }
    if (k->levels) {
        return lanes > 1 && (real || lanes == 4) && pffft_internal_pass_config(PFFFT_PASS_CONFIG_SPLIT);
    }
    return 1;
}

int
main(void) {
    static const int larger[] = {576, 640, 768, 960, 1024, 1152, 1536, 1600, 1920, 2048, 3072, 3840, 4096};
    const long size = sysconf(_SC_PAGESIZE);
    fenced f[4];
    float* plain[4];
    size_t k;
    int i, real;
    if (size <= 0) {
        perror("sysconf");
        return 2;
    }
    page = (size_t)size;
    for (i = 0; i < 4; ++i) {
        f[i] = fenced_new();
        plain[i] = (float*)pffft_aligned_malloc(MAX_FLOATS * sizeof(float));
        if (!plain[i]) {
            printf("out of memory\n");
            return 2;
        }
    }
    (void)signal(SIGSEGV, on_fault);
#ifdef SIGBUS
    (void)signal(SIGBUS, on_fault);
#endif
    for (k = 0; k < sizeof(kinds) / sizeof(kinds[0]); ++k) {
        int setups[2] = {0, 0};
        for (real = 0; real < 2; ++real) {
            const pffft_transform_t t = real ? PFFFT_REAL : PFFFT_COMPLEX;
            for (i = 1; i <= 512 + (int)(sizeof(larger) / sizeof(larger[0])); ++i) {
                const int n = i <= 512 ? i : larger[i - 513];
                PFFFT_Setup* s = new_setup(&kinds[k], n, t);
                if (s) {
                    check_setup(s, n, real, kinds[k].what, f, plain);
                    pffft_destroy_setup(s);
                    ++setups[real];
                }
            }
        }
        printf("%s: %d complex and %d real setups\n", kinds[k].what, setups[0], setups[1]);
        (void)fflush(stdout);
        for (real = 0; real < 2; ++real) {
            if (setups[real] == 0 && must_have(&kinds[k], real)) {
                printf("FAIL: no %s setup of this kind\n", real ? "real" : "complex");
                ++failures;
            }
        }
    }
    for (i = 0; i < 4; ++i) {
        pffft_aligned_free(plain[i]);
    }
    printf("%d calls, %d failure(s)\n", calls, failures);
    return failures ? 1 : 0;
}

#else

int
main(void) {
    printf("no memory protection here: skipped\n");
    return 77;
}

#endif
