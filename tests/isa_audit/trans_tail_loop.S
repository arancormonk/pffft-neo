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
// expect: transition pffft_v3_loop
// expect: transition pffft_v3_loop_helper
// 4-lane FMA functions that the code of another object calls: a jump back to
// a function's own first instruction, and a call of itself, are no callers,
// so both may return to baseline code
	.text
	.globl pffft_v3_loop
pffft_v3_loop:
	dec %ecx
	jne pffft_v3_loop
	test %edx, %edx
	jne pffft_v3_loop_helper
	vaddps %ymm0, %ymm0, %ymm0
	ret
pffft_v3_loop_helper:
	vaddps %ymm0, %ymm0, %ymm0
	ret
