# SPDX-License-Identifier: GPL-2.0-or-later
# A parent project whose options reach the library two ways: a directory
# option (add_compile_options()) and an earlier one of PFFFT's own
# (target_compile_options(BEFORE)). The targets that compile the library's
# code, or code linked with it (its variant objects, the tests that compile
# pffft.c themselves), must get PFFFT's options in PFFFT's order
# (pffft_library_options(), pffft_variant_options() in CMakeLists.txt):
# check_options.py compares their compile commands with pffft.c's, and the
# build must link. tools/quality.sh builds and checks it with GCC or Clang
# on x86-64. With T_SOURCE_MARCH=ON it is instead a parent that compiles
# everything for x86-64-v3 but pffft.c and pffft_common.c, which it
# compiles for x86-64 by options of those sources alone: pffft.c is then
# not fused and uses the 4-lane FMA copy, which pffft_v3_tu.c compiles
# whatever its own flags, so the library and its tests must link
# (tools/quality.sh builds it without the prefetching object, and runs
# nothing: the other units do not take options of pffft.c's source).
cmake_minimum_required(VERSION 3.18)
project(pffft_option_order LANGUAGES C)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(PFFFT_BUILD_TESTS ON CACHE BOOL "Build the float FFT tests" FORCE)
enable_testing()
option(
    T_SOURCE_MARCH
    "pffft.c and pffft_common.c for x86-64, the rest for x86-64-v3"
    OFF
)
if(T_SOURCE_MARCH)
    string(APPEND CMAKE_C_FLAGS " -march=x86-64-v3")
    add_subdirectory(../.. pffft)
    set_source_files_properties(
        ../../src/pffft.c
        ../../src/pffft_common.c
        TARGET_DIRECTORY PFFFT
        PROPERTIES COMPILE_OPTIONS -march=x86-64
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
