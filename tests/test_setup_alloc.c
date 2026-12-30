// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
 * Exercise the allocations inside each setup, including retry and cleanup:
 * the setup and its twiddles, without which there is no setup, and the table
 * of roots, freed before the setup is returned, without which the setup is
 * the same. And the files that setups open: the CPU files of the Arm CPU probe.
 *
 * usage: test_setup_alloc [FIXTURE CLASS]
 * Each run is a fresh process, so the probe has not scanned yet. Setups
 * whose schedule the class cannot decide (sizes outside the thresholds and
 * the split limits of the classes, plans that cannot run depth first,
 * invalid sizes, forced schedules) open no CPU file; then the first setup
 * that can use the class scans, without allocating, and later ones open
 * nothing. Every complex setup must be depth first exactly where its plan
 * allows and its buffer reaches the threshold of the class found, and
 * every setup split exactly where its plan allows and its array is larger
 * than the split limit of the class (with the default limits, which do
 * not differ between the classes, none needs the class for the split). Without arguments the
 * probe reads this system; with them it reads FIXTURE (a directory like
 * /sys/devices/system/cpu) and must find CLASS (PFFFT_ARM_CLASS_*).
 * Default setups also take the line-store passes (PFFFT_LINES) exactly where
 * their plan has a pass that can use them and their array reaches the
 * threshold of the system (all Cortex-A53 cores or not); they ask for the
 * class only where the thresholds differ.
 * Whether the build has the probe is derived here from the target and the
 * library's definitions, not asked of the library.
 */
/* its checks are assertions, whatever NDEBUG the command line or a forced
   header gives */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <pffft/pffft.h>
#include "pffft_internal.h"

/* pffft_pass_config.h needs SIMD_SZ; its thresholds do not depend on it */
#define SIMD_SZ 4
/* whether the build keeps the default split limits (it defines none of
   them), for the measured values of check_class_splits() */
#if !defined(PFFFT_SPLIT_MAX_BYTES_REAL) && !defined(PFFFT_SPLIT_MAX_BYTES_REAL_ARM_A53)                               \
    && !defined(PFFFT_SPLIT_MAX_BYTES_COMPLEX) && !defined(PFFFT_SPLIT_MAX_BYTES_COMPLEX_ARM_A53)
#define T_DEFAULT_SPLIT_LIMITS 1
#else
#define T_DEFAULT_SPLIT_LIMITS 0
#endif
#include "pffft_pass_config.h"
#include "pffft_cpu_arm.h"
#include "pffft_split_select.h"

/* the condition of PFFFT_ARM_CPU_PROBE in pffft_impl.h, with the NEON
   backend selected as simd/pf_neon_float.h selects it on AArch64 */
#if defined(__aarch64__) && defined(__linux__) && defined(__GNUC__) && defined(__ARM_NEON)                             \
    && !defined(PFFFT_SIMD_DISABLE) && !defined(PFFFT_DISABLE_ARM_CPU_PROBE)
#define T_PROBE 1
#else
#define T_PROBE 0
#endif
/* the condition of PFFFT_LINES there: the probe, and the line-store
   passes built (CMakeLists.txt defines PFFFT_LINES_TU) */
#if T_PROBE && defined(PFFFT_LINES_TU) && !defined(PFFFT_DISABLE_LINE_STORES)
#define T_LINES 1
#else
#define T_LINES 0
#endif

/* live: the blocks allocated and not freed; live0, those before main
   runs (an instrumentation runtime's constructors may allocate, as
   Clang's --coverage does), from which the setups must leave it */
static int calls, fail_at, live, live0;
/* openat system calls, those of CPU files; volatile, since the C library
   declares syscall() a leaf function (one that calls nothing of this
   file), and the wrapping makes it one that does */
static volatile int opens, cpu_opens;
static const char* cpu_fixture; /* where CPU files are read from instead, or NULL */

