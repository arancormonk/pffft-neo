// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
 * Exercise both allocations inside each setup, including retry and cleanup,
 * and the files that setups open: the CPU files of the Arm CPU probe.
 *
 * usage: test_setup_alloc [FIXTURE CLASS]
 * Each run is a fresh process, so the probe has not scanned yet. Setups
 * whose schedule the class cannot decide (sizes outside the thresholds,
 * plans that cannot run depth first, invalid sizes, real transforms,
 * forced schedules) open no CPU file; then the first setup that can use
 * the class scans, without allocating, and later ones open nothing. Every
 * complex setup must be depth first exactly where its plan allows and its
 * buffer reaches the threshold of the class found. Without arguments the
 * probe reads this system; with them it reads FIXTURE (a directory like
 * /sys/devices/system/cpu) and must find CLASS (PFFFT_ARM_CLASS_*).
 * Whether the build has the probe is derived here from the target and the
 * library's definitions, not asked of the library.
 */
#include <assert.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pffft/pffft.h>
#include "pffft_internal.h"

/* pffft_pass_config.h needs SIMD_SZ; its thresholds do not depend on it */
#define SIMD_SZ 4
#include "pffft_pass_config.h"
#include "pffft_cpu_arm.h"

/* the condition of PFFFT_ARM_CPU_PROBE in pffft_impl.h, with the NEON
   backend selected as simd/pf_neon_float.h selects it on AArch64 */
#if defined(__aarch64__) && defined(__linux__) && defined(__GNUC__) && defined(__ARM_NEON)                             \
    && !defined(PFFFT_SIMD_DISABLE) && !defined(PFFFT_DISABLE_ARM_CPU_PROBE)
#define T_PROBE 1
#else
#define T_PROBE 0
#endif

static int calls, fail_at, live;
static int opens, cpu_opens;    /* open calls, those of CPU files */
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

// GNU ld --wrap requires these exact external names.
// NOLINTBEGIN(bugprone-reserved-identifier,misc-use-internal-linkage)
void* __real_malloc(size_t size);
void __real_free(void* ptr);
void* __wrap_malloc(size_t size);
void __wrap_free(void* ptr);
int __real_open(const char* path, int flags, ...);
int __wrap_open(const char* path, int flags, ...);

int
__wrap_open(const char* path, int flags, ...) {
    char moved[PFFFT_ARM_PATH_BYTES];
    int mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    path = t_path(path, moved, sizeof(moved));
    return path ? __real_open(path, flags, mode) : -1;
}

/* builds with large-file offsets (-D_FILE_OFFSET_BITS=64) call open64 */
#ifdef PFFFT_TEST_WRAP_OPEN64
int __real_open64(const char* path, int flags, ...);
int __wrap_open64(const char* path, int flags, ...);

int
__wrap_open64(const char* path, int flags, ...) {
    char moved[PFFFT_ARM_PATH_BYTES];
    int mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    path = t_path(path, moved, sizeof(moved));
    return path ? __real_open64(path, flags, mode) : -1;
}
#endif

void*
__wrap_malloc(size_t size) {
    void* ptr;
    if (++calls == fail_at) {
        return NULL;
    }
    ptr = __real_malloc(size);
    if (ptr) {
        ++live;
    }
    return ptr;
}

void
__wrap_free(void* ptr) {
    if (ptr) {
        --live;
    }
    __real_free(ptr);
}

// NOLINTEND(bugprone-reserved-identifier,misc-use-internal-linkage)

/* the plan of a complex setup can run depth first (cfft_df_top() with
   one top pass): 4 lanes, at least three passes, the first of radix 4 */
static int
t_plan_allows(const PFFFT_Setup* s) {
    int count;
    const int* f = pffft_internal_plan(s, &count);
    return pffft_setup_simd_size(s) == 4 && count >= 3 && f[0] == 4;
}

/* the complex sizes of the checks: powers of two, 3 * 2^k (plans with a
   radix-6 pass), and plans with radix-5 passes */
static const int t_sizes[] = {16,    32,    64,     128,     256,    512,     1024,    2048,    4096,  8192, 16384,
                              32768, 65536, 131072, 262144,  524288, 1048576, 2097152, 4194304, 96,    768,  6144,
                              24576, 98304, 393216, 1572864, 48000,  96000,   100000,  192000,  800000};
#define T_SIZE_COUNT ((int)(sizeof(t_sizes) / sizeof(t_sizes[0])))

/* setups that the class cannot decide, in a process that has not
   scanned: no CPU file */
