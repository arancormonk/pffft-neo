// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
// Fixture for check_isa_baseline.py --self-test: the ISA marker of a library
// whose baseline code was built for more than baseline x86-64; the audit skips it.
// expect: none
// expect-marker: skip
	.text
	.globl marker_above
marker_above:
	ret
	.data
	.asciz "pffft-isa-x86-64:above-baseline,fma=on"
