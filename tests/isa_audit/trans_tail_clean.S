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
// 8-lane code whose returns to baseline code are clean, reached by tail
// jumps or beside them:
// - w8_clean_a jumps to a helper that cleans up;
// - w8_clean_shared returns as it was entered: clean through the jump from
//   w8_clean_b and the call in w8_clean_wrapper, which w8_clean_d jumps to,
//   and dirty only to w8_clean_c, 8-lane code that cleans up afterwards;
// - w8_clean_e calls a helper that cleans up;
// - w8_clean_f calls one that jumps to abort() with the upper state dirty,
//   from where it does not return, and cleans up otherwise;
// - base_ext jumps to code of another object, which objdump shows as a jump
//   to the function behind it (w8_clean_behind, called by 8-lane code alone,
//   which cleans up what it returns through its own tail jump)
	.text
w8_clean_early:
	vzeroupper
	ret
	.globl base_clean
base_clean:
	call w8_clean_a
	call w8_clean_b
	call w8_clean_c
	call w8_clean_e
	call w8_clean_f
	jmp w8_clean_d
	.globl w8_clean_a
w8_clean_a:
	vaddps %ymm0, %ymm0, %ymm0
	jmp w8_clean_helper
	.globl w8_clean_b
w8_clean_b:
	jmp w8_clean_shared
	.globl w8_clean_c
w8_clean_c:
	vaddps %ymm0, %ymm0, %ymm0
	call w8_clean_shared
	vzeroupper
	ret
	.globl w8_clean_d
w8_clean_d:
	jmp w8_clean_wrapper
w8_clean_wrapper:
	call w8_clean_shared
	ret
	.globl w8_clean_e
w8_clean_e:
	vaddps %ymm0, %ymm0, %ymm0
	call w8_clean_early
	call w8_clean_caller
	ret
	.globl w8_clean_f
w8_clean_f:
	call w8_clean_check
	ret
w8_clean_check:
	vaddps %ymm3, %ymm3, %ymm3
	test %ecx, %ecx
	jne abort
	vzeroupper
	ret
	.globl abort
abort:
	ud2
w8_clean_helper:
	vaddps %ymm1, %ymm1, %ymm1
	vzeroupper
	ret
w8_clean_shared:
	ret
w8_clean_caller:
	call w8_clean_behind
	vzeroupper
	ret
	.globl base_ext
base_ext:
	jmp base_elsewhere
w8_clean_behind:
	jmp w8_clean_dirty
w8_clean_dirty:
	vaddps %ymm2, %ymm2, %ymm2
	ret
