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
// expect: transition pffft_v3_dirty
// expect: transition pffft_v3_sse
// expect: transition pffft_v3_callout
// the transition rule covers the 4-lane FMA code: a dirty return to the
// caller, legacy SSE code reached dirty, and a call into baseline code
// with the upper state dirty (the last two clean up before they return,
// so that each finding is the one of its case)
	.text
	.globl base_v3
base_v3:
	call pffft_v3_dirty
	call pffft_v3_sse
	call pffft_v3_callout
	ret
	.globl base_v3_helper
base_v3_helper:
	ret
	.globl pffft_v3_sse
pffft_v3_sse:
	vaddps %ymm0, %ymm0, %ymm0
	addps %xmm1, %xmm1
	vzeroupper
	ret
	.globl pffft_v3_callout
pffft_v3_callout:
	vaddps %ymm0, %ymm0, %ymm0
	call base_v3_helper
	vzeroupper
	ret
	.globl pffft_v3_dirty
pffft_v3_dirty:
	vaddps %ymm0, %ymm0, %ymm0
	ret
