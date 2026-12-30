// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
 */

/*
  Whether pffft_new_setup() uses the 8-lane AVX2 backend at a size, from the
  CPU class of pffft_x86_wide_class(), the CPU vendor and, for real
  transforms of the inferred class, the L2 size; and the depth-first
  threshold of the 4-lane backend by CPU vendor.
  Static; pffft.c and the tests include this file.
*/

#ifndef PFFFT_WIDE_SELECT_H
#define PFFFT_WIDE_SELECT_H

#include "pffft_setup.h"
#include "pffft_wide_sizes.h"
#include "pffft_cpu_x86.h"

/* whether the 8-lane backend handles N: a multiple of 64 (complex) or 128
   (real) with N/8 = 2^a 3^b 5^c, at most PFFFT_MAX_N. Baseline ISA: runs
   before the CPU check. */
static int
pffft_wide_supports(int N, pffft_transform_t transform) {
    int m;
    if (N <= 0 || N > PFFFT_MAX_N) {
        return 0;
    }
    if (transform == PFFFT_REAL) {
        if (N % 128) {
            return 0;
        }
    } else if (transform == PFFFT_COMPLEX) {
        if (N % 64) {
            return 0;
        }
    } else {
        return 0;
    }
    m = N / 8;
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

static int
pffft_wide_in_table(const int* sizes, int count, int N) {
    int lo = 0, hi = count;
    while (lo < hi) {
        const int mid = lo + (hi - lo) / 2;
        if (sizes[mid] == N) {
            return 1;
        }
        if (sizes[mid] < N) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return 0;
}

/* The largest array, 8 N bytes, that complex transforms run with 8 lanes on
   the CPUs that were not measured here (pffft_cpu_x86.h). These are upstream
   PFFFT's limits, above which it splits a transform into blocks that fit the
   cache, with 4 lanes, but for two: on Granite Rapids it splits from 1 MiB
   on (here 131072 points run depth first, which its 8 lanes do not), and
   AMD families after 1Fh, unknown yet, have the lower limit there. Of the
   110 sizes to 1 MiB that the 8-lane backend supports, all are in the table
   of the measured Zen 3 desktop CPU and 109 in that of Zen 4, of the 91 from
   there to 8 MiB all and 78. */
#define PFFFT_WIDE_COMPLEX_MAX_BYTES     1048576u
#define PFFFT_WIDE_COMPLEX_MAX_BYTES_AMD 8388608u

/* fused: whether the 8-lane code has fused multiply-adds (no
   PFFFT_DISABLE_FMA). Without them the backward error at 384 points is 5.05%
   above that of the 4 lanes, where a new default may cost 5%
   (tools/accuracy_compare.py). */
static int
pffft_wide_complex_rule(int N, int vendor, int fused) {
    return pffft_wide_supports(N, PFFFT_COMPLEX) && (fused || N != 384)
           && (unsigned)N * 8u
                  <= (vendor == PFFFT_X86_VENDOR_AMD ? PFFFT_WIDE_COMPLEX_MAX_BYTES_AMD : PFFFT_WIDE_COMPLEX_MAX_BYTES);
}

/* Bytes the inferred class may need at N: input, output, work and the
   setup's twiddles, one buffer each. Keeping them in L2 is a conservative
   rule for CPUs that were not measured: it stays where the instruction
   saving per element dominates, not a claim about cache residency. */
static unsigned long long
pffft_wide_working_set(int N, pffft_transform_t transform) {
    return 4ull * (unsigned long long)N * (transform == PFFFT_REAL ? 4u : 8u);
}

/* the 8-lane size tables of a CPU class: real and complex sizes and their
   counts */
typedef struct {
    const int* real_sizes;
    const int* complex_sizes;
    int real_count;
    int complex_count;
} pffft_wide_tables_t;

/* nonzero if the 8-lane backend is the default at N for a CPU of class cls
   (PFFFT_X86_WIDE_*) and vendor (PFFFT_X86_VENDOR_*) with an L2 of l2_bytes
   (0: unknown), and with fused multiply-adds or not. The tables are
   looked up by class, not chosen in a switch: MSVC without optimization
   (/Od) compiles a switch of six or more dense cases to a jump table that
   keeps its index in a stack slot, which the instruction audit cannot prove
   (tests/check_isa_baseline.py), so the MSVC x64 Debug image audit fails on
   the table's bytes. */
static int
pffft_wide_default(int N, pffft_transform_t transform, int cls, int vendor, unsigned long long l2_bytes, int fused) {
    static const pffft_wide_tables_t tables[] = {
        [PFFFT_X86_WIDE_OFF] = {0, 0, 0, 0},
        /* complex sizes of this class and of PFFFT_X86_WIDE_COMPLEX: by rule */
        [PFFFT_X86_WIDE_INFERRED] = {pffft_wide_inferred_real_sizes, 0, PFFFT_WIDE_INFERRED_REAL_COUNT, 0},
        [PFFFT_X86_WIDE_ZEN3] =
            {
                pffft_wide_zen3_real_sizes,
                pffft_wide_zen3_complex_sizes,
                PFFFT_WIDE_ZEN3_REAL_COUNT,
                PFFFT_WIDE_ZEN3_COMPLEX_COUNT,
            },
        [PFFFT_X86_WIDE_ZEN4] =
            {
                pffft_wide_zen4_real_sizes,
                pffft_wide_zen4_complex_sizes,
                PFFFT_WIDE_ZEN4_REAL_COUNT,
                PFFFT_WIDE_ZEN4_COMPLEX_COUNT,
            },
        [PFFFT_X86_WIDE_ZEN3_DESKTOP] =
            {
                pffft_wide_zen3_desktop_real_sizes,
                pffft_wide_zen3_desktop_complex_sizes,
                PFFFT_WIDE_ZEN3_DESKTOP_REAL_COUNT,
                PFFFT_WIDE_ZEN3_DESKTOP_COMPLEX_COUNT,
            },
        [PFFFT_X86_WIDE_ZEN3_SERVER] =
            {
                pffft_wide_zen3_server_real_sizes,
                pffft_wide_zen3_server_complex_sizes,
                PFFFT_WIDE_ZEN3_SERVER_REAL_COUNT,
                PFFFT_WIDE_ZEN3_SERVER_COMPLEX_COUNT,
            },
        /* large complex sizes only: pffft_cpu_x86.h */
        [PFFFT_X86_WIDE_HASWELL_X] =
            {
                pffft_wide_haswell_x_real_sizes,
                pffft_wide_haswell_x_complex_sizes,
                PFFFT_WIDE_HASWELL_X_REAL_COUNT,
                PFFFT_WIDE_HASWELL_X_COMPLEX_COUNT,
            },
    };
    const int real = transform == PFFFT_REAL;
    const pffft_wide_tables_t* t;
    if (!real && (cls == PFFFT_X86_WIDE_COMPLEX || cls == PFFFT_X86_WIDE_INFERRED)) {
        return pffft_wide_complex_rule(N, vendor, fused);
    }
    if (cls < 0 || cls >= (int)(sizeof(tables) / sizeof(tables[0]))) {
        return 0;
    }
    if (cls == PFFFT_X86_WIDE_INFERRED && (!l2_bytes || pffft_wide_working_set(N, transform) > l2_bytes)) {
        return 0;
    }
    t = &tables[cls];
    return real ? pffft_wide_in_table(t->real_sizes, t->real_count, N)
                : pffft_wide_in_table(t->complex_sizes, t->complex_count, N);
}

/* the smallest buffer, in bytes, for the depth-first schedule of a 4-lane
   complex setup on a CPU of vendor PFFFT_X86_VENDOR_* (pffft_pass_config.h,
   which must be included first) */
static unsigned long long
pffft_df_min_bytes_native(int vendor) {
#ifndef PFFFT_PASS_CONFIG_H
#error "pffft_df_min_bytes_native() needs pffft_pass_config.h"
#endif
    switch (vendor) {
        case PFFFT_X86_VENDOR_INTEL: return (unsigned long long)(PFFFT_DEPTH_FIRST_MIN_BYTES_INTEL);
        case PFFFT_X86_VENDOR_AMD: return (unsigned long long)(PFFFT_DEPTH_FIRST_MIN_BYTES_AMD);
        default: return (unsigned long long)(PFFFT_DEPTH_FIRST_MIN_BYTES);
    }
}

#endif /* PFFFT_WIDE_SELECT_H */
