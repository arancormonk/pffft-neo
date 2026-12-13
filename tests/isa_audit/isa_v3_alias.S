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
// expect: isa base_v3_alias
// one function under a baseline and a 4-lane FMA name: baseline code can
// run it, so no FMA
	.text
	.globl base_v3_alias
	.globl pffft_v3_alias
#if !defined(_WIN32)
	.type base_v3_alias, @function
	.type pffft_v3_alias, @function
#endif
base_v3_alias:
pffft_v3_alias:
	vfmadd231ps %xmm1, %xmm2, %xmm0
	ret
