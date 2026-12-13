// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
// Fixture for check_isa_baseline.py --self-test; "expect:" lines list the
// findings (rule, function) the audit must report, one per finding.
#if defined(_WIN32)
#  define RODATA16 .section .rdata$a16,"dr"
#  define RODATA32 .section .rdata$a32,"dr"
#else
#  define RODATA16 .section .rodata.a16,"a"
#  define RODATA32 .section .rodata.a32,"a"
#endif
// expect: none
// the 4-lane FMA transforms (pffft_v3_*): the extensions of the CPU check,
// and 16-byte aligned accesses through pointers, which the public API
// promises, as in baseline code
	.text
pffft_v3_ok:
	vmovaps (%rdi), %xmm0
	vfmadd231ps (%rsi), %xmm1, %xmm0
	vfnmadd213ps %xmm2, %xmm1, %xmm0
	vmovaps %xmm0, (%rdx)
	vmovups (%rdi), %ymm3
	vzeroupper
	ret
