// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
 */

/*
  Contract tests for the setup-selected 8-lane AVX2 float backend
  (src/pffft_wide_impl.h); test_pffft_accuracy checks its numerics.

  - CPU detection: decoding truth table, and the order of the probes
    (XGETBV only after CPUID reports OSXSAVE and AVX, CPUID leaf 7 only
    when leaf 0 reports it), through fake CPUID/XGETBV operations.
  - Backend selection: deterministic, sizes the backend does not handle
    stay with the 4-lane implementation, and the default picks it at the
    measured sizes of pffft_wide_sizes.h or, for complex transforms on CPUs
    that were not measured, by the rule of pffft_wide_select.h.
  - Depth-first threshold of the 4-lane backend and the split limits
    (PFFFT_SPLIT): by vendor through the fake operations, and at the sizes
    around them on this CPU.
  - Alignment: the API promises only 16-byte aligned buffers. All eight
    transform modes and every spectral operation run with each distinct
    buffer (input, second operand, output, work) at 16 mod 32 bytes or 64-byte
    aligned, independently, with every alias pattern the API allows and
    work = NULL, and must give bit-identical results to separate 64-byte
    aligned buffers without touching guard regions around them.
  - Concurrency: setups are created and used from several threads.
  - Stack: with a work buffer from the caller the 8-lane transforms and the
    reorder run in a thread with a small stack.
*/

/* tests/private_definitions gives the library a private definition,
   T_PARENT_PRIVATE_DEFINITION, and this test T_EXPECT_PARENT_PRIVATE_DEFINITION:
   the library's private definitions must reach this test's sources */
#if defined(T_EXPECT_PARENT_PRIVATE_DEFINITION) && !defined(T_PARENT_PRIVATE_DEFINITION)
#error "the library's private definitions did not reach this test"
#endif

#include "pffft/pffft.h"
#include "pffft_internal.h"
/* whether the build gives the thresholds of the 4-lane FMA rule
   (pffft_cpu_x86.h), before the header sets the defaults */
#if defined(PFFFT_X86_V3_MIN_BYTES) || defined(PFFFT_X86_V3_MAX_BYTES)
#define T_V3_DEFAULT_LIMITS 0
#else
#define T_V3_DEFAULT_LIMITS 1
#endif
#include "pffft_cpu_x86.h"
/* the pass schedule's limits as this file sees them, for the checks of
   the headers' functions (pffft_wide_select.h, pffft_split_select.h); the
   8-lane backend is built only next to the 4-lane SSE one. The checks of
   the library's choices take its own (t_lib_*()). */
#define SIMD_SZ 4
#include "pffft_pass_config.h"
#include "pffft_wide_select.h"
#include "pffft_split_select.h"
/* the library's PFFFT_SPLIT and PFFFT_TERMINAL_RADIX8 as it was compiled
   (pffft_internal_pass_config(), set in main()) */
static int t_split, t_terminal_radix8;
/* the split limits as pffft_split_max_bytes() must return them */
#define T_SPLIT_LIMIT(x) ((long long)(x) < 0 ? ~0ull : (unsigned long long)(x))
static const unsigned long long t_split_real[3] = {
    T_SPLIT_LIMIT(PFFFT_SPLIT_MAX_BYTES_REAL),
    T_SPLIT_LIMIT(PFFFT_SPLIT_MAX_BYTES_REAL_INTEL),
    T_SPLIT_LIMIT(PFFFT_SPLIT_MAX_BYTES_REAL_AMD),
};
static const unsigned long long t_split_complex[3] = {
    T_SPLIT_LIMIT(PFFFT_SPLIT_MAX_BYTES_COMPLEX),
    T_SPLIT_LIMIT(PFFFT_SPLIT_MAX_BYTES_COMPLEX_INTEL),
    T_SPLIT_LIMIT(PFFFT_SPLIT_MAX_BYTES_COMPLEX_AMD),
};
#undef T_SPLIT_LIMIT
static const unsigned long long t_df_min_other = (unsigned long long)(PFFFT_DEPTH_FIRST_MIN_BYTES);
static const unsigned long long t_df_min_intel = (unsigned long long)(PFFFT_DEPTH_FIRST_MIN_BYTES_INTEL);
static const unsigned long long t_df_min_amd = (unsigned long long)(PFFFT_DEPTH_FIRST_MIN_BYTES_AMD);
#undef SIMD_SZ

/* the library's split limit of transform t on a CPU of kind 'kind'
   (PFFFT_SPLIT_CPU_*), as pffft_split_max_bytes() gives it: all ones for
   a kind that never splits */
static unsigned long long
t_lib_split_max(pffft_transform_t t, int kind) {
    return pffft_internal_pass_limit(
        (t == PFFFT_REAL ? PFFFT_PASS_LIMIT_SPLIT_MAX_BYTES_REAL : PFFFT_PASS_LIMIT_SPLIT_MAX_BYTES_COMPLEX) + kind);
}

#if (defined(__x86_64__) || defined(_M_X64)) && !defined(_M_ARM64EC)
/* the library's 4-lane depth-first threshold for a CPU of vendor
   PFFFT_X86_VENDOR_*, as pffft_df_min_bytes_native() gives it (x86-64
   only, like its one user, test_df_threshold_here()) */
static unsigned long long
t_lib_df_min(int vendor) {
    int which = PFFFT_PASS_LIMIT_DEPTH_FIRST_MIN_BYTES;
    if (vendor == PFFFT_X86_VENDOR_INTEL) {
        which = PFFFT_PASS_LIMIT_DEPTH_FIRST_MIN_BYTES_INTEL;
    } else if (vendor == PFFFT_X86_VENDOR_AMD) {
        which = PFFFT_PASS_LIMIT_DEPTH_FIRST_MIN_BYTES_AMD;
    }
    return pffft_internal_pass_limit(which);
}
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#ifdef PFFFT_TEST_THREADS
#include <pthread.h>
#include <unistd.h>
/* the sanitizers that make every stack frame much larger */
#ifdef __SANITIZE_ADDRESS__
#define T_LARGE_FRAMES
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(memory_sanitizer)
#define T_LARGE_FRAMES
#endif
#endif
/* test_stack(): not with those, and only where a thread can be given a stack
   size, an option of POSIX */
#if defined(_POSIX_THREAD_ATTR_STACKSIZE) && _POSIX_THREAD_ATTR_STACKSIZE > 0 && !defined(T_LARGE_FRAMES)
#define T_STACK_TEST
#endif
#endif

static int failures = 0;
/* --emulated: the dispatch checks bounded for a CPU emulator
   (tests/run_emulated_cpu_tests.sh): the setups on fake CPUs at the small
   sizes and the thresholds of the 4-lane FMA and prefetching rules, none
   of the large setups of the vendor's split and depth-first limits and of
   the size table, which native runs check */
static int t_emulated = 0;
/* whether the library has the prefetching passes (PFFFT_PREFETCH,
   pffft_wide_config.h), as the library says (pffft_internal_has_prefetch():
   whatever options reached it, which this test need not have): where the
   CPU check leaves the 4-lane code, the rest of that rule decides nothing;
   set by main */
static int t_prefetch = 0;

static void
check(int ok, const char* what, int a, int b) {
    if (!ok) {
        ++failures;
        printf("FAIL: %s (%d, %d)\n", what, a, b);
    }
}

