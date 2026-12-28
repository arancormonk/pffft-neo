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
// expect: decode w8_entered_1
// expect: decode w8_entered_2
// expect: decode w8_entered_3
// expect: decode w8_entered_4
// expect-image: decode w8_entered_1
// expect-image: decode w8_entered_2
// expect-image: decode w8_entered_4
// a table of another function that enters a dispatch behind its bounds check,
// with an index that nothing has checked: from a dispatch that is proven (1),
// that has an entry in another section, as GCC's cold parts are (2), that has
// no bounds check (3), and that has an entry in another object (4). In a
// linked program the audit does not follow (3) out of its function: a
// documented limit;
// no finding: the table of w8_loops leads to the first instruction of its own
// dispatch, which checks the index again
#if defined(_WIN32)
#  define COLD .section .text$cold,"xr"
#else
#  define COLD .section .text.cold,"ax",@progbits
#endif
	.text
	.globl w8_entered_1
w8_entered_1:
	vaddps %ymm0, %ymm0, %ymm0
	cmp $1, %ecx
	ja .Ldefault1
	mov %ecx, %ecx
.Lafter1:
	lea .Ltable1(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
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
	.globl w8_entered_2
w8_entered_2:
	vaddps %ymm0, %ymm0, %ymm0
	cmp $1, %ecx
	ja .Ldefault2
	mov %ecx, %ecx
.Lafter2:
	lea .Ltable2(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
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
	.globl w8_entered_3
w8_entered_3:
	vaddps %ymm0, %ymm0, %ymm0
	cmp $1, %ecx
	ja .Ldefault3
	mov %ecx, %ecx
.Lafter3:
	lea .Ltable3(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lcase3_0:
	vzeroupper
	ret
.Lcase3_1:
	vzeroupper
	ret
.Ldefault3:
	vzeroupper
	ret
	RODATA16
	.p2align 2
.Ltable3:
	.long .Lcase3_0-.Ltable3
	.long .Lcase3_1-.Ltable3
	.text
	.globl w8_entered_4
w8_entered_4:
	vaddps %ymm0, %ymm0, %ymm0
	cmp $1, %ecx
	ja .Ldefault4
	mov %ecx, %ecx
.Lafter4:
	lea .Ltable4(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lcase4_0:
	vzeroupper
	ret
.Lcase4_1:
	vzeroupper
	ret
.Ldefault4:
	vzeroupper
	ret
	RODATA16
	.p2align 2
.Ltable4:
	.long .Lcase4_0-.Ltable4
	.long .Lcase4_1-.Ltable4
	.text
	.globl w8_loops
w8_loops:
	vaddps %ymm0, %ymm0, %ymm0
	xor %ecx, %ecx
.Lagain5:
	cmp $1, %ecx
	ja .Ldefault5
	mov %ecx, %ecx
	lea .Ltable5(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lcase5_1:
	vzeroupper
	ret
.Ldefault5:
	vzeroupper
	ret
	RODATA16
	.p2align 2
.Ltable5:
	.long .Lagain5-.Ltable5
	.long .Lcase5_1-.Ltable5
	.text
	.globl base_enters_1
base_enters_1:
	cmp $1, %edi
	ja .Lstay_1
	mov %edi, %edi
	lea .Ltable_1(%rip), %rdx
	movslq (%rdx,%rdi,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lstay_1:
	ret
	RODATA16
.Ltable_1:
	.long .Lstay_1-.Ltable_1
	.long .Lafter1-.Ltable_1
	.text
	.globl base_enters_2
base_enters_2:
	cmp $1, %edi
	ja .Lstay_2
	mov %edi, %edi
	lea .Ltable_2(%rip), %rdx
	movslq (%rdx,%rdi,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lstay_2:
	ret
	RODATA16
.Ltable_2:
	.long .Lcold-.Ltable_2
	.long .Lafter2-.Ltable_2
	.text
	.globl base_enters_3
base_enters_3:
	and $1, %edi
	lea .Ltable_3(%rip), %rdx
	movslq (%rdx,%rdi,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lstay_3:
	ret
	RODATA16
.Ltable_3:
	.long .Lstay_3-.Ltable_3
	.long .Lafter3-.Ltable_3
	.text
	.globl base_enters_4
base_enters_4:
	cmp $1, %edi
	ja .Lstay_4
	mov %edi, %edi
	lea .Ltable_4(%rip), %rdx
	movslq (%rdx,%rdi,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lstay_4:
	ret
	RODATA16
.Ltable_4:
	.long base_elsewhere-.Ltable_4
	.long .Lafter4-.Ltable_4
	.text
	COLD
	.globl base_cold
base_cold:
	nop
.Lcold:
	ret
