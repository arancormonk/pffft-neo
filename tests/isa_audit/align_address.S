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
// expect: align w8_adr_fs
// expect: align w8_adr_gs
// expect: align w8_adr_gs_only
// expect: align w8_adr_absolute
// expect: align w8_adr_absolute_sse
// addresses with a segment's base, which is not known, and those that are a
// displacement alone; w8_adr_rip, an aligned constant, is proven
	.text
	.globl w8_adr_fs
w8_adr_fs:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	vmovaps %ymm0, %fs:(%rsp)
	vzeroupper
	leave
	ret
	.globl w8_adr_gs
w8_adr_gs:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	vmovaps %gs:32(%rsp), %ymm0
	vzeroupper
	leave
	ret
	.globl w8_adr_gs_only
w8_adr_gs_only:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	vmovaps %gs:0x40, %ymm0
	vzeroupper
	leave
	ret
	.globl w8_adr_absolute
w8_adr_absolute:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	vmovaps 0x1040, %ymm0
	vzeroupper
	leave
	ret
	.globl w8_adr_absolute_sse
w8_adr_absolute_sse:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	addps 0x1040, %xmm0
	vzeroupper
	leave
	ret
	.globl w8_adr_rip
w8_adr_rip:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	vmovaps .Lconstant(%rip), %ymm0
	vzeroupper
	leave
	ret
	RODATA32
	.p2align 5
.Lconstant:
	.fill 32, 1, 0
