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
// expect: transition w8_part.cold
// the part of a function that a compiler moved away (its unlikely code)
// jumps back into the middle of it, where it cleans up. The transition rule
// takes that jump for one to other code; w8_part returns clean, and so does
// its caller
	.text
	.globl base_part
base_part:
	jmp w8_part_caller
	.globl w8_part_caller
w8_part_caller:
	call w8_part
	ret
	.globl w8_part
w8_part:
	vaddps %ymm0, %ymm0, %ymm0
	test %ecx, %ecx
	jne w8_part.cold
.Lback:
	vzeroupper
	ret
	.globl w8_part.cold
w8_part.cold:
	vaddps %ymm1, %ymm1, %ymm1
	jmp .Lback
