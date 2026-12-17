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
// expect: transition w8_calls_plt_name
// expect: transition w8_calls_plt_section
// functions of the code itself whose names only end like those that the
// linkage table's entries get in a linked program (mold), one of them in a
// section of the table's name: no runtime helpers
#if defined(_WIN32)
#  define PLT .section .plt,"xr"
#else
#  define PLT .section .plt,"ax",@progbits
#endif
	.text
	.globl base_plt_name
base_plt_name:
	call w8_calls_plt_name
	call w8_calls_plt_section
	ret
	.globl w8_calls_plt_name
w8_calls_plt_name:
	vaddps %ymm0, %ymm0, %ymm0
	call abort$plt
	vzeroupper
	ret
	.globl w8_calls_plt_section
w8_calls_plt_section:
	vaddps %ymm0, %ymm0, %ymm0
	call __assert_fail$plt
	vzeroupper
	ret
	.globl abort$plt
abort$plt:
	addps %xmm0, %xmm0
	ret
	PLT
	.globl __assert_fail$plt
__assert_fail$plt:
	addps %xmm0, %xmm0
	ret
