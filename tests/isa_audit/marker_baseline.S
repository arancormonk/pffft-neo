// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
// Fixture for check_isa_baseline.py --self-test: the ISA marker of a library
// whose baseline code was built for baseline x86-64; the audit runs.
// expect: none
// expect-marker: audit
	.text
	.globl marker_baseline
marker_baseline:
	ret
	.data
	.asciz "pffft-isa-x86-64:baseline,fma=on"