static void
check_no_scan(void) {
    static const int ineligible[] = {96000, 100000, 192000, 800000, 48000}; /* plans with radix 5 first */
    static const int invalid[] = {70000, 65552, 100001, 1 << 27};           /* not sizes of the library */
    size_t i;
    PFFFT_Setup* s;
    for (i = 0; i < sizeof(ineligible) / sizeof(ineligible[0]); ++i) {
        s = pffft_new_setup(ineligible[i], PFFFT_COMPLEX);
        assert(s && pffft_internal_depth_first_levels(s) == 0);
        pffft_destroy_setup(s);
    }
    for (i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        assert(!pffft_new_setup(invalid[i], PFFFT_COMPLEX));
    }
    for (i = 0; i < (size_t)T_SIZE_COUNT; ++i) {
        const int n = t_sizes[i];
        /* real transforms, forced schedules, sizes outside the thresholds */
        if (n >= pffft_min_fft_size(PFFFT_REAL) && n % 32 == 0) {
            s = pffft_new_setup(n, PFFFT_REAL);
            assert(s && pffft_internal_depth_first_levels(s) == 0);
            pffft_destroy_setup(s);
        }
        s = pffft_internal_new_setup(n, PFFFT_COMPLEX, PFFFT_BACKEND_AUTO | PFFFT_BACKEND_BREADTH_FIRST);
        assert(s);
        pffft_destroy_setup(s);
        s = pffft_internal_new_setup(n, PFFFT_COMPLEX, PFFFT_BACKEND_AUTO | PFFFT_BACKEND_DEPTH_FIRST);
        assert(s);
        pffft_destroy_setup(s);
        if (!pffft_arm_class_needed(n, PFFFT_COMPLEX, PFFFT_DF_AUTO)) {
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
    for (i = 0; i < T_SIZE_COUNT; ++i) {
        const int n = t_sizes[i], before = cpu_opens;
        PFFFT_Setup* s;
        calls = 0;
        s = pffft_new_setup(n, PFFFT_COMPLEX);
        assert(s && calls == 2); /* the setup's two allocations, none of the scan */
        if (T_PROBE && !scanned && pffft_arm_class_needed(n, PFFFT_COMPLEX, PFFFT_DF_AUTO) && t_plan_allows(s)) {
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
   it and the buffer reaches the threshold of class cls (>= 0: with the
   probe; else checked only for zero CPU files) */
static void
check_setups(int cls) {
    const unsigned long long min_bytes = pffft_arm_row(cls)->df_min_bytes;
    const int before = cpu_opens;
    int i;
    for (i = 0; i < T_SIZE_COUNT; ++i) {
        const int n = t_sizes[i];
        PFFFT_Setup* s = pffft_new_setup(n, PFFFT_COMPLEX);
        assert(s);
        if (cls >= 0) {
            const int expected = PFFFT_DEPTH_FIRST && t_plan_allows(s) && 8ULL * (unsigned long long)n >= min_bytes;
            assert((pffft_internal_depth_first_levels(s) > 0) == expected);
        }
        pffft_destroy_setup(s);
        if (n >= pffft_min_fft_size(PFFFT_REAL) && n % 32 == 0) {
            s = pffft_new_setup(n, PFFFT_REAL);
            assert(s && pffft_internal_depth_first_levels(s) == 0);
            pffft_destroy_setup(s);
        }
    }
    assert(cpu_opens == before && pffft_internal_arm_class() == cls);
}

/* the open() calls of this file are counted too: the wrapping works */
static void
check_interception(void) {
    const int before = opens;
    const int fd = open("/dev/null", O_RDONLY);
    assert(opens == before + 1);
    if (fd >= 0) {
        (void)close(fd);
    }
}

static int
check_cpu_files(const char* fixture, int expected) {
    int cls;
    check_interception();
    cpu_fixture = fixture;
    cpu_opens = 0;
    check_no_scan();
    cls = check_first_scan();
    check_setups(cls);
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
    }
    return 0;
}

int
main(int argc, char** argv) {
    int n, point;
    if (argc == 3) {
        /* a fixture system */
        char* end = NULL;
        const long expected = strtol(argv[2], &end, 10);
        assert(end && *end == '\0');
        return check_cpu_files(argv[1], (int)expected);
    }
    assert(argc == 1);
    (void)argv;
    for (n = 256; n <= 512; n *= 2) {
        for (point = 1; point <= 2; ++point) {
            PFFFT_Setup* s;
            calls = 0;
            fail_at = point;
            s = pffft_new_setup(n, PFFFT_REAL);
            assert(!s && calls == point && live == 0);
            calls = 0;
            fail_at = 0;
            s = pffft_new_setup(n, PFFFT_REAL);
            assert(s && calls == 2);
            pffft_destroy_setup(s);
            assert(live == 0);
            /* the 8-lane backend, where available: its failures are reported too,
         without falling back to (and allocating for) the 4-lane setup */
            calls = 0;
            fail_at = 0;
            s = pffft_internal_new_setup(n, PFFFT_REAL, PFFFT_BACKEND_W8);
            if (s) {
                assert(calls == 2 && pffft_setup_simd_size(s) == 8);
                pffft_destroy_setup(s);
                assert(live == 0);
                calls = 0;
                fail_at = point;
                s = pffft_internal_new_setup(n, PFFFT_REAL, PFFFT_BACKEND_W8);
                assert(!s && calls == point && live == 0);
            }
        }
    }
    /* this system */
    fail_at = 0;
    return check_cpu_files(NULL, -1);
}