/* the sizes the 8-lane backend supports, as pffft_wide_supports() has them */
static int
wide_eligible(int N, pffft_transform_t t) {
    int m;
    if (N <= 0 || N % (t == PFFFT_REAL ? 128 : 64)) {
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
in_table(const int* table, int count, int N) {
    int i;
    for (i = 0; i < count; ++i) {
        if (table[i] == N) {
            return 1;
        }
    }
    return 0;
}

/* the largest size the lookup checks reach: one step (64 points) beyond
   the largest entry of the table, and at least 2^20 */
static int
lookup_top(const int* table, int count, int top) {
    if (count > 0 && table[count - 1] > top) {
        top = table[count - 1];
    }
    return top;
}

/* ---------------- CPU detection ---------------- */

#define ECX_ALL                                                                                                        \
    (PFFFT_X86_ECX1_SSE3 | PFFFT_X86_ECX1_SSSE3 | PFFFT_X86_ECX1_SSE41 | PFFFT_X86_ECX1_SSE42 | PFFFT_X86_ECX1_POPCNT  \
     | PFFFT_X86_ECX1_XSAVE | PFFFT_X86_ECX1_OSXSAVE | PFFFT_X86_ECX1_AVX | PFFFT_X86_ECX1_FMA | PFFFT_X86_ECX1_MOVBE  \
     | PFFFT_X86_ECX1_F16C)

#define ECX81_ALL PFFFT_X86_ECX81_LZCNT

static void
test_decode(void) {
    const unsigned avx2 = PFFFT_X86_EBX7_AVX2 | PFFFT_X86_EBX7_BMI1 | PFFFT_X86_EBX7_BMI2;
    check(pffft_x86_decode_wide(7, ECX_ALL, avx2, ECX81_ALL, 0x7, 1) == 1, "decode: all features", 0, 0);
    check(pffft_x86_decode_wide(0xd, ECX_ALL, avx2, ECX81_ALL, 0xe7, 1) == 1, "decode: AVX-512 state too", 0, 0);
    check(pffft_x86_decode_wide(7, ECX_ALL & ~PFFFT_X86_ECX1_FMA, avx2, ECX81_ALL, 0x7, 1) == 0, "decode: no FMA", 0,
          0);
    check(pffft_x86_decode_wide(7, ECX_ALL & ~PFFFT_X86_ECX1_FMA, avx2, ECX81_ALL, 0x7, 0) == 1,
          "decode: no FMA, not needed", 0, 0);
    check(pffft_x86_decode_wide(7, ECX_ALL & ~PFFFT_X86_ECX1_AVX, avx2, ECX81_ALL, 0x7, 1) == 0, "decode: no AVX", 0,
          0);
    check(pffft_x86_decode_wide(7, ECX_ALL & ~PFFFT_X86_ECX1_OSXSAVE, avx2, ECX81_ALL, 0x7, 1) == 0,
          "decode: no OSXSAVE", 0, 0);
    check(pffft_x86_decode_wide(7, ECX_ALL, 0, ECX81_ALL, 0x7, 1) == 0, "decode: no AVX2", 0, 0);
    check(pffft_x86_decode_wide(7, ECX_ALL, avx2, ECX81_ALL, 0x5, 1) == 0, "decode: no XMM state", 0, 0);
    check(pffft_x86_decode_wide(7, ECX_ALL, avx2, ECX81_ALL, 0x3, 1) == 0, "decode: no YMM state", 0, 0);
    check(pffft_x86_decode_wide(7, ECX_ALL, avx2, ECX81_ALL, 0x1, 1) == 0, "decode: XCR0 = 1", 0, 0);
    check(pffft_x86_decode_wide(6, ECX_ALL, avx2, ECX81_ALL, 0x7, 1) == 0, "decode: max leaf 6", 0, 0);
    {
        /* every extension the 8-lane code may use is required (the ISA audit
       allows exactly these in pffft_w8_* functions) */
        int k;
        for (k = 0; k < PFFFT_X86_WIDE_ISA_COUNT; ++k) {
            const pffft_x86_isa_entry* e = &pffft_x86_wide_isa[k];
            unsigned ecx = ECX_ALL & ~(e->reg == 1 ? e->bit : 0u), ebx = avx2 & ~(e->reg == 7 ? e->bit : 0u);
            int fma = e->reg == 1 && e->bit == PFFFT_X86_ECX1_FMA;
            unsigned all = ECX81_ALL; /* the test's features in the register of e */
            if (e->reg == 1) {
                all = ECX_ALL;
            } else if (e->reg == 7) {
                all = avx2;
            }
            check((all & e->bit) != 0, "ISA table entry in the test's feature set", k, 0);
            const unsigned e81 = ECX81_ALL & ~(e->reg == 0x81 ? e->bit : 0u);
            check(pffft_x86_decode_wide(7, ecx, ebx, e81, 0x7, 1) == 0, "decode: ISA table entry missing", k, 0);
            check(pffft_x86_decode_wide(7, ecx, ebx, e81, 0x7, 0) == fma,
                  "decode: ISA table entry missing, no FMA needed", k, 0);
        }
    }
}

typedef struct {
    unsigned max_leaf, vendor[3], eax1, ecx1, ebx7, edx7;
    unsigned long long xcr0;
    /* deterministic cache leaves (4 / 8000_001Dh): eax, ebx, ecx, edx per subleaf */
    unsigned leaf4[4][4], leaf1d[4][4];
    int n_leaf4, n_leaf1d;
    unsigned max_ext, ecx81, ecx86;
    int xgetbv_calls, leaf0_calls, leaf1_calls, leaf7_calls, bad;
} fake_cpu;

static void
fake_cpuid(void* ctx, unsigned leaf, unsigned subleaf, unsigned* r) {
    fake_cpu* f = (fake_cpu*)ctx;
    r[0] = r[1] = r[2] = r[3] = 0;
    if (leaf >= 0x80000000u) {
        /* 8000_0000h itself is always valid */
        if (leaf != 0x80000000u && leaf > f->max_ext) {
            f->bad = 1;
        }
        if (leaf == 0x80000000u) {
            r[0] = f->max_ext;
        } else if (leaf == 0x80000001u) {
            r[2] = f->ecx81;
        } else if (leaf == 0x80000006u) {
            r[2] = f->ecx86;
        } else if (leaf == 0x8000001Du && (int)subleaf < f->n_leaf1d) {
            memcpy(r, f->leaf1d[subleaf], 4 * sizeof *r);
        }
        return;
    }
    if (leaf > f->max_leaf) {
        f->bad = 1; /* unsupported leaf queried */
    }
    if (leaf == 0) {
        ++f->leaf0_calls;
        r[0] = f->max_leaf;
        r[1] = f->vendor[0];
        r[3] = f->vendor[1];
        r[2] = f->vendor[2];
    } else if (leaf == 1) {
        ++f->leaf1_calls;
        r[0] = f->eax1;
        r[2] = f->ecx1;
    } else if (leaf == 4) {
        if ((int)subleaf < f->n_leaf4) {
            memcpy(r, f->leaf4[subleaf], 4 * sizeof *r);
        }
    } else if (leaf == 7) {
        ++f->leaf7_calls;
        if (subleaf == 0) {
            r[1] = f->ebx7;
            r[3] = f->edx7;
        }
    }
}

static unsigned long long
fake_xgetbv(void* ctx, unsigned index) {
    fake_cpu* f = (fake_cpu*)ctx;
    ++f->xgetbv_calls;
    /* XGETBV faults unless the OS enabled XSAVE; executing it also needs AVX here */
    if (!(f->ecx1 & PFFFT_X86_ECX1_OSXSAVE) || !(f->ecx1 & PFFFT_X86_ECX1_AVX) || index != 0) {
        f->bad = 1;
    }
    return f->xcr0;
}

static const unsigned amd_vendor[3] = {0x68747541u, 0x69746e65u, 0x444d4163u};   /* AuthenticAMD */
static const unsigned intel_vendor[3] = {0x756e6547u, 0x49656e69u, 0x6c65746eu}; /* GenuineIntel */

static fake_cpu
fake(const unsigned* vendor, unsigned eax1, unsigned ecx1, unsigned ebx7, unsigned long long xcr0, unsigned max_leaf) {
    fake_cpu f;
    memset(&f, 0, sizeof f);
    f.max_leaf = max_leaf;
    memcpy(f.vendor, vendor, sizeof f.vendor);
    f.eax1 = eax1;
    f.ecx1 = ecx1;
    f.ebx7 = ebx7;
    f.xcr0 = xcr0;
    f.max_ext = 0x80000008u;
    f.ecx81 = PFFFT_X86_ECX81_LZCNT;
    return f;
}

static pffft_x86_cpu_ops
fake_ops(fake_cpu* f) {
    pffft_x86_cpu_ops ops;
    ops.cpuid = fake_cpuid;
    ops.xgetbv = fake_xgetbv;
    ops.ctx = f;
    return ops;
}

static int
probe(fake_cpu* f, int need_fma, pffft_x86_cpu_id* id) {
    pffft_x86_cpu_ops ops = fake_ops(f);
    return pffft_x86_probe_wide(&ops, need_fma, id);
}

static void
test_probe(void) {
    const unsigned avx2 = PFFFT_X86_EBX7_AVX2 | PFFFT_X86_EBX7_BMI1 | PFFFT_X86_EBX7_BMI2;
    pffft_x86_cpu_id id;
    fake_cpu f;
    int r;

    /* Ryzen 9 5950X (Zen 3, family 19h model 21h) */
    f = fake(amd_vendor, 0x00A20F10u, ECX_ALL, avx2, 0x7, 0x10);
    r = probe(&f, 1, &id);
    check(r == 1 && !f.bad && f.xgetbv_calls == 1, "probe: Zen 3 supported", r, f.bad);
    check(id.vendor == PFFFT_X86_VENDOR_AMD && id.family == 0x19 && id.model == 0x21, "probe: Zen 3 family/model",
          (int)id.family, (int)id.model);
    check(pffft_x86_wide_class(&id) == PFFFT_X86_WIDE_ZEN3_DESKTOP, "probe: Zen 3 desktop is measured", 0, 0);
    /* EPYC 7763 (Milan, family 19h model 01h): measured, its own table */
    f = fake(amd_vendor, 0x00A00F11u, ECX_ALL, avx2, 0x7, 0x10);
    r = probe(&f, 1, &id);
    check(r == 1 && id.model == 0x01 && pffft_x86_wide_class(&id) == PFFFT_X86_WIDE_ZEN3_SERVER, "probe: Zen 3 server",
          r, (int)id.model);

    /* Zen 4 (Raphael, model 61h): measured; Skylake (family 6 model 5Eh): inferred */
    f = fake(amd_vendor, 0x00A60F12u, ECX_ALL, avx2, 0x7, 0x10);
    r = probe(&f, 1, &id);
    check(r == 1 && id.model == 0x61 && pffft_x86_wide_class(&id) == PFFFT_X86_WIDE_ZEN4, "probe: Zen 4", r,
          (int)id.model);
    f = fake(intel_vendor, 0x000506E3u, ECX_ALL, avx2, 0x7, 0x16);
    r = probe(&f, 1, &id);
    check(r == 1 && id.vendor == PFFFT_X86_VENDOR_INTEL && id.family == 6 && id.model == 0x5E
              && pffft_x86_wide_class(&id) == PFFFT_X86_WIDE_INFERRED,
          "probe: Skylake", r, (int)id.model);

    /* Xeon E5-2697 v3 (Haswell-EP, family 6 model 3Fh): measured, its own table */
    f = fake(intel_vendor, 0x000306F2u, ECX_ALL, avx2, 0x7, 0xF);
    r = probe(&f, 1, &id);
    check(r == 1 && id.model == 0x3F && pffft_x86_wide_class(&id) == PFFFT_X86_WIDE_HASWELL_X, "probe: Haswell-X", r,
          (int)id.model);

    /* missing prerequisites: no XGETBV, no out-of-range leaf */
    f = fake(amd_vendor, 0x00A20F10u, ECX_ALL & ~PFFFT_X86_ECX1_OSXSAVE, avx2, 0x7, 0x10);
    r = probe(&f, 1, &id);
    check(r == 0 && f.xgetbv_calls == 0 && !f.bad, "probe: no OSXSAVE", r, f.xgetbv_calls);
    f = fake(amd_vendor, 0x00A20F10u, ECX_ALL & ~PFFFT_X86_ECX1_AVX, avx2, 0x7, 0x10);
    r = probe(&f, 1, &id);
    check(r == 0 && f.xgetbv_calls == 0 && !f.bad, "probe: no AVX", r, f.xgetbv_calls);
    f = fake(amd_vendor, 0x00A20F10u, ECX_ALL & ~PFFFT_X86_ECX1_FMA, avx2, 0x7, 0x10);
    r = probe(&f, 1, &id);
    check(r == 0 && f.xgetbv_calls == 0 && !f.bad, "probe: no FMA", r, f.xgetbv_calls);
    f = fake(amd_vendor, 0x00A20F10u, ECX_ALL & ~PFFFT_X86_ECX1_FMA, avx2, 0x7, 0x10);
    r = probe(&f, 0, &id);
    check(r == 1 && !f.bad, "probe: no FMA, not needed", r, f.bad);
    f = fake(intel_vendor, 0x000206A7u, ECX_ALL, avx2, 0x7, 0x6); /* max leaf 6 */
    r = probe(&f, 1, &id);
    check(r == 0 && f.leaf7_calls == 0 && f.leaf1_calls == 0 && f.xgetbv_calls == 0 && !f.bad, "probe: max leaf 6", r,
          f.leaf7_calls);
    f = fake(intel_vendor, 0x000206A7u, ECX_ALL, 0, 0x7, 0xd); /* AVX, no AVX2 */
    r = probe(&f, 1, &id);
    check(r == 0 && !f.bad, "probe: no AVX2", r, f.bad);
    f = fake(amd_vendor, 0x00A20F10u, ECX_ALL, avx2, 0x3, 0x10); /* OS without YMM state */
    r = probe(&f, 1, &id);
    check(r == 0 && f.xgetbv_calls == 1 && !f.bad, "probe: no YMM state", r, f.xgetbv_calls);
    f = fake(amd_vendor, 0x00A20F10u, ECX_ALL, avx2, 0x1, 0x10);
    r = probe(&f, 1, NULL);
    check(r == 0 && !f.bad, "probe: XCR0 = 1, no id", r, f.bad);

    /* 06_9A stepping 4 with Hybrid clear: Arizona Beach (Gracemont E-cores only) */
    f = fake(intel_vendor, 0x000906A4u, ECX_ALL, avx2, 0x7, 0x20);
    r = probe(&f, 1, &id);
    check(r == 1 && id.model == 0x9A && !id.hybrid && pffft_x86_wide_class(&id) == PFFFT_X86_WIDE_OFF,
          "probe: 906A4 Gracemont-only is off", r, (int)id.model);
    f.edx7 = PFFFT_X86_EDX7_HYBRID; /* and with it: Alder Lake-P, big cores and small ones */
    r = probe(&f, 1, &id);
    check(r == 1 && id.model == 0x9A && id.hybrid && pffft_x86_wide_class(&id) == PFFFT_X86_WIDE_COMPLEX,
          "probe: 906A4 hybrid", r, id.hybrid);
    /* Alder Lake-S 06_97 with and without the Hybrid bit */
    f = fake(intel_vendor, 0x00090672u, ECX_ALL, avx2, 0x7, 0x20);
    r = probe(&f, 1, &id);
    check(r == 1 && pffft_x86_wide_class(&id) == PFFFT_X86_WIDE_INFERRED, "probe: 06_97 P-cores only", r, id.hybrid);
    f.edx7 = PFFFT_X86_EDX7_HYBRID;
    r = probe(&f, 1, &id);
    check(r == 1 && id.hybrid && pffft_x86_wide_class(&id) == PFFFT_X86_WIDE_COMPLEX, "probe: 06_97 hybrid", r,
          id.hybrid);
}

/* ---------------- CPU classes ---------------- */

static int
cls(int vendor, unsigned family, unsigned model, int hybrid) {
    pffft_x86_cpu_id id;
    id.vendor = vendor;
    id.family = family;
    id.model = model;
    id.hybrid = hybrid;
    id.max_leaf = 0x20;
    return pffft_x86_wide_class(&id);
}

static void
test_classes(void) {
    enum {
        O = PFFFT_X86_WIDE_OFF,
        I = PFFFT_X86_WIDE_INFERRED,
        M = PFFFT_X86_WIDE_ZEN3,
        Z4 = PFFFT_X86_WIDE_ZEN4,
        ZS = PFFFT_X86_WIDE_ZEN3_SERVER,
        ZD = PFFFT_X86_WIDE_ZEN3_DESKTOP,
        H = PFFFT_X86_WIDE_HASWELL_X,
        C = PFFFT_X86_WIDE_COMPLEX,
    };

    static const struct {
        unsigned family, model;
        int expect;
    } amd[] = {
        /* Zen 3: server and desktop measured, the APUs with both models' sizes; Badami inferred */
        {0x19, 0x00, ZS},
        {0x19, 0x01, ZS},
        {0x19, 0x08, ZS},
        {0x19, 0x0F, ZS},
        {0x19, 0x20, ZD},
        {0x19, 0x21, ZD},
        {0x19, 0x2F, ZD},
        {0x19, 0x40, M},
        {0x19, 0x4F, M},
        {0x19, 0x50, M},
        {0x19, 0x5F, M},
        {0x19, 0x30, I},
        {0x19, 0x3F, I},
        /* Zen 4 (measured) and models without a name around it */
        {0x19, 0x10, Z4},
        {0x19, 0x11, Z4},
        {0x19, 0x1F, Z4},
        {0x19, 0x60, Z4},
        {0x19, 0x61, Z4},
        {0x19, 0x7F, Z4},
        {0x19, 0x80, C},
        {0x19, 0x90, C}, /* MI300A, a Zen 4 that was not measured */
        {0x19, 0x9F, C},
        {0x19, 0xA0, Z4},
        {0x19, 0xAF, Z4},
        {0x19, 0xB0, C},
        {0x19, 0xFF, C},
        /* family 17h: Zen and Zen+ off (50h to 5Fh too), Zen 2 ranges inferred, the other models complex */
        {0x17, 0x00, O},
        {0x17, 0x01, O},
        {0x17, 0x08, O},
        {0x17, 0x11, O},
        {0x17, 0x18, O},
        {0x17, 0x20, O},
        {0x17, 0x2F, O},
        {0x17, 0x30, I},
        {0x17, 0x31, I},
        {0x17, 0x3F, I},
        {0x17, 0x40, C},
        {0x17, 0x46, C},
        {0x17, 0x47, I},
        {0x17, 0x48, C},
        {0x17, 0x4F, C},
        {0x17, 0x50, O},
        {0x17, 0x5F, O},
        {0x17, 0x60, I},
        {0x17, 0x68, I},
        {0x17, 0x71, I},
        {0x17, 0x7F, I},
        {0x17, 0x80, C},
        {0x17, 0x83, C},
        {0x17, 0x84, I},
        {0x17, 0x87, I},
        {0x17, 0x88, C},
        {0x17, 0x8F, C},
        {0x17, 0x90, I},
        {0x17, 0xA0, I},
        {0x17, 0xAF, I},
        {0x17, 0xB0, C},
        /* Zen 5, and Zen 6 (50h-5Fh, 80h-CFh, D8h-E7h) */
        {0x1A, 0x00, I},
        {0x1A, 0x44, I},
        {0x1A, 0x4F, I},
        {0x1A, 0x50, C},
        {0x1A, 0x5F, C},
        {0x1A, 0x60, I},
        {0x1A, 0x77, I},
        {0x1A, 0x78, C},
        {0x1A, 0xCF, C},
        {0x1A, 0xD0, I},
        {0x1A, 0xD7, I},
        {0x1A, 0x80, C},
        {0x1A, 0xD8, C},
        {0x1A, 0xE7, C},
        {0x1A, 0xFF, C},
        /* Excavator, Jaguar, family 18h (Hygon's), future families */
        {0x15, 0x60, O},
        {0x16, 0x30, O},
        {0x18, 0x00, O},
        {0x1B, 0x00, C},
        {0x20, 0x00, C},
    };

    static const unsigned char intel_inferred[] = {
        0x3C, 0x45, 0x46, 0x3D, 0x47, 0x4E, 0x5E, 0x8E, 0x9E, 0xA5, 0xA6, 0x66, 0x7D, 0x7E, 0x8C, 0x8D, 0xA7,
    };
    /* servers before Ice Lake, CPUs with small cores alone, Xeon Phi */
    static const unsigned char intel_off[] = {
        0x4F, 0x56, 0x55, 0xBE, 0xAF, 0xB6, 0xDD, 0x57, 0x85, 0x4D, 0x5D, 0x5F, 0x7A, 0x86, 0x96, 0x9C,
    };
    /* servers from Ice Lake on; hybrid parts; Bartlett Lake; models without a name, which count as later ones */
    static const unsigned char intel_complex[] = {
        0x6A, 0x6C, 0x8F, 0xCF, 0xAD, 0xAE, 0xBA, 0xAA, 0xAC, 0xB5, 0xC5, 0xC6, 0xBD, 0xCC, 0xE5, 0xD5,
        0xD7, 0x9D, 0x44, 0x48, 0x65, 0x67, 0x7C, 0x7F, 0x8B, 0x9F, 0xA4, 0xA8, 0x98, 0xB8, 0xC0, 0xFF,
    };
    static const unsigned char intel_pcore_only[] = {0x97, 0xB7, 0xBF};
    size_t k;
    for (k = 0; k < sizeof amd / sizeof amd[0]; ++k) {
        check(cls(PFFFT_X86_VENDOR_AMD, amd[k].family, amd[k].model, 0) == amd[k].expect, "class: AMD family/model",
              (int)amd[k].family, (int)amd[k].model);
    }
    for (k = 0; k < sizeof intel_inferred; ++k) {
        check(cls(PFFFT_X86_VENDOR_INTEL, 6, intel_inferred[k], 0) == I, "class: Intel inferred", 6, intel_inferred[k]);
        check(cls(PFFFT_X86_VENDOR_INTEL, 6, intel_inferred[k], 1) == C, "class: Intel hybrid bit", 6,
              intel_inferred[k]);
    }
    for (k = 0; k < sizeof intel_off; ++k) {
        check(cls(PFFFT_X86_VENDOR_INTEL, 6, intel_off[k], 0) == O, "class: Intel off", 6, intel_off[k]);
        check(cls(PFFFT_X86_VENDOR_INTEL, 6, intel_off[k], 1) == O, "class: Intel off, hybrid", 6, intel_off[k]);
    }
    for (k = 0; k < sizeof intel_complex; ++k) {
        check(cls(PFFFT_X86_VENDOR_INTEL, 6, intel_complex[k], 0) == C, "class: Intel complex", 6, intel_complex[k]);
        check(cls(PFFFT_X86_VENDOR_INTEL, 6, intel_complex[k], 1) == C, "class: Intel complex, hybrid", 6,
              intel_complex[k]);
    }
    /* Alder Lake-P (9Ah): hybrid, or the parts with small cores alone */
    check(cls(PFFFT_X86_VENDOR_INTEL, 6, 0x9A, 1) == C, "class: 9Ah hybrid", 6, 0x9A);
    check(cls(PFFFT_X86_VENDOR_INTEL, 6, 0x9A, 0) == O, "class: 9Ah not hybrid", 6, 0x9A);
    for (k = 0; k < sizeof intel_pcore_only; ++k) {
        check(cls(PFFFT_X86_VENDOR_INTEL, 6, intel_pcore_only[k], 0) == I, "class: P-core-only", 6,
              intel_pcore_only[k]);
        check(cls(PFFFT_X86_VENDOR_INTEL, 6, intel_pcore_only[k], 1) == C, "class: hybrid", 6, intel_pcore_only[k]);
    }
    /* Haswell-X (3Fh): measured, in family 6 and without the hybrid bit only */
    check(cls(PFFFT_X86_VENDOR_INTEL, 6, 0x3F, 0) == H, "class: Haswell-X", 6, 0x3F);
    check(cls(PFFFT_X86_VENDOR_INTEL, 6, 0x3F, 1) == O, "class: Haswell-X, hybrid bit", 6, 0x3F);
    check(cls(PFFFT_X86_VENDOR_INTEL, 0x13, 0x3F, 0) == C, "class: Intel family 13h, model 3Fh", 0x13, 0x3F);
    check(cls(PFFFT_X86_VENDOR_OTHER, 6, 0x3F, 0) == O, "class: other vendor, Haswell-X numbers", 6, 0x3F);
    check(cls(PFFFT_X86_VENDOR_AMD, 6, 0x3F, 0) == O, "class: AMD family 6, model 3Fh", 6, 0x3F);
    /* Intel families beyond 6 (Diamond Rapids 13h, Nova Lake 12h, hybrid), Pentium 4, other vendors */
    check(cls(PFFFT_X86_VENDOR_INTEL, 0x13, 0x01, 0) == C, "class: Intel family 13h", 0x13, 1);
    check(cls(PFFFT_X86_VENDOR_INTEL, 0x12, 0x01, 1) == C, "class: Intel family 12h", 0x12, 1);
    check(cls(PFFFT_X86_VENDOR_INTEL, 0x11, 0x01, 0) == O, "class: Intel family 11h", 0x11, 1);
    check(cls(PFFFT_X86_VENDOR_INTEL, 0x0F, 0x06, 0) == O, "class: Intel family 0Fh", 0x0F, 6);
    /* listed model numbers count only in family 6 (AMD: only in their family) */
    check(cls(PFFFT_X86_VENDOR_INTEL, 0x13, 0x5E, 0) == C, "class: Intel family 13h, model 5Eh", 0x13, 0x5E);
    check(cls(PFFFT_X86_VENDOR_INTEL, 0x12, 0x97, 0) == C, "class: Intel family 12h, model 97h", 0x12, 0x97);
    check(cls(PFFFT_X86_VENDOR_INTEL, 0x13, 0xBE, 0) == C, "class: Intel family 13h, model BEh", 0x13, 0xBE);
    check(cls(PFFFT_X86_VENDOR_INTEL, 0x05, 0x3C, 0) == O, "class: Intel family 5, model 3Ch", 5, 0x3C);
    check(cls(PFFFT_X86_VENDOR_AMD, 0x06, 0x3C, 0) == O, "class: AMD family 6, model 3Ch", 6, 0x3C);
    check(cls(PFFFT_X86_VENDOR_INTEL, 0x19, 0x21, 0) == C, "class: Intel, Zen 3 numbers", 0x19, 0x21);
    check(cls(PFFFT_X86_VENDOR_OTHER, 0x18, 0x00, 0) == O, "class: Hygon", 0x18, 0);
    check(cls(PFFFT_X86_VENDOR_OTHER, 0x19, 0x21, 0) == O, "class: other vendor, Zen 3 numbers", 0x19, 0x21);
    check(cls(PFFFT_X86_VENDOR_OTHER, 6, 0x5E, 0) == O, "class: other vendor, Skylake numbers", 6, 0x5E);
}

/* ---------------- L2 size ---------------- */

/* a deterministic cache leaf entry: type (1 data, 2 instruction, 3 unified),
   level, ways, partitions, line size, sets, stored as the leaves do */
static void
cache_entry(unsigned* r, unsigned type, unsigned level, unsigned ways, unsigned partitions, unsigned line,
            unsigned sets) {
    r[0] = type | (level << 5);
    r[1] = (ways - 1) << 22 | (partitions - 1) << 12 | (line - 1);
    r[2] = sets - 1;
    r[3] = 0;
}

static unsigned long long
l2_of(fake_cpu* f, int* bad) {
    pffft_x86_cpu_ops ops = fake_ops(f);
    pffft_x86_cpu_id id;
    unsigned long long l2;
    pffft_x86_probe_wide(&ops, 1, &id);
    l2 = pffft_x86_l2_bytes(&ops, &id);
    *bad = f->bad;
    return l2;
}

static void
test_l2(void) {
    const unsigned avx2 = PFFFT_X86_EBX7_AVX2 | PFFFT_X86_EBX7_BMI1 | PFFFT_X86_EBX7_BMI2;
    fake_cpu f;
    unsigned long long l2;
    int bad;

    /* Intel: leaf 4 (i7-1065G7: 48 KiB L1d, 32 KiB L1i, 512 KiB L2, 8 MiB L3); the
     legacy 8000_0006h value (256 KiB) is not used */
    f = fake(intel_vendor, 0x000706E5u, ECX_ALL, avx2, 0x7, 0x1B);
    cache_entry(f.leaf4[0], 1, 1, 12, 1, 64, 64);
    cache_entry(f.leaf4[1], 2, 1, 8, 1, 64, 64);
    cache_entry(f.leaf4[2], 3, 2, 8, 1, 64, 1024);
    cache_entry(f.leaf4[3], 3, 3, 16, 1, 64, 8192);
    f.n_leaf4 = 4;
    f.max_ext = 0x80000008u;
    f.ecx86 = 256u << 16;
    l2 = l2_of(&f, &bad);
    check(l2 == 512ULL * 1024 && !bad, "L2: Intel leaf 4", (int)(l2 >> 10), bad);
    /* raw partition count 0 is one partition; two partitions double it */
    cache_entry(f.leaf4[2], 3, 2, 8, 2, 64, 1024);
    l2 = l2_of(&f, &bad);
    check(l2 == 1024ULL * 1024 && !bad, "L2: Intel two partitions", (int)(l2 >> 10), bad);
    /* no level-2 entry, or the list ends at once */
    cache_entry(f.leaf4[2], 3, 3, 16, 1, 64, 8192);
    f.n_leaf4 = 3;
    l2 = l2_of(&f, &bad);
    check(l2 == 0 && !bad, "L2: Intel without L2 entry", (int)(l2 >> 10), bad);
    f.n_leaf4 = 0;
    l2 = l2_of(&f, &bad);
    check(l2 == 0 && !bad, "L2: Intel empty leaf 4", (int)(l2 >> 10), bad);

    /* AMD: leaf 8000_001Dh with TOPOEXT (Zen 3: 512 KiB L2) */
    f = fake(amd_vendor, 0x00A20F10u, ECX_ALL, avx2, 0x7, 0x10);
    cache_entry(f.leaf1d[0], 1, 1, 8, 1, 64, 64);
    cache_entry(f.leaf1d[1], 2, 1, 8, 1, 64, 64);
    cache_entry(f.leaf1d[2], 3, 2, 8, 1, 64, 1024);
    f.n_leaf1d = 3;
    f.max_ext = 0x80000023u;
    f.ecx81 = PFFFT_X86_ECX81_TOPOEXT;
    f.ecx86 = 1024u << 16;
    l2 = l2_of(&f, &bad);
    check(l2 == 512ULL * 1024 && !bad, "L2: AMD leaf 8000_001Dh", (int)(l2 >> 10), bad);
    /* invalid 8000_001Dh: the legacy leaf */
    f.n_leaf1d = 0;
    l2 = l2_of(&f, &bad);
    check(l2 == 1024ULL * 1024 && !bad, "L2: AMD fallback to 8000_0006h", (int)(l2 >> 10), bad);
    /* no TOPOEXT: the legacy leaf, and 8000_001Dh is not queried */
    f.n_leaf1d = 3;
    f.ecx81 = 0;
    l2 = l2_of(&f, &bad);
    check(l2 == 1024ULL * 1024 && !bad, "L2: AMD without TOPOEXT", (int)(l2 >> 10), bad);
    /* TOPOEXT but 8000_001Dh beyond the maximum extended leaf */
    f.ecx81 = PFFFT_X86_ECX81_TOPOEXT;
    f.max_ext = 0x80000008u;
    l2 = l2_of(&f, &bad);
    check(l2 == 1024ULL * 1024 && !bad, "L2: AMD 8000_001Dh not available", (int)(l2 >> 10), bad);
    /* maximum extended leaf below 8000_0006h, or not an extended leaf number */
    f.max_ext = 0x80000005u;
    l2 = l2_of(&f, &bad);
    check(l2 == 0 && !bad, "L2: AMD without 8000_0006h", (int)(l2 >> 10), bad);
    f.max_ext = 0x0000000Fu;
    l2 = l2_of(&f, &bad);
    check(l2 == 0 && !bad, "L2: AMD invalid 8000_0000h", (int)(l2 >> 10), bad);
    /* other vendors: unknown */
    f = fake(amd_vendor, 0x00A20F10u, ECX_ALL, avx2, 0x7, 0x10);
    f.vendor[0] = 0x6f677948u; /* "Hygo..." */
    f.max_ext = 0x80000008u;
    f.ecx86 = 512u << 16;
    l2 = l2_of(&f, &bad);
    check(l2 == 0 && !bad, "L2: other vendor", (int)(l2 >> 10), bad);
}

/* ---------------- output prefetching of the 4-lane passes ---------------- */

static int
prefetch_of(fake_cpu* f, unsigned long long bytes, int real) {
    pffft_x86_cpu_ops ops = fake_ops(f);
    return pffft_x86_prefetch_passes(&ops, bytes, real);
}

static void
test_prefetch_rule(void) {
    const unsigned avx2 = PFFFT_X86_EBX7_AVX2 | PFFFT_X86_EBX7_BMI1 | PFFFT_X86_EBX7_BMI2;
    const int all = 1, none = 0;
    fake_cpu f;
    int r;

    /* Intel, 48 KiB L1d in leaf 4 (i7-1065G7, Ice Lake client 7Eh): from
       24 KiB on */
    f = fake(intel_vendor, 0x000706E5u, ECX_ALL, avx2, 0x7, 0x1B);
    cache_entry(f.leaf4[0], 1, 1, 12, 1, 64, 64);
    cache_entry(f.leaf4[1], 2, 1, 8, 1, 64, 64);
    cache_entry(f.leaf4[2], 3, 2, 8, 1, 64, 1024);
    f.n_leaf4 = 3;
    check(prefetch_of(&f, 24576, 1) == all, "prefetch: Intel 48 KiB, real 24 KiB", 0, 0);
    check(prefetch_of(&f, 24575, 1) == none, "prefetch: Intel 48 KiB, real below 24 KiB", 0, 0);
    check(prefetch_of(&f, 12288, 1) == none, "prefetch: Intel 48 KiB, real 12 KiB", 0, 0);
    check(prefetch_of(&f, 12287, 1) == 0, "prefetch: Intel 48 KiB, real below 12 KiB", 0, 0);
    check(prefetch_of(&f, 24576, 0) == all, "prefetch: Intel 48 KiB, complex 24 KiB", 0, 0);
    check(prefetch_of(&f, 24575, 0) == 0, "prefetch: Intel 48 KiB, complex below 24 KiB", 0, 0);
    check(prefetch_of(&f, 1ull << 30, 0) == all, "prefetch: Intel 48 KiB, complex 1 GiB", 0, 0);
    check(!f.bad, "prefetch: Intel, only valid leaves", 0, 0);
    /* the level-1 entry is the data one, not the instruction cache */
    cache_entry(f.leaf4[0], 2, 1, 8, 1, 64, 64);
    cache_entry(f.leaf4[1], 1, 1, 8, 1, 64, 64);
    check(prefetch_of(&f, 16384, 0) == all, "prefetch: Intel 32 KiB L1d after L1i", 0, 0);
    check(prefetch_of(&f, 16383, 0) == 0, "prefetch: Intel 32 KiB L1d after L1i, below", 0, 0);
    check(prefetch_of(&f, 16384, 1) == all && prefetch_of(&f, 16383, 1) == none, "prefetch: Intel 32 KiB, real", 0, 0);
    /* hybrid parts (Alder Lake-S 97h) never */
    f.eax1 = 0x00090672u;
    f.edx7 = PFFFT_X86_EDX7_HYBRID;
    check(prefetch_of(&f, 1ull << 30, 1) == 0, "prefetch: Intel hybrid", 0, 0);
    /* the same model with only P-cores (i5-12400) */
    f.edx7 = 0;
    check(prefetch_of(&f, 1ull << 30, 1) == all, "prefetch: Intel P-cores only", 0, 0);
    /* Atom cores (Alder Lake-N BEh, Tremont 86h) and other families never */
    f.eax1 = 0x000B06E0u;
    check(prefetch_of(&f, 1ull << 30, 1) == 0, "prefetch: Intel Gracemont", 0, 0);
    f.eax1 = 0x00080665u;
    check(prefetch_of(&f, 1ull << 30, 0) == 0, "prefetch: Intel Tremont", 0, 0);
    f.eax1 = 0x00000F43u; /* family 15 */
    check(prefetch_of(&f, 1ull << 30, 1) == 0, "prefetch: Intel family 15", 0, 0);
    /* Ice Lake server (6Ah): complex transforms from 1 MiB, real ones as usual */
    f.eax1 = 0x000606A6u;
    check(prefetch_of(&f, 16384, 1) == all && prefetch_of(&f, 16383, 1) == none, "prefetch: Ice Lake server, real", 0,
          0);
    check(prefetch_of(&f, 1048575, 0) == 0 && prefetch_of(&f, 1048576, 0) == all, "prefetch: Ice Lake server, complex",
          0, 0);
    check(!f.bad, "prefetch: Intel models, only valid leaves", 0, 0);
    /* no level-1 data entry, or no leaf 4, or a size that is not a level-1
       cache's: never */
    f = fake(intel_vendor, 0x000306F2u, ECX_ALL, avx2, 0x7, 0xF); /* Haswell-EP 3Fh */
    cache_entry(f.leaf4[0], 2, 1, 8, 1, 64, 64);
    cache_entry(f.leaf4[1], 3, 2, 8, 1, 64, 512);
    f.n_leaf4 = 2;
    check(prefetch_of(&f, 1ull << 30, 1) == 0, "prefetch: Intel without a level-1 data entry", 0, 0);
    f.n_leaf4 = 0;
    check(prefetch_of(&f, 1ull << 30, 1) == 0, "prefetch: Intel with leaf 4 empty", 0, 0);
    cache_entry(f.leaf4[0], 1, 1, 16, 4, 64, 4096); /* 16 MiB */
    f.n_leaf4 = 1;
    check(prefetch_of(&f, 1ull << 30, 1) == 0, "prefetch: Intel, implausible level-1 size", 0, 0);
    f = fake(intel_vendor, 0x000006F6u, ECX_ALL, 0, 0x7, 0x3);
    check(prefetch_of(&f, 1ull << 30, 1) == 0 && !f.bad, "prefetch: Intel with max leaf 3", 0, f.bad);
    /* Haswell without leaf 7 in its maximum leaf still prefetches */
    f = fake(intel_vendor, 0x000306F2u, ECX_ALL, 0, 0x7, 0x6);
    cache_entry(f.leaf4[0], 1, 1, 8, 1, 64, 64);
    f.n_leaf4 = 1;
    r = prefetch_of(&f, 16384, 0);
    check(r == all && f.leaf7_calls == 0 && !f.bad, "prefetch: Intel with max leaf 6", r, f.leaf7_calls);
    /* below 8 KiB no CPUID at all */
    f = fake(intel_vendor, 0x000706E5u, ECX_ALL, avx2, 0x7, 0x1B);
    r = prefetch_of(&f, 8191, 1);
    check(r == 0 && f.leaf0_calls == 0, "prefetch: no probe below 8 KiB", r, f.leaf0_calls);
    /* other vendors never */
    f = fake(amd_vendor, 0x00A20F10u, ECX_ALL, avx2, 0x7, 0x10);
    cache_entry(f.leaf4[0], 1, 1, 8, 1, 64, 64);
    f.n_leaf4 = 1;
    check(prefetch_of(&f, 1ull << 30, 1) == 0 && prefetch_of(&f, 1ull << 30, 0) == 0, "prefetch: AMD", 0, 0);
    f.vendor[0] = 0x6f677948u; /* "Hygo..." */
    check(prefetch_of(&f, 1ull << 30, 1) == 0, "prefetch: other vendor", 0, 0);
}

/* ---------------- 4-lane FMA transforms (PFFFT_V3) ---------------- */

/* the thresholds of the rule as the library was compiled with them
   (pffft_internal_v3_limits(), whatever definitions reached pffft.c),
   else this file's (a library without the 4-lane FMA transforms), and its
   Haswell-X policy (pffft_internal_v3_haswell_ep(), in every build).
   t_v3_enabled: whether the library has those transforms; t_v3_fused: and
   its native code the same arithmetic, so that their setups differ from the
   native ones in the last complex pass alone. Set by main */
static unsigned long long t_v3_lo = 0, t_v3_hi = 0;
static int t_v3_haswell_ep = 0, t_v3_enabled = 0, t_v3_fused = 0;

static void
t_v3_limits(void) {
    t_v3_enabled = pffft_internal_v3_limits(&t_v3_lo, &t_v3_hi);
    t_v3_fused = t_v3_enabled && pffft_internal_baseline_fma();
    if (!t_v3_enabled) {
        t_v3_lo = pffft_x86_v3_min_bytes;
        t_v3_hi = pffft_x86_v3_max_bytes;
    }
    t_v3_haswell_ep = pffft_internal_v3_haswell_ep();
    check(!t_v3_fused || t_v3_haswell_ep, "v3: the Haswell-X rule of a library whose native code is fused", 0, 0);
}

/* whether the transforms of s, a complex setup of N with the [re | im]
   kernels, run one, in either direction or in both, worked out here from
   its plan and schedule: the last pass of each sub-transform (whole, split
   block, depth-first leaf) takes one where its radix has one (4; 8 and 6
   with the merged terminal passes) and its array has more than the
   library's threshold (32 bytes per element); a forward plan of one
   radix-4 pass takes none */
static int
t_ri_runs(const PFFFT_Setup* s, int N, int both) {
    int count, k, blocks = 1;
    const int* plan = pffft_internal_plan(s, &count);
    const int ip = count > 0 ? plan[count - 1] : 0, df = pffft_internal_depth_first_levels(s);
    if (df > 0) {
        blocks = 1 << (2 * df);
    } else {
        for (k = 0; k < pffft_internal_split_levels(s); ++k) {
            blocks *= plan[k];
        }
    }
    return (ip == 4 || (t_terminal_radix8 && (ip == 8 || ip == 6))) && !(both && count == 1 && ip == 4)
           && (unsigned long long)(N / 4 / blocks) * 32u > pffft_internal_v3_ri_min_bytes();
}

/* whether a setup without a request for or against the 4-lane FMA
   transforms is one of them, where the copy's rule says 'rule' for its CPU
   and size: as the rule says, but in a library whose native code is fused
   (t_v3_fused) only with a kernel to run: one of the plan of s, a complex
   setup of N, on a CPU that gets the kernels, without PFFFT_BACKEND_NO_RI */
static int
t_v3_automatic(int rule, const pffft_x86_cpu_id* id, const PFFFT_Setup* s, int N, int real, int backend) {
    return t_v3_enabled && rule
           && (!t_v3_fused
               || (!real && s && !(backend & PFFFT_BACKEND_NO_RI) && pffft_x86_ri_cpu(id) && t_ri_runs(s, N, 0)));
}

/* the rule with those thresholds and that policy */
static int
t_v3_select(const pffft_x86_cpu_ops* ops, unsigned long long bytes, int real, int request, int prefetch) {
    return pffft_x86_v3_select_within(ops, bytes, real, request, prefetch, t_v3_lo, t_v3_hi, t_v3_haswell_ep, NULL);
}

/* whether a 4-lane setup of 'bytes' per array uses the copy by default on
   the fake Haswell-X of the tests (32 KiB L1d), worked out apart from the
   rule: only where the library keeps the copy there
   (pffft_internal_v3_haswell_ep()), within the thresholds, and, with the
   prefetching passes, below half the L1d */
static int
t_haswell_x_v3(unsigned long long bytes, int prefetch) {
    return t_v3_haswell_ep && bytes >= t_v3_lo && bytes < t_v3_hi && (!prefetch || bytes < 16384);
}

/* the rule on the fake CPU in a build with the prefetching passes: 1, 0,
   or -1 (forced, unavailable); v3_without_pf_of() in one without them */
static int
v3_of(fake_cpu* f, unsigned long long bytes, int real, int request) {
    pffft_x86_cpu_ops ops = fake_ops(f);
    return t_v3_select(&ops, bytes, real, request, 1);
}

static int
v3_without_pf_of(fake_cpu* f, unsigned long long bytes, int real, int request) {
    pffft_x86_cpu_ops ops = fake_ops(f);
    return t_v3_select(&ops, bytes, real, request, 0);
}

/* the rule at the configured thresholds, whatever they are: lo, the
   minimum, and hi, the cap of the CPUs other than the Zen 3 desktop
   class; a size of each side where there is one */
static void
test_v3_rule(void) {
    const unsigned avx2 = PFFFT_X86_EBX7_AVX2 | PFFFT_X86_EBX7_BMI1 | PFFFT_X86_EBX7_BMI2;
    const unsigned long long lo = t_v3_lo, hi = t_v3_hi, big = lo > (1ull << 30) ? lo : 1ull << 30;
    fake_cpu f;
    int r;

    /* Ryzen 9 5950X (Zen 3 desktop, measured): every size from the minimum */
    f = fake(amd_vendor, 0x00A20F10u, ECX_ALL, avx2, 0x7, 0x10);
    if (lo > 0) {
        r = v3_of(&f, lo - 1, 1, 0);
        check(r == 0 && f.leaf0_calls == 0 && f.xgetbv_calls == 0, "v3: Zen 3 below the minimum, no CPUID", r,
              f.leaf0_calls);
    }
    check(v3_of(&f, lo, 1, 0) == 1 && v3_of(&f, lo, 0, 0) == 1, "v3: Zen 3 desktop at the minimum", 0, 0);
    check(v3_of(&f, hi > lo ? hi : lo, 0, 0) == 1 && v3_of(&f, big, 1, 0) == 1, "v3: Zen 3 desktop, every size", 0, 0);
    check(v3_of(&f, 32, 1, 1) == 1 && v3_of(&f, big, 0, -1) == 0, "v3: Zen 3 forced on and off", 0, 0);
    check(!f.bad, "v3: Zen 3, only valid leaves", 0, 0);
    /* the other Zen 3 classes and Zen 4: from the minimum below the cap only */
    {
        static const unsigned eax1[3] = {0x00A00F11u, 0x00A50F00u, 0x00A60F12u}; /* EPYC 7763, Cezanne, Zen 4 */
        int k;
        for (k = 0; k < 3; ++k) {
            f = fake(amd_vendor, eax1[k], ECX_ALL, avx2, 0x7, 0x10);
            if (hi > lo) {
                check(v3_of(&f, hi - 1, k & 1, 0) == 1, "v3: AMD below the cap", k, 0);
            }
            check(v3_of(&f, hi > lo ? hi : lo, k & 1, 0) == 0 && (big < hi || v3_of(&f, big, 1, 0) == 0),
                  "v3: AMD from the cap", k, 0);
        }
    }
    /* an AVX2 CPU without FMA (or with FMA masked, as hypervisors can),
       without the OS's YMM state, or with AVX only (Sandy Bridge): never,
       and NULL when forced */
    f = fake(amd_vendor, 0x00A20F10u, ECX_ALL & ~PFFFT_X86_ECX1_FMA, avx2, 0x7, 0x10);
    check(v3_of(&f, lo, 1, 0) == 0 && v3_of(&f, lo, 1, 1) == -1, "v3: no FMA", 0, 0);
    f = fake(amd_vendor, 0x00A20F10u, ECX_ALL, avx2, 0x3, 0x10);
    check(v3_of(&f, lo, 1, 0) == 0 && v3_of(&f, lo, 1, 1) == -1 && !f.bad, "v3: no YMM state", 0, f.bad);
    f = fake(intel_vendor, 0x000206A7u, ECX_ALL & ~PFFFT_X86_ECX1_FMA, 0, 0x7, 0xD); /* Sandy Bridge */
    check(v3_of(&f, lo, 1, 0) == 0 && v3_of(&f, lo, 1, 1) == -1 && !f.bad, "v3: Sandy Bridge", 0, f.bad);
    f = fake(intel_vendor, 0x000306C3u, ECX_ALL, avx2, 0x7, 0x6); /* max leaf 6: no AVX2 to see */
    check(v3_of(&f, lo, 1, 0) == 0 && !f.bad, "v3: max leaf 6", 0, f.bad);
    /* a hybrid part never prefetches: the cap alone, with or without the
       prefetching passes; with FMA masked, never */
    f = fake(intel_vendor, 0x00090672u, ECX_ALL, avx2, 0x7, 0x20);
    f.edx7 = PFFFT_X86_EDX7_HYBRID;
    cache_entry(f.leaf4[0], 1, 1, 12, 1, 64, 64);
    f.n_leaf4 = 1;
    if (hi > lo) {
        check(v3_of(&f, hi - 1, 1, 0) == 1 && v3_without_pf_of(&f, hi - 1, 1, 0) == 1, "v3: hybrid below the cap", 0,
              0);
    }
    check(v3_of(&f, hi > lo ? hi : lo, 1, 0) == 0 && (big < hi || v3_without_pf_of(&f, big, 0, 0) == 0),
          "v3: hybrid, cap", 0, 0);
    check(v3_of(&f, big, 0, 1) == 1 && v3_without_pf_of(&f, lo, 1, -1) == 0, "v3: hybrid forced", 0, 0);
    f.ecx1 &= ~PFFFT_X86_ECX1_FMA;
    check(v3_of(&f, lo, 1, 0) == 0, "v3: hybrid without FMA", 0, 0);
    check(!f.bad, "v3: Intel, only valid leaves", 0, 0);
    printf("4-lane FMA rule: from %llu bytes, other CPUs below %llu\n", lo, hi);
}

/* a fake Intel CPU with AVX2 and FMA and a 32 KiB L1d (leaf 4) */
static fake_cpu
fake_intel_l1d32(unsigned eax1) {
    const unsigned avx2 = PFFFT_X86_EBX7_AVX2 | PFFFT_X86_EBX7_BMI1 | PFFFT_X86_EBX7_BMI2;
    fake_cpu f = fake(intel_vendor, eax1, ECX_ALL, avx2, 0x7, 0xF);
    cache_entry(f.leaf4[0], 1, 1, 8, 1, 64, 64);
    cache_entry(f.leaf4[1], 2, 1, 8, 1, 64, 64);
    f.n_leaf4 = 2;
    return f;
}

/* Haswell-X (Intel family 6 model 3Fh, Xeon E5/E7 v3): the copy only where
   the library keeps it there (pffft_internal_v3_haswell_ep()), with or
   without the prefetching passes, at the thresholds whatever they are;
   forced as on any CPU. Other CPUs keep the rule: the same model number
   under another vendor or family, Broadwell-EP (4Fh), Broadwell-DE (56h)
   and Skylake-SP (55h). */
static void
test_v3_haswell_x(void) {
    const unsigned long long lo = t_v3_lo, hi = t_v3_hi;
    static const unsigned others[3] = {0x000406F1u, 0x00050661u, 0x00050654u};
    unsigned long long sizes[3];
    pffft_x86_cpu_id id;
    fake_cpu f;
    int n = 0, i, real, pf, k, r;
    if (hi > lo) {
        sizes[n++] = lo;
        sizes[n++] = lo + (hi - lo) / 2;
        sizes[n++] = hi - 1;
    }
    f = fake_intel_l1d32(0x000306F2u);
    r = probe(&f, 1, &id);
    check(r == 1 && id.vendor == PFFFT_X86_VENDOR_INTEL && id.family == 6 && id.model == 0x3F, "v3: Haswell-X decoded",
          r, (int)id.model);
    for (i = 0; i < n; ++i) {
        for (real = 0; real < 2; ++real) {
            for (pf = 0; pf < 2; ++pf) {
                r = pf ? v3_of(&f, sizes[i], real, 0) : v3_without_pf_of(&f, sizes[i], real, 0);
                check(r == t_haswell_x_v3(sizes[i], pf), "v3: Haswell-X by default", i, real * 2 + pf);
            }
        }
    }
    /* the hybrid bit (which no 3Fh part sets, and which keeps 3Fh out of
       the 8-lane class) does not change it: such a CPU never prefetches,
       so the thresholds alone where the copy is kept */
    f.edx7 = PFFFT_X86_EDX7_HYBRID;
    r = probe(&f, 1, &id);
    check(r == 1 && id.hybrid && pffft_x86_wide_class(&id) != PFFFT_X86_WIDE_HASWELL_X, "v3: Haswell-X hybrid decoded",
          r, id.hybrid);
    for (i = 0; i < n; ++i) {
        for (real = 0; real < 2; ++real) {
            for (pf = 0; pf < 2; ++pf) {
                r = pf ? v3_of(&f, sizes[i], real, 0) : v3_without_pf_of(&f, sizes[i], real, 0);
                check(r == t_haswell_x_v3(sizes[i], 0), "v3: Haswell-X with the hybrid bit by default", i,
                      real * 2 + pf);
            }
        }
    }
    check(v3_of(&f, lo, 1, 1) == 1, "v3: Haswell-X with the hybrid bit forced on", 0, 0);
    f.edx7 = 0;
    check(v3_of(&f, 32, 1, 1) == 1 && v3_of(&f, lo, 0, 1) == 1 && v3_without_pf_of(&f, lo, 1, 1) == 1,
          "v3: Haswell-X forced on", 0, 0);
    check(v3_of(&f, lo, 1, -1) == 0 && v3_without_pf_of(&f, lo, 0, -1) == 0, "v3: Haswell-X forced off", 0, 0);
    check(!f.bad, "v3: Haswell-X, only valid leaves", 0, 0);
    f.ecx1 &= ~PFFFT_X86_ECX1_FMA;
    check(v3_of(&f, lo, 1, 1) == -1 && v3_of(&f, lo, 1, 0) == 0, "v3: Haswell-X without FMA", 0, 0);
    f = fake_intel_l1d32(0x000306F2u);
    f.xcr0 = 0x3;
    check(v3_of(&f, lo, 1, 1) == -1 && v3_of(&f, lo, 1, 0) == 0, "v3: Haswell-X without YMM state", 0, 0);
    /* the rule as on other CPUs: model 3Fh of family 15, model 3Fh of
       another vendor, and the later Intel server models */
    f = fake_intel_l1d32(0x00030FF2u);
    r = probe(&f, 1, &id);
    check(r == 1 && id.family == 15 && id.model == 0x3F, "v3: family 15 model 3Fh decoded", (int)id.family,
          (int)id.model);
    for (i = 0; i < n; ++i) {
        check(v3_of(&f, sizes[i], 1, 0) == 1 && v3_without_pf_of(&f, sizes[i], 0, 0) == 1, "v3: family 15 model 3Fh", i,
              0);
    }
    f = fake_intel_l1d32(0x000306F2u);
    memcpy(f.vendor, amd_vendor, sizeof f.vendor);
    for (i = 0; i < n; ++i) {
        check(v3_of(&f, sizes[i], 1, 0) == 1, "v3: model 3Fh of another vendor", i, 0);
    }
    for (k = 0; k < 3; ++k) {
        f = fake_intel_l1d32(others[k]);
        for (i = 0; i < n; ++i) {
            for (pf = 0; pf < 2; ++pf) {
                r = pf ? v3_of(&f, sizes[i], 0, 0) : v3_without_pf_of(&f, sizes[i], 0, 0);
                check(r == (!pf || sizes[i] < 16384), "v3: later Intel server models", k, i * 2 + pf);
            }
        }
        check(!f.bad, "v3: later Intel server models, only valid leaves", k, 0);
    }
    printf("4-lane FMA rule on Haswell-X: %s\n", t_v3_haswell_ep ? "as on other CPUs" : "not by default");
}

/* the default thresholds (where this file's definitions keep them) and
   their interplay with prefetching, where the library has them */
static void
test_v3_defaults(void) {
    const unsigned avx2 = PFFFT_X86_EBX7_AVX2 | PFFFT_X86_EBX7_BMI1 | PFFFT_X86_EBX7_BMI2;
    fake_cpu f;
    int r;
#if T_V3_DEFAULT_LIMITS
    check(pffft_x86_v3_min_bytes == 512 && pffft_x86_v3_max_bytes == 16384, "v3: default limits",
          (int)pffft_x86_v3_min_bytes, (int)pffft_x86_v3_max_bytes);
#endif
    /* the rule of the header's thresholds is the rule given them */
    f = fake(amd_vendor, 0x00A00F11u, ECX_ALL, avx2, 0x7, 0x10);
    {
        pffft_x86_cpu_ops ops = fake_ops(&f);
        unsigned long long bytes;
        fake_cpu hsx = fake_intel_l1d32(0x000306F2u);
        pffft_x86_cpu_ops hsx_ops = fake_ops(&hsx);
        for (bytes = 256; bytes <= 65536; bytes *= 2) {
            check(pffft_x86_v3_select(&ops, bytes, 1, 0, 1, NULL)
                      == pffft_x86_v3_select_within(&ops, bytes, 1, 0, 1, pffft_x86_v3_min_bytes,
                                                    pffft_x86_v3_max_bytes, pffft_x86_v3_haswell_ep, NULL),
                  "v3: the header's rule", (int)bytes, 0);
            check(pffft_x86_v3_select(&hsx_ops, bytes, 1, 0, 1, NULL)
                      == pffft_x86_v3_select_within(&hsx_ops, bytes, 1, 0, 1, pffft_x86_v3_min_bytes,
                                                    pffft_x86_v3_max_bytes, pffft_x86_v3_haswell_ep, NULL),
                  "v3: the header's rule on Haswell-X", (int)bytes, 0);
        }
    }
    if (t_v3_lo != 512 || t_v3_hi != 16384) {
        printf("4-lane FMA thresholds given by the build: the default ones are not checked\n");
        return;
    }
    /* Haswell (3Ch) with a 32 KiB L1d: below the cap, where the SSE code
       would not prefetch (from 16 KiB on, the cap) */
    f = fake(intel_vendor, 0x000306C3u, ECX_ALL, avx2, 0x7, 0xD);
    cache_entry(f.leaf4[0], 1, 1, 8, 1, 64, 64);
    cache_entry(f.leaf4[1], 2, 1, 8, 1, 64, 64);
    f.n_leaf4 = 2;
    check(v3_of(&f, 512, 1, 0) == 1 && v3_of(&f, 16383, 0, 0) == 1, "v3: Haswell below the cap", 0, 0);
    check(v3_of(&f, 16384, 1, 0) == 0 && v3_of(&f, 1ull << 30, 0, 0) == 0, "v3: Haswell from the cap", 0, 0);
    check(v3_of(&f, 1ull << 30, 0, 1) == 1, "v3: Haswell forced", 0, 0);
    /* a 16 KiB L1d: prefetching from 8 KiB, so no copy from there */
    cache_entry(f.leaf4[0], 1, 1, 4, 1, 64, 64);
    check(v3_of(&f, 8191, 1, 0) == 1 && v3_of(&f, 8192, 1, 0) == 0 && v3_of(&f, 8192, 0, 0) == 0,
          "v3: Intel 16 KiB L1d, prefetch sizes", 0, 0);
    /* without the prefetching passes in the build: the cap alone */
    check(v3_without_pf_of(&f, 8192, 1, 0) == 1 && v3_without_pf_of(&f, 16383, 0, 0) == 1
              && v3_without_pf_of(&f, 16384, 1, 0) == 0 && v3_without_pf_of(&f, 511, 1, 0) == 0,
          "v3: Intel 16 KiB L1d, no prefetching passes", 0, 0);
    check(v3_without_pf_of(&f, 1ull << 30, 0, 1) == 1 && v3_without_pf_of(&f, 512, 1, -1) == 0,
          "v3: no prefetching passes, forced", 0, 0);
    r = !f.bad;
    check(r, "v3: Intel, only valid leaves", 0, 0);
}

static void
test_v3_cache(void) {
    const unsigned avx2 = PFFFT_X86_EBX7_AVX2 | PFFFT_X86_EBX7_BMI1 | PFFFT_X86_EBX7_BMI2;
    fake_cpu f;
    int r;
    /* the cache of one setup: each leaf read once for the 8-lane probe, the
       class, the vendor, prefetching and this rule */
    {
        pffft_x86_cpu_ops raw, ops;
        pffft_x86_cpuid_cache cache;
        pffft_x86_cpu_id id;
        unsigned long long l2;
        int k;
        f = fake(intel_vendor, 0x000306C3u, ECX_ALL, avx2, 0x7, 0xD);
        cache_entry(f.leaf4[0], 1, 1, 8, 1, 64, 64);
        cache_entry(f.leaf4[1], 2, 1, 8, 1, 64, 64);
        cache_entry(f.leaf4[2], 3, 2, 8, 1, 64, 512);
        f.n_leaf4 = 3;
        raw = fake_ops(&f);
        pffft_x86_cache_ops(&raw, &cache, &ops);
        r = pffft_x86_probe_wide(&ops, 1, &id);
        r += pffft_x86_probe_wide(&ops, 0, &id);
        l2 = pffft_x86_l2_bytes(&ops, &id);
        r += t_v3_select(&ops, 4096, 1, 1, 1);
        r += pffft_x86_prefetch_passes(&ops, 1ull << 20, 1);
        check(r == 4 && l2 == 262144, "v3: cached probes", r, (int)(l2 >> 10));
        check(f.leaf0_calls == 1 && f.leaf1_calls == 1 && f.leaf7_calls == 1 && f.xgetbv_calls == 1 && !f.bad,
              "v3: each leaf read once", f.leaf0_calls + f.leaf1_calls + f.leaf7_calls, f.xgetbv_calls);
        /* a full cache reads through, and keeps nothing more */
        pffft_x86_cache_ops(&raw, &cache, &ops);
        for (k = 0; k < PFFFT_X86_CPUID_CACHE; ++k) {
            cache.leaf[k] = 0x40000000u + (unsigned)k; /* leaves no probe reads */
            cache.subleaf[k] = 0;
        }
        cache.count = PFFFT_X86_CPUID_CACHE;
        r = pffft_x86_probe_wide(&ops, 1, &id);
        r += pffft_x86_probe_wide(&ops, 1, &id);
        check(r == 2 && f.leaf0_calls == 3 && cache.count == PFFFT_X86_CPUID_CACHE, "v3: full cache reads the CPU", r,
              f.leaf0_calls);
    }
}

/* ---------------- default selection rule ---------------- */

/* the measured table of a CPU class, NULL for the others */
static const int*
measured_table(int cls, int real, int* count) {
    if (cls == PFFFT_X86_WIDE_ZEN3) {
        *count = real ? PFFFT_WIDE_ZEN3_REAL_COUNT : PFFFT_WIDE_ZEN3_COMPLEX_COUNT;
        return real ? pffft_wide_zen3_real_sizes : pffft_wide_zen3_complex_sizes;
    }
    if (cls == PFFFT_X86_WIDE_ZEN3_DESKTOP) {
        *count = real ? PFFFT_WIDE_ZEN3_DESKTOP_REAL_COUNT : PFFFT_WIDE_ZEN3_DESKTOP_COMPLEX_COUNT;
        return real ? pffft_wide_zen3_desktop_real_sizes : pffft_wide_zen3_desktop_complex_sizes;
    }
    if (cls == PFFFT_X86_WIDE_ZEN3_SERVER) {
        *count = real ? PFFFT_WIDE_ZEN3_SERVER_REAL_COUNT : PFFFT_WIDE_ZEN3_SERVER_COMPLEX_COUNT;
        return real ? pffft_wide_zen3_server_real_sizes : pffft_wide_zen3_server_complex_sizes;
    }
    if (cls == PFFFT_X86_WIDE_ZEN4) {
        *count = real ? PFFFT_WIDE_ZEN4_REAL_COUNT : PFFFT_WIDE_ZEN4_COMPLEX_COUNT;
        return real ? pffft_wide_zen4_real_sizes : pffft_wide_zen4_complex_sizes;
    }
    if (cls == PFFFT_X86_WIDE_HASWELL_X) {
        *count = real ? PFFFT_WIDE_HASWELL_X_REAL_COUNT : PFFFT_WIDE_HASWELL_X_COMPLEX_COUNT;
        return real ? pffft_wide_haswell_x_real_sizes : pffft_wide_haswell_x_complex_sizes;
    }
    *count = 0;
    return NULL;
}

static void
test_select_rule(void) {
    enum {
        O = PFFFT_X86_WIDE_OFF,
        I = PFFFT_X86_WIDE_INFERRED,
        M = PFFFT_X86_WIDE_ZEN3,
        Z4 = PFFFT_X86_WIDE_ZEN4,
        ZS = PFFFT_X86_WIDE_ZEN3_SERVER,
        ZD = PFFFT_X86_WIDE_ZEN3_DESKTOP,
        H = PFFFT_X86_WIDE_HASWELL_X,
        C = PFFFT_X86_WIDE_COMPLEX,
        AMD = PFFFT_X86_VENDOR_AMD,
        INTEL = PFFFT_X86_VENDOR_INTEL,
    };

    int t, i, measured_only = 0, inferred_checked = 0, limited = 0, zen4_differs = 0, amd_only = 0, by_rule = 0;
    int desktop_only = 0, both_only = 0;
    for (t = 0; t < 2; ++t) {
        const pffft_transform_t type = t ? PFFFT_REAL : PFFFT_COMPLEX;
        int mc, zc, dc, sc, hc;
        const int *mt = measured_table(M, t, &mc), *zt = measured_table(Z4, t, &zc);
        const int *dt = measured_table(ZD, t, &dc), *st = measured_table(ZS, t, &sc);
        const int* ht = measured_table(H, t, &hc);
        /* (real sizes: the complex ones of these CPUs go by a rule) */
        static const int none[1] = {0};
        const int* it = t ? pffft_wide_inferred_real_sizes : none;
        const int ic = t ? PFFFT_WIDE_INFERRED_REAL_COUNT : 0;
        /* every table's entries and the size after the largest of them */
        const int top =
            lookup_top(
                it, ic,
                lookup_top(mt, mc,
                           lookup_top(zt, zc, lookup_top(dt, dc, lookup_top(st, sc, lookup_top(ht, hc, 1 << 20))))))
            + 64;
        int N, fused;
        for (i = 0; i < zc; ++i) {
            check(wide_eligible(zt[i], type), "select: Zen 4 table entry the backend cannot handle", zt[i], t);
            if (i) {
                check(zt[i] > zt[i - 1], "select: Zen 4 table not increasing", zt[i], t);
            }
        }
        for (i = 0; i < dc; ++i) {
            check(wide_eligible(dt[i], type), "select: Zen 3 desktop entry the backend cannot handle", dt[i], t);
            if (i) {
                check(dt[i] > dt[i - 1], "select: Zen 3 desktop table not increasing", dt[i], t);
            }
        }
        for (i = 0; i < sc; ++i) {
            check(wide_eligible(st[i], type), "select: Zen 3 server entry the backend cannot handle", st[i], t);
            if (i) {
                check(st[i] > st[i - 1], "select: Zen 3 server table not increasing", st[i], t);
            }
        }
        for (i = 0; i < hc; ++i) {
            check(wide_eligible(ht[i], type), "select: Haswell-X entry the backend cannot handle", ht[i], t);
            if (i) {
                check(ht[i] > ht[i - 1], "select: Haswell-X table not increasing", ht[i], t);
            }
        }
        /* the sizes for unmeasured Zen 3 models passed on both measured ones */
        for (i = 0; i < mc; ++i) {
            check(in_table(dt, dc, mt[i]) && in_table(st, sc, mt[i]), "select: Zen 3 size not in both models' tables",
                  mt[i], t);
        }
        for (i = 0; i < ic; ++i) {
            check(in_table(mt, mc, it[i]), "select: inferred size not in the Zen 3 table", it[i], t);
            check(in_table(zt, zc, it[i]), "select: inferred size not in the Zen 4 table", it[i], t);
            if (i) {
                check(it[i] > it[i - 1], "select: inferred table not increasing", it[i], t);
            }
        }
        for (N = 64; N <= top; N += 64) {
            const unsigned long long ws = pffft_wide_working_set(N, type);
            const int in_m = in_table(mt, mc, N), in_i = in_table(it, ic, N);
            check(pffft_wide_supports(N, type) == wide_eligible(N, type), "select: supported sizes", N, t);
            if (!wide_eligible(N, type)) {
                continue;
            }
            /* the measured tables, without fused multiply-adds and with them */
            for (fused = 0; fused < 2; ++fused) {
                const int k = 2 * t + fused;
                check(pffft_wide_default(N, type, M, AMD, 0, fused) == in_m, "select: measured", N, k);
                check(pffft_wide_default(N, type, Z4, AMD, 0, fused) == in_table(zt, zc, N), "select: Zen 4", N, k);
                check(pffft_wide_default(N, type, ZD, AMD, 0, fused) == in_table(dt, dc, N), "select: Zen 3 desktop", N,
                      k);
                check(pffft_wide_default(N, type, ZS, AMD, 0, fused) == in_table(st, sc, N), "select: Zen 3 server", N,
                      k);
                check(pffft_wide_default(N, type, H, INTEL, 0, fused) == in_table(ht, hc, N), "select: Haswell-X", N,
                      k);
            }
            if (in_table(dt, dc, N) && !in_table(st, sc, N)) {
                ++desktop_only;
            }
            if (in_table(st, sc, N) && in_table(dt, dc, N) && !in_m) {
                ++both_only;
            }
            if (in_table(zt, zc, N) != in_m) {
                ++zen4_differs;
            }
            check(pffft_wide_default(N, type, O, INTEL, 1ull << 40, 1) == 0, "select: off", N, t);
            check(pffft_wide_default(N, type, -1, AMD, 1ull << 40, 1) == 0
                      && pffft_wide_default(N, type, 1000, AMD, 1ull << 40, 1) == 0,
                  "select: no class", N, t);
            if (!t) {
                /* arrays of up to 1 MiB (AMD: 8 MiB), whatever the L2 */
                const int fits = N <= 131072, fits_amd = N <= 1048576;
                check(pffft_wide_default(N, type, C, INTEL, 0, 1) == fits, "select: complex by rule", N, 0);
                check(pffft_wide_default(N, type, C, AMD, 0, 1) == fits_amd, "select: complex by rule, AMD", N, 0);
                check(pffft_wide_default(N, type, I, INTEL, 0, 1) == fits, "select: inferred, complex", N, 0);
                check(pffft_wide_default(N, type, I, AMD, 1, 1) == fits_amd, "select: inferred, complex, AMD", N, 0);
                /* without fused multiply-adds all but 384 */
                check(pffft_wide_default(N, type, C, AMD, 0, 0) == (fits_amd && N != 384)
                          && pffft_wide_default(N, type, I, INTEL, 0, 0) == (fits && N != 384),
                      "select: without fused multiply-adds", N, 0);
                by_rule += fits;
                amd_only += fits_amd && !fits;
                continue;
            }
            check(pffft_wide_default(N, type, C, INTEL, 1ull << 40, 1) == 0
                      && pffft_wide_default(N, type, C, AMD, 1ull << 40, 1) == 0,
                  "select: complex class, real", N, t);
            check(pffft_wide_default(N, type, I, INTEL, 0, 1) == 0, "select: inferred, L2 unknown", N, t);
            check(pffft_wide_default(N, type, I, INTEL, 1ull << 40, 1) == in_i, "select: inferred, large L2", N, t);
            check(pffft_wide_default(N, type, I, INTEL, ws, 1) == in_i, "select: inferred, L2 = working set", N, t);
            check(pffft_wide_default(N, type, I, INTEL, ws - 1, 1) == 0, "select: inferred, L2 below working set", N,
                  t);
            check(ws == 16ull * (unsigned long long)N, "select: working set", N, t);
            if (in_m && !in_i) {
                ++measured_only;
            }
            if (in_i) {
                ++inferred_checked;
            }
            if (in_i && pffft_wide_default(N, type, I, INTEL, 256ULL * 1024, 1) == 0) {
                ++limited;
            }
        }
    }
    /* the cases that tell the tables and the limit apart exist */
    check(measured_only > 0 && inferred_checked > 0 && limited > 0 && zen4_differs > 0, "select: distinguishing cases",
          measured_only, limited);
    /* sizes of the desktop table alone tell it from the other two of Zen 3,
       and one size, real 256, those two from each other: the later sweeps of
       the desktop CPU, where it passes, count for that CPU's table alone */
    check(desktop_only > 0 && both_only == 1, "select: Zen 3 models' tables", desktop_only, both_only);
    check(by_rule == 110 && amd_only == 91, "select: complex sizes by rule", by_rule, amd_only);
    /* the measured tables as decided, not as generated: counts and ends */
    {
        static const struct {
            int cls, real, count, first, last;
        } decided[] = {
            {M, 0, 163, 128, 1024000},  {M, 1, 118, 384, 1036800},  {ZD, 0, 219, 64, 8388608},
            {ZD, 1, 209, 128, 5308416}, {ZS, 0, 163, 128, 1024000}, {ZS, 1, 119, 256, 1036800},
            {Z4, 0, 187, 64, 1036800},  {Z4, 1, 164, 384, 1048576},
        };

        for (i = 0; i < (int)(sizeof decided / sizeof decided[0]); ++i) {
            int count;
            const int* sizes = measured_table(decided[i].cls, decided[i].real, &count);
            check(count == decided[i].count && sizes[0] == decided[i].first && sizes[count - 1] == decided[i].last,
                  "select: table of a measured class", i, count);
        }
    }
    /* the sizes of the Zen 3 desktop table that later sweeps decided
       (wide_size_table.py --again), which must not have replaced the others */
    {
        static const struct {
            int real, sizes[9];
        } again[] = {
            {0, {48000, 51840, 57600, 64000, 80000, 86400, 307200, 327680, 345600}},
            {1, {256, 20480, 36864, 61440, 73728, 93312, 98304, 192000, 196608}},
            {1, {276480, 279936, 307200, 409600, 622080, 663552}},
        };

        int k;
        for (i = 0; i < (int)(sizeof again / sizeof again[0]); ++i) {
            const int real = again[i].real;
            for (k = 0; k < 9 && again[i].sizes[k]; ++k) {
                check(pffft_wide_default(again[i].sizes[k], real ? PFFFT_REAL : PFFFT_COMPLEX, ZD, AMD, 0, 1) == 1,
                      "select: Zen 3 desktop, size measured again", again[i].sizes[k], real);
            }
        }
    }
    /* the sizes at which zreorder or zconvolve was slower with 8 lanes in a
       sweep (wide_size_table.py): in, where a transform next to the one, or
       two transforms with 32 of the other, make up for it, and out, where
       they do not or for another reason. Each for two classes, or for one
       twice */
    {
        static const struct {
            int cls, also, real, in, sizes[26];
        } auxiliary[] = {
            {
                M,
                ZS,
                0,
                1,
                {
                    48000,  51840,  57600,  64000,  65536,  69120,  72000,  80000,  86400,
                    92160,  93312,  102400, 115200, 120000, 128000, 144000, 163840, 192000,
                    240000, 279936, 307200, 331776, 345600, 360000, 512000, 737280,
                },
            },
            {
                M,
                ZS,
                1,
                1,
                {20480, 36864, 61440, 73728, 80000, 92160, 93312, 192000, 196608, 240000, 279936, 622080, 663552},
            },
            {M, ZS, 0, 0, {207360, 276480, 576000, 1036800}},
            {M, ZS, 1, 0, {98304, 768000}},
            {M, M, 1, 0, {256}}, /* a transform, on the desktop CPU */
            {ZS, ZS, 1, 1, {256}},
            {Z4, Z4, 0, 1, {24000}},
            {Z4, Z4, 0, 0, {13824}}, /* accuracy (--leave-out) */
            {Z4, Z4, 1, 1, {55296}},
            {Z4, Z4, 1, 0, {128}},
            {H, H, 0, 1, {17280, 19200}},
            {H, H, 0, 0, {18432}},
            {H, H, 0, 0, {55296}}, /* a transform */
            {ZD, ZD, 1, 0, {2359296, 2560000, 6400000, 6480000, 7077888}},
            /* measured again, with other results than before */
            {ZD, ZD, 1, 0, {1769472, 3317760, 6220800, 6635520}},
        };

        int k;
        for (i = 0; i < (int)(sizeof auxiliary / sizeof auxiliary[0]); ++i) {
            const pffft_transform_t type = auxiliary[i].real ? PFFFT_REAL : PFFFT_COMPLEX;
            for (k = 0; k < 26 && auxiliary[i].sizes[k]; ++k) {
                const int N = auxiliary[i].sizes[k];
                check(pffft_wide_default(N, type, auxiliary[i].cls, AMD, 0, 1) == auxiliary[i].in
                          && pffft_wide_default(N, type, auxiliary[i].also, AMD, 0, 1) == auxiliary[i].in,
                      "select: size that turns on zreorder or zconvolve", N, i);
            }
        }
    }
    /* the rule asks for a supported size itself */
    check(!pffft_wide_default(32, PFFFT_COMPLEX, C, INTEL, 0, 1)
              && pffft_wide_default(64, PFFFT_COMPLEX, C, INTEL, 0, 1)
              && !pffft_wide_default(96, PFFFT_COMPLEX, C, INTEL, 0, 1)
              && !pffft_wide_default(448, PFFFT_COMPLEX, C, INTEL, 0, 1),
          "select: complex by rule, sizes the backend cannot handle", 0, 0);
    /* the Haswell-X table as decided, not as generated: complex sizes from
       16384 points only (wide_size_table.py --min-size haswell_x
       complex=16384 real=none), 126 of them from 17280 to 1920000 */
    check(PFFFT_WIDE_HASWELL_X_REAL_COUNT == 0, "select: Haswell-X real sizes", PFFFT_WIDE_HASWELL_X_REAL_COUNT, 0);
    check(PFFFT_WIDE_HASWELL_X_COMPLEX_COUNT == 126 && pffft_wide_haswell_x_complex_sizes[0] == 17280
              && pffft_wide_haswell_x_complex_sizes[PFFFT_WIDE_HASWELL_X_COMPLEX_COUNT - 1] == 1920000,
          "select: Haswell-X complex table", PFFFT_WIDE_HASWELL_X_COMPLEX_COUNT, pffft_wide_haswell_x_complex_sizes[0]);
    for (i = 64; i < 16384; i += 64) {
        check(!pffft_wide_default(i, PFFFT_COMPLEX, PFFFT_X86_WIDE_HASWELL_X, INTEL, 0, 1),
              "select: Haswell-X below the cut", i, 0);
    }
    check(!pffft_wide_default(16384, PFFFT_COMPLEX, PFFFT_X86_WIDE_HASWELL_X, INTEL, 0, 1)
              && pffft_wide_default(17280, PFFFT_COMPLEX, PFFFT_X86_WIDE_HASWELL_X, INTEL, 0, 1)
              && !pffft_wide_default(4096, PFFFT_REAL, PFFFT_X86_WIDE_HASWELL_X, INTEL, 0, 1),
          "select: Haswell-X at the cut", 0, 0);
}

/* the plan of a forced 8-lane real setup, through pffft_internal_plan
   (MSVC compiles the 8-lane passes in a translation unit of their own,
   which test_pffft_passes cannot reach): N = 768, per-lane length
   96 = 2 4 4 3, an array of 3072 bytes, takes the radix-6 merge where
   PFFFT_REAL_RADIX6_MAX_BYTES_WIDE is at least that, else the radix-8 one */
static void
test_wide_plan(void) {
    static const int plain[] = {2, 4, 4, 3};
    static const int r6[] = {4, 4, 6}, r8[] = {4, 3, 8};
    const int radix6 = 4ull * 768 <= pffft_internal_pass_limit(PFFFT_PASS_LIMIT_REAL_RADIX6_MAX_BYTES_WIDE);
    const int* merged = radix6 ? r6 : r8;
    const int* want = t_terminal_radix8 ? merged : plain;
    int nwant = t_terminal_radix8 ? 3 : 4, count = 0, k, same;
    PFFFT_Setup* s = pffft_internal_new_setup(768, PFFFT_REAL, PFFFT_BACKEND_W8);
    const int* f;
    check(s != NULL, "wide plan: setup", 768, 0);
    if (!s) {
        return;
    }
    f = pffft_internal_plan(s, &count);
    same = count == nwant;
    for (k = 0; same && k < count; ++k) {
        same = f[k] == want[k];
    }
    check(same, "wide plan: N = 768 at the radix-6 limit", count, count > 0 ? f[count - 1] : 0);
    pffft_destroy_setup(s);
}

/* The plans of forced 8-lane complex setups of N = 8 3 4^k points: 3, 4, ...,
   4 for the shortest one, below the depth-first threshold and between the
   two limits of the other plan, 4, ..., 4, 3, 4, which runs depth first,
   elsewhere. With the default limits: 6144, 24576 and 98304 points and those
   from 1572864 on. */
static void
test_wide_plan_three(void) {
    const unsigned long long from = pffft_internal_pass_limit(PFFFT_PASS_LIMIT_DEPTH_FIRST_MIN_BYTES_WIDE),
                             max = pffft_internal_pass_limit(PFFFT_PASS_LIMIT_DEPTH_FIRST_THREE_MAX_BYTES_WIDE),
                             beyond = pffft_internal_pass_limit(PFFFT_PASS_LIMIT_DEPTH_FIRST_THREE_FAR_BYTES_WIDE),
                             leaf = pffft_internal_pass_limit(PFFFT_PASS_LIMIT_DEPTH_FIRST_LEAF_BYTES);
    const int can = pffft_internal_pass_config(PFFFT_PASS_CONFIG_DEPTH_FIRST);
    int N, led_count = 0, other_count = 0;
    for (N = 384; N <= (t_emulated ? 24576 : 1572864); N *= 4) {
        const unsigned long long bytes = 8ull * (unsigned long long)N;
        const int led = can && N >= 1536 && bytes >= from && (bytes <= max || bytes > beyond);
        PFFFT_Setup* s = pffft_internal_new_setup(N, PFFFT_COMPLEX, PFFFT_BACKEND_W8);
        const int* f;
        int count = 0, k, prod = 1, same = 1, forced;
        check(s != NULL, "wide plan, 3 4^k: setup", N, 0);
        if (!s) {
            continue;
        }
        f = pffft_internal_plan(s, &count);
        for (k = 0; k < count; ++k) {
            same = same && f[k] == (k == (led ? count - 2 : 0) ? 3 : 4);
            prod *= f[k];
        }
        check(same && prod == N / 8, "wide plan, 3 4^k: factors", N, led);
        /* two passes make sixteen slices of N / 128 elements; radix-4 passes
           go on within a slice until it is a leaf, of at most 'leaf' bytes or,
           if forced, of the last two passes alone */
        for (forced = 0; forced < 2; ++forced) {
            PFFFT_Setup* d =
                pffft_internal_new_setup(N, PFFFT_COMPLEX, PFFFT_BACKEND_W8 | (forced ? PFFFT_BACKEND_DEPTH_FIRST : 0));
            int want = 0, m = N / 128;
            if (led) {
                for (want = 1; m > 12 && (forced || 64ull * (unsigned long long)m > leaf); m /= 4) {
                    ++want;
                }
            }
            check(d && pffft_internal_depth_first_levels(d) == want, "wide plan, 3 4^k: depth", N,
                  d ? pffft_internal_depth_first_levels(d) : -1);
            pffft_destroy_setup(d);
        }
        led_count += led;
        other_count += !led;
        pffft_destroy_setup(s);
    }
    printf("8-lane plans of 3 4^k points per lane: %d start with radix 4, %d with radix 3\n", led_count, other_count);
}

/* ---------------- backend selection ---------------- */

static void
test_selection(int have_wide) {
    static const int sizes[][2] = {
        {96, PFFFT_COMPLEX}, {32, PFFFT_REAL},      {192, PFFFT_REAL},  {64, PFFFT_COMPLEX},
        {128, PFFFT_REAL},   {1024, PFFFT_COMPLEX}, {4096, PFFFT_REAL},
    };
    size_t i;
    for (i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
        const int N = sizes[i][0];
        const pffft_transform_t t = (pffft_transform_t)sizes[i][1];
        const int eligible = (t == PFFFT_COMPLEX ? N % 64 : N % 128) == 0;
        PFFFT_Setup *a = pffft_new_setup(N, t), *b = pffft_new_setup(N, t);
        PFFFT_Setup* n = pffft_internal_new_setup(N, t, PFFFT_BACKEND_NATIVE);
        PFFFT_Setup* w = pffft_internal_new_setup(N, t, PFFFT_BACKEND_W8);
        check(a && b && n, "selection: setups", N, (int)t);
        if (a && b) {
            const int lanes = pffft_setup_simd_size(a);
            check(lanes == pffft_setup_simd_size(b), "selection: deterministic", N, lanes);
            check(lanes == pffft_simd_size() || (lanes == 8 && have_wide && eligible), "selection: lane count", N,
                  lanes);
        }
        if (n) {
            check(pffft_setup_simd_size(n) == pffft_simd_size(), "selection: native lanes", N, 0);
        }
        check((w != NULL) == (have_wide && eligible), "selection: forced 8-lane", N, w != NULL);
        if (w) {
            check(pffft_setup_simd_size(w) == 8, "selection: 8 lanes", N, pffft_setup_simd_size(w));
        }
        if (a) {
            pffft_destroy_setup(a);
        }
        if (b) {
            pffft_destroy_setup(b);
        }
        if (n) {
            pffft_destroy_setup(n);
        }
        if (w) {
            pffft_destroy_setup(w);
        }
    }
}

/* the choices the library was compiled with (pffft_internal_wide_policy()),
   and whether its 8-lane code has fused multiply-adds; set by main */
static int t_policy = 0, t_fused = 1;

/* whether pffft_new_setup() looks the CPU's class up, as all but two research
   builds do */
static int
t_by_class(void) {
    return !(t_policy & (PFFFT_WIDE_POLICY_ALL_SIZES | PFFFT_WIDE_POLICY_UNKNOWN_CPUS));
}

/* the CPU classes by number (PFFFT_X86_WIDE_*) */
static const char* const t_class_names[] = {
    [PFFFT_X86_WIDE_OFF] = "off",
    [PFFFT_X86_WIDE_INFERRED] = "inferred",
    [PFFFT_X86_WIDE_ZEN3] = "measured (zen3)",
    [PFFFT_X86_WIDE_ZEN4] = "measured (zen4)",
    [PFFFT_X86_WIDE_ZEN3_DESKTOP] = "measured (zen3 desktop)",
    [PFFFT_X86_WIDE_ZEN3_SERVER] = "measured (zen3 server)",
    [PFFFT_X86_WIDE_HASWELL_X] = "measured (haswell-x)",
    [PFFFT_X86_WIDE_COMPLEX] = "complex by rule",
};

/* this CPU's class and L2 size as pffft.c derives them, with the build
   options the library was compiled with */
#if (defined(__x86_64__) || defined(_M_X64)) && !defined(_M_ARM64EC)
#ifdef _MSC_VER
#include <intrin.h>
#else
#include <cpuid.h>
#endif
static void
real_cpuid(void* ctx, unsigned leaf, unsigned subleaf, unsigned* r) {
    (void)ctx;
#ifdef _MSC_VER
    {
        int v[4];
        __cpuidex(v, (int)leaf, (int)subleaf);
        r[0] = (unsigned)v[0];
        r[1] = (unsigned)v[1];
        r[2] = (unsigned)v[2];
        r[3] = (unsigned)v[3];
    }
#else
    unsigned a, b, c, d;
    __cpuid_count(leaf, subleaf, a, b, c, d);
    r[0] = a;
    r[1] = b;
    r[2] = c;
    r[3] = d;
#endif
}

static unsigned long long
real_xgetbv(void* ctx, unsigned index) {
    (void)ctx;
    (void)index;
    return 0x7; /* only used when the 8-lane backend is available, i.e. the OS has YMM state */
}

static int
this_cpu_class(unsigned long long* l2, int* vendor) {
    pffft_x86_cpu_ops ops;
    pffft_x86_cpu_id id;
    int c;
    ops.cpuid = real_cpuid;
    ops.xgetbv = real_xgetbv;
    ops.ctx = NULL;
    *l2 = 0;
    pffft_x86_probe_wide(&ops, 0, &id);
    *vendor = id.vendor;
    c = pffft_x86_wide_class(&id);
    /* "raw class" is the detected class before the build-time overrides below */
    printf("CPU vendor %d family %02Xh model %02Xh hybrid %d, raw class %s\n", id.vendor, id.family, id.model,
           id.hybrid, t_class_names[c]);
    if (t_policy & PFFFT_WIDE_POLICY_UNKNOWN_CPUS) {
        return PFFFT_X86_WIDE_ZEN3;
    }
    if (c == PFFFT_X86_WIDE_INFERRED && !(t_policy & PFFFT_WIDE_POLICY_INFERRED)) {
        c = PFFFT_X86_WIDE_COMPLEX;
    }
    if (c == PFFFT_X86_WIDE_INFERRED) {
        *l2 = pffft_x86_l2_bytes(&ops, &id);
    }
    return c;
}
#else
static int
this_cpu_class(unsigned long long* l2, int* vendor) {
    *l2 = 0;
    *vendor = PFFFT_X86_VENDOR_OTHER;
    return PFFFT_X86_WIDE_OFF;
}
#endif

/* the setups' prefetch flags: forced on or off, and by default as the rule
   above gives them for this CPU; with the native 4-lane code
   (PFFFT_BACKEND_NO_V3), as the 4-lane FMA transforms never prefetch */
static void
test_prefetch_setup(void) {
    static const int sizes[] = {256, 1024, 2048, 3072, 4096, 8192, 65536};
    const int native = PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_BREADTH_FIRST | PFFFT_BACKEND_NO_V3;
    const int built = pffft_internal_has_prefetch();
    int k, cplx;
    for (cplx = 0; cplx < 2; ++cplx) {
        const pffft_transform_t t = cplx ? PFFFT_COMPLEX : PFFFT_REAL;
        for (k = 0; k < (int)(sizeof(sizes) / sizeof(sizes[0])); ++k) {
            const int N = sizes[k];
            PFFFT_Setup* on = pffft_internal_new_setup(N, t, native | PFFFT_BACKEND_PREFETCH);
            PFFFT_Setup* off = pffft_internal_new_setup(N, t, native | PFFFT_BACKEND_NO_PREFETCH);
            PFFFT_Setup* def = pffft_internal_new_setup(N, t, native);
            PFFFT_Setup* w8 = pffft_internal_new_setup(N, t, PFFFT_BACKEND_W8 | PFFFT_BACKEND_PREFETCH);
            int p_on, expect = 0;
            if (!on || !off || !def) {
                check(0, "prefetch: setup", N, cplx);
                goto next;
            }
            p_on = pffft_internal_prefetch_passes(on);
            check(p_on == built, "prefetch: forced on", N, p_on);
            check(pffft_internal_prefetch_passes(off) == 0, "prefetch: forced off", N, cplx);
#if (defined(__x86_64__) || defined(_M_X64)) && !defined(_M_ARM64EC)
            if (built) {
                pffft_x86_cpu_ops ops;
                int f;
                ops.cpuid = real_cpuid;
                ops.xgetbv = real_xgetbv;
                ops.ctx = NULL;
                f = pffft_x86_prefetch_passes(&ops, 4ull * N * (cplx ? 2 : 1), !cplx);
                expect = f;
            }
#endif
            check(pffft_internal_prefetch_passes(def) == expect, "prefetch: default", N, cplx);
            check(!w8 || pffft_internal_prefetch_passes(w8) == 0, "prefetch: 8-lane setups never", N, cplx);
        next:
            pffft_destroy_setup(on);
            pffft_destroy_setup(off);
            pffft_destroy_setup(def);
            pffft_destroy_setup(w8);
        }
    }
    printf("prefetching passes: %s in this build\n", built > 0 ? "present" : "not present");
    {
        /* builds with the 8-lane backend have them, unless built with
           PFFFT_DISABLE_PREFETCH (tests/CMakeLists.txt passes it on) */
        const char* require_wide = getenv("PFFFT_TEST_REQUIRE_WIDE");
#ifdef PFFFT_DISABLE_PREFETCH
        check(built == 0, "prefetch: present although PFFFT_DISABLE_PREFETCH", built, 0);
        (void)require_wide;
#else
        check(built > 0 || !require_wide || strcmp(require_wide, "1") != 0,
              "prefetch: required with the 8-lane backend (PFFFT_TEST_REQUIRE_WIDE=1)", built, 0);
#endif
    }
}

/* ---------------- the 4-lane FMA transforms of this build ---------------- */

/* the forward and backward results, ordered and not, of a setup on x */
static void
run_modes(PFFFT_Setup* s, const float* x, float* out, float* work, int nf) {
    pffft_transform(s, x, out, work, PFFFT_FORWARD);
    pffft_transform(s, x, out + nf, work, PFFFT_BACKWARD);
    pffft_transform_ordered(s, x, out + (ptrdiff_t)(2 * nf), work, PFFFT_FORWARD);
    pffft_transform_ordered(s, x, out + (ptrdiff_t)(3 * nf), work, PFFFT_BACKWARD);
}

static const char* const t_mode_names[4] = {"forward", "backward", "ordered forward", "ordered backward"};

/* the results of the native and the FMA transforms (run_modes() of two
   setups of the same schedule) differ in each mode: forward and backward,
   unordered and ordered, each with its own fused multiply-adds */
static void
check_modes_differ(const float* native, const float* fma, int nf, int N, const char* what) {
    int m;
    for (m = 0; m < 4; ++m) {
        if (memcmp(native + (ptrdiff_t)(m * nf), fma + (ptrdiff_t)(m * nf), sizeof(float) * (size_t)nf) == 0) {
            ++failures;
            printf("FAIL: v3: %s: %s results of the FMA transforms equal the native ones (N=%d)\n", what,
                   t_mode_names[m], N);
        }
    }
}

/* the CPUID leaf-1 EAX of a family and model (stepping 0) */
static unsigned
t_eax1(unsigned family, unsigned model) {
    const unsigned base = family >= 0xF ? 0xF : family, ext = family >= 0xF ? family - 0xF : 0;
    return (ext << 20) | ((model >> 4) << 16) | (base << 8) | ((model & 0xF) << 4);
}

/* The CPUs of the [re | im] kernels of the 4-lane FMA transforms
   (pffft_x86_ri_cpu()): AMD's from Zen 2 on (every model that the 8-lane
   classes do not turn off, later ones included), every Intel big core with
   AVX2, hybrids and server parts included; not Zen and Zen+, Excavator,
   Hygon, the Atom-class E-core parts, Xeon Phi, unknown Intel models and
   other vendors. The counts pin the
   lists, so that a change of them (here or in the 8-lane classes) is seen;
   and the classifier reads the CPU as the probe decodes it, the extended
   family and model fields included. */
static void
test_ri_classes(void) {
    static const unsigned hygon_vendor[3] = {0x6f677948u, 0x656e6975u, 0x6e65476eu}; /* HygonGenuine */

    static const struct {
        int intel;
        unsigned family, model;
        int hybrid, expect;
    } cases[] = {
        /* AMD: Zen and Zen+ off, on from Zen 2 on */
        {0, 0x17, 0x01, 0, 0},
        {0, 0x17, 0x08, 0, 0},
        {0, 0x17, 0x18, 0, 0},
        {0, 0x17, 0x2F, 0, 0},
        {0, 0x17, 0x30, 0, 1},
        {0, 0x17, 0x31, 0, 1},
        {0, 0x17, 0x40, 0, 1},
        {0, 0x17, 0x71, 0, 1},
        {0, 0x17, 0xA0, 0, 1},
        /* Zen 3 and 4 */
        {0, 0x19, 0x01, 0, 1},
        {0, 0x19, 0x21, 0, 1},
        {0, 0x19, 0x50, 0, 1},
        {0, 0x19, 0x61, 0, 1},
        {0, 0x19, 0x80, 0, 1},
        {0, 0x19, 0xFF, 0, 1},
        /* Zen 5, Zen 6, Excavator, Hygon's family, a later one */
        {0, 0x1A, 0x44, 0, 1},
        {0, 0x1A, 0x50, 0, 1},
        {0, 0x15, 0x60, 0, 0},
        {0, 0x18, 0x00, 0, 0},
        {0, 0x1B, 0x00, 0, 1},
        /* Intel big cores: client, server, hybrid (both bits) */
        {1, 6, 0x3C, 0, 1},
        {1, 6, 0x3F, 0, 1},
        {1, 6, 0x3F, 1, 1},
        {1, 6, 0x4F, 0, 1},
        {1, 6, 0x55, 0, 1},
        {1, 6, 0x6A, 0, 1},
        {1, 6, 0x8F, 0, 1},
        {1, 6, 0xAD, 0, 1},
        {1, 6, 0xA7, 0, 1},
        {1, 6, 0x97, 1, 1},
        {1, 6, 0x97, 0, 1},
        {1, 6, 0x9A, 1, 1},
        {1, 6, 0xBA, 1, 1},
        {1, 6, 0xC6, 1, 1},
        {1, 6, 0xCC, 1, 1},
        {1, 18, 0x01, 1, 1},
        {1, 18, 0x03, 1, 1},
        {1, 19, 0x01, 0, 1},
        /* Intel E-core-only, Xeon Phi, older and unknown models */
        {1, 6, 0xBE, 0, 0},
        {1, 6, 0x9A, 0, 0},
        {1, 6, 0xAF, 0, 0},
        {1, 6, 0xB6, 0, 0},
        {1, 6, 0xDD, 0, 0},
        {1, 6, 0x57, 0, 0},
        {1, 6, 0x85, 0, 0},
        {1, 6, 0x2A, 0, 0},
        {1, 6, 0x8A, 1, 0},
        {1, 6, 0xFF, 0, 0},
        {1, 18, 0x02, 0, 0},
        {1, 19, 0x02, 0, 0},
        {1, 0xF, 0x06, 0, 0},
    };

    pffft_x86_cpu_id id;
    unsigned family, model;
    int i, intel6 = 0, intel_other = 0, amd = 0;
    for (i = 0; i < (int)(sizeof cases / sizeof cases[0]); ++i) {
        const int intel = cases[i].intel;
        memset(&id, 0, sizeof id);
        id.vendor = intel ? PFFFT_X86_VENDOR_INTEL : PFFFT_X86_VENDOR_AMD;
        id.family = cases[i].family;
        id.model = cases[i].model;
        id.hybrid = cases[i].hybrid;
        check(pffft_x86_ri_cpu(&id) == cases[i].expect, "ri: CPU class", (int)id.family, (int)id.model);
        /* the same through the probe of a fake CPU with that leaf 1 */
        {
            fake_cpu f = fake(intel ? intel_vendor : amd_vendor, t_eax1(id.family, id.model), ECX_ALL,
                              PFFFT_X86_EBX7_AVX2 | PFFFT_X86_EBX7_BMI1 | PFFFT_X86_EBX7_BMI2, 0x7, 0xD);
            pffft_x86_cpu_id got;
            f.edx7 = id.hybrid ? PFFFT_X86_EDX7_HYBRID : 0;
            check(probe(&f, 1, &got) && got.family == id.family && got.model == id.model
                      && pffft_x86_ri_cpu(&got) == cases[i].expect,
                  "ri: CPU class through the probe", (int)id.family, (int)id.model);
        }
    }
    /* other vendors: off whatever their family and model */
    memset(&id, 0, sizeof id);
    id.vendor = PFFFT_X86_VENDOR_OTHER;
    id.family = 0x18;
    id.model = 0x01;
    check(!pffft_x86_ri_cpu(&id), "ri: Hygon", 0x18, 1);
    {
        fake_cpu f = fake(hygon_vendor, t_eax1(0x18, 0x01), ECX_ALL,
                          PFFFT_X86_EBX7_AVX2 | PFFFT_X86_EBX7_BMI1 | PFFFT_X86_EBX7_BMI2, 0x7, 0xD);
        pffft_x86_cpu_id got;
        check(probe(&f, 1, &got) && got.vendor == PFFFT_X86_VENDOR_OTHER && !pffft_x86_ri_cpu(&got),
              "ri: Hygon through the probe", 0x18, 1);
    }
    /* the lists, pinned here so that a change of them (here or in the
       8-lane classes, whose AMD models these are) is seen: 43 Intel
       family-6 models, 9Ah only with the hybrid bit; outside family 6 only
       Nova Lake (family 18, models
       1 and 3) and Diamond Rapids (family 19, model 1), both unmeasured;
       and every AMD model from Zen 2 on (family 17h from model 30h but not
       50h to 5Fh, family 19h and later ones) */
    memset(&id, 0, sizeof id);
    id.vendor = PFFFT_X86_VENDOR_INTEL;
    id.family = 6;
    for (model = 0; model < 256; ++model) {
        id.model = model;
        intel6 += pffft_x86_ri_cpu(&id);
    }
    check(intel6 == 42, "ri: Intel family-6 models", intel6, 42);
    id.model = 0x9A;
    id.hybrid = 1;
    check(pffft_x86_ri_cpu(&id), "ri: Intel model 9Ah, hybrid", 6, 0x9A);
    id.hybrid = 0;
    for (family = 0; family <= 0x2F; ++family) {
        for (model = 0; model < 256 && family != 6; ++model) {
            const int want = (family == 18 && (model == 0x01 || model == 0x03)) || (family == 19 && model == 0x01);
            id.family = family;
            id.model = model;
            intel_other += pffft_x86_ri_cpu(&id);
            if (pffft_x86_ri_cpu(&id) != want) {
                check(0, "ri: Intel model outside family 6", (int)family, (int)model);
            }
        }
    }
    check(intel_other == 3, "ri: Intel models outside family 6", intel_other, 3);
    id.vendor = PFFFT_X86_VENDOR_AMD;
    for (family = 0x10; family <= 0x2F; ++family) {
        for (model = 0; model < 256; ++model) {
            const int want = family >= 0x19 || (family == 0x17 && model >= 0x30 && !(model >= 0x50 && model <= 0x5F));
            id.family = family;
            id.model = model;
            amd += pffft_x86_ri_cpu(&id);
            if (pffft_x86_ri_cpu(&id) != want) {
                check(0, "ri: AMD model", (int)family, (int)model);
            }
        }
    }
    check(amd == 192 + 23 * 256, "ri: AMD models", amd, 192 + 23 * 256);
    printf("[re | im] CPU classes: %d Intel family-6 models, %d AMD models\n", intel6, amd);
}

/* Which 4-lane transforms the setups use (PFFFT_BACKEND_V3): forced on
   where the build and CPU have them (else NULL), forced off, and by
   default by the rule of pffft_x86_v3_select() for this CPU, whatever the
   schedule; contradictory requests give NULL. The results: the FMA
   transforms must differ from the native ones on this input (their
   multiply-adds are fused) and the default setup must give the bits of
   the forced setup it matches, in every schedule. */
static void
test_v3_setup(void) {
    static const int sizes[][2] = {
        {32, PFFFT_REAL},      {96, PFFFT_REAL},      {64, PFFFT_REAL},       {320, PFFFT_REAL},
        {4000, PFFFT_REAL},    {4096, PFFFT_REAL},    {20000, PFFFT_REAL},    {65536, PFFFT_REAL},
        {16, PFFFT_COMPLEX},   {48, PFFFT_COMPLEX},   {480, PFFFT_COMPLEX},   {1920, PFFFT_COMPLEX},
        {2048, PFFFT_COMPLEX}, {4096, PFFFT_COMPLEX}, {20000, PFFFT_COMPLEX},
    };
    static const int requests[] = {
        PFFFT_BACKEND_NATIVE,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_BREADTH_FIRST,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_DEPTH_FIRST,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_SPLIT | PFFFT_BACKEND_BREADTH_FIRST,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_SPLIT,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_PREFETCH,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_PREFETCH,
        PFFFT_BACKEND_AUTO,
        PFFFT_BACKEND_AUTO | PFFFT_BACKEND_NO_V3,
    };
    const int have_v3 = pffft_internal_v3_available();
    /* a baseline that fuses already (flags the build did not see:
       pffft_internal_baseline_fma()) gives both arithmetics the same bits */
    const int baseline_fma = pffft_internal_baseline_fma();
    int i, j, k, used = 0, differ = 0, auto_native = 0, auto_w8 = 0;
    for (i = 0; i < (int)(sizeof sizes / sizeof sizes[0]); ++i) {
        const int N = sizes[i][0];
        const pffft_transform_t t = (pffft_transform_t)sizes[i][1];
        const int nf = t == PFFFT_COMPLEX ? 2 * N : N;
        int expect = 0;
        pffft_x86_cpu_id id = {0};
        float *x = (float*)pffft_aligned_malloc(sizeof(float) * (size_t)nf),
              *work = (float*)pffft_aligned_malloc(sizeof(float) * (size_t)nf),
              *ref[2] =
                  {
                      (float*)pffft_aligned_malloc(4 * sizeof(float) * (size_t)nf),
                      (float*)pffft_aligned_malloc(4 * sizeof(float) * (size_t)nf),
                  },
              *out = (float*)pffft_aligned_malloc(4 * sizeof(float) * (size_t)nf);
        PFFFT_Setup* forced[2];
        float* twin_out[2] = {
            (float*)pffft_aligned_malloc(4 * sizeof(float) * (size_t)nf),
            (float*)pffft_aligned_malloc(4 * sizeof(float) * (size_t)nf),
        };
        /* (j * 7919) % 1000 as a recurrence (7919 = 919 mod 1000): MSVC
           vectorizes the product and remainder with SSE4.1, which the
           image audit rejects outside the 8-lane code */
        for (j = 0, k = 0; j < nf; ++j) {
            x[j] = (float)k / 997.0f - 0.5f;
            k += 919;
            if (k >= 1000) {
                k -= 1000;
            }
        }
#if (defined(__x86_64__) || defined(_M_X64)) && !defined(_M_ARM64EC)
        if (have_v3) {
            pffft_x86_cpu_ops ops;
            ops.cpuid = real_cpuid;
            ops.xgetbv = real_xgetbv;
            ops.ctx = NULL;
            expect = t_v3_select(&ops, 4ull * (unsigned long long)nf, t == PFFFT_REAL, 0, t_prefetch);
            (void)pffft_x86_probe_wide(&ops, 1, &id);
        }
#endif
        /* the references breadth first, whatever the build's thresholds:
           the schedule the others match in every bit, or forward */
        forced[0] = pffft_internal_new_setup(
            N, t, PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_V3 | PFFFT_BACKEND_BREADTH_FIRST | PFFFT_BACKEND_NO_SHORT);
        forced[1] =
            pffft_internal_new_setup(N, t, PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_V3 | PFFFT_BACKEND_BREADTH_FIRST);
        check(forced[0] && !pffft_internal_v3_passes(forced[0]) && !pffft_internal_depth_first_levels(forced[0])
                  && !pffft_internal_split_levels(forced[0]),
              "v3: forced off, breadth first", N, (int)t);
        check((forced[1] != NULL) == have_v3, "v3: forced on where available", N, forced[1] != NULL);
        if (forced[1]) {
            check(pffft_internal_v3_passes(forced[1]) && !pffft_internal_prefetch_passes(forced[1])
                      && pffft_setup_simd_size(forced[1]) == 4 && !pffft_internal_depth_first_levels(forced[1])
                      && !pffft_internal_split_levels(forced[1]),
                  "v3: forced on, 4 lanes, no prefetching, breadth first", N, (int)t);
        }
        if (forced[0]) {
            run_modes(forced[0], x, ref[0], work, nf);
        }
        if (forced[1]) {
            run_modes(forced[1], x, ref[1], work, nf);
            if (N >= 48 && !baseline_fma) {
                ++differ;
                check_modes_differ(ref[0], ref[1], nf, N, "breadth first");
            }
        }
        /* every schedule, and the automatic choice of lanes: the setup's
           arithmetic is the rule's (none with NO_V3, none on 8 lanes), and
           its results, in every mode, are those of its twin of that
           arithmetic, made with the same request (the same schedule and
           depth-first levels, whose backward bits are their own), with
           only the arithmetic forced; the twins differ in every mode */
        for (j = 0; j < (int)(sizeof requests / sizeof requests[0]); ++j) {
            /* (the general code: the functions of the shortest lengths are
               compared with it in test_pffft_accuracy) */
            const int request = requests[j] | PFFFT_BACKEND_NO_SHORT;
            const int automatic = (request & 0xff) == PFFFT_BACKEND_AUTO;
            /* the twins of an automatic request: the 4-lane setups it makes */
            const int twin_request =
                automatic ? PFFFT_BACKEND_NATIVE | (request & ~0xff & ~PFFFT_BACKEND_NO_V3) : request;
            PFFFT_Setup* s = pffft_internal_new_setup(N, t, request);
            const int want =
                (request & PFFFT_BACKEND_NO_V3) ? 0 : t_v3_automatic(expect, &id, s, N, t == PFFFT_REAL, request);
            PFFFT_Setup* twin[2] = {NULL, NULL};
            if (!s) {
                check(0, "v3: setup", N, request);
                continue;
            }
            if (pffft_setup_simd_size(s) == 8) {
                check(automatic && !pffft_internal_v3_passes(s), "v3: an 8-lane setup with the FMA transforms", N,
                      request);
                ++auto_w8;
                pffft_destroy_setup(s);
                continue;
            }
            check(pffft_internal_v3_passes(s) == want, "v3: the rule's arithmetic, any schedule", N, request);
            used += pffft_internal_v3_passes(s);
            auto_native += automatic;
            twin[0] = pffft_internal_new_setup(N, t, twin_request | PFFFT_BACKEND_NO_V3);
            twin[1] = have_v3 ? pffft_internal_new_setup(N, t, twin_request | PFFFT_BACKEND_V3) : NULL;
            run_modes(s, x, out, work, nf);
            for (k = 0; k < 2; ++k) {
                if (!twin[k]) {
                    check(k == 1 && !have_v3, "v3: twin setup", N, request);
                    continue;
                }
                run_modes(twin[k], x, twin_out[k], work, nf);
                check(pffft_internal_v3_passes(twin[k]) == k
                          && pffft_internal_depth_first_levels(twin[k]) == pffft_internal_depth_first_levels(s)
                          && pffft_internal_split_levels(twin[k]) == pffft_internal_split_levels(s),
                      "v3: twin with the setup's schedule", N, request);
            }
            if (twin[want]) {
                check(memcmp(out, twin_out[want], 4 * sizeof(float) * (size_t)nf) == 0,
                      "v3: setup gives the bits of its arithmetic", N, request);
            }
            /* breadth-first forward bits whatever the schedule */
            if (forced[want]) {
                check(memcmp(out, ref[want], sizeof(float) * (size_t)nf) == 0
                          && memcmp(out + (ptrdiff_t)(2 * nf), ref[want] + (ptrdiff_t)(2 * nf),
                                    sizeof(float) * (size_t)nf)
                                 == 0,
                      "v3: forward bits of the breadth-first setup", N, request);
            }
            if (twin[0] && twin[1] && N >= 48 && !baseline_fma) {
                ++differ;
                check_modes_differ(twin_out[0], twin_out[1], nf, N,
                                   pffft_internal_depth_first_levels(s) ? "depth first" : "the setup's schedule");
            }
            pffft_destroy_setup(twin[0]);
            pffft_destroy_setup(twin[1]);
            pffft_destroy_setup(s);
        }
        {
            /* AUTO with V3: 4 lanes; contradictions: NULL */
            PFFFT_Setup* a = pffft_internal_new_setup(N, t, PFFFT_BACKEND_AUTO | PFFFT_BACKEND_V3);
            PFFFT_Setup* b = pffft_internal_new_setup(N, t, PFFFT_BACKEND_W8 | PFFFT_BACKEND_V3);
            PFFFT_Setup* c =
                pffft_internal_new_setup(N, t, PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_V3 | PFFFT_BACKEND_NO_V3);
            PFFFT_Setup* d = pffft_internal_new_setup(N, t, PFFFT_BACKEND_W8 | PFFFT_BACKEND_NO_V3);
            PFFFT_Setup* w = pffft_internal_new_setup(N, t, PFFFT_BACKEND_W8);
            /* NO_V3 changes the arithmetic of 4-lane setups only: the lanes
               of AUTO and W8 stay */
            PFFFT_Setup* e = pffft_internal_new_setup(N, t, PFFFT_BACKEND_AUTO);
            PFFFT_Setup* f = pffft_internal_new_setup(N, t, PFFFT_BACKEND_AUTO | PFFFT_BACKEND_NO_V3);
            check((a != NULL) == have_v3 && (!a || (pffft_setup_simd_size(a) == 4 && pffft_internal_v3_passes(a))),
                  "v3: AUTO | V3", N, a != NULL);
            check(!b && !c, "v3: contradictory requests", N, (b != NULL) + 2 * (c != NULL));
            check((d != NULL) == (w != NULL) && (!d || (!pffft_internal_v3_passes(d) && pffft_setup_simd_size(d) == 8))
                      && (!w || pffft_setup_simd_size(w) == 8),
                  "v3: W8 | NO_V3 as W8, 8 lanes", N, d ? pffft_setup_simd_size(d) : 0);
            check(e && f && pffft_setup_simd_size(f) == pffft_setup_simd_size(e) && !pffft_internal_v3_passes(f),
                  "v3: AUTO | NO_V3 with the lanes of AUTO", N, f ? pffft_setup_simd_size(f) : 0);
            pffft_destroy_setup(a);
            pffft_destroy_setup(b);
            pffft_destroy_setup(c);
            pffft_destroy_setup(d);
            pffft_destroy_setup(w);
            pffft_destroy_setup(e);
            pffft_destroy_setup(f);
        }
        pffft_destroy_setup(forced[0]);
        pffft_destroy_setup(forced[1]);
        pffft_aligned_free(twin_out[0]);
        pffft_aligned_free(twin_out[1]);
        pffft_aligned_free(x);
        pffft_aligned_free(work);
        pffft_aligned_free(ref[0]);
        pffft_aligned_free(ref[1]);
        pffft_aligned_free(out);
    }
    printf("4-lane FMA transforms: %s; default setups using them: %d; FMA/native comparisons: %d; automatic "
           "setups: %d of 4 lanes, %d of 8\n",
           have_v3 ? "available" : "not available in this build or on this CPU", used, have_v3 ? differ : 0,
           auto_native, auto_w8);
    /* real 320 has no 8-lane plan: the automatic 4-lane path is always run */
    check(auto_native > 0, "v3: automatic 4-lane setups compared", auto_native, auto_w8);
    {
        const char* require = getenv("PFFFT_TEST_REQUIRE_V3");
        check(have_v3 || !require || strcmp(require, "1") != 0,
              "v3: required (PFFFT_TEST_REQUIRE_V3=1) but not available", 0, 0);
    }
}

/* The 4-lane FMA transforms of the library (t_v3_enabled): in a build that
   compiles pffft_v3_tu.c, from that unit, whatever the baseline flags. A
   build of pffft.c without it has them where its own baseline has AVX2 and
   FMA (as pffft.c's compiler says, pffft_internal_baseline_fma(): this
   test's own flags can differ, as with a parent project's private -march
   for the library). A CPU that runs the 8-lane backend (whose check asks
   for AVX2 and FMA too) runs them; where there are none, they are not
   available and a forced setup is NULL. */
/* whether the build has the copy's unit (PFFFT_V3_TU) and the unit compiled
   the copy; one definition for each kind of build, so that the test calling
   it reads the same in every build */
#ifdef PFFFT_V3_TU
static int
t_v3_unit_built(void) {
    return pffft_internal_v3_unit_built();
}
#else
static int
t_v3_unit_built(void) {
    return 0;
}
#endif

static void
test_v3_unit(int have_wide) {
    const int fused = pffft_internal_baseline_fma(), built = t_v3_unit_built();
    const int available = pffft_internal_v3_available();
    const char* where = t_v3_enabled ? "compiled in pffft.c" : "none";
    PFFFT_Setup* s = pffft_internal_new_setup(1024, PFFFT_REAL, PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_V3);
    check(t_v3_enabled ? !have_wide || available : !available, "v3: available where the library has the transforms",
          t_v3_enabled, available);
    check((s != NULL) == available, "v3: a forced setup where they are available", available, s != NULL);
    check(!built || t_v3_enabled, "v3: a copy that pffft.c does not use", built, fused);
    check(built || fused || !t_v3_enabled, "v3: the transforms without a unit that has them", built, fused);
    pffft_destroy_setup(s);
    if (built) {
        where = "pffft_v3_tu.c";
    }
    printf("4-lane FMA transforms: %s (baseline code %s)\n", where, fused ? "fused" : "not fused");
}

/* ---------------- one CPU probe per setup ---------------- */

/* CPUID and XGETBV through a fake CPU, counting the reads of each leaf
   and subleaf */
typedef struct {
    pffft_x86_cpu_ops inner;
    int n, xgetbv;
    unsigned leaf[64], subleaf[64];
    int count[64];
} counting_cpu;

static void
counting_cpuid(void* ctx, unsigned leaf, unsigned subleaf, unsigned* r) {
    counting_cpu* c = (counting_cpu*)ctx;
    int k;
    for (k = 0; k < c->n && (c->leaf[k] != leaf || c->subleaf[k] != subleaf); ++k) {}
    if (k == c->n && c->n < 64) {
        c->leaf[k] = leaf;
        c->subleaf[k] = subleaf;
        c->count[k] = 0;
        ++c->n;
    }
    if (k < 64) {
        ++c->count[k];
    }
    c->inner.cpuid(c->inner.ctx, leaf, subleaf, r);
}

static unsigned long long
counting_xgetbv(void* ctx, unsigned index) {
    counting_cpu* c = (counting_cpu*)ctx;
    ++c->xgetbv;
    return c->inner.xgetbv(c->inner.ctx, index);
}

/* what a setup of N with these PFFFT_BACKEND_* flags read from the fake
   CPU and what it is (made through pffft_internal_new_setup_cpu()) */
typedef struct {
    int most;   /* the most reads of one CPUID leaf (or of XGETBV) */
    int cpuid;  /* all CPUID reads */
    int xgetbv; /* XGETBV reads */
    int made;   /* a setup */
    int levels; /* its split levels */
    int v3;     /* whether it runs the 4-lane FMA transforms */
    int pf;     /* whether it runs the prefetching passes */
    int df;     /* its depth-first levels */
    int lanes;  /* its lanes */
    int kernel; /* whether its plan has a last pass for the [re | im] kernels */
} setup_probe;

/* the request of PFFFT_BACKEND_* flags without their modifiers (the flags
   from 0x100 on): PFFFT_BACKEND_AUTO, _NATIVE or _W8 */
#define T_BASE_BACKEND(backend) ((backend) & 0xFF)

/* The setup bit of the [re | im] kernels (PFFFT_SETUP_RI,
   pffft_internal_v3_ri()) on fake CPUs, native requests only (no 8-lane
   setup code runs): a 4-lane FMA setup of complex 480 (3840 bytes; the
   rule with the library's limits decides whether an unforced request
   gets one) has the bit where the CPU is one of
   pffft_x86_ri_cpu()'s; PFFFT_BACKEND_RI gives it on any CPU that runs the
   4-lane FMA transforms (and asks for those), PFFFT_BACKEND_NO_RI never;
   both, RI with NO_V3 or with W8: NULL; RI on a CPU without FMA: NULL.
   Where the library has no such transforms (t_v3_enabled), every
   RI request gives NULL and no setup has the bit. Then the modifiers on
   automatic and 8-lane requests at complex 128, a size the 8-lane backend
   takes (where this CPU runs the 8-lane setup code: have_wide): NO_RI
   gives the lanes and arithmetic of the request without it and no
   kernels; AUTO | RI the 4-lane FMA transforms with the kernels (NULL
   without the copy); W8 | RI NULL. */
static int fake_request_runs_here(int have_wide, int backend);

static void
test_ri_setup(int have_wide) {
    const unsigned avx2 = PFFFT_X86_EBX7_AVX2 | PFFFT_X86_EBX7_BMI1 | PFFFT_X86_EBX7_BMI2;

    static const struct {
        int intel;
        unsigned family, model;
        int hybrid, ri;
    } cpus[] = {
        {0, 0x19, 0x21, 0, 1}, /* Zen 3 desktop */
        {0, 0x17, 0x01, 0, 0}, /* Zen */
        {0, 0x17, 0x71, 0, 1}, /* Zen 2 */
        {1, 6, 0x3F, 0, 1},    /* Haswell-EP */
        {1, 6, 0x97, 1, 1},    /* Alder Lake, hybrid */
        {1, 6, 0xBE, 0, 0},    /* Gracemont (Alder Lake-N) */
    };

    const int used = t_v3_enabled;
    int i;
    pffft_x86_cpu_ops ops;
    PFFFT_Setup* s;
    if (!pffft_internal_x86_probe()) {
        printf("[re | im] setups: this build reads no x86 CPU: skipped\n");
        return;
    }
    for (i = 0; i < (int)(sizeof cpus / sizeof cpus[0]); ++i) {
        fake_cpu f = fake(cpus[i].intel ? intel_vendor : amd_vendor, t_eax1(cpus[i].family, cpus[i].model), ECX_ALL,
                          avx2, 0x7, 0xD);
        int k;
        static const int requests[][3] = {
            /* flags, made, v3: 1 forced, 2 by the rule (pffft_x86_v3_select()
               with the library's limits), 0 never */
            {PFFFT_BACKEND_NATIVE, 1, 2},
            {PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_RI, 1, 1},
            {PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_RI, 1, 2},
            {PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_V3 | PFFFT_BACKEND_RI, 1, 1},
            {PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_V3, 1, 0},
            {PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_RI | PFFFT_BACKEND_NO_RI, 0, 0},
            {PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_RI | PFFFT_BACKEND_NO_V3, 0, 0},
            {PFFFT_BACKEND_W8 | PFFFT_BACKEND_RI, 0, 0},
        };
        static const int bases[2] = {PFFFT_BACKEND_AUTO, PFFFT_BACKEND_W8};
        int b;
        f.edx7 = cpus[i].hybrid ? PFFFT_X86_EDX7_HYBRID : 0;
        for (b = 0; b < 2; ++b) {
            const int base = bases[b];
            PFFFT_Setup *plain, *no_ri, *ri;
            fake_cpu g = f;
            if (!fake_request_runs_here(have_wide, base)) {
                continue;
            }
            ops = fake_ops(&g);
            plain = pffft_internal_new_setup_cpu(128, PFFFT_COMPLEX, base, &ops);
            g = f;
            ops = fake_ops(&g);
            no_ri = pffft_internal_new_setup_cpu(128, PFFFT_COMPLEX, base | PFFFT_BACKEND_NO_RI, &ops);
            g = f;
            ops = fake_ops(&g);
            ri = pffft_internal_new_setup_cpu(128, PFFFT_COMPLEX, base | PFFFT_BACKEND_RI, &ops);
            check((no_ri != NULL) == (plain != NULL), "ri setup 128: NO_RI made as without it", i, base);
            if (plain && no_ri) {
                check(pffft_setup_simd_size(no_ri) == pffft_setup_simd_size(plain), "ri setup 128: NO_RI lanes", i,
                      base);
                check(pffft_internal_v3_passes(no_ri) == (!t_v3_fused && pffft_internal_v3_passes(plain)),
                      "ri setup 128: NO_RI arithmetic", i, base);
                check(!pffft_internal_v3_ri(no_ri), "ri setup 128: NO_RI kernels", i, base);
            }
            if (base == PFFFT_BACKEND_W8) {
                check(ri == NULL, "ri setup 128: W8 | RI is NULL", i, base);
            } else {
                check((ri != NULL) == used, "ri setup 128: AUTO | RI made", i, base);
                check(
                    !ri || (pffft_setup_simd_size(ri) == 4 && pffft_internal_v3_passes(ri) && pffft_internal_v3_ri(ri)),
                    "ri setup 128: AUTO | RI is the 4-lane FMA transforms with the kernels", i, base);
            }
            pffft_destroy_setup(plain);
            pffft_destroy_setup(no_ri);
            pffft_destroy_setup(ri);
        }
        for (k = 0; k < (int)(sizeof requests / sizeof requests[0]); ++k) {
            const int flags = requests[k][0], ri_req = (flags & PFFFT_BACKEND_RI) != 0;
            const int made = requests[k][1] && (used || !ri_req);
            fake_cpu r = f;
            int v3, gains;
            ops = fake_ops(&r);
            s = pffft_internal_new_setup_cpu(480, PFFFT_COMPLEX, flags, &ops);
            check((s != NULL) == made, "ri setup: made", i, k);
            /* whether the copy has something to add to the native code: a
               kernel of the plan, where that has the copy's arithmetic */
            gains = !t_v3_fused || (s && t_ri_runs(s, 480, 0) && !(flags & PFFFT_BACKEND_NO_RI));
            fake_cpu g = f;
            ops = fake_ops(&g);
            /* complex 480: 3840 bytes per array */
            v3 = used
                 && (requests[k][2] == 1
                     || (requests[k][2] == 2 && t_v3_select(&ops, 3840, 0, 0, t_prefetch) > 0 && gains
                         && (!t_v3_fused || cpus[i].ri)));
            /* Haswell-X by default only where the library keeps the copy
               there (pffft_internal_v3_haswell_ep()), worked out apart from
               the rule; forced, it gets the copy and, from
               pffft_x86_ri_cpu(), the kernels */
            check(!(cpus[i].intel && cpus[i].model == 0x3F && requests[k][2] == 2)
                      || v3 == (used && gains && t_haswell_x_v3(3840, t_prefetch)),
                  "ri setup: Haswell-X by the library's policy", i, k);
            const int ri = v3 && !(flags & PFFFT_BACKEND_NO_RI) && (ri_req || cpus[i].ri);
            if (s) {
                check(pffft_internal_v3_passes(s) == v3, "ri setup: 4-lane FMA transforms", i, k);
                check(pffft_internal_v3_ri(s) == ri, "ri setup: [re | im] kernels", i, k);
            }
            pffft_destroy_setup(s);
        }
    }
    /* no FMA: neither the copy nor the kernels; RI asks for both */
    {
        fake_cpu f = fake(amd_vendor, t_eax1(0x19, 0x21), ECX_ALL & ~PFFFT_X86_ECX1_FMA, avx2, 0x7, 0xD);
        ops = fake_ops(&f);
        s = pffft_internal_new_setup_cpu(480, PFFFT_COMPLEX, PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_RI, &ops);
        check(s == NULL, "ri setup: RI without FMA", 0, 0);
        pffft_destroy_setup(s);
        f = fake(amd_vendor, t_eax1(0x19, 0x21), ECX_ALL & ~PFFFT_X86_ECX1_FMA, avx2, 0x7, 0xD);
        ops = fake_ops(&f);
        s = pffft_internal_new_setup_cpu(480, PFFFT_COMPLEX, PFFFT_BACKEND_NATIVE, &ops);
        check(s && !pffft_internal_v3_passes(s) && !pffft_internal_v3_ri(s), "ri setup: no FMA", 0, 0);
        pffft_destroy_setup(s);
    }
    printf("[re | im] setups: %s\n", used ? "checked" : "checked (no 4-lane FMA transforms in pffft.c)");
}

/* whether a setup of these flags on a fake CPU may be made on this CPU: a
   fake CPU that passes the 8-lane check gives AUTO and W8 requests (with
   any modifiers) 8 lanes, whose setup code runs AVX2, so only native ones
   where this CPU does not run the 8-lane backend (have_wide) */
static int
fake_request_runs_here(int have_wide, int backend) {
    return have_wide || T_BASE_BACKEND(backend) == PFFFT_BACKEND_NATIVE;
}

/* the 8-lane setups made on fake CPUs (none where this CPU does not run
   the 8-lane backend; test_pffft_wide --without-wide checks it on any) */
static int t_fake_eight_lanes = 0;

static setup_probe
setup_reads(int have_wide, fake_cpu* f, int N, pffft_transform_t t, int backend) {
    counting_cpu c;
    pffft_x86_cpu_ops ops;
    PFFFT_Setup* s;
    setup_probe r;
    int k;
    memset(&c, 0, sizeof c);
    memset(&r, 0, sizeof r);
    if (!fake_request_runs_here(have_wide, backend)) {
        check(0, "setup probes: a request that can give 8 lanes on a CPU without them", N, backend);
        return r;
    }
    c.inner = fake_ops(f);
    ops.cpuid = counting_cpuid;
    ops.xgetbv = counting_xgetbv;
    ops.ctx = &c;
    s = pffft_internal_new_setup_cpu(N, t, backend, &ops);
    r.made = s != NULL;
    r.levels = s ? pffft_internal_split_levels(s) : -1;
    r.v3 = s ? pffft_internal_v3_passes(s) : 0;
    r.pf = s ? pffft_internal_prefetch_passes(s) : 0;
    r.df = s ? pffft_internal_depth_first_levels(s) : 0;
    r.lanes = s ? pffft_setup_simd_size(s) : 0;
    r.kernel = r.lanes == 4 && t == PFFFT_COMPLEX && t_ri_runs(s, N, 0);
    pffft_destroy_setup(s);
    t_fake_eight_lanes += r.lanes == 8;
    check(have_wide || r.lanes != 8, "setup probes: 8 lanes on a CPU without them", N, backend);
    r.xgetbv = r.most = c.xgetbv;
    for (k = 0; k < c.n; ++k) {
        r.most = c.count[k] > r.most ? c.count[k] : r.most;
        r.cpuid += c.count[k];
    }
    return r;
}

/* what flags ask for: 1 the thing that 'on' forces, else -1 none of it
   ('off'), else 0, the library's choice */
static int
t_request(int flags, int on, int off) {
    if (flags & on) {
        return 1;
    }
    return (flags & off) ? -1 : 0;
}

/* what a 4-lane setup of N with these PFFFT_BACKEND_* flags must be on
   the fake CPU, from the rules themselves (pffft_x86_v3_select(),
   pffft_x86_prefetch_passes()) on a copy of it: whether there is one
   (*made: not for a forced 4-lane FMA setup the CPU or the build cannot
   run), whether it runs the 4-lane FMA transforms (*v3: the build's own
   prefetching decides, whatever the request's prefetch flags), and
   whether it prefetches (*pf: never with FMA; forced, never, or as the
   CPU's rule says; depth-first setups never, which the caller checks) */
static void
native_decisions(const fake_cpu* cpu, int N, pffft_transform_t t, int backend, int kernel, int* made, int* v3,
                 int* pf) {
    const unsigned long long bytes = (t == PFFFT_REAL ? 4ull : 8ull) * (unsigned long long)N;
    const int real = t == PFFFT_REAL;
    const int request = t_request(backend, PFFFT_BACKEND_V3, PFFFT_BACKEND_NO_V3);
    const int mode = t_request(backend, PFFFT_BACKEND_PREFETCH, PFFFT_BACKEND_NO_PREFETCH);
    fake_cpu f = *cpu;
    /* in a library without the 4-lane FMA transforms: no setup where they
       are forced, else a native one */
    *made = request <= 0;
    *v3 = 0;
    if (t_v3_enabled) {
        pffft_x86_cpu_ops ops = fake_ops(&f);
        int select = t_v3_select(&ops, bytes, real, request, t_prefetch);
        if (select > 0 && request == 0 && t_v3_fused) {
            /* as t_v3_automatic() */
            pffft_x86_cpu_id id;
            f = *cpu;
            (void)probe(&f, 1, &id);
            select = kernel && !(backend & PFFFT_BACKEND_NO_RI) && pffft_x86_ri_cpu(&id);
        }
        *made = select >= 0;
        *v3 = select > 0;
    }
    f = *cpu;
    *pf = t_prefetch && *made && !*v3 && mode >= 0 && (mode > 0 || prefetch_of(&f, bytes, real));
}

/* the whole setup path reads each CPUID leaf, and XGETBV, once at most,
   through the operations it is given (pffft_internal_new_setup_cpu()):
   the 8-lane selection, the 4-lane FMA transforms, the depth-first
   threshold, the split limit and prefetching on one probe. In builds that
   read the CPU so (pffft_internal_x86_probe(); elsewhere the test is
   skipped), the setups that must probe it do (forced 4-lane FMA and 8-lane
   requests read CPUID and, on CPUs with AVX and the OS's XSAVE, XGETBV),
   their arithmetic and lanes are the fake CPU's, and the split of real
   transforms follows its vendor, as the limit given directly does. Every
   setup of the matrix is what the rules make of the fake CPU
   (native_decisions(): made or not, arithmetic, prefetching), at the
   thresholds of both rules (512 and 16384 bytes, half of a 16 and 32 KiB
   level-1 cache) and where the CPU check stops early (no AVX2, no FMA). A
   setup the fake CPU gives 8 lanes runs the 8-lane setup code, so the
   requests that can give them (PFFFT_BACKEND_W8, AUTO, with any modifiers)
   are made only where this CPU runs the 8-lane backend
   (fake_request_runs_here()); the native ones never run code
   beyond baseline x86-64 while making a setup (a 4-lane FMA setup's code
   runs only in its transforms). */
static void
test_setup_probes(int have_wide) {
    const unsigned avx2 = PFFFT_X86_EBX7_AVX2 | PFFFT_X86_EBX7_BMI1 | PFFFT_X86_EBX7_BMI2;
    static const int real_sizes[] = {
        32, 96, 128, 288, 1920, 2048, 4000, 4096, 65536, 1 << 20, 4718592, 5000000, 5668704,
    };
    static const int complex_sizes[] = {16, 48, 64, 288, 960, 1024, 1920, 2048, 98304, 1 << 20, 3 << 19, 2621440};
    static const int backends[] = {
        PFFFT_BACKEND_AUTO,
        PFFFT_BACKEND_NATIVE,
        PFFFT_BACKEND_W8,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_V3,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_V3,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_DEPTH_FIRST,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_SPLIT,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_PREFETCH,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_PREFETCH,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_BREADTH_FIRST,
        PFFFT_BACKEND_AUTO | PFFFT_BACKEND_NO_PREFETCH,
    };
    /* the fake CPUs that pass the 8-lane check with FMA, and without it
       (builds with PFFFT_DISABLE_FMA, whose 8-lane backend does not need
       it: then the AMD part with FMA masked passes, and both that and
       Sandy Bridge, which have AVX and the OS's XSAVE, are read up to
       XGETBV). Whether the library's 8-lane check asks for FMA is the
       library's (whatever options reached it): an Intel AVX2 part with FMA
       masked, another than the AMD one below, makes an 8-lane setup or
       not (only where this CPU runs the 8-lane backend, the only place
       these are used) */
    static const int capable[6] = {1, 1, 1, 0, 0, 1};
    int w8_capable[6] = {1, 1, 1, 0, 0, 1}, w8_xgetbv[6] = {1, 1, 1, 0, 0, 1};
    fake_cpu cpus[6];
    setup_probe r;
    int i, j, k, b, made, v3, pf, setups = 0, by_vendor = 0, prefetching = 0;
    if (!pffft_internal_x86_probe()) {
        printf("setup probes: this build reads no x86 CPU: skipped\n");
        return;
    }
    if (have_wide) {
        fake_cpu masked = fake(intel_vendor, 0x000306C3u, ECX_ALL & ~PFFFT_X86_ECX1_FMA, avx2, 0x7, 0xD);
        r = setup_reads(have_wide, &masked, 1024, PFFFT_REAL, PFFFT_BACKEND_W8);
        if (r.made) {
            w8_capable[4] = 1;
            w8_xgetbv[3] = w8_xgetbv[4] = 1;
        }
        printf("setup probes: the 8-lane check %s FMA\n", r.made ? "does not ask for" : "asks for");
    }
    /* Zen 3 desktop; Haswell with a 32 KiB L1d (prefetching); a vendor
       of neither kind with AVX2 and FMA; Sandy Bridge (AVX, no AVX2: the
       CPU check stops early, and it prefetches with its 32 KiB L1d); AMD
       with FMA masked; Haswell with a 16 KiB L1d (prefetching from 8 KiB,
       below the cap of the 4-lane FMA transforms) */
    cpus[0] = fake(amd_vendor, 0x00A20F10u, ECX_ALL, avx2, 0x7, 0x10);
    cpus[1] = fake(intel_vendor, 0x000306C3u, ECX_ALL, avx2, 0x7, 0xD);
    cache_entry(cpus[1].leaf4[0], 1, 1, 8, 1, 64, 64);
    cache_entry(cpus[1].leaf4[1], 2, 1, 8, 1, 64, 64);
    cache_entry(cpus[1].leaf4[2], 3, 2, 8, 1, 64, 512);
    cpus[1].n_leaf4 = 3;
    cpus[2] = fake(amd_vendor, 0x00A20F10u, ECX_ALL, avx2, 0x7, 0x10);
    cpus[2].vendor[0] = 0x6f677948u; /* "Hygo..." */
    cpus[3] = fake(intel_vendor, 0x000206A7u, ECX_ALL & ~PFFFT_X86_ECX1_FMA, 0, 0x7, 0xD);
    cache_entry(cpus[3].leaf4[0], 1, 1, 8, 1, 64, 64);
    cpus[3].n_leaf4 = 1;
    cpus[4] = fake(amd_vendor, 0x00A20F10u, ECX_ALL & ~PFFFT_X86_ECX1_FMA, avx2, 0x7, 0x10);
    cpus[5] = fake(intel_vendor, 0x000306C3u, ECX_ALL, avx2, 0x7, 0xD);
    cache_entry(cpus[5].leaf4[0], 1, 1, 4, 1, 64, 64);
    cpus[5].n_leaf4 = 1;
    for (i = 0; i < 6; ++i) {
        for (k = 0; k < 2; ++k) {
            const pffft_transform_t t = k ? PFFFT_COMPLEX : PFFFT_REAL;
            const int* sizes = k ? complex_sizes : real_sizes;
            const int count = k ? (int)(sizeof complex_sizes / sizeof complex_sizes[0])
                                : (int)(sizeof real_sizes / sizeof real_sizes[0]);
            for (j = 0; j < count; ++j) {
                for (b = 0; b < (int)(sizeof backends / sizeof backends[0]); ++b) {
                    /* the largest sizes with two requests only; emulated, the
                       sizes up to the cap of the 4-lane FMA rule (16 KiB) */
                    if ((sizes[j] > (1 << 20) && b > 1) || (t_emulated && sizes[j] > (k ? 2048 : 4096))) {
                        continue;
                    }
                    if (!fake_request_runs_here(have_wide, backends[b])) {
                        continue;
                    }
                    r = setup_reads(have_wide, &cpus[i], sizes[j], t, backends[b]);
                    check(r.most <= 1, "setup probes: each leaf once", sizes[j], 100 * i + b);
                    check(!cpus[i].bad, "setup probes: only valid leaves", sizes[j], 100 * i + b);
                    if (backends[b] == PFFFT_BACKEND_W8) {
                        check(r.made == (w8_capable[i] && wide_eligible(sizes[j], t))
                                  && (!r.made || (r.lanes == 8 && !r.v3 && !r.pf)),
                              "setup probes: an 8-lane setup as the CPU allows", sizes[j], 100 * i + b);
                    } else if (r.lanes == 8) {
                        check(T_BASE_BACKEND(backends[b]) == PFFFT_BACKEND_AUTO && w8_capable[i] && !r.v3 && !r.pf,
                              "setup probes: 8 lanes only by AUTO on a capable CPU", sizes[j], 100 * i + b);
                    } else {
                        native_decisions(&cpus[i], sizes[j], t, backends[b], r.kernel, &made, &v3, &pf);
                        check(r.made == made && (!made || (r.lanes == 4 && r.v3 == v3 && r.pf == (pf && r.df <= 0))),
                              "setup probes: the setup the rules make", sizes[j], 100 * i + b);
                        prefetching += r.pf;
                    }
                    ++setups;
                }
            }
        }
        /* the setups that must read the fake CPU, and what they become */
        if (t_v3_enabled) {
            /* (automatic: complex 512, the same 4096 bytes, with a kernel to
               run, t_v3_automatic(); its CPUs get them but the third) */
            r = setup_reads(have_wide, &cpus[i], 1024, PFFFT_REAL, PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_V3);
            /* (XGETBV once the CPUID leaves allow the rest: with FMA) */
            check(r.cpuid > 0 && r.xgetbv == capable[i], "setup probes: a forced 4-lane FMA setup reads the CPU",
                  r.cpuid, r.xgetbv);
            check(r.made == capable[i] && r.v3 == capable[i], "setup probes: forced 4-lane FMA as the CPU allows", i,
                  r.made);
            r = setup_reads(have_wide, &cpus[i], 512, PFFFT_COMPLEX, PFFFT_BACKEND_NATIVE);
            check(r.made && r.lanes == 4
                      && r.v3
                             == ((!t_v3_fused || (r.kernel && i != 2))
                                 && (t_prefetch ? v3_of(&cpus[i], 4096, 0, 0) : v3_without_pf_of(&cpus[i], 4096, 0, 0))
                                        > 0),
                  "setup probes: default 4-lane arithmetic of the CPU", i, r.v3);
        }
        if (have_wide) {
            r = setup_reads(have_wide, &cpus[i], 1024, PFFFT_REAL, PFFFT_BACKEND_W8);
            check(r.cpuid > 0 && r.xgetbv == w8_xgetbv[i], "setup probes: an 8-lane setup reads the CPU", r.cpuid,
                  r.xgetbv);
            check(r.made == w8_capable[i] && (!r.made || r.lanes == 8), "setup probes: 8 lanes as the CPU allows", i,
                  r.lanes);
        }
    }
    /* the split of real setups by the fake CPU's vendor (AMD, Intel,
       other); not emulated (setups of millions of points) */
    for (i = 0; i < (t_emulated ? 0 : 3); ++i) {
        static const int vendors[3] = {PFFFT_X86_VENDOR_AMD, PFFFT_X86_VENDOR_INTEL, PFFFT_X86_VENDOR_OTHER};
        for (j = 0; j < (int)(sizeof real_sizes / sizeof real_sizes[0]); ++j) {
            const int N = real_sizes[j];
            PFFFT_Setup* g = pffft_internal_new_setup_split(N, PFFFT_REAL, PFFFT_BACKEND_NATIVE,
                                                            t_lib_split_max(PFFFT_REAL, vendors[i]));
            const int want = g ? pffft_internal_split_levels(g) : -1;
            r = setup_reads(have_wide, &cpus[i], N, PFFFT_REAL, PFFFT_BACKEND_NATIVE);
            check(r.levels == want, "setup probes: split by the fake CPU's vendor", N, 10 * i + r.levels);
            by_vendor += i == 0
                         && t_lib_split_max(PFFFT_REAL, PFFFT_X86_VENDOR_AMD)
                                != t_lib_split_max(PFFFT_REAL, PFFFT_X86_VENDOR_INTEL);
            pffft_destroy_setup(g);
        }
    }
    /* where the build prefetches, some setups of the matrix do */
    check(!t_prefetch || prefetching > 0, "setup probes: prefetching setups", prefetching, 0);
    printf("setup probes: %d setups on the fake CPUs (%d prefetching); split by vendor checked at %d sizes\n", setups,
           prefetching, by_vendor);
}

/* Fake CPUs that were not measured, through pffft_new_setup()'s own path:
   the newer ones take 8 lanes for complex transforms of every supported size
   to 131072 points (AMD: 1048576), without fused multiply-adds but 384, and 4
   for the larger ones, the others 4 for all. So does one that hides its FMA,
   where the library's 8-lane code needs it. Real transforms take 4, but in a build with PFFFT_WIDE_INFERRED those
   of the class 'inferred' at the sizes of its table that fit the level-2
   cache, here 256 KiB. AUTO requests as in test_haswell_x_setups(). The
   research builds that ignore the classes have nothing to check. */
static void
test_newer_cpu_setups(int have_wide) {
    static const struct {
        const char* name;
        int amd;
        unsigned eax1;
        int hybrid, wide; /* wide: 0 never, 1 complex, 2 also of the class 'inferred' */
        int no_fma;
    } cpus[] = {
        {"Haswell", 0, 0x000306C3u, 0, 2, 0},
        {"Skylake", 0, 0x000506E3u, 0, 2, 0},
        {"Coffee Lake", 0, 0x000906EAu, 0, 2, 0},
        {"Ice Lake server", 0, 0x000606A6u, 0, 1, 0},
        {"Sapphire Rapids", 0, 0x000806F8u, 0, 1, 0},
        {"Emerald Rapids", 0, 0x000C06F2u, 0, 1, 0},
        {"Granite Rapids", 0, 0x000A06D1u, 0, 1, 0},
        {"Raptor Lake", 0, 0x000B0671u, 1, 1, 0},
        {"Arrow Lake", 0, 0x000C0662u, 1, 1, 0},
        {"Zen 2", 1, 0x00870F10u, 0, 2, 0},
        {"Zen 5", 1, 0x00B40F40u, 0, 2, 0},
        {"Zen 6", 1, 0x00B50F00u, 0, 1, 0},
        {"MI300A", 1, 0x00A90F00u, 0, 1, 0},
        {"Haswell without FMA", 0, 0x000306C3u, 0, 2, 1},
        {"Zen 5 without FMA", 1, 0x00B40F40u, 0, 2, 1},
        {"Broadwell server", 0, 0x000406F1u, 0, 0, 0},
        {"Skylake server", 0, 0x00050654u, 0, 0, 0},
        {"Alder Lake-N", 0, 0x000B06E0u, 0, 0, 0},
        {"Sierra Forest", 0, 0x000A06F3u, 0, 0, 0},
        {"Zen", 1, 0x00800F11u, 0, 0, 0},
    };

    /* complex sizes: 1 on all of them, 2 on AMD's, 3 not without FMA */
    static const int sizes[][2] = {
        {64, 1},    {128, 1},    {384, 3},    {576, 1},    {1024, 1},    {6144, 1},
        {48000, 1}, {131072, 1}, {138240, 2}, {163840, 2}, {1048576, 2}, {1105920, 0},
    };
    const unsigned avx2 = PFFFT_X86_EBX7_AVX2 | PFFFT_X86_EBX7_BMI1 | PFFFT_X86_EBX7_BMI2;
    const int opt_in = (t_policy & PFFFT_WIDE_POLICY_INFERRED) != 0;
    int c, k, eight = 0, four = 0, real8 = 0, deep = 0;
    if (!pffft_internal_x86_probe() || !have_wide || t_emulated || !t_by_class()) {
        printf("setups of newer CPUs: not checked here\n");
        return;
    }
    for (c = 0; c < (int)(sizeof cpus / sizeof cpus[0]); ++c) {
        const int wide = cpus[c].no_fma && t_fused ? 0 : cpus[c].wide;
        fake_cpu f = fake(cpus[c].amd ? amd_vendor : intel_vendor, cpus[c].eax1,
                          cpus[c].no_fma ? ECX_ALL & ~PFFFT_X86_ECX1_FMA : ECX_ALL, avx2, 0x7, 0xF);
        f.edx7 = cpus[c].hybrid ? PFFFT_X86_EDX7_HYBRID : 0;
        /* 32 KiB of level 1 and 256 KiB of level 2, in Intel's leaf or
           AMD's, which its feature flag announces */
        cache_entry(f.leaf4[0], 1, 1, 8, 1, 64, 64);
        cache_entry(f.leaf4[1], 3, 2, 8, 1, 64, 512);
        f.n_leaf4 = 2;
        if (cpus[c].amd) {
            memcpy(f.leaf1d, f.leaf4, sizeof f.leaf1d);
            f.n_leaf1d = 2;
            f.n_leaf4 = 0;
            f.max_ext = 0x8000001Du;
            f.ecx81 |= PFFFT_X86_ECX81_TOPOEXT;
        }
        for (k = 0; k < (int)(sizeof sizes / sizeof sizes[0]); ++k) {
            const int N = sizes[k][0], which = sizes[k][1];
            const int in = wide && (which == 1 || (which == 2 && cpus[c].amd) || (which == 3 && t_fused));
            const int in_real = wide == 2 && opt_in && 16 * 2 * N <= 256 * 1024
                                && in_table(pffft_wide_inferred_real_sizes, PFFFT_WIDE_INFERRED_REAL_COUNT, 2 * N);
            setup_probe r = setup_reads(have_wide, &f, N, PFFFT_COMPLEX, PFFFT_BACKEND_AUTO);
            check(r.made && r.lanes == (in ? 8 : 4), cpus[c].name, N, r.lanes);
            if (r.lanes == 8) {
                /* with the schedule of the 8-lane backend at that size */
                PFFFT_Setup* w = pffft_internal_new_setup(N, PFFFT_COMPLEX, PFFFT_BACKEND_W8);
                check(w && r.df == pffft_internal_depth_first_levels(w), cpus[c].name, N, 100 + r.df);
                deep += r.df > 0;
                pffft_destroy_setup(w);
            }
            eight += r.lanes == 8;
            four += r.lanes == 4;
            r = setup_reads(have_wide, &f, 2 * N, PFFFT_REAL, PFFFT_BACKEND_AUTO);
            check(r.made && r.lanes == (in_real ? 8 : 4), cpus[c].name, 2 * N, -r.lanes);
        }
        /* two real sizes by name, whatever the table says: 2048 points fit
           that cache, 32768 do not */
        k = setup_reads(have_wide, &f, 2048, PFFFT_REAL, PFFFT_BACKEND_AUTO).lanes;
        check(k == (wide == 2 && opt_in ? 8 : 4), cpus[c].name, 2048, -k);
        real8 += k == 8;
        k = setup_reads(have_wide, &f, 32768, PFFFT_REAL, PFFFT_BACKEND_AUTO).lanes;
        check(k == 4, cpus[c].name, 32768, -k);
        check(!f.bad, cpus[c].name, 0, 0);
    }
    check(!pffft_internal_pass_config(PFFFT_PASS_CONFIG_DEPTH_FIRST) || deep > 0, "newer CPUs: depth first", deep, 0);
    printf("setups of newer CPUs: %d complex ones with 8 lanes (%d depth first), %d with 4; real 2048 with 8 on %d\n",
           eight, deep, four, real8);
}

/* A fake Haswell-X (Xeon E5 v3, 06_3F, 32 KiB L1d) through
   pffft_new_setup()'s own path: 8 lanes by default exactly at the sizes of
   its table, and at the other sizes the 4-lane setup the v3 and prefetch
   rules make, as on other Intel CPUs. AUTO requests only where this CPU
   runs the 8-lane backend (their setup code runs AVX2 there); the research
   builds that do not look at the class check only the native side. */
static void
test_haswell_x_setups(int have_wide) {
    const unsigned avx2 = PFFFT_X86_EBX7_AVX2 | PFFFT_X86_EBX7_BMI1 | PFFFT_X86_EBX7_BMI2;
    fake_cpu f = fake(intel_vendor, 0x000306F2u, ECX_ALL, avx2, 0x7, 0xF);
    const int by_default = have_wide && !t_emulated && t_by_class();
    int k, N, made, v3, pf, eight = 0, four = 0;
    setup_probe r;
    if (!pffft_internal_x86_probe()) {
        printf("Haswell-X setups: this build reads no x86 CPU: skipped\n");
        return;
    }
    cache_entry(f.leaf4[0], 1, 1, 8, 1, 64, 64);
    cache_entry(f.leaf4[1], 2, 1, 8, 1, 64, 64);
    cache_entry(f.leaf4[2], 3, 2, 8, 1, 64, 512);
    f.n_leaf4 = 3;
    for (k = 0; k < 2; ++k) {
        const pffft_transform_t t = k ? PFFFT_COMPLEX : PFFFT_REAL;
        int count;
        const int* table = measured_table(PFFFT_X86_WIDE_HASWELL_X, k ? 0 : 1, &count);
        /* every supported size up to 64 KiB per array, the table's first
           and last entries, and the supported sizes just below and above
           the first (the table may start above 64 KiB per array); emulated,
           only the sizes up to 64 KiB per array */
        int below = 0, above = 0;
        for (N = 64; count > 0 && N < table[0]; N += 64) {
            below = wide_eligible(N, t) ? N : below;
        }
        for (N = count > 0 ? table[0] + 64 : 0; count > 0 && !above && N <= PFFFT_MAX_N; N += 64) {
            above = wide_eligible(N, t) ? N : 0;
        }
        for (N = 64; N <= (k ? 8192 : 16384) || (count > 0 && N <= table[count - 1]); N += 64) {
            if (!wide_eligible(N, t)
                || (N > (k ? 8192 : 16384)
                    && (t_emulated || (N != table[0] && N != table[count - 1] && N != below && N != above)))) {
                continue;
            }
            r = setup_reads(have_wide, &f, N, t, PFFFT_BACKEND_NATIVE);
            native_decisions(&f, N, t, PFFFT_BACKEND_NATIVE, r.kernel, &made, &v3, &pf);
            check(r.made && r.lanes == 4 && r.v3 == v3 && r.pf == (pf && r.df <= 0),
                  "Haswell-X: the 4-lane setup the rules make", N, k);
            /* the copy, worked out apart from the rule */
            check(v3
                      == (t_v3_enabled && (!t_v3_fused || r.kernel)
                          && t_haswell_x_v3((k ? 8ull : 4ull) * (unsigned long long)N, t_prefetch)),
                  "Haswell-X: the 4-lane FMA transforms only where the library keeps them", N, k);
            if (by_default) {
                const int in = in_table(table, count, N);
                r = setup_reads(have_wide, &f, N, t, PFFFT_BACKEND_AUTO);
                check(r.made && r.lanes == (in ? 8 : 4), "Haswell-X: 8 lanes by default at its table's sizes", N, k);
                if (!in) {
                    check(r.v3 == v3 && r.pf == (pf && r.df <= 0), "Haswell-X: default 4-lane setup", N, k);
                }
                eight += r.lanes == 8;
                four += r.lanes == 4;
            }
        }
    }
    check(!by_default || (eight > 0 && four > 0), "Haswell-X: both kinds of default setups", eight, four);
    /* the cut itself, whatever the generated arrays say: 4 lanes below
       complex 16384 points (a transform run alone pays the CPU's AVX clock
       transition there) and for every real size */
    if (by_default) {
        r = setup_reads(have_wide, &f, 16384, PFFFT_COMPLEX, PFFFT_BACKEND_AUTO);
        check(r.made && r.lanes == 4, "Haswell-X: complex 16384 by default on 4 lanes", r.lanes, 0);
        r = setup_reads(have_wide, &f, 17280, PFFFT_COMPLEX, PFFFT_BACKEND_AUTO);
        check(r.made && r.lanes == 8, "Haswell-X: complex 17280 by default on 8 lanes", r.lanes, 0);
        r = setup_reads(have_wide, &f, 4096, PFFFT_REAL, PFFFT_BACKEND_AUTO);
        check(r.made && r.lanes == 4, "Haswell-X: real 4096 by default on 4 lanes", r.lanes, 0);
    }
    /* end to end: real 1024 (4096 bytes per array) by default, and forced
       to the copy (NULL where the build has none to run) */
    r = setup_reads(have_wide, &f, 1024, PFFFT_REAL, PFFFT_BACKEND_NATIVE);
    check(r.made && r.lanes == 4 && r.v3 == (t_v3_enabled && !t_v3_fused && t_haswell_x_v3(4096, t_prefetch)),
          "Haswell-X: real 1024 by default", r.v3, r.lanes);
    r = setup_reads(have_wide, &f, 1024, PFFFT_REAL, PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_V3);
    check(t_v3_enabled ? (r.made && r.lanes == 4 && r.v3) : !r.made, "Haswell-X: real 1024 forced to FMA", r.made,
          r.v3);
    check(!f.bad, "Haswell-X: only valid leaves", 0, 0);
    printf("Haswell-X setups: %d with 8 lanes, %d with 4 lanes by default\n", eight, four);
}

/* ---------------- depth-first thresholds ---------------- */

/* the threshold of pffft_df_min_bytes_native() for the vendor that a probe
   of the fake CPU reports, whether or not the CPU can run the 8-lane
   backend */
static unsigned long long
df_min_of(fake_cpu* f) {
    pffft_x86_cpu_id id;
    (void)probe(f, 1, &id);
    check(!f->bad, "depth-first threshold: probe order", (int)f->max_leaf, 0);
    return pffft_df_min_bytes_native(id.vendor);
}

#if (defined(__x86_64__) || defined(_M_X64)) && !defined(_M_ARM64EC)
/* the schedule of the complex setup of N with these PFFFT_BACKEND_* flags:
   1 depth first, 0 not, -1 an 8-lane setup */
static int
df_of(int N, int backend) {
    PFFFT_Setup* s = pffft_internal_new_setup(N, PFFFT_COMPLEX, backend);
    int df;
    if (!s) {
        check(0, "depth-first threshold: setup", N, backend);
        return 0;
    }
    df = pffft_setup_simd_size(s) == 8 ? -1 : pffft_internal_depth_first_levels(s) > 0;
    pffft_destroy_setup(s);
    return df;
}

/* from N = 16 base 2^k on, upwards or downwards in powers of two, the
   first size of 16 base to 2^21 points whose 4-lane plan allows the
   depth-first schedule; 0 if none */
static int
df_plan_from(int N, int base, int up) {
    for (; N >= 16 * base && N <= (1 << 21); N = up ? 2 * N : N / 2) {
        if (df_of(N, PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_DEPTH_FIRST) == 1) {
            return N;
        }
    }
    return 0;
}

/* the default schedule of N on either side of the threshold: with the
   4-lane backend forced, and as pffft_new_setup() picks it where that is
   the 4-lane backend (after the CPU probe of the 8-lane selection) */
static void
check_df_side(int N, int from_thr, unsigned long long thr) {
    const int d = df_of(N, PFFFT_BACKEND_AUTO);
    check(df_of(N, PFFFT_BACKEND_NATIVE) == from_thr, "depth-first threshold: 4-lane schedule", N, (int)(thr >> 10));
    check(d < 0 || d == from_thr, "depth-first threshold: pffft_new_setup() schedule", N, (int)(thr >> 10));
}

/* on this CPU: at the sizes 2^k and 3 2^k on either side of its vendor's
   threshold whose plans allow the depth-first schedule (on Zen 3 desktop
   pffft_new_setup() picks 4 lanes for 3 2^19 points, 12 MiB, between the
   AMD threshold and that of other vendors) */
static void
test_df_threshold_here(void) {
    pffft_x86_cpu_ops ops;
    pffft_x86_cpu_id id;
    unsigned long long thr;
    int base;
    ops.cpuid = real_cpuid;
    ops.xgetbv = real_xgetbv;
    ops.ctx = NULL;
    (void)pffft_x86_probe_wide(&ops, 0, &id);
    thr = t_lib_df_min(id.vendor);
    printf("4-lane depth-first threshold %llu KiB (vendor %d), checked at N =", thr >> 10, id.vendor);
    for (base = 1; base <= 3; base += 2) {
        int N = 16 * base, below, above = 0;
        while (2 * N <= (1 << 21) && 8ull * (unsigned long long)N < thr) {
            N *= 2;
        }
        if (8ull * (unsigned long long)N >= thr) {
            above = df_plan_from(N, base, 1);
            below = df_plan_from(N / 2, base, 0);
        } else {
            below = df_plan_from(N, base, 0);
        }
        if (below) {
            check_df_side(below, 0, thr);
        }
        if (above) {
            check_df_side(above, 1, thr);
        }
        printf(" %d, %d", below, above);
    }
    printf("\n");
}
#endif

/* The 4-lane depth-first threshold by vendor, through the fake probe; then
   on this CPU, where the 8-lane backend runs (so that the build has the
   CPU probe). */
static void
test_df_thresholds(int have_wide) {
    const unsigned avx2 = PFFFT_X86_EBX7_AVX2 | PFFFT_X86_EBX7_BMI1 | PFFFT_X86_EBX7_BMI2;
    fake_cpu f;
    f = fake(intel_vendor, 0x000306C3u, ECX_ALL, avx2, 0x7, 0xd); /* Haswell */
    check(df_min_of(&f) == t_df_min_intel, "depth-first threshold: Intel", 6, 0x3C);
    f = fake(intel_vendor, 0x000206A7u, ECX_ALL & ~PFFFT_X86_ECX1_AVX, 0, 0x7, 0xd); /* no AVX */
    check(df_min_of(&f) == t_df_min_intel, "depth-first threshold: Intel without AVX", 6, 0x2A);
    f = fake(amd_vendor, 0x00A20F10u, ECX_ALL, avx2, 0x7, 0x10); /* Zen 3 */
    check(df_min_of(&f) == t_df_min_amd, "depth-first threshold: AMD", 0x19, 0x21);
    f = fake(amd_vendor, 0x00A20F10u, ECX_ALL, 0, 0x7, 0x10); /* no AVX2 */
    check(df_min_of(&f) == t_df_min_amd, "depth-first threshold: AMD without AVX2", 0x19, 0x21);
    f = fake(amd_vendor, 0x00A20F10u, ECX_ALL, avx2, 0x7, 0x10);
    f.vendor[0] = 0x6f677948u; /* "Hygo..." */
    check(df_min_of(&f) == t_df_min_other, "depth-first threshold: other vendor", 0x19, 0x21);
    f = fake(intel_vendor, 0x000206A7u, ECX_ALL, avx2, 0x7, 0x6); /* max leaf 6: vendor not decoded */
    check(df_min_of(&f) == t_df_min_other, "depth-first threshold: max leaf 6", 6, 0x2A);
#if (defined(__x86_64__) || defined(_M_X64)) && !defined(_M_ARM64EC)
    if (have_wide && !t_emulated) {
        test_df_threshold_here();
    }
#else
    (void)have_wide;
#endif
}

static void
test_size_table(int have_wide) {
    int t, i, N, vendor;
    unsigned long long l2;
    const int cpu_class = this_cpu_class(&l2, &vendor);
    printf("CPU class %s, L2 %llu KiB\n", t_class_names[cpu_class], l2 >> 10);
    for (t = 0; t < 2; ++t) {
        const pffft_transform_t type = t ? PFFFT_REAL : PFFFT_COMPLEX;
        /* the table this CPU uses (the Zen 3 one on other CPUs, for the checks below) */
        int count;
        const int* table =
            measured_table(PFFFT_X86_WIDE_IS_MEASURED(cpu_class) ? cpu_class : PFFFT_X86_WIDE_ZEN3, t, &count);
        int wide_count = 0, eligible = 0, checked = 0;
        for (i = 0; i < count; ++i) {
            check(wide_eligible(table[i], type), "size table: entry the backend cannot handle", table[i], t);
            if (i) {
                check(table[i] > table[i - 1], "size table: not increasing", table[i], t);
            }
        }
        for (N = 64; N <= (1 << 20); N += 64) {
            PFFFT_Setup* s;
            int lanes;
            if (!wide_eligible(N, type)) {
                continue;
            }
            /* large setups are slow under emulation: above 2^16 check the table
         entries and every 8th other size */
            if (N > (1 << 16) && !in_table(table, count, N) && eligible++ % 8) {
                continue;
            }
            if (N <= (1 << 16)) {
                ++eligible;
            }
            ++checked;
            s = pffft_new_setup(N, type);
            if (!s) {
                check(0, "size table: setup", N, t);
                continue;
            }
            lanes = pffft_setup_simd_size(s);
            pffft_destroy_setup(s);
            if (lanes == 8) {
                ++wide_count;
            }
            if (t_policy & PFFFT_WIDE_POLICY_ALL_SIZES) {
                check(lanes == (have_wide ? 8 : pffft_simd_size()), "size table: all sizes", N, lanes);
                continue;
            }
            /* exactly the rule of pffft_wide_select.h for this CPU */
            check(lanes
                      == (have_wide && pffft_wide_default(N, type, cpu_class, vendor, l2, t_fused) ? 8
                                                                                                   : pffft_simd_size()),
                  "size table: default lanes", N, lanes);
            if (!in_table(table, count, N)
                && (t || PFFFT_X86_WIDE_IS_MEASURED(cpu_class) || cpu_class == PFFFT_X86_WIDE_OFF)) {
                check(lanes == pffft_simd_size(), "size table: 8 lanes at a size not in the table", N, lanes);
            }
        }
        /* above 2^20, through the table's largest entry and one step
           beyond it: the lookup alone, without setups */
        {
            const int cls = PFFFT_X86_WIDE_IS_MEASURED(cpu_class) ? cpu_class : PFFFT_X86_WIDE_ZEN3;
            const int top = lookup_top(table, count, 1 << 20) + 64;
            int looked_up = 0, above = 0;
            for (i = 0; i < count; ++i) {
                above += table[i] > (1 << 20);
            }
            for (N = (1 << 20) + 64; N <= top; N += 64) {
                if (!wide_eligible(N, type)) {
                    continue;
                }
                check(pffft_wide_default(N, type, cls, vendor, 0, t_fused) == in_table(table, count, N),
                      "size table: lookup", N, t);
                looked_up += pffft_wide_default(N, type, cls, vendor, 0, t_fused);
            }
            check(looked_up == above, "size table: entries above 2^20 found by the lookup", looked_up, above);
        }
        printf("%s: default uses 8 lanes at %d of %d checked sizes (table: %d)\n", t ? "REAL" : "COMPLEX", wide_count,
               checked, count);
    }
}

/* ---------------- split limits ---------------- */

/* the split limit of pffft_split_max_bytes() for the vendor that a probe
   of the fake CPU reports */
static unsigned long long
split_max_of(fake_cpu* f, pffft_transform_t t) {
    pffft_x86_cpu_id id;
    (void)probe(f, 1, &id);
    check(!f->bad, "split limit: probe order", (int)f->max_leaf, 0);
    return pffft_split_max_bytes(t, id.vendor);
}

#if (defined(__x86_64__) || defined(_M_X64)) && !defined(_M_ARM64EC)
/* whether the split may take the 4-lane plan of N: more than two passes
   and, complex, not depth first at any size */
static int
split_plan(int N, pffft_transform_t t) {
    PFFFT_Setup* s = pffft_internal_new_setup(N, t, PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_DEPTH_FIRST);
    int count = 0, ok;
    if (!s) {
        return 0;
    }
    (void)pffft_internal_plan(s, &count);
    ok = count > 2 && !pffft_internal_depth_first_levels(s);
    pffft_destroy_setup(s);
    return ok;
}

/* the next valid size from N up (up) or down whose 4-lane plan the split
   may take and, with not_wide, that the 8-lane backend does not support;
   0 if none in (0, 2^24]: the search stops at the smallest size */
static int
split_size_from(int N, pffft_transform_t t, int up, int not_wide) {
    for (;;) {
        N = pffft_nearest_transform_size(N, t, up);
        if (N <= 0 || N > (1 << 24)) {
            return 0;
        }
        if (split_plan(N, t) && (!not_wide || !pffft_wide_supports(N, t))) {
            return N;
        }
        if (!up && N <= pffft_min_fft_size(t)) {
            return 0;
        }
        N += up ? 1 : -1;
    }
}

/* the setup of N with these PFFFT_BACKEND_* flags must be split exactly
   where its own plan allows it (more than two passes; complex: 4 lanes
   and not depth first at any size) and its array is above the limit
   ('above') */
static void
check_split_of(int N, pffft_transform_t t, int backend, int above, unsigned long long limit) {
    PFFFT_Setup* s = pffft_internal_new_setup(N, t, backend);
    int count = 0, expected;
    if (!s) {
        check(0, "split limit: setup", N, backend);
        return;
    }
    (void)pffft_internal_plan(s, &count);
    expected = above && count > 2 && (t == PFFFT_REAL || (pffft_setup_simd_size(s) == 4 && split_plan(N, t)));
    check((pffft_internal_split_levels(s) > 0) == expected,
          backend == PFFFT_BACKEND_AUTO ? "split limit: pffft_new_setup() setup" : "split limit: 4-lane setup", N,
          (int)(limit >> 10));
    pffft_destroy_setup(s);
}

/* the default split on either side of the limit: with the 4-lane backend
   forced, and as pffft_new_setup() picks it, on its own lanes */
static void
check_split_side(int N, pffft_transform_t t, int above, unsigned long long limit) {
    check_split_of(N, t, PFFFT_BACKEND_NATIVE, above, limit);
    check_split_of(N, t, PFFFT_BACKEND_AUTO, above, limit);
}

/* on this CPU, where the build splits: the largest size with an array not
   larger than its vendor's limit (12 MiB real: equal) is not split, the
   smallest above it is, and so is a real one above it that the 8-lane
   backend does not support (whose setup probes the vendor itself) */
static void
test_split_limit_here(void) {
    pffft_x86_cpu_ops ops;
    pffft_x86_cpu_id id;
    int k;
    ops.cpuid = real_cpuid;
    ops.xgetbv = real_xgetbv;
    ops.ctx = NULL;
    (void)pffft_x86_probe_wide(&ops, 0, &id);
    printf("split limits (vendor %d):", id.vendor);
    for (k = 0; k < 2; ++k) {
        const pffft_transform_t t = k ? PFFFT_COMPLEX : PFFFT_REAL;
        const unsigned long long limit = t_lib_split_max(t, id.vendor);
        const unsigned long long per = k ? 8 : 4; /* bytes per point */
        int below, above, other;
        if (!t_split || limit > per << 24) {
            printf(" %s none up to 2^24 points;", k ? "complex" : "real");
            continue;
        }
        below = limit / per ? split_size_from((int)(limit / per), t, 0, 0) : 0;
        above = split_size_from((int)(limit / per) + 1, t, 1, 0);
        other = k ? 0 : split_size_from((int)(limit / per) + 1, t, 1, 1);
        if (below) {
            check_split_side(below, t, 0, limit);
        }
        if (above) {
            check_split_side(above, t, 1, limit);
        }
        if (other) {
            check_split_side(other, t, 1, limit);
        }
        printf(" %s %llu KiB, at N = %d, %d, %d;", k ? "complex" : "real", limit >> 10, below, above, other);
    }
    printf("\n");
}
#endif

/* The split limits by vendor, through the fake probe, real and complex;
   then on this CPU, where the 8-lane backend runs (so that the build has
   the CPU probe). */
static void
test_split_limits(int have_wide) {
    const unsigned avx2 = PFFFT_X86_EBX7_AVX2 | PFFFT_X86_EBX7_BMI1 | PFFFT_X86_EBX7_BMI2;
    fake_cpu f;
    int k;
    /* the library reports its split limits by these kinds */
    check(PFFFT_PASS_LIMIT_SPLIT_MAX_BYTES_COMPLEX - PFFFT_PASS_LIMIT_SPLIT_MAX_BYTES_REAL == PFFFT_SPLIT_CPU_KINDS
              && PFFFT_PASS_LIMIT_REAL_RADIX6_MAX_BYTES - PFFFT_PASS_LIMIT_SPLIT_MAX_BYTES_COMPLEX
                     == PFFFT_SPLIT_CPU_KINDS,
          "split limit: the library's kinds", PFFFT_SPLIT_CPU_KINDS, 0);
    for (k = 0; k < 2; ++k) {
        const pffft_transform_t t = k ? PFFFT_COMPLEX : PFFFT_REAL;
        const unsigned long long* want = k ? t_split_complex : t_split_real;
        f = fake(intel_vendor, 0x000306C3u, ECX_ALL, avx2, 0x7, 0xd); /* Haswell */
        check(split_max_of(&f, t) == want[PFFFT_SPLIT_CPU_INTEL], "split limit: Intel", 6, k);
        f = fake(intel_vendor, 0x000206A7u, ECX_ALL & ~PFFFT_X86_ECX1_AVX, 0, 0x7, 0xd); /* no AVX */
        check(split_max_of(&f, t) == want[PFFFT_SPLIT_CPU_INTEL], "split limit: Intel without AVX", 6, k);
        f = fake(amd_vendor, 0x00A20F10u, ECX_ALL, avx2, 0x7, 0x10); /* Zen 3 */
        check(split_max_of(&f, t) == want[PFFFT_SPLIT_CPU_AMD], "split limit: AMD", 0x19, k);
        f = fake(amd_vendor, 0x00A20F10u, ECX_ALL, avx2, 0x7, 0x10);
        f.vendor[0] = 0x6f677948u; /* "Hygo..." */
        check(split_max_of(&f, t) == want[PFFFT_SPLIT_CPU_OTHER], "split limit: other vendor", 0x19, k);
        f = fake(intel_vendor, 0x000206A7u, ECX_ALL, avx2, 0x7, 0x6); /* max leaf 6: vendor not decoded */
        check(split_max_of(&f, t) == want[PFFFT_SPLIT_CPU_OTHER], "split limit: max leaf 6", 6, k);
    }
    /* the size rule: equality stays unsplit; PFFFT_SPLIT_ON and _OFF stay */
    check(pffft_split_by_size(1024, PFFFT_REAL, PFFFT_SPLIT_AUTO, 4096) == PFFFT_SPLIT_OFF, "split limit: equal", 1024,
          0);
    check(pffft_split_by_size(1024, PFFFT_REAL, PFFFT_SPLIT_AUTO, 4095) == PFFFT_SPLIT_AUTO, "split limit: above", 1024,
          0);
    check(pffft_split_by_size(1024, PFFFT_COMPLEX, PFFFT_SPLIT_AUTO, 8191) == PFFFT_SPLIT_AUTO,
          "split limit: complex above", 1024, 0);
    check(pffft_split_by_size(1024, PFFFT_REAL, PFFFT_SPLIT_ON, ~0ull) == PFFFT_SPLIT_ON, "split limit: forced", 1024,
          0);
    check(pffft_split_by_size(1024, PFFFT_REAL, PFFFT_SPLIT_OFF, 0) == PFFFT_SPLIT_OFF, "split limit: off", 1024, 0);
#if (defined(__x86_64__) || defined(_M_X64)) && !defined(_M_ARM64EC)
    if (have_wide && !t_emulated) {
        test_split_limit_here();
    }
#else
    (void)have_wide;
#endif
}

/* ---------------- alignment ---------------- */

#define GUARD       64 /* floats of guard region on each side */
#define GUARD_VALUE 12345.0f

typedef struct {
    float* base; /* 64-byte aligned allocation */
    float* p;    /* the buffer: base + GUARD + offset */
    int n, offset;
} guarded;

static guarded
guarded_new(int n, int offset) {
    guarded g;
    int i;
    g.n = n;
    g.offset = offset;
    g.base = (float*)pffft_aligned_malloc(sizeof(float) * (size_t)(n + 2 * GUARD + 8));
    if (!g.base) {
        printf("out of memory\n");
        exit(2);
    }
    for (i = 0; i < n + 2 * GUARD + 8; ++i) {
        g.base[i] = GUARD_VALUE;
    }
    g.p = g.base + GUARD + offset;
    return g;
}

static int
guarded_intact(const guarded* g) {
    int i;
    for (i = 0; i < GUARD + g->offset; ++i) {
        if (g->base[i] != GUARD_VALUE) {
            return 0;
        }
    }
    for (i = GUARD + g->offset + g->n; i < g->n + 2 * GUARD + 8; ++i) {
        if (g->base[i] != GUARD_VALUE) {
            return 0;
        }
    }
    return 1;
}

static void
fill(float* x, int n, unsigned seed) {
    int i;
    for (i = 0; i < n; ++i) {
        seed = seed * 1664525u + 1013904223u;
        x[i] = (float)((int)(seed >> 9) - (1 << 22)) / (float)(1 << 22);
    }
}

/* the eight transform modes (ops 0..7), then the spectral operations */
#define NUM_TRANSFORM_OPS 8

enum {
    OP_REORDER_FWD = NUM_TRANSFORM_OPS,
    OP_REORDER_BWD,
    OP_ZCONV,
    OP_ZCONV_SCALE,
    OP_ZCONV_ACC,
    OP_ZP,
    OP_ZCONV_ZP,
    NUM_OPS,
};

#define OP_IS_BACKWARD(op) ((op) & 1)
#define OP_IS_ORDERED(op)  ((op) & 2)
#define OP_IS_INPLACE(op)  ((op) & 4)

static const char* op_names[NUM_OPS] = {
    "forward",
    "backward",
    "ordered forward",
    "ordered backward",
    "in-place forward",
    "in-place backward",
    "in-place ordered forward",
    "in-place ordered backward",
    "zreorder forward",
    "zreorder backward",
    "zconvolve",
    "zconvolve_scale",
    "zconvolve_accumulate",
    "zconvert_zp",
    "zconvolve_zp",
};

/* operands: a (input), b (second spectral operand), o (output) */
enum { ALIAS_NONE, ALIAS_OA, ALIAS_OB, ALIAS_AB, ALIAS_ALL, NUM_ALIAS };

static const char* alias_names[NUM_ALIAS] = {"", " out=a", " out=b", " a=b", " out=a=b"};

static int
op_operands(int op) { /* 1: a only, 2: a and b */
    return op == OP_ZCONV || op == OP_ZCONV_SCALE || op == OP_ZCONV_ACC || op == OP_ZCONV_ZP ? 2 : 1;
}

/* whether op supports the alias pattern; transforms take their in-place
   mode from the op, zreorder must not alias */
static int
alias_allowed(int op, int alias) {
    if (op < NUM_TRANSFORM_OPS) {
        return alias == (OP_IS_INPLACE(op) ? ALIAS_OA : ALIAS_NONE);
    }
    if (op == OP_REORDER_FWD || op == OP_REORDER_BWD) {
        return alias == ALIAS_NONE;
    }
    if (op_operands(op) == 1) {
        return alias == ALIAS_NONE || alias == ALIAS_OA;
    }
    return 1;
}

/* run op; returns 0 if the op does not apply to this transform type */
static int
run_op(PFFFT_Setup* s, int op, int real, const float* a, const float* b, float* o, float* work) {
    if (op < NUM_TRANSFORM_OPS) {
        const pffft_direction_t dir = OP_IS_BACKWARD(op) ? PFFFT_BACKWARD : PFFFT_FORWARD;
        if (OP_IS_ORDERED(op)) {
            pffft_transform_ordered(s, a, o, work, dir);
        } else {
            pffft_transform(s, a, o, work, dir);
        }
        return 1;
    }
    switch (op) {
        case OP_REORDER_FWD: pffft_zreorder(s, a, o, PFFFT_FORWARD); return 1;
        case OP_REORDER_BWD: pffft_zreorder(s, a, o, PFFFT_BACKWARD); return 1;
        case OP_ZCONV: pffft_zconvolve(s, a, b, o); return 1;
        case OP_ZCONV_SCALE: pffft_zconvolve_scale(s, a, b, o, 0.25f); return 1;
        case OP_ZCONV_ACC: pffft_zconvolve_accumulate(s, a, b, o, 0.25f); return 1;
        case OP_ZP: return real ? (pffft_zconvert_zp(s, a, o, 2.0f) == 0) : 0;
        case OP_ZCONV_ZP: return real ? (pffft_zconvolve_zp(s, a, b, o) == 0) : 0;
        default: return 0;
    }
}

static int alignment_cases;

/* Every op with every alias pattern it allows, each distinct buffer at a
   16- or 64-byte aligned address (offset 4 or 0 floats) and work = NULL
   or not, compared bitwise with the same op on separate 64-byte aligned
   buffers holding the same values. */
static void test_alignment_size_levels(int N, pffft_transform_t t, int backend, int levels);

static void
test_alignment_size(int N, pffft_transform_t t, int backend) {
    test_alignment_size_levels(N, t, backend, 0);
}

/* the same with a split setup of 'levels' levels (1 or 2: split limit 0),
   where levels is not 0 */
static void
test_alignment_size_levels(int N, pffft_transform_t t, int backend, int levels) {
    const int real = t == PFFFT_REAL, nf = real ? N : 2 * N;
    const size_t nbytes = sizeof(float) * (size_t)nf;
    PFFFT_Setup* s = levels == 2 ? pffft_internal_new_setup_split(N, t, backend, 0)
                                 : pffft_internal_new_setup(N, t, backend | (levels ? PFFFT_BACKEND_SPLIT : 0));
    float *x = (float*)pffft_aligned_malloc(nbytes), *y = (float*)pffft_aligned_malloc(nbytes);
    float* z = (float*)pffft_aligned_malloc(nbytes);
    float *ra = (float*)pffft_aligned_malloc(nbytes), *rb = (float*)pffft_aligned_malloc(nbytes);
    float *ref = (float*)pffft_aligned_malloc(nbytes), *work = (float*)pffft_aligned_malloc(nbytes);
    int op, alias, offs;
    if (!s || !x || !y || !z || !ra || !rb || !ref || !work) {
        check(0, "alignment: setup/allocation", N, (int)t);
        goto done;
    }
    if (backend & PFFFT_BACKEND_SPLIT) {
        check(pffft_internal_split_levels(s) == t_split, "alignment: split setup", N, (int)t);
    }
    if (levels) {
        check(pffft_internal_split_levels(s) == levels * t_split, "alignment: split levels", N, levels);
    }
    /* the arithmetic an explicit request asks for, whatever the schedule */
    if (backend & (PFFFT_BACKEND_V3 | PFFFT_BACKEND_NO_V3)) {
        check(pffft_internal_v3_passes(s) == ((backend & PFFFT_BACKEND_V3) != 0), "alignment: the requested arithmetic",
              N, levels);
    }
    /* and the last-pass kernels it asks for (PFFFT_BACKEND_RI asks for the
       4-lane FMA transforms too) */
    if (backend & (PFFFT_BACKEND_RI | PFFFT_BACKEND_NO_RI)) {
        check(pffft_internal_v3_ri(s) == ((backend & PFFFT_BACKEND_RI) != 0), "alignment: the requested kernels", N,
              levels);
        check(!(backend & PFFFT_BACKEND_RI) || pffft_internal_v3_passes(s), "alignment: kernels without the copy", N,
              levels);
    }
    fill(x, nf, 1u + (unsigned)N);
    fill(y, nf, 7u + (unsigned)N);
    fill(z, nf, 13u + (unsigned)N);

    for (op = 0; op < NUM_OPS; ++op) {
        const int two = op_operands(op) == 2, transform = op < NUM_TRANSFORM_OPS;
        for (alias = 0; alias < NUM_ALIAS; ++alias) {
            /* the values the operands start with: aliased ones share them */
            const int o_is_a = alias == ALIAS_OA || alias == ALIAS_ALL, o_is_b = alias == ALIAS_OB;
            const int b_is_a = alias == ALIAS_AB || alias == ALIAS_ALL;
            const float *va = x, *vb = b_is_a ? x : y, *vo = o_is_b ? y : z;
            if (o_is_a) {
                vo = x;
            }
            if (!alias_allowed(op, alias) || (!two && (alias == ALIAS_OB || alias == ALIAS_AB || alias == ALIAS_ALL))) {
                continue;
            }
            memcpy(ra, va, nbytes);
            memcpy(rb, vb, nbytes);
            memcpy(ref, vo, nbytes);
            if (!run_op(s, op, real, ra, rb, ref, work)) {
                break; /* does not apply to this type */
            }

            /* offset bits: a, b, o, work; only for distinct buffers that exist */
            for (offs = 0; offs < 16; ++offs) {
                const int oa = (offs & 1) ? 4 : 0, ob = (offs & 2) ? 4 : 0, oo = (offs & 4) ? 4 : 0,
                          ow = (offs & 8) ? 4 : 0;
                guarded ga, gb, go, gw;
                int use_null_work;
                if (ob && (!two || b_is_a)) {
                    continue;
                }
                if (oo && (o_is_a || o_is_b)) {
                    continue;
                }
                if (ow && !transform) {
                    continue;
                }
                ga = guarded_new(nf, oa);
                gb = guarded_new(nf, ob);
                go = guarded_new(nf, oo);
                gw = guarded_new(nf, ow);
                for (use_null_work = 0; use_null_work < 1 + transform; ++use_null_work) {
                    float *pa = ga.p, *pb = b_is_a ? ga.p : gb.p, *po = o_is_b ? gb.p : go.p;
                    int ok;
                    if (o_is_a) {
                        po = ga.p;
                    }
                    memcpy(ga.p, va, nbytes);
                    memcpy(gb.p, vb, nbytes);
                    memcpy(go.p, vo, nbytes);
                    run_op(s, op, real, pa, pb, po, use_null_work ? NULL : gw.p);
                    ++alignment_cases;
                    ok = memcmp(po, ref, nbytes) == 0;
                    /* operands that are not the output are left untouched */
                    if (pa != po) {
                        ok = ok && memcmp(pa, va, nbytes) == 0;
                    }
                    if (two && pb != po && pb != pa) {
                        ok = ok && memcmp(pb, vb, nbytes) == 0;
                    }
                    if (!ok || !guarded_intact(&ga) || !guarded_intact(&gb) || !guarded_intact(&go)
                        || !guarded_intact(&gw)) {
                        ++failures;
                        printf("FAIL: alignment: %s %s%s N=%d offsets a/b/out/work %d/%d/%d/%d%s%s\n",
                               real ? "REAL" : "COMPLEX", op_names[op], alias_names[alias], N, 4 * oa, 4 * ob, 4 * oo,
                               4 * ow, use_null_work ? " work=NULL" : "", ok ? " (guard region overwritten)" : "");
                    }
                }
                pffft_aligned_free(ga.base);
                pffft_aligned_free(gb.base);
                pffft_aligned_free(go.base);
                pffft_aligned_free(gw.base);
            }
        }
    }
done:
    if (s) {
        pffft_destroy_setup(s);
    }
    pffft_aligned_free(x);
    pffft_aligned_free(y);
    pffft_aligned_free(z);
    pffft_aligned_free(ra);
    pffft_aligned_free(rb);
    pffft_aligned_free(ref);
    pffft_aligned_free(work);
}

static void
test_alignment(void) {
    static const int complex_sizes[] = {64, 192, 320, 1024, 1536, 4096};
    static const int real_sizes[] = {128, 384, 640, 2048, 3072, 3840, 8192};
    size_t i;
    for (i = 0; i < sizeof complex_sizes / sizeof complex_sizes[0]; ++i) {
        test_alignment_size(complex_sizes[i], PFFFT_COMPLEX, PFFFT_BACKEND_W8);
    }
    for (i = 0; i < sizeof real_sizes / sizeof real_sizes[0]; ++i) {
        test_alignment_size(real_sizes[i], PFFFT_REAL, PFFFT_BACKEND_W8);
    }
    /* split real setups (PFFFT_SPLIT): the plans have more than two
       passes from 384 points on, and their blocks' plans, without the
       first factor, have an even number of passes (384: 4, 4, 3; 640;
       8192) or an odd one (2048: 4, 4, 4, 4; 3072; 3840: 4, 3, 5, 8) */
    for (i = 1; i < sizeof real_sizes / sizeof real_sizes[0]; ++i) {
        test_alignment_size(real_sizes[i], PFFFT_REAL, PFFFT_BACKEND_W8 | PFFFT_BACKEND_SPLIT);
    }
    /* two levels (split limit 0): 2048 (4, 4, 4, 4) and 8192 (4, 4, 4, 4,
       4), whose second-level blocks have an even and an odd number of
       passes */
    test_alignment_size_levels(2048, PFFFT_REAL, PFFFT_BACKEND_W8, 2);
    test_alignment_size_levels(8192, PFFFT_REAL, PFFFT_BACKEND_W8, 2);
    printf("alignment: %d cases\n", alignment_cases);
}

static void
test_alignment_short(void) {
    /* the native setups to 256 points: those of the shortest lengths run
       functions of their own (PFFFT_SHORT), the others the general code */
    const int before = alignment_cases, backend = PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_V3
                                                  | PFFFT_BACKEND_BREADTH_FIRST | PFFFT_BACKEND_NO_PREFETCH
                                                  | PFFFT_BACKEND_NO_LINES;
    int n, cplx, own = 0;
    for (cplx = 0; cplx < 2; ++cplx) {
        const pffft_transform_t t = cplx ? PFFFT_COMPLEX : PFFFT_REAL;
        for (n = 1; n <= 256; ++n) {
            if (pffft_is_valid_size(n, t) && pffft_simd_size() == 4) {
                PFFFT_Setup* s = pffft_internal_new_setup(n, t, backend);
                own += s && pffft_internal_short(s);
                pffft_destroy_setup(s);
                test_alignment_size(n, t, backend);
            }
        }
    }
    printf("alignment, shortest 4-lane setups: %d cases, %d setups with functions of their own\n",
           alignment_cases - before, own);
    if (pffft_internal_has_short() && own == 0) {
        ++failures;
        printf("FAIL: no setup has functions of its own\n");
    }
}

/* split 4-lane setups (native lanes: SSE, NEON, four scalar lanes), one
   level (forced) and two (split limit 0): real 2048 (4, 4, 4, 8) and 3840
   (4, 4, 4, 3, 5), complex 576 (3, 3, 4, 4) and 1920 (5, 4, 4, 6): each
   first factor followed by more than two passes */
static void
test_alignment_native_split(void) {
    static const int split_sizes[][2] = {{2048, 0}, {3840, 0}, {576, 1}, {1920, 1}};
    const int before = alignment_cases;
    size_t i;
    /* both 4-lane arithmetics where the build and CPU have the FMA one
       (PFFFT_BACKEND_V3), unsplit (real 384, complex 96) too */
    static const int arith[2] = {PFFFT_BACKEND_NO_V3, PFFFT_BACKEND_V3};
    const int count = pffft_internal_v3_available() ? 2 : 1;
    int a;
    for (a = 0; a < count; ++a) {
        const int backend = PFFFT_BACKEND_NATIVE | arith[a];
        for (i = 0; i < sizeof split_sizes / sizeof split_sizes[0]; ++i) {
            const pffft_transform_t t = split_sizes[i][1] ? PFFFT_COMPLEX : PFFFT_REAL;
            test_alignment_size_levels(split_sizes[i][0], t, backend, 1);
            test_alignment_size_levels(split_sizes[i][0], t, backend, 2);
        }
        test_alignment_size(384, PFFFT_REAL, backend | PFFFT_BACKEND_NO_SPLIT);
        test_alignment_size(96, PFFFT_COMPLEX, backend | PFFFT_BACKEND_NO_SPLIT);
    }
    /* the [re | im] kernels of the 4-lane FMA transforms forced
       (PFFFT_BACKEND_RI), where the build and the CPU have those: the last
       pass of radix 4 (80), 6 (96) and 8 (160) unsplit, of radix 4 in split
       blocks of 1536 bytes (576, one level), and in depth-first leaves of
       radix 6 (384) and 8 (512), each above the threshold */
    if (count == 2) {
        /* N and schedule flags; the kernel runs where t_ri_runs() says */
        const int ri = PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_V3 | PFFFT_BACKEND_RI;
        const int ri_cases[][2] = {
            {80, PFFFT_BACKEND_NO_SPLIT},     {96, PFFFT_BACKEND_NO_SPLIT},
            {160, PFFFT_BACKEND_NO_SPLIT},    {576, PFFFT_BACKEND_SPLIT | PFFFT_BACKEND_BREADTH_FIRST},
            {384, PFFFT_BACKEND_DEPTH_FIRST}, {512, PFFFT_BACKEND_DEPTH_FIRST},
        };
        for (i = 0; i < sizeof ri_cases / sizeof ri_cases[0]; ++i) {
            const int n = ri_cases[i][0], flags = ri | ri_cases[i][1];
            PFFFT_Setup* s = pffft_internal_new_setup(n, PFFFT_COMPLEX, flags);
            const int runs = s && pffft_internal_v3_ri_kernels(s, PFFFT_FORWARD) > 0
                             && pffft_internal_v3_ri_kernels(s, PFFFT_BACKWARD) > 0;
            check(!s || runs == t_ri_runs(s, n, 1), "alignment: [re | im] kernels where expected", n, runs);
            pffft_destroy_setup(s);
            if (flags & PFFFT_BACKEND_SPLIT) {
                test_alignment_size_levels(n, PFFFT_COMPLEX, ri, 1);
            } else {
                test_alignment_size(n, PFFFT_COMPLEX, flags);
            }
        }
    }
    printf("alignment of native split setups: %d cases (%d arithmetics)\n", alignment_cases - before, count);
}

/* the same with native setups of every build, one lane included: 16-byte
   aligned buffers are enough there too (the public entries assert the API's
   16 bytes, not more) */
static void
test_alignment_native(void) {
    static const int sizes[][2] = {{128, 0}, {384, 0}, {1024, 0}, {64, 1}, {192, 1}, {1024, 1}};
    const int before = alignment_cases;
    size_t i;
    for (i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
        const pffft_transform_t t = sizes[i][1] ? PFFFT_COMPLEX : PFFFT_REAL;
        test_alignment_size(sizes[i][0], t, PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_BREADTH_FIRST);
    }
    printf("alignment of native setups: %d cases\n", alignment_cases - before);
}

/* ---------------- concurrency ---------------- */

#ifdef PFFFT_TEST_THREADS
#define NUM_THREADS   8
#define THREAD_ROUNDS 200

static float* thread_ref[2];

static void*
thread_main(void* arg) {
    const int N = 1024;
    float* x = (float*)pffft_aligned_malloc(sizeof(float) * 2 * N);
    float* out = (float*)pffft_aligned_malloc(sizeof(float) * 2 * N);
    int round, *bad = (int*)arg;
    if (!x || !out) {
        *bad = 1;
        pffft_aligned_free(out);
        pffft_aligned_free(x);
        return NULL;
    }
    fill(x, 2 * N, 99u);
    for (round = 0; round < THREAD_ROUNDS; ++round) {
        const int cplx = round & 1;
        PFFFT_Setup* s = pffft_new_setup(N, cplx ? PFFFT_COMPLEX : PFFFT_REAL);
        if (!s) {
            *bad = 1;
            break;
        }
        pffft_transform_ordered(s, x, out, NULL, PFFFT_FORWARD);
        if (memcmp(out, thread_ref[cplx], sizeof(float) * (size_t)(cplx ? 2 * N : N)) != 0) {
            *bad = 1;
        }
        pffft_destroy_setup(s);
    }
    pffft_aligned_free(x);
    pffft_aligned_free(out);
    return NULL;
}

static void
test_threads(void) {
    const int N = 1024;
    pthread_t threads[NUM_THREADS];
    int bad[NUM_THREADS], started = 0, i, cplx;
    float* x = (float*)pffft_aligned_malloc(sizeof(float) * 2 * N);
    if (!x) {
        check(0, "threads: allocation", 0, 0);
        return;
    }
    fill(x, 2 * N, 99u);
    for (cplx = 0; cplx < 2; ++cplx) {
        PFFFT_Setup* s = pffft_new_setup(N, cplx ? PFFFT_COMPLEX : PFFFT_REAL);
        thread_ref[cplx] = (float*)pffft_aligned_malloc(sizeof(float) * 2 * N);
        if (!s || !thread_ref[cplx]) {
            check(0, "threads: setup", cplx, 0);
            if (s) {
                pffft_destroy_setup(s);
            }
            goto cleanup;
        }
        pffft_transform_ordered(s, x, thread_ref[cplx], NULL, PFFFT_FORWARD);
        pffft_destroy_setup(s);
    }
    for (i = 0; i < NUM_THREADS; ++i) {
        bad[i] = 0;
        if (pthread_create(&threads[i], NULL, thread_main, &bad[i]) != 0) {
            check(0, "threads: pthread_create", i, 0);
            break;
        }
        ++started;
    }
    for (i = 0; i < started; ++i) {
        pthread_join(threads[i], NULL);
        check(bad[i] == 0, "threads: concurrent setup/transform results", i, bad[i]);
    }
cleanup:
    pffft_aligned_free(thread_ref[0]);
    pffft_aligned_free(thread_ref[1]);
    pffft_aligned_free(x);
}

#ifdef T_STACK_TEST
/* What the transforms and the reorder may take of a thread's stack
   when the caller gives the work buffer (pffft.h: threads usually have a
   small stack), without optimization too, where every inlined copy of a
   function keeps stack space of its own. Runs before other threads: glibc may
   give a new thread the stack of one that has ended, a larger one too. */
#define STACK_LIMIT_KIB 128

static void*
stack_main(void* arg) {
    /* floats per array: with the largest, a scratch buffer on the stack in
       place of the one that is given would not fit */
    static const int sizes[] = {128, 1920, 16384, 32768};
    /* the 8-lane transforms, also breadth first at every size, and the native
       and 4-lane FMA ones breadth first */
    static const int backends[] = {
        PFFFT_BACKEND_W8,
        PFFFT_BACKEND_W8 | PFFFT_BACKEND_BREADTH_FIRST,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_V3 | PFFFT_BACKEND_BREADTH_FIRST,
        PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_V3 | PFFFT_BACKEND_BREADTH_FIRST,
    };
    int* bad = (int*)arg;
    size_t i;
    int kind, mode;
    for (i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
        const size_t bytes = sizeof(float) * (size_t)sizes[i];
        for (kind = 0; kind < 2 * (t_v3_enabled ? 4 : 3); ++kind) {
            const int cplx = kind & 1;
            PFFFT_Setup* s = pffft_internal_new_setup(cplx ? sizes[i] / 2 : sizes[i], cplx ? PFFFT_COMPLEX : PFFFT_REAL,
                                                      backends[kind >> 1]);
            float* x = (float*)pffft_aligned_malloc(bytes);
            float* y = (float*)pffft_aligned_malloc(bytes);
            float* work = (float*)pffft_aligned_malloc(bytes);
            if (s && x && y && work) {
                fill(x, sizes[i], 7u);
                for (mode = 0; mode < 2; ++mode) {
                    const pffft_direction_t d = mode ? PFFFT_BACKWARD : PFFFT_FORWARD;
                    pffft_transform(s, x, y, work, d);
                    pffft_transform_ordered(s, x, y, work, d);
                    pffft_transform(s, y, y, work, d);
                    pffft_transform_ordered(s, y, y, work, d);
                    pffft_zreorder(s, x, y, d);
                }
            } else {
                *bad = 1;
            }
            if (s) {
                pffft_destroy_setup(s);
            }
            pffft_aligned_free(x);
            pffft_aligned_free(y);
            pffft_aligned_free(work);
        }
    }
    return NULL;
}

static void
test_stack(void) {
    pthread_attr_t attr;
    pthread_t thread;
    int bad = 0;
    if (pthread_attr_init(&attr) != 0) {
        check(0, "stack: attributes", 0, 0);
        return;
    }
    if (pthread_attr_setstacksize(&attr, (size_t)STACK_LIMIT_KIB * 1024) != 0) {
        printf("no threads with %d KiB of stack here: not tested\n", STACK_LIMIT_KIB);
    } else {
        /* a crash from here on: they need more */
        printf("transforms in a thread with %d KiB of stack\n", STACK_LIMIT_KIB);
        (void)fflush(stdout);
        if (pthread_create(&thread, &attr, stack_main, &bad) != 0) {
            check(0, "stack: pthread_create", 0, 0);
        } else {
            pthread_join(thread, NULL);
            check(!bad, "stack: setup", 0, 0);
        }
    }
    pthread_attr_destroy(&attr);
}
#endif
#endif

/* --without-wide: the setups on fake CPUs as where this CPU does not run
   the 8-lane backend (as on a CPU without AVX2, whose setup code a fake
   CPU with it would run there), on any CPU: none may have 8 lanes */
static int
test_without_wide(void) {
    test_setup_probes(0);
    check(t_fake_eight_lanes == 0, "without the 8-lane backend: 8-lane setups on fake CPUs", t_fake_eight_lanes, 0);
    if (failures) {
        printf("%d FAILURES\n", failures);
        return 1;
    }
    printf("without the 8-lane backend: no 8-lane setup on the fake CPUs; all checks passed\n");
    return 0;
}

int
main(int argc, char** argv) {
    PFFFT_Setup* probe;
    int have_wide;
    t_v3_limits();
    t_policy = pffft_internal_wide_policy();
    t_fused = !(t_policy & PFFFT_WIDE_POLICY_UNFUSED);
    t_prefetch = pffft_internal_has_prefetch();
    t_split = pffft_internal_pass_config(PFFFT_PASS_CONFIG_SPLIT);
    t_terminal_radix8 = pffft_internal_pass_config(PFFFT_PASS_CONFIG_TERMINAL_RADIX8);
    if (argc > 1) {
        if (argc == 2 && strcmp(argv[1], "--without-wide") == 0) {
            return test_without_wide();
        }
        if (argc == 2 && strcmp(argv[1], "--emulated") == 0) {
            t_emulated = 1;
            printf("emulated: the dispatch checks at small sizes and the rules' thresholds\n");
        } else {
            printf("usage: test_pffft_wide [--without-wide | --emulated]\n");
            return 2;
        }
    }
    probe = pffft_internal_new_setup(128, PFFFT_REAL, PFFFT_BACKEND_W8);
    have_wide = probe != NULL;
    if (probe) {
        pffft_destroy_setup(probe);
    }
    printf("8-lane backend %s\n", have_wide ? "available: testing it" : "not available in this build or on this CPU");
    /* CI jobs on AVX2+FMA machines with builds that contain the backend set
     this to verify the wide backend executes. */
    const char* require_wide = getenv("PFFFT_TEST_REQUIRE_WIDE");
    if (!have_wide && require_wide && strcmp(require_wide, "1") == 0) {
        printf("FAIL: the 8-lane backend is required (PFFFT_TEST_REQUIRE_WIDE=1)\n");
        return 1;
    }

    test_decode();
    test_probe();
    test_classes();
    test_l2();
    test_prefetch_rule();
    test_v3_rule();
    test_v3_haswell_x();
    test_v3_defaults();
    test_v3_cache();
    test_ri_classes();
    test_select_rule();
    test_selection(have_wide);
    if (!t_emulated) {
        test_size_table(have_wide);
    }
    test_prefetch_setup();
    test_v3_setup();
    test_ri_setup(have_wide);
    test_v3_unit(have_wide);
    test_setup_probes(have_wide);
    test_newer_cpu_setups(have_wide);
    test_haswell_x_setups(have_wide);
    test_df_thresholds(have_wide);
    test_split_limits(have_wide);
    if (have_wide) {
        test_wide_plan();
        test_wide_plan_three();
        test_alignment();
    }
    test_alignment_native();
    if (pffft_simd_size() == 4) {
        test_alignment_short();
        test_alignment_native_split();
    }
#ifdef PFFFT_TEST_THREADS
#ifdef T_STACK_TEST
    if (have_wide) {
        test_stack();
    }
#endif
    test_threads();
#endif

    if (failures) {
        printf("%d FAILURES\n", failures);
        return 1;
    }
    printf("all checks passed\n");
    return 0;
}
