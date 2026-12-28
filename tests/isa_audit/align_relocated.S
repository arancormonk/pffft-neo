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
// expect: align w8_rel_and
// expect: align w8_rel_sub
// expect: align w8_rel_add
// expect: align w8_rel_lea
// expect: align w8_rel_access
// no-image: a 32-bit absolute address does not link into a DLL
// values that a relocation sets: an object holds 0 in their place, which says
// nothing about the address
	.text
	.globl w8_rel_and
w8_rel_and:
	push %rbp
	mov %rsp, %rbp
	and $base_value, %rsp
	vmovaps %ymm0, (%rsp)
	vzeroupper
	leave
	ret
	.globl w8_rel_sub
w8_rel_sub:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	sub $base_value, %rsp
	vmovaps %ymm0, (%rsp)
	vzeroupper
	leave
	ret
	.globl w8_rel_add
w8_rel_add:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	add $base_value, %rsp
	vmovaps %ymm0, (%rsp)
	vzeroupper
	leave
	ret
	.globl w8_rel_lea
w8_rel_lea:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	lea base_value(%rsp), %rax
	vmovaps %ymm0, (%rax)
	vzeroupper
	leave
	ret
	.globl w8_rel_access
w8_rel_access:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	vmovaps %ymm0, base_value(%rsp)
	vzeroupper
	leave
	ret
