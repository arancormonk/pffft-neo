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
// expect: transition pffft_v3_tail_helper
// as trans_tail_return.S for the 4-lane FMA functions, whose last pass uses
// the ymm registers
	.text
	.globl base_v3_tail
base_v3_tail:
	jmp pffft_v3_tail
	.globl pffft_v3_tail
pffft_v3_tail:
	jmp pffft_v3_tail_helper
pffft_v3_tail_helper:
	vaddps %ymm0, %ymm0, %ymm0
	ret
