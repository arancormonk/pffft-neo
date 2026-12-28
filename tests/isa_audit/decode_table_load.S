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
// expect: decode w8_load_32
// expect: decode w8_load_segment
// a dispatch proven but for its load, which reads another address than the
// table's: from 32-bit registers, or with a segment's base
	.text
	.globl w8_load_32
w8_load_32:
	vaddps %ymm0, %ymm0, %ymm0
	cmp $1, %ecx
	ja .Ldefault1
	mov %ecx, %ecx
	lea .Ltable1(%rip), %rdx
	movslq (%edx,%ecx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lcase1_0:
	vzeroupper
	ret
.Lcase1_1:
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
	.globl w8_load_segment
w8_load_segment:
	vaddps %ymm0, %ymm0, %ymm0
	cmp $1, %ecx
	ja .Ldefault2
	mov %ecx, %ecx
	lea .Ltable2(%rip), %rdx
	movslq %fs:(%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lcase2_0:
	vzeroupper
	ret
.Lcase2_1:
	vzeroupper
	ret
.Ldefault2:
	vzeroupper
	ret
	RODATA16
	.p2align 2
.Ltable2:
	.long .Lcase2_0-.Ltable2
	.long .Lcase2_1-.Ltable2
	.text
