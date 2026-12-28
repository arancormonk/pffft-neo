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
// expect: transition w8_parted.cold tail jump to non-8-lane code
// expect: transition w8_returns.cold return to non-8-lane code
// expect: transition w8_uses legacy SSE instruction
// expect: transition w8_carries indirect jump
// expect: transition w8_carries.cold tail jump to non-8-lane code
// expect: transition w8_carries.cold return to non-8-lane code
// expect: transition w8_uses_start legacy SSE instruction
// expect: transition w8_middle return to non-8-lane code
// tables that enter their function's cold part behind its start, as GCC writes
// it for cases that call cold functions:
// - w8_parted leaves from there with the upper state dirty. Nothing lies
//   between that jump and w8_parted_next, so objdump shows a jump to it;
// - w8_returns returns dirty from there, and so does w8_gives, to 8-lane code
//   alone: w8_uses then runs legacy SSE code;
// - w8_carries is dirty at its jump, and the part leaves as it was entered: at
//   its start it jumps to other code, behind it it returns;
// and tables that enter other code:
// - w8_starts, with no bounds check, enters its cold part at its start, which
//   returns dirty to w8_uses_start (w8_cleans calls the part as well, and
//   cleans up). Both parts lie at the start of a section of their own;
// - base_enters, baseline code, enters w8_middle behind its first return, and
//   what runs there returns dirty
#if defined(_WIN32)
#  define COLD .section .text$cold,"xr"
#  define STARTS .section .text$starts,"xr"
#  define STARTS_COLD .section .text$starts_cold,"xr"
#else
#  define COLD .section .text.cold,"ax",@progbits
#  define STARTS .section .text.starts,"ax",@progbits
#  define STARTS_COLD .section .text.starts_cold,"ax",@progbits
#endif
	.text
	.globl w8_parted
w8_parted:
	cmp $1, %ecx
	ja .Ldefault1
	mov %ecx, %ecx
	lea .Ltable1(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Ldefault1:
	ret
	COLD
	.globl w8_parted.cold
w8_parted.cold:
	jmp base_cold
.Lpart_second:
	vaddps %ymm0, %ymm0, %ymm0
	jmp base_cold
	.globl w8_parted_next
w8_parted_next:
	vzeroupper
	ret
	.globl w8_returns.cold
w8_returns.cold:
	jmp base_cold
.Lpart_2:
	vaddps %ymm0, %ymm0, %ymm0
	ret
	.globl w8_gives.cold
w8_gives.cold:
	jmp base_cold
.Lpart_3:
	vaddps %ymm0, %ymm0, %ymm0
	ret
	.globl w8_carries.cold
w8_carries.cold:
	jmp base_cold
.Lpart_4:
	ret
	.text
	RODATA16
	.p2align 2
.Ltable1:
	.long w8_parted.cold-.Ltable1
	.long .Lpart_second-.Ltable1
	.text
	.globl w8_returns
w8_returns:
	cmp $1, %ecx
	ja .Ldefault2
	mov %ecx, %ecx
	lea .Ltable2(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Ldefault2:
	vzeroupper
	ret
	RODATA16
	.p2align 2
.Ltable2:
	.long w8_returns.cold-.Ltable2
	.long .Lpart_2-.Ltable2
	.text
	.globl w8_gives
w8_gives:
	cmp $1, %ecx
	ja .Ldefault3
	mov %ecx, %ecx
	lea .Ltable3(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Ldefault3:
	vzeroupper
	ret
	RODATA16
	.p2align 2
.Ltable3:
	.long w8_gives.cold-.Ltable3
	.long .Lpart_3-.Ltable3
	.text
	.globl w8_carries
w8_carries:
	vaddps %ymm0, %ymm0, %ymm0
	cmp $1, %ecx
	ja .Ldefault4
	mov %ecx, %ecx
	lea .Ltable4(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Ldefault4:
	vzeroupper
	ret
	RODATA16
	.p2align 2
.Ltable4:
	.long w8_carries.cold-.Ltable4
	.long .Lpart_4-.Ltable4
	.text
	.globl w8_uses
w8_uses:
	call w8_gives
	addss %xmm1, %xmm1
	vzeroupper
	ret
	STARTS
	.globl w8_starts
w8_starts:
	and $1, %ecx
	lea .Ltable5(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
	STARTS_COLD
	.globl w8_starts.cold
w8_starts.cold:
	vaddps %ymm0, %ymm0, %ymm0
	ret
	.globl w8_cleans
w8_cleans:
	call w8_starts.cold
	vzeroupper
	ret
	.text
	RODATA16
	.p2align 2
.Ltable5:
	.long w8_starts.cold-.Ltable5
	.long w8_starts.cold-.Ltable5
	.text
	.globl w8_uses_start
w8_uses_start:
	call w8_starts
	addss %xmm1, %xmm1
	vzeroupper
	ret
	.globl w8_middle
w8_middle:
	ret
.Lmiddle:
	vaddps %ymm0, %ymm0, %ymm0
	ret
	.globl base_enters
base_enters:
	cmp $1, %ecx
	ja .Ldefault6
	mov %ecx, %ecx
	lea .Ltable6(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Ldefault6:
	ret
	RODATA16
	.p2align 2
.Ltable6:
	.long .Ldefault6-.Ltable6
	.long .Lmiddle-.Ltable6
