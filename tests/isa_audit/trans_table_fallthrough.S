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
// expect: transition w8_fall_sse legacy SSE instruction
// expect: transition w8_fall_again tail jump to non-8-lane code
// code that a table enters with the upper state dirty, and other ways lead to
// clean:
// - w8_fall_sse: legacy SSE code behind a vzeroupper that only the case before
//   it runs;
// - w8_fall_again: the function's first instructions (a loop from there on)
	.text
	.globl w8_fall_sse
w8_fall_sse:
	vaddps %ymm0, %ymm0, %ymm0
	cmp $1, %ecx
	ja .Ldefault1
	mov %ecx, %ecx
	lea .Ltable1(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lcase1_0:
	vzeroupper
.Lcase1_1:
	addss %xmm1, %xmm1
	vzeroupper
	ret
.Ldefault1:
	vzeroupper
	ret
	RODATA16
	.p2align 2
.Ltable1:
	.long .Lcase1_0-.Ltable1
	.long .Lcase1_1-.Ltable1
	.text
	.globl w8_fall_again
w8_fall_again:
.Lagain:
	sub $1, %esi
	js base_elsewhere
	vaddps %ymm0, %ymm0, %ymm0
	cmp $1, %ecx
	ja .Ldefault2
	mov %ecx, %ecx
	lea .Ltable2(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lcase2_1:
	vzeroupper
	ret
.Ldefault2:
	vzeroupper
	ret
	RODATA16
	.p2align 2
.Ltable2:
	.long .Lagain-.Ltable2
	.long .Lcase2_1-.Ltable2
