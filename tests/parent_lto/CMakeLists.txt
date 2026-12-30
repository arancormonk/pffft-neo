# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
# A parent project that turns on link-time optimization through its compile
# options (T_LTO_OPTIONS), not CMake's INTERPROCEDURAL_OPTIMIZATION or the C
# flags: the instruction audit (tests/isa_audit.cmake) must see it in the
# library's objects and audit the linked program. tools/quality.sh builds
# and audits it with GCC, with objects that hold machine code as well and
# without.
cmake_minimum_required(VERSION 3.18)
project(pffft_parent_lto LANGUAGES C)

set(T_LTO_OPTIONS -flto CACHE STRING "The parent's compile options")
add_compile_options(${T_LTO_OPTIONS})
set(PFFFT_BUILD_TESTS ON CACHE BOOL "Build the float FFT tests" FORCE)
enable_testing()
add_subdirectory(../.. pffft)
