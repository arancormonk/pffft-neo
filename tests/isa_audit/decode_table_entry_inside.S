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
// expect: decode base_inside
// expect-image: isa base_inside
// a table entry behind the first byte of an instruction: here vaddps in the
// bytes of an immediate, which an object's audit has not decoded (an image is
// decoded again from the entry, and the vaddps found)
	.text
	.globl base_inside
base_inside:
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
	movabs $0x909090c3c058fcc5, %rax
	ret
.Ldefault1:
	ret
	RODATA16
	.p2align 2
.Ltable1:
	.long .Lcase1_0-.Ltable1
	.long .Lcase1_1+2-.Ltable1
	.text
