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
// expect: transition w8_inner_leaf
// functions entered behind their first instruction:
// - w8_past is called by 8-lane code alone, behind its endbr64, and returns
//   dirty through its tail jump to that code, which cleans up: no finding;
// - baseline code calls into w8_inner, behind its first instruction, and
//   returns from there through a tail jump; what the start jumps to returns
//   to 8-lane code alone, which cleans up
	.text
	.globl base_entry
base_entry:
	call w8_past_caller
	call w8_inner+2
	ret
	.globl w8_past_caller
w8_past_caller:
	call .Lpast
	call w8_inner
	vzeroupper
	ret
	.globl w8_past
w8_past:
	endbr64
.Lpast:
	jmp w8_past_leaf
w8_past_leaf:
	vaddps %ymm0, %ymm0, %ymm0
	ret
	.globl w8_inner
w8_inner:
	jmp w8_inner_first	/* (2 bytes) */
	jmp w8_inner_leaf
w8_inner_first:
	vaddps %ymm2, %ymm2, %ymm2
	ret
w8_inner_leaf:
	vaddps %ymm1, %ymm1, %ymm1
	ret
