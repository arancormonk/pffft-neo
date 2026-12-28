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
// expect: decode w8_rel_bound
// expect: align w8_rel_bound
// expect: decode w8_rel_load
// no-image: a 32-bit absolute address does not link into a DLL
// a dispatch proven but for its bound, or the displacement of its load, which
// a relocation sets: an object holds 0 in its place. The first says nothing of
// the table's length then: case 1, which case 0 falls into, stores through the
// caller's pointer where the table enters it
	.text
	.globl w8_rel_bound
w8_rel_bound:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	cmp $base_value, %ecx
	ja .Ldefault1
	mov %ecx, %ecx
	lea .Ltable1(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lcase1_0:
	mov %rsp, %rdi
.Lcase1_1:
	vmovaps %ymm0, (%rdi)
.Ldefault1:
	vzeroupper
	leave
	ret
	RODATA16
	.p2align 2
.Ltable1:
	.long .Lcase1_0-.Ltable1
	.long .Lcase1_1-.Ltable1
	.text
	.globl w8_rel_load
w8_rel_load:
	vaddps %ymm0, %ymm0, %ymm0
	cmp $1, %ecx
	ja .Ldefault2
	mov %ecx, %ecx
	lea .Ltable2(%rip), %rdx
	movslq base_value(%rdx,%rcx,4), %rax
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
