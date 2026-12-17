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
// expect: transition w8_far_end
// functions of other code sections, whose names the relocations of their
// callers do not give: the assembler writes the section and an offset for a
// local function
// - w8_sec_mid returns dirty through its tail jump, to 8-lane code that
//   cleans up: no finding;
// - w8_far_end is reached from baseline code through two tail jumps, the
//   second one back into the section of the first
#if defined(_WIN32)
#  define HOT .section .text$hot,"xr"
#  define COLD .section .text$cold,"xr"
#else
#  define HOT .section .text.hot,"ax",@progbits
#  define COLD .section .text.cold,"ax",@progbits
#endif
	.text
	.globl base_sec
base_sec:
	call w8_sec
	jmp w8_far
	.globl w8_sec
w8_sec:
	call w8_sec_mid
	vzeroupper
	ret
	.globl w8_far
w8_far:
	jmp w8_far_mid
w8_far_first:
	ret
w8_far_end:
	vaddps %ymm1, %ymm1, %ymm1
	ret
	HOT
w8_sec_first:
	ret
w8_sec_mid:
	jmp w8_sec_leaf
w8_sec_leaf:
	vaddps %ymm0, %ymm0, %ymm0
	ret
	COLD
w8_cold_first:
	ret
w8_far_mid:
	jmp w8_far_end
