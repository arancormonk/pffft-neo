// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
 * Exercise both allocations inside each setup, including retry and cleanup,
 * and the files that setups open: the CPU files of the Arm CPU probe.
 *
 * usage: test_setup_alloc [FIXTURE CLASS]
 * Without arguments: the allocations, then setups on this system, which
 * open CPU files only in builds with the Arm CPU probe, and there only in
 * the first setup whose schedule depends on the class. With arguments the
 * probe reads FIXTURE (a directory like /sys/devices/system/cpu) instead,
 * and must find CLASS (PFFFT_ARM_CLASS_*) and give the setups its
 * depth-first threshold.
 */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pffft/pffft.h>
#include "pffft_internal.h"

/* pffft_pass_config.h needs SIMD_SZ; its thresholds do not depend on it */
#define SIMD_SZ 4
#include "pffft_pass_config.h"
#include "pffft_cpu_arm.h"

// GNU ld --wrap requires these exact external names.
// NOLINTBEGIN(bugprone-reserved-identifier,misc-use-internal-linkage)
void* __real_malloc(size_t size);
void __real_free(void* ptr);
void* __wrap_malloc(size_t size);
void __wrap_free(void* ptr);
FILE* __real_fopen(const char* path, const char* mode);
FILE* __wrap_fopen(const char* path, const char* mode);
static int calls, fail_at, live;
static int opens, cpu_opens;    /* fopen calls, those of CPU files */
static const char* cpu_fixture; /* where CPU files are read from instead, or NULL */

FILE*
__wrap_fopen(const char* path, const char* mode) {
    static const char sys[] = PFFFT_ARM_SYSFS_CPU;
    ++opens;
    if (strncmp(path, sys, sizeof(sys) - 1) == 0) {
        ++cpu_opens;
        if (cpu_fixture) {
            char moved[PFFFT_ARM_PATH_BYTES];
            if (snprintf(moved, sizeof(moved), "%s%s", cpu_fixture, path + sizeof(sys) - 1) >= (int)sizeof(moved)) {
                return NULL;
            }
            return __real_fopen(moved, mode);
        }
    }
    return __real_fopen(path, mode);
}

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

/* complex and real setups of the powers of two from 2^4 to 2^22 points;
   cls >= 0: a build with the probe, whose complex setups from 2^8 points
   on (plans that start with radix-4 passes) must be depth first exactly
   from the threshold of class cls */
static void
check_setups(int cls) {
    const unsigned long long min_bytes = pffft_arm_row(cls)->df_min_bytes;
    int n, first = 1;
    for (n = 16; n <= (1 << 22); n *= 2) {
        const int before = cpu_opens, needed = pffft_arm_class_needed(n, PFFFT_COMPLEX, 0);
        PFFFT_Setup* s = pffft_new_setup(n, PFFFT_COMPLEX);
        assert(s);
        /* the CPU files: only for the first setup that needs the class */
        assert(cpu_opens == before || (needed && first));
        first = first && !needed;
        if (cls >= 0 && n >= 256 && PFFFT_DEPTH_FIRST) {
            const int df = pffft_internal_depth_first_levels(s) > 0;
            assert(df == (8ULL * (unsigned long long)n >= min_bytes));
        }
        pffft_destroy_setup(s);
        if (n >= pffft_min_fft_size(PFFFT_REAL)) {
            s = pffft_new_setup(n, PFFFT_REAL);
            assert(s && pffft_internal_depth_first_levels(s) == 0);
            pffft_destroy_setup(s);
        }
    }
}

/* fresh: no setup of this process has scanned yet */
static int
check_cpu_files(const char* fixture, int expected, int fresh) {
    int opens_before, cls;
    FILE* f;
    /* the interception works: this file's own fopen is counted */
    opens_before = opens;
    f = fopen("/dev/null", "rb");
    assert(opens == opens_before + 1);
    if (f) {
        (void)fclose(f);
    }
    cpu_fixture = fixture;
    cpu_opens = 0;
    if (pffft_internal_arm_class() < 0) {
        /* no probe: no CPU file */
        check_setups(-1);
        assert(cpu_opens == 0);
        printf("no Arm CPU probe in this build\n");
        return 0;
    }
    /* the probe: the call above scanned in a fresh process (the scan reads
       the list at least); setups add no reads */
    assert(cpu_opens >= 1 || !fresh);
    cls = pffft_internal_arm_class();
    cpu_opens = 0;
    check_setups(cls);
    assert(cpu_opens == 0);
    printf("Arm CPU class %d%s%s\n", cls, fixture ? " of " : "", fixture ? fixture : "");
    /* the library's result is the header's, scanned here once more */
    {
        char root[PFFFT_ARM_PATH_BYTES];
        int cache = PFFFT_ARM_CLASS_UNKNOWN;
        pffft_arm_cpu_ops ops;
        const int len = snprintf(root, sizeof(root), "%s", fixture ? fixture : PFFFT_ARM_SYSFS_CPU);
        assert(len > 0 && len < (int)sizeof(root));
        cpu_fixture = NULL;
        ops.read_cpu_list = pffft_arm_sysfs_cpu_list;
        ops.read_cpu_midr = pffft_arm_sysfs_midr;
        ops.ctx = root;
        if (pffft_arm_cached_class(&cache, &ops) != cls) {
            printf("FAIL: the library found class %d, the header %d\n", cls, cache);
            return 1;
        }
    }
    if (fixture && cls != expected) {
        printf("FAIL: expected class %d\n", expected);
        return 1;
    }
    return 0;
}

/* the first setups of a process that need the class scan once, the
   others not at all */
static void
check_first_scan(void) {
    int n, scans = 0, needed = 0, probe;
    for (n = 16; n <= (1 << 22); n *= 2) {
        const int before = cpu_opens;
        PFFFT_Setup* s = pffft_new_setup(n, PFFFT_COMPLEX);
        assert(s);
        if (cpu_opens != before) {
            /* the first one that needs the class */
            assert(pffft_arm_class_needed(n, PFFFT_COMPLEX, 0) && !needed);
            ++scans;
        }
        needed = needed || pffft_arm_class_needed(n, PFFFT_COMPLEX, 0);
        pffft_destroy_setup(s);
    }
    /* with the probe exactly one scan if any setup needed it, else none */
    probe = pffft_internal_arm_class() >= 0;
    assert(scans == (probe && needed));
}

int
main(int argc, char** argv) {
    int n, point;
    if (argc == 3) {
        /* a fixture system, in a process of its own: the class is
           scanned once per process */
        const char* end = NULL;
        long expected = strtol(argv[2], (char**)&end, 10);
        assert(end && *end == '\0');
        return check_cpu_files(argv[1], (int)expected, 1);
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
    /* this system: the first setup that needs the class scans */
    cpu_opens = 0;
    check_first_scan();
    return check_cpu_files(NULL, -1, 0);
}
