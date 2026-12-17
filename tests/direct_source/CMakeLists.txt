# SPDX-License-Identifier: GPL-2.0-or-later
# A project that compiles src/pffft.c and src/pffft_common.c itself, as
# applications that embed the library do: none of its other translation
# units and none of its CMake definitions, so a reference of pffft.c to one
# of those units does not link. With C flags whose baseline has AVX2 and
# FMA (-march=x86-64-v3, MSVC's /arch:AVX2), pffft.c then compiles the copy
# of the 4-lane transforms with the 256-bit kernels of the last complex pass
# itself (PFFFT_V3_INCLUDED): test_direct_v3ri counts their calls
# (PFFFT_V3_RI_HOOKS), and fails where there are none with
# PFFFT_TEST_REQUIRE_V3=1 in the environment. With MSVC, pffft has the
# 8-lane backend in a unit of its own, pffft_wide_tu.c, as those applications
# compile it, and pffft_counted in pffft.c. tools/quality.sh and the CI jobs
# with such flags build and run it.
cmake_minimum_required(VERSION 3.18)
project(pffft_direct_source LANGUAGES C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
enable_testing()

foreach(hooks IN ITEMS "" _counted)
    add_library(pffft${hooks} STATIC ../../src/pffft.c ../../src/pffft_common.c)
    target_include_directories(
        pffft${hooks}
        PUBLIC ../../include ../../include/pffft ../../src
    )
    target_compile_definitions(pffft${hooks} PUBLIC PFFFT_STATIC_DEFINE)
    if(UNIX AND NOT APPLE)
        target_link_libraries(pffft${hooks} PUBLIC m)
    endif()
endforeach()
target_compile_definitions(pffft_counted PRIVATE PFFFT_V3_RI_HOOKS=1)
if(MSVC)
    target_sources(pffft PRIVATE ../../src/pffft_wide_tu.c)
    # (for test_direct_wide too, whose rules for the CPU are the library's)
    target_compile_definitions(pffft PUBLIC PFFFT_WIDE_TU=1)
    set_source_files_properties(
        ../../src/pffft_wide_tu.c
        PROPERTIES COMPILE_OPTIONS "/arch:AVX2"
    )
endif()

add_executable(test_direct_float ../test_pffft.c)
add_executable(test_direct_wide ../test_pffft_wide.c)
add_executable(test_direct_v3ri ../test_pffft_accuracy.c)
target_compile_definitions(
    test_direct_v3ri
    PRIVATE T_V3_RI_ONLY=1 T_V3_RI_HOOKS=1
)
target_link_libraries(test_direct_float PRIVATE pffft)
target_link_libraries(test_direct_wide PRIVATE pffft)
target_link_libraries(test_direct_v3ri PRIVATE pffft_counted)
if(MSVC)
    foreach(
        target
        IN
        ITEMS
            pffft
            pffft_counted
            test_direct_float
            test_direct_wide
            test_direct_v3ri
    )
        target_compile_definitions(
            ${target}
            PRIVATE _CRT_SECURE_NO_WARNINGS _USE_MATH_DEFINES
        )
    endforeach()
endif()
foreach(test IN ITEMS test_direct_float test_direct_wide test_direct_v3ri)
    add_test(NAME ${test} COMMAND ${test})
endforeach()
set_tests_properties(test_direct_v3ri PROPERTIES SKIP_RETURN_CODE 77)