/* path, counted, or where the fixture has it: NULL if that is too long */
static const char*
t_path(const char* path, char* moved, size_t size) {
    static const char sys[] = PFFFT_ARM_SYSFS_CPU;
    ++opens;
    if (strncmp(path, sys, sizeof(sys) - 1) != 0) {
        return path;
    }
    ++cpu_opens;
    if (!cpu_fixture) {
        return path;
    }
    return snprintf(moved, size, "%s%s", cpu_fixture, path + sizeof(sys) - 1) < (int)size ? moved : NULL;
}

/* GNU ld --wrap=NAME calls __wrap_NAME for NAME, and NAME itself for
   __real_NAME. C reserves such identifiers: the functions have names of
   their own here, and those symbols by asm labels. */
#define T_REAL(name) __asm__("__real_" #name)
#define T_WRAP(name) __asm__("__wrap_" #name)
void* real_malloc(size_t size) T_REAL(malloc);
void* real_calloc(size_t count, size_t size) T_REAL(calloc);
void real_free(void* ptr) T_REAL(free);
long real_syscall(long number, ...) T_REAL(syscall);
// NOLINTBEGIN(misc-use-internal-linkage)
void* wrap_malloc(size_t size) T_WRAP(malloc);
void* wrap_calloc(size_t count, size_t size) T_WRAP(calloc);
void wrap_free(void* ptr) T_WRAP(free);
long wrap_syscall(long number, ...) T_WRAP(syscall);

/* the probe's system calls (PFFFT_ARM_READ_SYSCALL), each with the
   arguments pffft_arm_read_file() passes: openat (dirfd, path, flags),
   counted and, for a fixture, redirected; read (fd, buffer, count); close
   (fd). Nothing else of this program makes system calls through
   syscall(). */
long
wrap_syscall(long number, ...) {
    long result;
    va_list ap;
    va_start(ap, number);
    if (number == SYS_openat) {
        char moved[PFFFT_ARM_PATH_BYTES];
        const long dirfd = va_arg(ap, long);
        const char* path = va_arg(ap, const char*);
        const long flags = va_arg(ap, long);
        path = t_path(path, moved, sizeof(moved));
        if (path) {
            result = real_syscall(number, dirfd, path, flags);
        } else {
            errno = ENAMETOOLONG;
            result = -1;
        }
    } else if (number == SYS_read) {
        const long fd = va_arg(ap, long);
        char* buf = va_arg(ap, char*);
        const unsigned long count = va_arg(ap, unsigned long);
        result = real_syscall(number, fd, buf, count);
    } else if (number == SYS_close) {
        const long fd = va_arg(ap, long);
        result = real_syscall(number, fd);
    } else {
        printf("FAIL: unexpected system call %ld\n", number);
        abort();
    }
    va_end(ap);
    return result;
}

static int in_calloc; /* a C library's calloc() may call malloc() for the same block */

void*
wrap_malloc(size_t size) {
    void* ptr;
    if (in_calloc) {
        return real_malloc(size);
    }
    if (++calls == fail_at) {
        return NULL;
    }
    ptr = real_malloc(size);
    if (ptr) {
        ++live;
    }
    return ptr;
}

void*
wrap_calloc(size_t count, size_t size) {
    void* ptr;
    if (++calls == fail_at) {
        return NULL;
    }
    in_calloc = 1;
    ptr = real_calloc(count, size);
    in_calloc = 0;
    if (ptr) {
        ++live;
    }
    return ptr;
}

void
wrap_free(void* ptr) {
    if (ptr) {
        --live;
    }
    real_free(ptr);
}

// NOLINTEND(misc-use-internal-linkage)

/* the plan of a complex setup can run depth first (cfft_df_top() with
   one top pass): 4 lanes, at least three passes, the first of radix 4 */
static int
t_plan_allows(const PFFFT_Setup* s) {
    int count;
    const int* f = pffft_internal_plan(s, &count);
    return pffft_setup_simd_size(s) == 4 && count >= 3 && f[0] == 4;
}

