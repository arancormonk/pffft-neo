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
// expect: transition pffft_v3_got_helper
// a tail jump through the linker's table of addresses (GCC -fno-plt): its
// relocation names the function
	.text
	.globl base_got
base_got:
	call pffft_v3_got
	ret
	.globl pffft_v3_got
pffft_v3_got:
#if defined(__ELF__)
	jmp *pffft_v3_got_helper@GOTPCREL(%rip)
#else
	jmp pffft_v3_got_helper
#endif
	.globl pffft_v3_got_helper
pffft_v3_got_helper:
	vaddps %ymm0, %ymm0, %ymm0
	ret
