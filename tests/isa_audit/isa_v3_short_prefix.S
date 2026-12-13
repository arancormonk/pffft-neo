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
// expect: isa v3_probe
// only pffft_v3_* is the 4-lane FMA code: a function with the short
// prefix alone is baseline code, where FMA is not allowed
	.text
	.globl v3_probe
v3_probe:
	vfmadd231ps %xmm2, %xmm1, %xmm0
	ret