/* The library's switches and limits as it was compiled
   (pffft_internal_pass_config(), pffft_internal_pass_limit()): a parent's
   options can give it others than this file sees in pffft_pass_config.h,
   whose functions (pffft_split_depth()) it still uses. */
static int
t_lib_config(int which) {
    const int v = pffft_internal_pass_config(which);
    assert(v == 0 || v == 1);
    return v;
}

/* the library's split limit of transform t on a CPU of kind 'kind'
   (PFFFT_SPLIT_CPU_*): all ones for a kind that never splits */
static unsigned long long
t_lib_split_max(pffft_transform_t t, int kind) {
    return pffft_internal_pass_limit(
        (t == PFFFT_REAL ? PFFFT_PASS_LIMIT_SPLIT_MAX_BYTES_REAL : PFFFT_PASS_LIMIT_SPLIT_MAX_BYTES_COMPLEX) + kind);
}

/* the library's depth-first threshold of Arm class cls (the A53 class's
   own, else the generic one, as pffft_arm_row() maps them) */
static unsigned long long
t_lib_df_min(int cls) {
    return pffft_internal_pass_limit(cls == PFFFT_ARM_CLASS_A53 ? PFFFT_PASS_LIMIT_DEPTH_FIRST_MIN_BYTES_ARM_A53
                                                                : PFFFT_PASS_LIMIT_DEPTH_FIRST_MIN_BYTES);
}

/* pffft_arm_class_needed() with the library's switch and thresholds: the
   default schedule of a complex setup whose buffer, 8 N bytes, is at least
   the smaller class threshold and below the larger */
static int
t_lib_class_needed(int n, pffft_transform_t t) {
    const unsigned long long bytes = 8ULL * (unsigned long long)n, other = t_lib_df_min(PFFFT_ARM_CLASS_OTHER),
                             a53 = t_lib_df_min(PFFFT_ARM_CLASS_A53);
    return t_lib_config(PFFFT_PASS_CONFIG_DEPTH_FIRST) && t == PFFFT_COMPLEX && n > 0
           && bytes >= (other < a53 ? other : a53) && bytes < (other < a53 ? a53 : other);
}

/* the forced modifiers of a setup that cannot need the class */
#define T_FORCED (PFFFT_BACKEND_BREADTH_FIRST | PFFFT_BACKEND_NO_SPLIT | PFFFT_BACKEND_NO_LINES)

/* the plan of the setup of N on 4 lanes, from a setup that cannot need
   the class (forced breadth first, unsplit, no line stores): its number of
   passes and first factor, and whether it can run depth first (in builds
   with that schedule) */
static int
t_plan(int n, pffft_transform_t t, int* first, int* df) {
    PFFFT_Setup* s = pffft_internal_new_setup(n, t, PFFFT_BACKEND_NATIVE | T_FORCED);
    int count;
    const int* f;
    assert(s);
    f = pffft_internal_plan(s, &count);
    *first = f[0];
    *df = t_lib_config(PFFFT_PASS_CONFIG_DEPTH_FIRST) && t == PFFFT_COMPLEX && t_plan_allows(s);
    pffft_destroy_setup(s);
    return count;
}

/* whether the complex plan of N runs depth first where its size allows */
static int
t_df_plan(int n) {
    int first, df;
    (void)t_plan(n, PFFFT_COMPLEX, &first, &df);
    return df;
}

/* the split limits' kind of an Arm class, as pffft_impl.h maps it */
static int
t_split_kind(int cls) {
    return cls == PFFFT_ARM_CLASS_A53 ? PFFFT_SPLIT_CPU_ARM_A53 : PFFFT_SPLIT_CPU_OTHER;
}

/* the split levels of the default setup of N on a system of split kind
   'kind', as the setups count them (pffft_split_depth()): real plans, and
   complex ones that do not run depth first */
static int
t_split_depth(int n, pffft_transform_t t, int kind) {
    int first, df;
    const int nf = t_plan(n, t, &first, &df);
    return t_lib_config(PFFFT_PASS_CONFIG_SPLIT)
               ? pffft_split_depth(pffft_array_bytes(n, t), nf, first, !df, t_lib_split_max(t, kind))
               : 0;
}

