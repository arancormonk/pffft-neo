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
// expect: transition w8_kept_leaf
// expect-image: none
// a dirty return that stays a finding: nothing seems to call w8_kept, so that
// its tail jump returns to code out of sight. In Clang's COFF objects 8-lane
// code calls it, by the function behind it. objdump shows the target of that
// call, in front of the section, without its sign. The first of the audit's two
// runs by places does not follow it there and reports the return; the second
// does and would not. In a linked program neither has a reason to
#if defined(_WIN32)
#  define FIRST .section .text$first,"xr"
#else
#  define FIRST .section .text.first,"ax",@progbits
#endif
	.text
	.globl w8_kept
w8_kept:
	jmp w8_kept_leaf
w8_kept_leaf:
	vaddps %ymm0, %ymm0, %ymm0
	ret
	.p2align 4
	.globl w8_behind
w8_behind:
	vzeroupper
	ret
	FIRST
	.globl w8_calls_kept
w8_calls_kept:
#if !defined(__ELF__) && defined(__clang__)
	call w8_behind-16
#endif
	vzeroupper
	ret
