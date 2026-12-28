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
// expect: transition w8_calls_unnamed legacy SSE instruction
// expect-coff: transition w8_unnamed return to non-8-lane code
// expect-image: transition w8_calls_unnamed legacy SSE instruction
// w8_calls_unnamed calls the function behind the one it names. Nothing names
// that function, w8_unnamed, which returns dirty: an ELF object's audit would
// leave it out as code that nothing calls, a COFF object's takes it for
// called from out of sight as well
#if defined(_WIN32)
#  define OTHER .section .text$other,"xr"
#else
#  define OTHER .section .text.other,"ax",@progbits
#endif
	.text
	.globl w8_named
w8_named:
	vzeroupper		/* (3 bytes) */
	ret
w8_unnamed:
	vaddps %ymm0, %ymm0, %ymm0
	ret
	OTHER
	.globl w8_calls_unnamed
w8_calls_unnamed:
	call w8_named+4
	addss %xmm1, %xmm1
	vzeroupper
	ret