/* whether the split of the default setup of N depends on the class: the
   classes give it different split levels */
static int
t_split_needed(int n, pffft_transform_t t) {
    return t_split_depth(n, t, PFFFT_SPLIT_CPU_OTHER) != t_split_depth(n, t, PFFFT_SPLIT_CPU_ARM_A53);
}

/* whether the transforms of the 4-lane setup s of N run, in some mode, a
   pass or a finalize with a line-store form on its plan and schedule, as
   pffft_impl.h's pffft_lines_eligible() counts them (written out here):
   the ordered complex finalize with an even number of 4x4 blocks and an
   array of at least PFFFT_LINES_FINALIZE_MIN_BYTES; a radix-4 pass with
   ido = the vectors (real) or vector pairs (complex) over the product of
   the factors up to it: real with ido a multiple of 4 and at least 8;
   complex with ido even, or 1 with an even product of the factors before
   it in its block (of a split of L levels from factor L on; depth first,
   in the leaf, after the leading pass and the depth-first ones), not the
   leading pass of a depth-first setup, nor the depth-first passes after
   the first of them, which run in place, nor the first pass of a leaf of
   an odd number of passes, which does too */
static int
t_lines_plan(const PFFFT_Setup* s, int n, pffft_transform_t t) {
    const int vectors = n / 4, split = pffft_internal_split_levels(s), df = pffft_internal_depth_first_levels(s);
    const int leaf = df; /* the leaf's first factor: 1 + the depth-first passes after the leading one */
    const unsigned long long finalize_min = pffft_internal_lines_finalize_min_bytes();
    int count, k, j;
    const int* f = pffft_internal_plan(s, &count);
    if (t == PFFFT_COMPLEX && (vectors / 4) % 2 == 0 && pffft_array_bytes(n, t) >= finalize_min) {
        return 1;
    }
    for (k = 0; k < count; ++k) {
        int ido = vectors, l1 = 1, from = split < k ? split : k;
        for (j = 0; j <= k; ++j) {
            ido /= f[j];
        }
        if (f[k] != 4) {
            continue;
        }
        if (t == PFFFT_REAL) {
            if (ido % 4 == 0 && ido >= 8) {
                return 1;
            }
            continue;
        }
        if (df > 0) {
            if (k == 0 || (k > 1 && k < leaf) || (k == leaf && (count - leaf) % 2 != 0)) {
                continue;
            }
            from = k < leaf ? k : leaf;
        }
        for (j = from; j < k; ++j) {
            l1 *= f[j];
        }
        if (ido % 2 == 0 || (ido == 1 && l1 % 2 == 0)) {
            return 1;
        }
    }
    return 0;
}

/* whether the default setup of N, whose schedule s has, takes the
   line-store passes on a system of only Cortex-A53 cores or another one */
static int
t_lines(const PFFFT_Setup* s, int n, pffft_transform_t t, int only_a53) {
    return T_LINES && pffft_array_bytes(n, t) >= pffft_internal_lines_min_bytes(t, only_a53) && t_lines_plan(s, n, t);
}

/* whether the default setup of N may use the class: depth first, split
   or, on the schedule that it then has whatever the class (that of a
   setup without line stores, which does not scan), the line-store
   passes */
static int
t_class_needed(int n, pffft_transform_t t) {
    int needed;
    PFFFT_Setup* s;
    if (t == PFFFT_COMPLEX && t_lib_class_needed(n, t) && t_df_plan(n)) {
        return 1;
    }
    if (T_PROBE && t_split_needed(n, t)) {
        return 1;
    }
    if (!T_LINES) {
        return 0;
    }
    s = pffft_internal_new_setup(n, t, PFFFT_BACKEND_AUTO | PFFFT_BACKEND_NO_LINES);
    assert(s);
    needed = t_lines(s, n, t, 0) != t_lines(s, n, t, 1);
    pffft_destroy_setup(s);
    return needed;
}

