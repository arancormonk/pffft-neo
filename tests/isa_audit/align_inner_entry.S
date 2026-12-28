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
// expect: align w8_in_call
// expect: align w8_in_jump
// expect: align w8_in_own
// expect: align w8_in_unreached
// expect: align w8_in_kept
// expect: align w8_in_zeros
// expect: align w8_in_short
// expect: align w8_in_self
// expect: align w8_in_table.cold %rdi not a tracked stack address
// code behind a function's start that something else enters, where nothing is
// known of the registers:
// - w8_in_call and w8_in_jump: a call and a jump from another function;
// - w8_in_own: a call of the function's own middle, which moves the stack
//   pointer;
// - w8_in_unreached: an access that only such an entry reaches, and proves:
//   from its function's start it is not proven;
// - w8_in_kept: an access behind a call of abort(), which the first of the two
//   analyses takes to return, with a pointer that is not known then;
// - w8_in_zeros: the first instruction that objdump shows, but not the start of
//   the function: zeros, which it leaves out, lie in front (ELF);
// - w8_in_short: by a jump with an offset of 8 bits from another section (ELF,
//   which has a relocation for it);
// - w8_in_self: by a jump that Clang gives a relocation although it stays in
//   the function, in code that only another function enters;
// - w8_in_table.cold: its function's table enters it behind the instruction
//   that aligns the pointer;
// no findings:
// - w8_in_part, whose cold part is entered behind its start, as GCC writes
//   it for assertions: no aligned access there;
// - w8_in_stop: the code entered calls abort(), which does not return, so
//   nothing gets from there to the access behind the call
	.text
	.globl abort
abort:
	ud2
	.globl base_enters
base_enters:
	call .Lin_call
	test %ecx, %ecx
	je .Lin_stop
	jl .Lin_unreached
	jo .Lin_kept
	js .Lin_zeros
	jp .Lin_self
	jmp .Lin_jump
	.globl w8_in_call
w8_in_call:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	sub $64, %rsp
.Lin_call:
	vmovaps %ymm0, (%rsp)
	vzeroupper
	leave
	ret
	.globl w8_in_jump
w8_in_jump:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	sub $64, %rsp
.Lin_jump:
	vmovaps %ymm0, (%rsp)
	vzeroupper
	leave
	ret
	.globl w8_in_own
w8_in_own:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	sub $64, %rsp
	call .Lin_own
.Lin_own:
	vmovaps %ymm0, (%rsp)
	vzeroupper
	leave
	ret
	.globl w8_in_unreached
w8_in_unreached:
	ret
.Lin_unreached:
	and $-32, %rdi
	vmovaps %ymm0, (%rdi)
	vzeroupper
	ret
	.globl w8_in_kept
w8_in_kept:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	sub $64, %rsp
	test %ecx, %ecx
	jne .Lin_kept_buffer
	call abort
.Lin_kept_store:
	vmovaps %ymm0, (%rdi)
.Lin_kept:
	vzeroupper
	leave
	ret
.Lin_kept_buffer:
	mov %rsp, %rdi
	jmp .Lin_kept_store
	.globl w8_in_zeros
w8_in_zeros:
#if defined(__ELF__)
	.fill 16, 1, 0
#else
	nop
#endif
.Lin_zeros:
	vmovaps %xmm0, -24(%rsp)
	ret
	.globl w8_in_short
w8_in_short:
	and $-32, %rdi
.Lin_short:
	vmovaps %ymm0, (%rdi)
	vzeroupper
	ret
#if defined(__ELF__)
	.section .text.short,"ax",@progbits
#endif
	.globl base_enters_short
base_enters_short:
	jrcxz .Lin_short
	ret
	.text
	.globl w8_in_self
w8_in_self:
	and $-32, %rdi		/* (4 bytes) */
	vmovaps %ymm0, (%rdi)
	vzeroupper
	ret
.Lin_self:
	jmp w8_in_self+4
	.globl w8_in_part
w8_in_part:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	sub $64, %rsp
	test %ecx, %ecx
	je w8_in_part.cold
	test %edx, %edx
	je .Lin_part_second
	vmovaps %ymm0, (%rsp)
	vzeroupper
	leave
	ret
	.globl w8_in_part.cold
w8_in_part.cold:
	mov $1, %edi
	call abort
.Lin_part_second:
	mov $2, %edi
	call abort
	.globl w8_in_table.cold
w8_in_table.cold:
	and $-32, %rdi
.Lin_table:
	vmovaps %ymm0, (%rdi)
	vzeroupper
	ret
	.globl w8_in_table
w8_in_table:
	cmp $1, %ecx
	ja .Ldefault7
	mov %ecx, %ecx
	lea .Ltable7(%rip), %rdx
	movslq (%rdx,%rcx,4), %rax
	add %rdx, %rax
	jmp *%rax
.Ldefault7:
	ret
	RODATA16
	.p2align 2
.Ltable7:
	.long w8_in_table.cold-.Ltable7
	.long .Lin_table-.Ltable7
	.text
	.globl w8_in_stop
w8_in_stop:
	push %rbp
	mov %rsp, %rbp
	and $-32, %rsp
	sub $64, %rsp
	test %ecx, %ecx
	jne .Lin_stop_store
.Lin_stop:
	call abort
.Lin_stop_store:
	vmovaps %ymm0, (%rsp)
	vzeroupper
	leave
	ret
