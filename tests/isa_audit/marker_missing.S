// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
// Fixture for check_isa_baseline.py --self-test: code without the ISA
// marker, which the audit of a library fails.
// expect: none
// expect-marker: fail
	.text
	.globl marker_missing
marker_missing:
	ret