/* the complex sizes of the checks: powers of two, 3 * 2^k (plans with a
   radix-6 pass), and plans with radix-5 passes */
static const int t_sizes[] = {
    16,    32,    64,     128,     256,    512,     1024,    2048,    4096,   8192, 16384,
    32768, 65536, 131072, 262144,  524288, 1048576, 2097152, 4194304, 96,     768,  6144,
    24576, 98304, 393216, 1572864, 48000,  96000,   100000,  192000,  800000, 800,
};
#define T_SIZE_COUNT ((int)(sizeof(t_sizes) / sizeof(t_sizes[0])))

/* setups that the class cannot decide, in a process that has not
   scanned: no CPU file */
static void
check_no_scan(void) {
    /* plans with radix 5 first; 800 (5, 5, 8): no radix-4 pass and a
       finalize below the line stores' threshold, so no line stores either
       (with PFFFT_TERMINAL_RADIX8 0: 2, 5, 5, 4, whose last pass has an
       even l1 but an odd one in the blocks of a split) */
    static const int ineligible[] = {96000, 100000, 192000, 800000, 48000, 800};
    static const int invalid[] = {70000, 65552, 100001, 1 << 27}; /* not sizes of the library */
    size_t i;
    PFFFT_Setup* s;
    for (i = 0; i < sizeof(ineligible) / sizeof(ineligible[0]); ++i) {
        if (t_class_needed(ineligible[i], PFFFT_COMPLEX)) {
            continue; /* a build with split limits for the classes: the split may */
        }
        s = pffft_new_setup(ineligible[i], PFFFT_COMPLEX);
        assert(s && pffft_internal_depth_first_levels(s) == 0);
        assert(pffft_internal_line_stores(s) == t_lines(s, ineligible[i], PFFFT_COMPLEX, 0));
        pffft_destroy_setup(s);
    }
    for (i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        assert(!pffft_new_setup(invalid[i], PFFFT_COMPLEX));
    }
    /* invalid transform types and sizes below a plan, in every split mode
       (with a zero class limit, the split lookup would factor them) */
    for (i = 0; i < 64; ++i) {
        const int n = (int)i - 1;
        assert(!pffft_new_setup(n, (pffft_transform_t)2));
        assert(!pffft_internal_new_setup(n, (pffft_transform_t)-1, PFFFT_BACKEND_AUTO | PFFFT_BACKEND_SPLIT));
        if (n < pffft_min_fft_size(PFFFT_COMPLEX)) {
            assert(!pffft_new_setup(n, PFFFT_COMPLEX));
        }
        if (n < pffft_min_fft_size(PFFFT_REAL)) {
            assert(!pffft_new_setup(n, PFFFT_REAL));
        }
    }
    for (i = 0; i < (size_t)T_SIZE_COUNT; ++i) {
        const int n = t_sizes[i];
        /* real transforms, forced schedules, sizes outside the thresholds */
        if (n >= pffft_min_fft_size(PFFFT_REAL) && n % 32 == 0 && !t_class_needed(n, PFFFT_REAL)) {
            s = pffft_new_setup(n, PFFFT_REAL);
            assert(s && pffft_internal_depth_first_levels(s) == 0);
            pffft_destroy_setup(s);
        }
        s = pffft_internal_new_setup(n, PFFFT_COMPLEX,
                                     PFFFT_BACKEND_AUTO | PFFFT_BACKEND_BREADTH_FIRST | PFFFT_BACKEND_NO_LINES);
        assert(s);
        pffft_destroy_setup(s);
        /* the line stores alone forced: they never scan */
        s = pffft_internal_new_setup(n, PFFFT_COMPLEX, PFFFT_BACKEND_AUTO | T_FORCED);
        assert(s);
        pffft_destroy_setup(s);
        s = pffft_internal_new_setup(n, PFFFT_COMPLEX,
                                     PFFFT_BACKEND_AUTO | PFFFT_BACKEND_BREADTH_FIRST | PFFFT_BACKEND_NO_SPLIT
                                         | PFFFT_BACKEND_LINES);
        assert(s && pffft_internal_line_stores(s) == T_LINES);
        pffft_destroy_setup(s);
        if (!(T_PROBE && t_split_needed(n, PFFFT_COMPLEX))) { /* the split of a forced depth first may */
            s = pffft_internal_new_setup(n, PFFFT_COMPLEX,
                                         PFFFT_BACKEND_AUTO | PFFFT_BACKEND_DEPTH_FIRST | PFFFT_BACKEND_NO_LINES);
            assert(s);
            pffft_destroy_setup(s);
        }
        if (!t_lib_class_needed(n, PFFFT_COMPLEX) && !t_class_needed(n, PFFFT_COMPLEX)) {
            s = pffft_new_setup(n, PFFFT_COMPLEX);
            assert(s);
            pffft_destroy_setup(s);
        }
    }
    assert(cpu_opens == 0);
}

