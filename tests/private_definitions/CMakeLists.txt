# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
# A parent project that tunes the library with definitions of its own,
# private to PFFFT: the tests that check the library's choices against its
# tuning (test_pffft_accuracy_float, test_pffft_wide,
# test_pffft_accuracy_lines, test_pffft_accuracy_v3ri) must see them too. Each tuning definition
# here, read from a test's own build instead, made those tests fail; the
# marker T_PARENT_PRIVATE_DEFINITION, which the tests expect here
# (T_EXPECT_PARENT_PRIVATE_DEFINITION), fails their compilation if the
# definitions do not reach them on any target. tools/quality.sh builds and
# runs them.
cmake_minimum_required(VERSION 3.18)
project(pffft_private_definitions LANGUAGES C)

set(PFFFT_BUILD_TESTS ON CACHE BOOL "Build the float FFT tests" FORCE)
enable_testing()
add_subdirectory(../.. pffft)
# (fixed-width and limit constant macros too, which pffft_pass_config.h and
# pffft_cpu_x86.h must be able to evaluate wherever they are included)
# (the two limits of the 8-lane plans for 3 4^k points per lane are the sizes
# of 24576 and 98304 points: test_pffft_wide thus checks them at equality, and
# sees them select other lengths than the default ones, 393216 and not 98304;
# with a depth-first threshold of 0 only the plan rule itself keeps 384 points
# breadth first)
target_compile_definitions(
    PFFFT
    PRIVATE
        PFFFT_SPLIT_MAX_BYTES_REAL=8192
        PFFFT_TERMINAL_RADIX8=0
        "PFFFT_LINES_FINALIZE_MIN_BYTES=UINT64_C(1048576)"
        "PFFFT_X86_V3_MIN_BYTES=UINT64_C(512)"
        PFFFT_X86_V3_MAX_BYTES=ULLONG_MAX
        PFFFT_V3_RI_MIN_BYTES=768
        PFFFT_V3_HASWELL_EP=1
        PFFFT_DEPTH_FIRST_MIN_BYTES_WIDE=0
        PFFFT_DEPTH_FIRST_THREE_MAX_BYTES_WIDE=196608
        PFFFT_DEPTH_FIRST_THREE_FAR_BYTES_WIDE=786432
        T_PARENT_PRIVATE_DEFINITION=1
)
foreach(
    test
    IN
    ITEMS
        test_pffft_accuracy_float
        test_pffft_wide
        test_pffft_accuracy_lines
        test_pffft_accuracy_v3ri
)
    target_compile_definitions(
        ${test}
        PRIVATE T_EXPECT_PARENT_PRIVATE_DEFINITION=1
    )
endforeach()
