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
// expect: none
// code sections that share a name (clang -fno-unique-section-names), which
// objdump does not tell apart: w8_same_caller calls w8_same_cleans, with the
// upper state dirty, not the baseline code at the same offset of the other
// section. (Two section groups: older assemblers have no other way to it)
#if defined(__ELF__)
#  define TWIN(group) .section .text.twin,"axG",@progbits,group,comdat
#else
#  define TWIN(group) .text
#endif
	TWIN(w8_same_cleans)
	.globl w8_same_cleans
w8_same_cleans:
	vzeroupper
	ret
	.text
	.globl w8_same_caller
w8_same_caller:
	vaddps %ymm0, %ymm0, %ymm0
	call w8_same_cleans
	vzeroupper
	ret
	TWIN(base_same)
	.globl base_same
base_same:
	ret
