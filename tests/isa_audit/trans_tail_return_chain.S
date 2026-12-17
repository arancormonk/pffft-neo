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
// expect: transition w8_chain
// expect: transition w8_chain_end
// as trans_tail_return.S, with a call from baseline code, a conditional
// jump and a chain of two: the function that falls through returns dirty
// too, each return a finding of its own
	.text
	.globl base_chain
base_chain:
	call w8_chain
	ret
	.globl w8_chain
w8_chain:
	test %ecx, %ecx
	jne w8_chain_middle
	vaddps %ymm1, %ymm1, %ymm1
	ret
w8_chain_middle:
	jmp w8_chain_end
w8_chain_end:
	vaddps %ymm0, %ymm0, %ymm0
	ret