/* the default complex setups of every size: the first one that can use
   the class scans (with the probe), without allocating, the others open
   nothing; returns the class (-1 without the probe) */
static int
check_first_scan(void) {
    int i, scanned = 0;
    for (i = 0; i < 2 * T_SIZE_COUNT; ++i) {
        const int n = t_sizes[i / 2], before = cpu_opens;
        const pffft_transform_t t = i & 1 ? PFFFT_REAL : PFFFT_COMPLEX;
        PFFFT_Setup* s;
        int needed;
        if (t == PFFFT_REAL && (n < pffft_min_fft_size(PFFFT_REAL) || n % 32)) {
            continue;
        }
        needed = T_PROBE && t_class_needed(n, t);
        calls = 0;
        s = pffft_new_setup(n, t);
        assert(s && calls == 3); /* the setup's three allocations, none of the scan */
        if (!scanned && needed) {
            assert(cpu_opens > before); /* the list at least */
            scanned = 1;
        } else {
            assert(cpu_opens == before);
        }
        pffft_destroy_setup(s);
    }
    {
        const int before = cpu_opens, cls = pffft_internal_arm_class();
        /* the class: there with the probe, scanned by now if any setup
           could use it, and then fixed */
        assert(T_PROBE ? cls >= 0 : cls == -1);
        assert(cpu_opens == before || (T_PROBE && !scanned));
        return cls;
    }
}

/* every complex and real setup: depth first exactly where the plan allows
   it and the buffer reaches the threshold of class cls, and split into as
   many levels as the limit of the class gives its plan (cls >= 0: with
   the probe; else checked only for zero CPU files) */
static void
check_setups(int cls) {
    const unsigned long long min_bytes = t_lib_df_min(cls);
    const int before = cpu_opens;
    int i;
    const int only_a53 = cls >= 0 && pffft_internal_arm_only_a53() == 1;
    for (i = 0; i < T_SIZE_COUNT; ++i) {
        const int n = t_sizes[i];
        const int df_plan = t_df_plan(n);
        PFFFT_Setup* s = pffft_new_setup(n, PFFFT_COMPLEX);
        assert(s);
        if (cls >= 0) {
            const int expected = df_plan && 8ULL * (unsigned long long)n >= min_bytes;
            assert((pffft_internal_depth_first_levels(s) > 0) == expected);
            assert(pffft_internal_split_levels(s) == t_split_depth(n, PFFFT_COMPLEX, t_split_kind(cls)));
        }
        assert(pffft_internal_line_stores(s) == (cls >= 0 && t_lines(s, n, PFFFT_COMPLEX, only_a53)));
        pffft_destroy_setup(s);
        if (n >= pffft_min_fft_size(PFFFT_REAL) && n % 32 == 0) {
            s = pffft_new_setup(n, PFFFT_REAL);
            assert(s && pffft_internal_depth_first_levels(s) == 0);
            if (cls >= 0) {
                assert(pffft_internal_split_levels(s) == t_split_depth(n, PFFFT_REAL, t_split_kind(cls)));
            }
            assert(pffft_internal_line_stores(s) == (cls >= 0 && t_lines(s, n, PFFFT_REAL, only_a53)));
            pffft_destroy_setup(s);
        }
    }
    assert(cpu_opens == before && pffft_internal_arm_class() == cls);
}

