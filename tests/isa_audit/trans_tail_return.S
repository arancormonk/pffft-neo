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
// expect: transition w8_tret_helper
// baseline code jumps to w8_tret, which jumps to a helper that returns with
// the upper state dirty: the return goes to the caller of the baseline
// code, as in GCC's -Os code of pffft_transform()
	.text
	.globl base_tret
base_tret:
	jmp w8_tret
	.globl w8_tret
w8_tret:
	jmp w8_tret_helper
w8_tret_helper:
	vaddps %ymm0, %ymm0, %ymm0
	ret
