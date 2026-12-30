# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
# A parent project whose options reach the library two ways: a directory
# option (add_compile_options()) and an earlier one of PFFFT's own
# (target_compile_options(BEFORE)). The targets that compile the library's
# code, or code linked with it (its variant objects, the tests that compile
# pffft.c themselves), must get PFFFT's options in PFFFT's order
# (pffft_library_options(), pffft_variant_options() in CMakeLists.txt):
# check_options.py compares their compile commands with pffft.c's, and the
# build must link. tools/quality.sh builds and checks it with GCC or Clang
# on x86-64. With T_UNIT_FLAGS=ON, and C flags for x86-64, it is instead a
# parent that compiles pffft_v3_tu.c (and the tests' copy of it) with AVX2
# and FMA by options of that source: the unit compiles the 4-lane FMA copy
# whatever its own flags, and pffft.c uses it, so the library and its tests
# must link and pass, the instruction audit among them. With
# T_SOURCE_PROPERTY=NAME it is one that sets that property on pffft.c's
# source itself, which the other units would not get: the configuration must
# stop and name it (pffft_reject_source_properties() in CMakeLists.txt).
cmake_minimum_required(VERSION 3.18)
project(pffft_option_order LANGUAGES C)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(PFFFT_BUILD_TESTS ON CACHE BOOL "Build the float FFT tests" FORCE)
enable_testing()
option(T_UNIT_FLAGS "pffft_v3_tu.c with AVX2 and FMA, the rest without" OFF)
set(T_SOURCE_PROPERTY "" CACHE STRING "A property to set on pffft.c's source")
if(T_UNIT_FLAGS)
    add_subdirectory(../.. pffft)
    set_source_files_properties(
        ../../src/pffft_v3_tu.c
        TARGET_DIRECTORY PFFFT test_pffft_float
        PROPERTIES COMPILE_OPTIONS "-mavx2;-mfma"
    )
    return()
elseif(T_SOURCE_PROPERTY)
    add_subdirectory(../.. pffft)
    set_source_files_properties(
        ../../src/pffft.c
        TARGET_DIRECTORY PFFFT
        PROPERTIES ${T_SOURCE_PROPERTY} T_SOURCE
    )
    return()
endif()
add_compile_options(-march=x86-64)
add_subdirectory(../.. pffft)
# PFFFT compiles with -march=x86-64-v3 -march=x86-64: the second decides
target_compile_options(PFFFT BEFORE PRIVATE -march=x86-64-v3)
# a header forced on PFFFT, found in a directory of its own: the targets that
# take its options need its include directories too, or do not compile
target_compile_options(PFFFT PRIVATE -include forced.h)
target_include_directories(PFFFT PRIVATE private)
