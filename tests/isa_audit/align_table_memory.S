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
// expect: align w8_fall_memory %rdi not a tracked stack address
// expect: align w8_fall_narrow %rdi not a tracked stack address
// expect: align w8_fall_wide %rdi not a tracked stack address
// no-image: a 32-bit absolute address does not link into a DLL
// align_table_fallthrough.S for the tables of other code models. The values
// outside a table share case 0, so that the code of both cases is reached
// without the table too:
// - w8_fall_memory jumps through the table in memory (code that is not
//   position-independent);
// - w8_fall_narrow: absolute fields of 32 bits (x32);
// - w8_fall_wide: the large code model, with 64-bit fields relative to the
//   table; in Clang's COFF objects, which have none, with a table that a
//   64-bit immediate names
#if defined(__ELF__) || !defined(__clang__)
#  define FIELD .quad
#else
#  define FIELD .long
#endif
	.text
	.globl w8_fall_memory
w8_fall_memory:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	sub $64, %rsp
	cmp $1, %ecx
	ja .Lcase1_0
	mov %ecx, %ecx
	jmp *.Ltable1(,%rcx,8)
.Lcase1_0:
	mov %rsp, %rdi
.Lcase1_1:
	vmovaps %ymm0, (%rdi)
	vzeroupper
	leave
	ret
	.globl w8_fall_narrow
w8_fall_narrow:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	sub $64, %rsp
	cmp $1, %ecx
	ja .Lcase3_0
	mov %ecx, %ecx
	mov .Ltable3(,%rcx,4), %eax
	jmp *%rax
.Lcase3_0:
	mov %rsp, %rdi
.Lcase3_1:
	vmovaps %ymm0, (%rdi)
	vzeroupper
	leave
	ret
	.globl w8_fall_wide
w8_fall_wide:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	sub $64, %rsp
	cmp $1, %ecx
	ja .Lcase2_0
	mov %ecx, %ecx
#if defined(__ELF__) || !defined(__clang__)
	lea .Ltable2(%rip), %rdx
	add (%rdx,%rcx,8), %rdx
	jmp *%rdx
#else
	movabs $.Ltable2, %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
#endif
.Lcase2_0:
	mov %rsp, %rdi
.Lcase2_1:
	vmovaps %ymm0, (%rdi)
	vzeroupper
	leave
	ret
	RODATA16
	.p2align 3
.Ltable1:
	.quad .Lcase1_0
	.quad .Lcase1_1
	.fill 512, 1, 0
.Ltable2:
	FIELD .Lcase2_0-.Ltable2
	FIELD .Lcase2_1-.Ltable2
.Ltable3:
	.long .Lcase3_0
	.long .Lcase3_1
