# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
"""The verdict of a layout-pad comparison, shared by bench_compare.py and
wide_size_table.py (which imports nothing else of bench_compare.py)."""


def verdict(baseline, candidate):
    """'slower', 'faster' or 'overlap' from the per-pad medians of two builds."""
    if min(candidate) > max(baseline):
        return "slower"
    if max(candidate) < min(baseline):
        return "faster"
    return "overlap"
