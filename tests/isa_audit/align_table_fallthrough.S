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
// expect: align w8_fall_bound %rdi not a tracked stack address
// expect: align w8_fall_late %rdi not a tracked stack address
// expect: align w8_fall_mask %rdi not a tracked stack address
// expect: align w8_fall_stop %rdi not a tracked stack address
// expect: align w8_fall_section %rdi not a tracked stack address
// expect-coff: align w8_fall_rva %rdi not a tracked stack address
// expect-coff: align w8_fall_rva_mask %rdi not a tracked stack address
// expect-image: align w8_fall_bound %rdi not a tracked stack address
// expect-image: align w8_fall_late %rdi not a tracked stack address
// expect-image: align w8_fall_mask %rdi not a tracked stack address
// expect-image: align w8_fall_stop %rdi not a tracked stack address
// expect-image: align w8_fall_section %rdi not a tracked stack address
// expect-image: align w8_fall_rva %rdi not a tracked stack address
// a case that the one before falls into, but the table enters too: it stores
// through the caller's pointer then, not through the aligned buffer of case 0
// - w8_fall_bound: a proven dispatch. Its table has as many fields as the
//   bounds check allows: neither does it end at the second one, which the
//   prefetch and base_names_field name, nor does a table begin there, nor does
//   the pointer behind the table belong to it;
// - w8_fall_late: an instruction between the bounds check and its branch, as
//   GCC 13 writes it, so not proven;
// - w8_fall_mask: no bounds check (switch (k & 1), Clang), not proven;
// - w8_fall_stop: as w8_fall_mask, behind a conditional jump to a function that
//   does not return, which goes on where it is not taken;
// - w8_fall_section: ELF sections whose names start without a dot, for the
//   code and for the table, which a global symbol names (.global: the self-test
//   takes what .globl declares for functions);
// - w8_fall_rva, w8_fall_rva_mask: a proven and a masked dispatch with MSVC's
//   tables, whose fields are image-relative. In a linked image the table of
//   the second is not read: a documented limit
	.text
	.globl w8_fall_bound
w8_fall_bound:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	sub $64, %rsp
	cmp $1, %ecx
	ja .Ldefault1
	mov %ecx, %ecx
	lea .Ltable1(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lcase1_0:
	prefetcht0 .Lfield1_1(%rip)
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
.Lfield1_1:
	.long .Lcase1_1-.Ltable1
	.long .Lafter1-.
	.text
	.globl base_names_field
base_names_field:
	lea .Lfield1_1(%rip), %rax
	ret
	.globl w8_after
w8_after:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	movabs $0x1122334455667788, %rax
.Lafter1:
	vmovaps %ymm0, (%rsp)
	vzeroupper
	leave
	ret
	.globl w8_fall_late
w8_fall_late:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	sub $64, %rsp
	cmp $1, %ecx
	mov %rsp, %rsi
	ja .Ldefault2
	mov %ecx, %ecx
	lea .Ltable2(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lcase2_0:
	mov %rsp, %rdi
.Lcase2_1:
	vmovaps %ymm0, (%rdi)
.Ldefault2:
	vzeroupper
	leave
	ret
	RODATA16
	.p2align 2
.Ltable2:
	.long .Lcase2_0-.Ltable2
	.long .Lcase2_1-.Ltable2
	.text
	.globl w8_fall_mask
w8_fall_mask:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	sub $64, %rsp
	and $1, %ecx
	lea .Ltable3(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lcase3_0:
	mov %rsp, %rdi
.Lcase3_1:
	vmovaps %ymm0, (%rdi)
.Ldefault3:
	vzeroupper
	leave
	ret
	RODATA16
	.p2align 2
.Ltable3:
	.long .Lcase3_0-.Ltable3
	.long .Lcase3_1-.Ltable3
	.text
	.globl w8_fall_stop
w8_fall_stop:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	sub $64, %rsp
	test %esi, %esi
	jne abort
	and $1, %ecx
	lea .Ltable6(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lcase6_0:
	mov %rsp, %rdi
.Lcase6_1:
	vmovaps %ymm0, (%rdi)
.Ldefault6:
	vzeroupper
	leave
	ret
	RODATA16
	.p2align 2
.Ltable6:
	.long .Lcase6_0-.Ltable6
	.long .Lcase6_1-.Ltable6
	.text
	.globl abort
abort:
	ud2
#if defined(__ELF__)
	.section hotcode,"ax",@progbits
#endif
	.globl w8_fall_section
w8_fall_section:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	sub $64, %rsp
	cmp $1, %ecx
	ja .Ldefault7
	mov %ecx, %ecx
	lea jump_table(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lcase7_0:
	mov %rsp, %rdi
.Lcase7_1:
	vmovaps %ymm0, (%rdi)
.Ldefault7:
	vzeroupper
	leave
	ret
#if defined(__ELF__)
	.section tables,"a",@progbits
#else
	RODATA16
#endif
	.p2align 2
	.global jump_table
jump_table:
	.long .Lcase7_0-jump_table
	.long .Lcase7_1-jump_table
	.text
#if defined(_WIN32)
w8_fall_rva:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	sub $64, %rsp
	cmp $1, %ecx
	ja .Ldefault4
	mov %ecx, %ecx
	lea __ImageBase(%rip), %rdx
	// movl .Ltable4@imgrel(%rdx,%rcx,4), %eax, spelled out: binutils
	// before 2.42 has no @imgrel operands
	.byte 0x8b, 0x84, 0x8a
	.rva .Ltable4
	add %rdx, %rax
	jmp *%rax
.Lcase4_0:
	mov %rsp, %rdi
.Lcase4_1:
	vmovaps %ymm0, (%rdi)
.Ldefault4:
	vzeroupper
	leave
	ret
	RODATA16
	.p2align 2
.Ltable4:
	.rva .Lcase4_0
	.rva .Lcase4_1
	.text
w8_fall_rva_mask:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	sub $64, %rsp
	and $1, %ecx
	lea __ImageBase(%rip), %rdx
	// movl .Ltable5@imgrel(%rdx,%rcx,4), %eax, spelled out: binutils
	// before 2.42 has no @imgrel operands
	.byte 0x8b, 0x84, 0x8a
	.rva .Ltable5
	add %rdx, %rax
	jmp *%rax
.Lcase5_0:
	mov %rsp, %rdi
.Lcase5_1:
	vmovaps %ymm0, (%rdi)
.Ldefault5:
	vzeroupper
	leave
	ret
	RODATA16
	.p2align 2
.Ltable5:
	.rva .Lcase5_0
	.rva .Lcase5_1
	.text
#endif
