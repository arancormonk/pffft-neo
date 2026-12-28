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
// data that is no jump table:
// - what base_names_value names, though its first four bytes, b8 00 00 00
//   (mov $0, %eax), lead to an instruction as a table's field would: to the
//   access in w8_lookalike, 0xb8 bytes on. Entered there, the stack pointer
//   would not be known. Of a linked program the audit reads the bytes, and any
//   data can be like that, an array of sizes for example. A table that no
//   proven dispatch reads counts there only as far as it leads into the
//   function that names it;
// - an array of function pointers, w8_compares itself among them: its jump,
//   with the upper state dirty, goes neither to its own start nor to w8_pointed,
//   which returns dirty to 8-lane code alone;
// - nor does that of base_switches go to the function pointers behind its table.
//   It has no bounds check to say how long the table is;
// - what base_ends names, the end of its data, is the start of a table, but of
//   that of w8_behind
	.text
	.globl base_value
base_value:
	mov $0, %eax
	ret
	.globl base_names_value
base_names_value:
	lea base_value(%rip), %rax
	ret
	.globl w8_lookalike
w8_lookalike:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	.org base_value+0xb8, 0x90
	vmovaps %ymm0, (%rsp)
	vzeroupper
	leave
	ret
	.globl w8_compares
w8_compares:
	sub $1, %esi
	js base_elsewhere
	vaddps %ymm0, %ymm0, %ymm0
	lea .Lpointers(%rip), %rax
	mov (%rax,%rcx,8), %rdi
	cmp $1, %ecx
	ja .Lcompares_1
	mov %ecx, %ecx
	lea .Lcompares(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lcompares_0:
	vzeroupper
	ret
.Lcompares_1:
	vzeroupper
	ret
	.globl base_ends
base_ends:
	lea .Lbehind(%rip), %rax
	ret
	.globl w8_behind
w8_behind:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	cmp $1, %ecx
	ja .Lbehind_1
	mov %ecx, %ecx
	lea .Lbehind(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Lbehind_0:
	vmovaps %ymm0, (%rsp)
.Lbehind_1:
	vzeroupper
	leave
	ret
	.globl w8_pointed
w8_pointed:
	vaddps %ymm0, %ymm0, %ymm0
	ret
	.globl w8_calls_pointed
w8_calls_pointed:
	call w8_pointed
	vzeroupper
	ret
	.globl base_switches
base_switches:
	and $1, %ecx
	lea .Lswitch(%rip), %rdx
	jmp *(%rdx,%rcx,8)
.Lswitch_0:
	ret
.Lswitch_1:
	nop
	ret
	RODATA16
	.p2align 3
.Lswitch:
	.quad .Lswitch_0
	.quad .Lswitch_1
	.quad w8_pointed
	.quad w8_calls_pointed
	.quad 0
.Lpointers:
	.quad w8_compares
	.quad w8_pointed
	.quad 0
.Lcompares:
	.long .Lcompares_0-.Lcompares
	.long .Lcompares_1-.Lcompares
.Lbehind:
	.long .Lbehind_0-.Lbehind
	.long .Lbehind_1-.Lbehind
