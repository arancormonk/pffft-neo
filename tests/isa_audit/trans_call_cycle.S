// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
// Fixture for check_isa_baseline.py --self-test; "expect:" lines list the
// findings (rule, function, words of the text) the audit must report, one per
// finding.
#if defined(_WIN32)
#  define RODATA16 .section .rdata$a16,"dr"
#  define RODATA32 .section .rdata$a32,"dr"
#else
#  define RODATA16 .section .rodata.a16,"a"
#  define RODATA32 .section .rodata.a32,"a"
#endif
// expect: transition w8_cycle_out tail jump to non-8-lane code
// two functions that only call each other here (code of another object calls
// one of them): the jump that leaves with the upper state dirty is found all
// the same, also where objdump shows it as one to the function behind it
	.text
	.globl w8_cycle_out
w8_cycle_out:
	test %edx, %edx
	jne .Lout
	call w8_cycle_back
	ret
.Lout:
	vaddps %ymm0, %ymm0, %ymm0
	jmp base_elsewhere
	.globl w8_cycle_back
w8_cycle_back:
	call w8_cycle_out
	ret
