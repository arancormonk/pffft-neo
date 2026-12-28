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
// expect: transition w8_ends_outside tail jump to non-8-lane code
// expect: transition w8_ends_calling call to non-8-lane code
// expect: transition w8_calls_behind legacy SSE instruction
// expect: transition w8_calls_second legacy SSE instruction
// expect: transition w8_calls_before legacy SSE instruction
// calls and jumps that do not go where objdump shows them, or not to the
// start of the function they name:
// - w8_ends_outside leaves for code of another object with the upper state
//   dirty. Nothing lies between it and w8_follows, so objdump shows a jump to
//   w8_follows (GCC writes such code at -Os);
// - w8_ends_calling ends in such a call, of a function that does not return;
// - w8_calls_behind calls w8_cleans behind its first return: what runs there
//   returns dirty, to legacy SSE code;
// - w8_calls_second calls the second function of a section that is named
//   after the first, which cleans up; the second returns dirty;
// - w8_calls_before calls what lies in front of the function it names, from
//   the start of its section: a COFF object then shows a negative target;
// no findings: w8_leaves_hot and w8_leaves_local jump to 8-lane code in an ELF
// section whose name starts without a dot, to a global and to a local function
#if defined(_WIN32)
#  define OTHER .section .text$other,"xr"
#  define NAMED .section .text$w8_named,"xr"
#  define FIRST .section .text$first,"xr"
#  define HOTCODE .text
#else
#  define OTHER .section .text.other,"ax",@progbits
#  define NAMED .section .text.w8_named,"ax",@progbits
#  define FIRST .section .text.first,"ax",@progbits
#  define HOTCODE .section hotcode,"ax",@progbits
#endif
	.text
	.globl w8_cleans
w8_cleans:
	vzeroupper		/* (3 bytes) */
	ret
	vaddps %ymm0, %ymm0, %ymm0
	ret
	.globl w8_ends_outside
w8_ends_outside:
	vaddps %ymm0, %ymm0, %ymm0
	jmp base_elsewhere
	.globl w8_follows
w8_follows:
	vzeroupper
	ret
	.globl w8_ends_calling
w8_ends_calling:
	vaddps %ymm0, %ymm0, %ymm0
	call base_elsewhere
	.globl w8_follows_too
w8_follows_too:
	vzeroupper
	ret
	NAMED
w8_named:
	vzeroupper
	ret
w8_named_second:
	vaddps %ymm0, %ymm0, %ymm0
	ret
	.globl w8_calls_near
w8_calls_near:
	call w8_named_second
	call w8_named
	ret
	OTHER
	.globl w8_calls_behind
w8_calls_behind:
	call w8_cleans+4
	addss %xmm1, %xmm1
	vzeroupper
	ret
	.globl w8_calls_second
w8_calls_second:
	call w8_named_second
	addss %xmm1, %xmm1
	vzeroupper
	ret
	FIRST
	.globl w8_calls_before
w8_calls_before:
	call w8_follows-14	/* (the vaddps in w8_cleans) */
	addss %xmm1, %xmm1
	vzeroupper
	ret
	.text
	.globl w8_leaves_hot
w8_leaves_hot:
	vaddps %ymm0, %ymm0, %ymm0
	jmp w8_hot
	.globl w8_leaves_local
w8_leaves_local:
	vaddps %ymm0, %ymm0, %ymm0
	jmp w8_hot_local
	.globl w8_last
w8_last:
	vzeroupper
	ret
	HOTCODE
	.globl w8_hot
w8_hot:
	vzeroupper
	ret
w8_hot_local:
	vzeroupper
	ret
