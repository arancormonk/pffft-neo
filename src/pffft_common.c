// SPDX-License-Identifier: GPL-2.0-or-later AND LicenseRef-PFFFT
/* Modifications: Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com> */
#include "pffft.h"

#include <stdint.h>
#include <stdlib.h>

/* Whether the library's baseline code, everything but the 8-lane
   functions, was compiled for more than baseline x86-64 (SSE2), as the
   predefined macros of the build's flags say: any extension that
   tests/check_isa_baseline.py classifies as beyond SSE2. The audit reads
   this marker from the built library: it skips where the marker says so,
   and fails where the marker is missing. Data only, kept in the linked
   image (used, and retain against the linker's garbage collection where
   the compiler has it; /include for MSVC's linker). A GNU PE/COFF link
   (MinGW) with --gc-sections drops it: the audit then fails with "no ISA
   marker", on the safe side. */
#if (defined(__x86_64__) || defined(_M_X64)) && !defined(_M_ARM64EC)
#if defined(__SSE3__) || defined(__SSSE3__) || defined(__SSE4_1__) || defined(__SSE4_2__) || defined(__SSE4A__)        \
    || defined(__CRC32__) || defined(__POPCNT__) || defined(__LZCNT__) || defined(__ABM__) || defined(__MOVBE__)       \
    || defined(__BMI__) || defined(__BMI2__) || defined(__TBM__) || defined(__ADX__) || defined(__AES__)               \
    || defined(__PCLMUL__) || defined(__SHA__) || defined(__XSAVE__) || defined(__XSAVEOPT__) || defined(__XSAVEC__)   \
    || defined(__XSAVES__) || defined(__GCC_HAVE_SYNC_COMPARE_AND_SWAP_16) || defined(__PRFCHW__)                      \
    || defined(__RDRND__) || defined(__RDSEED__) || defined(__F16C__) || defined(__FMA__) || defined(__FMA4__)         \
    || defined(__XOP__) || defined(__AVX__) || defined(__AVX2__) || defined(__AVX512F__) || defined(__AVX10_1__)       \
    || defined(__VAES__) || defined(__VPCLMULQDQ__) || defined(__GFNI__) || defined(__AVXVNNI__)                       \
    || defined(__AVXIFMA__) || defined(__AVXNECONVERT__) || defined(__AVXVNNIINT8__) || defined(__AVXVNNIINT16__)      \
    || defined(__SHA512__) || defined(__SM3__) || defined(__SM4__) || defined(__AMX_TILE__) || defined(__APX_F__)      \
    || defined(__CMPCCXADD__) || defined(__USER_MSR__) || defined(__USERMSR__) || defined(__EGPR__)                    \
    || defined(__PUSH2POP2__) || defined(__PPX__) || defined(__NDD__) || defined(__CCMP__) || defined(__NF__)          \
    || defined(__CF__) || defined(__ZU__)
#define PFFFT_ISA_MARKER "pffft-isa-x86-64:above-baseline"
#else
#define PFFFT_ISA_MARKER "pffft-isa-x86-64:baseline"
#endif
#if defined(_MSC_VER)
extern const char pffft_isa_marker[];
const char pffft_isa_marker[] = PFFFT_ISA_MARKER;
#pragma comment(linker, "/include:pffft_isa_marker")
#elif defined(__GNUC__)
#if defined(__ELF__) && defined(__has_attribute)
#if __has_attribute(retain)
#define PFFFT_ISA_RETAIN __attribute__((retain))
#endif
#endif
#if !defined(PFFFT_ISA_RETAIN)
#define PFFFT_ISA_RETAIN
#endif
static const char pffft_isa_marker[] __attribute__((used)) PFFFT_ISA_RETAIN = PFFFT_ISA_MARKER;
#endif
#endif

/* SSE and co like 16-bytes aligned pointers
 * with a 64-byte alignment, we are even aligned on L2 cache lines... */
#define MALLOC_V4SF_ALIGNMENT                   64
#define EXTRA_BYTES_FOR_ALIGNMENT_AND_A_POINTER (MALLOC_V4SF_ALIGNMENT - 1 + sizeof(void*))

static void*
Valigned_malloc(size_t nb_bytes) {
    void *p, *p0;
    if (nb_bytes > SIZE_MAX - EXTRA_BYTES_FOR_ALIGNMENT_AND_A_POINTER) {
        return (void*)0;
    }
    p0 = malloc(nb_bytes + EXTRA_BYTES_FOR_ALIGNMENT_AND_A_POINTER);
    if (!p0) {
        return (void*)0;
    }
    /* Take the padding from the low address bits, retaining the malloc pointer. */
    unsigned char* base = (unsigned char*)p0 + sizeof(void*);
    uintptr_t misalignment = (uintptr_t)base & (MALLOC_V4SF_ALIGNMENT - 1);
    p = base + ((MALLOC_V4SF_ALIGNMENT - misalignment) & (MALLOC_V4SF_ALIGNMENT - 1));
    *((void**)p - 1) = p0;
    return p;
}

static void
Valigned_free(void* p) {
    if (p) {
        free(*((void**)p - 1));
    }
}

static int
next_power_of_two(int N) {
    /* https://graphics.stanford.edu/~seander/bithacks.html#RoundUpPowerOf2 */
    /* compute the next highest power of 2 of 32-bit v */
    unsigned v = N;
    v--;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;
    v++;
    return v;
}

static int
is_power_of_two(int N) {
    /* https://graphics.stanford.edu/~seander/bithacks.html#DetermineIfPowerOf2 */
    return N > 0 && !(N & (N - 1));
}

PFFFT_EXPORT void*
pffft_aligned_malloc(size_t nb_bytes) {
    return Valigned_malloc(nb_bytes);
}

PFFFT_EXPORT void
pffft_aligned_free(void* p) {
    Valigned_free(p);
}

PFFFT_EXPORT int
pffft_next_power_of_two(int N) {
    return next_power_of_two(N);
}

PFFFT_EXPORT int
pffft_is_power_of_two(int N) {
    return is_power_of_two(N);
}
