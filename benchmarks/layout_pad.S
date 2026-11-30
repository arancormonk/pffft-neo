// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
// PFFFT_BENCH_PAD bytes of code space. Linked between the driver and the
// library, they move the library's code by about that amount (see
// tools/bench_compare.py --pads, which checks where the linker put them).
#if !defined(__ELF__)
#error "layout_pad.S needs an ELF target"
#endif
#if !defined(PFFFT_BENCH_PAD) || PFFFT_BENCH_PAD <= 0
#error "PFFFT_BENCH_PAD must be a positive number of bytes"
#endif
// The GNU property notes that the compiler gives the other objects: one object
// without them turns the protection off for the whole executable.
#if defined(__CET__)
// x86 -fcf-protection: IBT and shadow stack
#include <cet.h>
#endif
#if defined(__aarch64__)
// AArch64 -mbranch-protection: BTI, PAC and GCS, as GNU_PROPERTY_AARCH64_FEATURE_1_AND
#if defined(__ARM_FEATURE_BTI_DEFAULT) && __ARM_FEATURE_BTI_DEFAULT
#define PFFFT_PAD_BTI 1
#else
#define PFFFT_PAD_BTI 0
#endif
#if defined(__ARM_FEATURE_PAC_DEFAULT) && __ARM_FEATURE_PAC_DEFAULT
#define PFFFT_PAD_PAC 2
#else
#define PFFFT_PAD_PAC 0
#endif
#if defined(__ARM_FEATURE_GCS_DEFAULT) && __ARM_FEATURE_GCS_DEFAULT
#define PFFFT_PAD_GCS 4
#else
#define PFFFT_PAD_GCS 0
#endif
#if PFFFT_PAD_BTI | PFFFT_PAD_PAC | PFFFT_PAD_GCS
    .pushsection .note.gnu.property, "a"
    .balign 8
    .long 4                     // name size
    .long 16                    // descriptor size
    .long 5                     // NT_GNU_PROPERTY_TYPE_0
    .asciz "GNU"
    .long 0xc0000000            // GNU_PROPERTY_AARCH64_FEATURE_1_AND
    .long 4
    .long PFFFT_PAD_BTI | PFFFT_PAD_PAC | PFFFT_PAD_GCS
    .long 0
    .popsection
#endif
#endif
    .text
    .globl pffft_bench_pad_start
pffft_bench_pad_start:
    .skip PFFFT_BENCH_PAD
    .globl pffft_bench_pad_end
pffft_bench_pad_end:
    .section .note.GNU-stack,"",%progbits
