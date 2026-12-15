# SPDX-License-Identifier: GPL-2.0-or-later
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
