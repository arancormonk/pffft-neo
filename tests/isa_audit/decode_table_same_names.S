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
// ELF sections that share a name (clang -fno-unique-section-names), which
// objdump does not tell apart:
// - two sections with a table each, at other offsets: no table is read,
//   rather than fields of the wrong one;
// - two sections of code: the jump of w8_same_1 to its own return, at the
//   offset of an access in w8_same_2, does not enter that.
// (Section groups: older assemblers have no other way to it)
#if defined(__ELF__)
#  define SAME(group) .section .rodata.same,"aG",@progbits,group,comdat
#  define SAME_CODE(group) .section .text.same,"axG",@progbits,group,comdat
#else
#  define SAME(group) RODATA16
#  define SAME_CODE(group) .text
#endif
	.text
	.globl base_same_1
base_same_1:
	cmp $1, %ecx
	ja .Ldefault1
	mov %ecx, %ecx
	lea .Ltable1(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lcase1_0:
	ret
.Lcase1_1:
	nop
	ret
.Ldefault1:
	ret
	.globl base_same_2
base_same_2:
	cmp $2, %ecx
	ja .Ldefault2
	mov %ecx, %ecx
	lea .Ltable2(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lcase2_0:
	movabs $0x1122334455667788, %rax
	ret
.Lcase2_1:
	movabs $0x1122334455667788, %rax
	ret
.Lcase2_2:
	movabs $0x1122334455667788, %rax
	ret
.Ldefault2:
	ret
	SAME(base_same_1)
	.p2align 2
	.long 0
.Ltable1:
	.long .Lcase1_0-.Ltable1
	.long .Lcase1_1-.Ltable1
	.text
	SAME(base_same_2)
	.p2align 2
.Ltable2:
	.long .Lcase2_0-.Ltable2
	.long .Lcase2_1-.Ltable2
	.long .Lcase2_2-.Ltable2
	.text
	SAME_CODE(w8_same_1)
	.globl w8_same_1
w8_same_1:
	test %esi, %esi
	je .Lsame_return
	movl $1, (%rdi)
.Lsame_return:			/* (offset 10) */
	ret
	SAME_CODE(w8_same_2)
	.globl w8_same_2
w8_same_2:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	nop
	nop
	vmovaps %ymm0, (%rsp)	/* (offset 10) */
	vzeroupper
	leave
	ret
