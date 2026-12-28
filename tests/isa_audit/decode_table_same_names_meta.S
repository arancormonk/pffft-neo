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
// two ELF sections of one name, of which only the first is part of the program
// (allocated). objdump lists the relocations of both under that name: that of
// the second would make a jump table of the data that base_use names, with an
// entry inside its first instruction
	.text
	.globl base_use
base_use:
	lea .Lmeta(%rip), %rax
	ret
#if defined(__ELF__)
	.section .meta,"aG",@progbits,meta_1,comdat
.Lmeta:
	.quad 0
	.section .meta,"G",@progbits,meta_2,comdat
	.quad base_use+1
#else
	RODATA16
.Lmeta:
	.quad 0
#endif
