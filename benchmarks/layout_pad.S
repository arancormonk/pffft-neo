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
#if defined(__CET__)
// The GNU property note of -fcf-protection (IBT, shadow stack), as in the
// compiled objects: one object without it turns the protection off for the
// whole executable.
#include <cet.h>
#endif
    .text
    .globl pffft_bench_pad_start
pffft_bench_pad_start:
    .skip PFFFT_BENCH_PAD
    .globl pffft_bench_pad_end
pffft_bench_pad_end:
    .section .note.GNU-stack,"",%progbits