/* the split limits of the Cortex-A53 class, as measured: none, written
   out here, not taken from pffft_pass_config.h. On the class found, small
   setups that a limit near the L2 size would split stay unsplit: real
   81920 (320 KiB, from where one level gained in every mode at every
   larger size measured up to 2 MiB), complex 49152 (384 KiB, a plan that
   starts with radix 3). test_pffft_passes checks larger sizes through the
   plan and the split depth, without allocating their tables. In builds
   with the default limits and the split. */
static void
check_class_splits(int cls) {
#if T_DEFAULT_SPLIT_LIMITS
    PFFFT_Setup* s;
    int k;
    if (cls < 0 || !t_lib_config(PFFFT_PASS_CONFIG_SPLIT)) {
        return;
    }
    /* and the library's limits are those defaults too */
    for (k = 0; k < PFFFT_SPLIT_CPU_KINDS; ++k) {
        if (t_lib_split_max(PFFFT_REAL, k) != pffft_split_max_bytes(PFFFT_REAL, k)
            || t_lib_split_max(PFFFT_COMPLEX, k) != pffft_split_max_bytes(PFFFT_COMPLEX, k)) {
            return;
        }
    }
    s = pffft_new_setup(81920, PFFFT_REAL);
    assert(s && pffft_internal_split_levels(s) == 0);
    pffft_destroy_setup(s);
    s = pffft_new_setup(49152, PFFFT_COMPLEX);
    assert(s && pffft_internal_split_levels(s) == 0 && pffft_internal_depth_first_levels(s) == 0);
    pffft_destroy_setup(s);
#else
    (void)cls;
#endif
}

/* the readers of pffft_cpu_arm.h, which the library uses, are counted
   when this file calls them too: the wrapping works */
static void
check_interception(void) {
    char buf[PFFFT_ARM_MIDR_BYTES];
    const int before = opens;
    assert(PFFFT_ARM_READ_SYSCALL);
    assert(pffft_arm_read_file("/dev/null", buf, (int)sizeof(buf)) == 0);
    assert(opens == before + 1);
}

static int
check_cpu_files(const char* fixture, int expected) {
    int cls;
    /* no CPU file since the process started, not even in the allocation
       checks of a run without arguments (the control does not count) */
    assert(cpu_opens == 0);
    assert(pffft_internal_has_line_stores() == T_LINES);
    check_interception();
    assert(cpu_opens == 0);
    cpu_fixture = fixture;
    check_no_scan();
    cls = check_first_scan();
    check_setups(cls);
    check_class_splits(cls);
    printf("Arm CPU class %d%s%s (probe %s)\n", cls, fixture ? " of " : "", fixture ? fixture : "",
           T_PROBE ? "expected" : "not expected");
    if (!T_PROBE) {
        return 0;
    }
    if (fixture) {
        /* a fixed system: the header's scan, through the same files, finds
           the library's class */
        char root[PFFFT_ARM_PATH_BYTES];
        int cache = PFFFT_ARM_CLASS_UNKNOWN;
        pffft_arm_cpu_ops ops;
        const int len = snprintf(root, sizeof(root), "%s", fixture);
        assert(len > 0 && len < (int)sizeof(root));
        cpu_fixture = NULL;
        ops.read_cpu_list = pffft_arm_sysfs_cpu_list;
        ops.read_cpu_midr = pffft_arm_sysfs_midr;
        ops.ctx = root;
        if (pffft_arm_cached_class(&cache, &ops) != cls) {
            printf("FAIL: the library found class %d, the header %d\n", cls, cache);
            return 1;
        }
        if (cls != expected) {
            printf("FAIL: expected class %d\n", expected);
            return 1;
        }
        /* and whether every CPU is an A53, from the same scan */
        if (pffft_internal_arm_only_a53() != ((cache & PFFFT_ARM_ONLY_A53) != 0)) {
            printf("FAIL: the library and the header disagree on PFFFT_ARM_ONLY_A53\n");
            return 1;
        }
    }
    return 0;
}

