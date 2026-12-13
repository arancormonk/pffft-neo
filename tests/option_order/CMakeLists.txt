# SPDX-License-Identifier: GPL-2.0-or-later
# A parent project whose options reach the library two ways: a directory
# option (add_compile_options()) and an earlier one of PFFFT's own
# (target_compile_options(BEFORE)). The targets that compile the library's
# code, or code linked with it (its variant objects, the tests that compile
# pffft.c themselves), must get PFFFT's options in PFFFT's order
# (pffft_library_options(), pffft_variant_options() in CMakeLists.txt):
# check_options.py compares their compile commands with pffft.c's, and the
# build must link. tools/quality.sh builds and checks it with GCC or Clang
# on x86-64.
cmake_minimum_required(VERSION 3.18)
project(pffft_option_order LANGUAGES C)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(PFFFT_BUILD_TESTS ON CACHE BOOL "Build the float FFT tests" FORCE)
enable_testing()
add_compile_options(-march=x86-64)
add_subdirectory(../.. pffft)
# PFFFT compiles with -march=x86-64-v3 -march=x86-64: the second decides
target_compile_options(PFFFT BEFORE PRIVATE -march=x86-64-v3)
