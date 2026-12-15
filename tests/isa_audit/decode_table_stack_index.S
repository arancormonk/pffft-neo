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
// expect-image: decode base_odt
// A documented limit of the audit, which must fail loudly: the jump table
// of an unoptimized MSVC build (/Od). The switch value is kept in a stack
// slot, the bounds check compares the slot, and the index is loaded from
// it with a sign extension; the audit proves only register indexes, so the
// image audit keeps all of the function, the table after its code among
// it. The entries are RVAs, whose bytes decode as instructions; with the
// code placed as here (.org; a linked DLL's .text starts at RVA 0x1000) the
// first entry, 0x90eb, reads as jmp .-0x6e, into the middle of the movl
// 0x68(%rsp) at .Lc1, and the second decoding from there overlaps it. In
// a COFF object the entries are ADDR32NB relocations whose fields hold the
// targets' offsets in .text (eb 80 00 00, 90 80 00 00), not zeros. The
// first entry reads as a jump to 0x8082, an int3 of the padding before
// .Lc1 and so an instruction start; an object is decoded once, linearly,
// so it has no finding. Linking adds .text's RVA to the fields, which moves
// that jump onto the middle of the movl: hence the object and DLL
// expectations differ. ELF objects keep the table in rodata.
	.text
	.org 0x8000, 0xcc
	.globl base_odt
base_odt:
	movl %ecx, 8(%rsp)
	subq $40, %rsp
	movl 48(%rsp), %eax
	decl %eax
	movl %eax, 32(%rsp)
	cmpl $1, 32(%rsp)
	ja .Ldef
	movslq 32(%rsp), %rax
#if defined(_WIN32)
	leaq __ImageBase(%rip), %rcx
	// movl .Ltab@imgrel(%rcx,%rax,4), %eax, spelled out: binutils before
	// 2.42 has no @imgrel operands
	.byte 0x8b, 0x84, 0x81
	.rva .Ltab
#else
	leaq .Ltab(%rip), %rcx
	movslq (%rcx,%rax,4), %rax
#endif
	addq %rcx, %rax
	jmpq *%rax
	.org 0x8090, 0xcc
.Lc1:
	movl 0x68(%rsp), %eax
	jmp .Lret
	.org 0x80eb, 0xcc
.Lc0:
	xorl %eax, %eax
	jmp .Lret
.Ldef:
	movl $-1, %eax
.Lret:
	addq $40, %rsp
	ret
#if defined(_WIN32)
	.org 0x8100, 0xcc
.Ltab:
	.rva .Lc0
	.rva .Lc1
#else
	RODATA16
	.p2align 2
.Ltab:
	.long .Lc0-.Ltab
	.long .Lc1-.Ltab
#endif