#define T_MAX_FLOATS 1024

/* the forward transform of n fixed floats, for comparing setups */
static void
t_spectrum(const PFFFT_Setup* s, int n, float* out) {
    float in[T_MAX_FLOATS] __attribute__((aligned(16))) = {0}, work[T_MAX_FLOATS] __attribute__((aligned(16)));
    int k;
    assert(n <= T_MAX_FLOATS);
    for (k = 0; k < n; ++k) {
        in[k] = (float)((k * 37 + 11) % 101) - 50.0f;
    }
    pffft_transform_ordered(s, in, out, work, PFFFT_FORWARD);
}

/* The allocations of one kind of setup: each of the first two failing gives
   no setup and leaves nothing behind; the third is the table of roots: its
   failure gives the setup, with the same results. Returns 0 where the build
   or CPU has no such setup. */
static int
check_allocations(int n, pffft_transform_t transform, int backend, int lanes) {
    float ref[T_MAX_FLOATS] __attribute__((aligned(16))), out[T_MAX_FLOATS] __attribute__((aligned(16)));
    const int floats = transform == PFFFT_REAL ? n : 2 * n;
    PFFFT_Setup* s;
    int point;
    calls = 0;
    fail_at = 0;
    s = pffft_internal_new_setup(n, transform, backend);
    if (!s) {
        assert(calls == 0 && live == live0);
        return 0;
    }
    assert(calls == 3 && live == live0 + 2 && (lanes == 0 || pffft_setup_simd_size(s) == lanes));
    t_spectrum(s, floats, ref);
    pffft_destroy_setup(s);
    assert(live == live0);
    for (point = 1; point <= 3; ++point) {
        calls = 0;
        fail_at = point;
        s = pffft_internal_new_setup(n, transform, backend);
        fail_at = 0;
        assert((s != NULL) == (point == 3) && calls == point);
        if (s) {
            assert(live == live0 + 2);
            t_spectrum(s, floats, out);
            assert(memcmp(out, ref, (size_t)floats * sizeof(float)) == 0);
            pffft_destroy_setup(s);
        }
        assert(live == live0);
    }
    return 1;
}

int
main(int argc, char** argv) {
    int n, t;
    if (argc == 3) {
        /* a fixture system: only builds with the probe read it (77: skipped) */
        char* end = NULL;
        if (!T_PROBE) {
            printf("no Arm CPU probe in this build: fixture %s not read\n", argv[1]);
            return 77;
        }
        const long expected = strtol(argv[2], &end, 10);
        assert(end && *end == '\0');
        return check_cpu_files(argv[1], (int)expected);
    }
    assert(argc == 1);
    (void)argv;
    live0 = live;
    /* breadth-first setups without line stores (T_FORCED), which never ask
       for the class, so that the checks of the CPU files below start before
       the first scan */
    for (n = 256; n <= 512; n *= 2) {
        for (t = 0; t < 2; ++t) {
            const pffft_transform_t transform = t ? PFFFT_COMPLEX : PFFFT_REAL;
            /* the default choice and the 4-lane (or one-lane) backend */
            const int found = check_allocations(n, transform, PFFFT_BACKEND_AUTO | T_FORCED, 0);
            const int native = check_allocations(n, transform, PFFFT_BACKEND_NATIVE | T_FORCED, pffft_simd_size());
            assert(found && native);
            /* the 8-lane backend, where available: its failures are reported
               too, without falling back to (and allocating for) the 4-lane
               setup */
            (void)check_allocations(n, transform, PFFFT_BACKEND_W8 | T_FORCED, 8);
        }
    }
    /* this system */
    fail_at = 0;
    return check_cpu_files(NULL, -1);
}
