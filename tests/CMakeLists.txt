# SPDX-License-Identifier: GPL-2.0-or-later AND LicenseRef-PFFFT
# Modifications: Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
# Derived in part from tests/CMakeLists.txt of PFFFT
# (https://github.com/marton78/pffft).
# The file has no notice of its own there; those of PFFFT are:
# Copyright (c) 2020  Dario Mambro ( dario.mambro@gmail.com )
# Copyright (c) 2019  Hayati Ayguen ( h_ayguen@web.de )
# Copyright (c) 2013  Julien Pommier ( pommier@modartt.com )
# License terms and disclaimer: third_party/pffft/LicenseRef-PFFFT.txt
add_executable(test_pffft_float test_pffft.c)
pffft_target_options(test_pffft_float)
add_executable(test_pffft_accuracy_float test_pffft_accuracy.c)
pffft_target_options(test_pffft_accuracy_float)
add_executable(test_pffft_wide test_pffft_wide.c)
pffft_target_options(test_pffft_wide)
add_executable(test_fft_factors test_fft_factors.c)
pffft_target_options(test_fft_factors)
foreach(
    test
    IN
    ITEMS
        test_pffft_float
        test_pffft_accuracy_float
        test_pffft_wide
        test_fft_factors
)
    target_link_libraries(${test} PRIVATE PFFFT)
    target_include_directories(${test} PRIVATE ../src)
    add_test(NAME ${test} COMMAND ${test})
endforeach()
# test_pffft_accuracy_float and test_pffft_wide read the library's tuning
# switches and limits (pffft_pass_config.h, pffft_wide_select.h,
# pffft_split_select.h) to know which schedule and backend each setup must
# get: they compile with the library's own definitions, the private ones
# too (those a parent project or this file gives PFFFT alone, the build
# options among them), as test_setup_alloc, test_pffft_cpu_arm and
# test_pffft_accuracy_lines (below) do. The others of the list read none. test_pffft_pass_config and
# test_simd_unfused test the headers with definitions of their own, and
# do not take the library's.
foreach(test IN ITEMS test_pffft_accuracy_float test_pffft_wide)
    target_compile_definitions(
        ${test}
        PRIVATE $<TARGET_PROPERTY:PFFFT,COMPILE_DEFINITIONS>
    )
endforeach()
# and, with GCC and Clang, test_pffft_wide with its options (and its include
# directories, which a -include among them may need): with link-time
# optimization the instruction audit covers this program (isa_audit.cmake),
# whose own code then must be compiled for the library's instruction set,
# not for a parent project's
if(NOT MSVC)
    pffft_library_options(test_pffft_wide)
    target_include_directories(
        test_pffft_wide
        PRIVATE $<TARGET_PROPERTY:PFFFT,INCLUDE_DIRECTORIES>
    )
endif()
add_test(NAME test_pffft_simd_macros COMMAND test_pffft_float --test-simd)
# the setups on fake CPUs as on a CPU without the 8-lane backend (whose
# setup code a fake AVX2 CPU would run there): none with 8 lanes
add_test(
    NAME test_pffft_wide_without_wide
    COMMAND test_pffft_wide --without-wide
)
# the bounded mode of tests/run_emulated_cpu_tests.sh, natively too
add_test(NAME test_pffft_wide_emulated COMMAND test_pffft_wide --emulated)

# The alignment assertions of the public entries, in builds with assertions
# (skipped elsewhere and outside POSIX systems)
add_executable(test_align_asserts test_align_asserts.c)
pffft_target_options(test_align_asserts)
target_link_libraries(test_align_asserts PRIVATE PFFFT)
target_include_directories(test_align_asserts PRIVATE ../src)
if(UNIX)
    target_compile_definitions(
        test_align_asserts
        PRIVATE _DEFAULT_SOURCE=1 _DARWIN_C_SOURCE=1
    )
endif()
add_test(NAME test_align_asserts COMMAND test_align_asserts)
set_tests_properties(test_align_asserts PROPERTIES SKIP_RETURN_CODE 77)

# Buffers against inaccessible pages: accesses outside them (skipped where the
# system has no mmap())
add_executable(test_buffer_ends test_buffer_ends.c)
pffft_target_options(test_buffer_ends)
target_link_libraries(test_buffer_ends PRIVATE PFFFT)
target_include_directories(test_buffer_ends PRIVATE ../src)
if(UNIX)
    target_compile_definitions(
        test_buffer_ends
        PRIVATE _DEFAULT_SOURCE=1 _DARWIN_C_SOURCE=1
    )
endif()
add_test(NAME test_buffer_ends COMMAND test_buffer_ends)
set_tests_properties(test_buffer_ends PROPERTIES SKIP_RETURN_CODE 77)

# The accuracy A/B driver of benchmarks/, built here too so that every
# configuration compiles and runs it.
add_executable(test_fft_accuracy ../benchmarks/fft_accuracy.c)
pffft_target_options(test_fft_accuracy)
target_link_libraries(test_fft_accuracy PRIVATE PFFFT)
target_include_directories(test_fft_accuracy PRIVATE ../src .)
add_test(
    NAME fft_accuracy_smoke
    COMMAND test_fft_accuracy --max 320 --seeds 1
)

if(NOT WIN32)
    find_package(Threads)
    if(Threads_FOUND)
        target_compile_definitions(test_pffft_wide PRIVATE PFFFT_TEST_THREADS)
        target_link_libraries(test_pffft_wide PRIVATE Threads::Threads)
    endif()
endif()

# Exercise static pass functions under the same flags as the library.
add_executable(
    test_pffft_passes_float
    test_pffft_passes.c
    ../src/pffft_common.c
)
pffft_target_options(test_pffft_passes_float)
target_include_directories(
    test_pffft_passes_float
    PRIVATE $<TARGET_PROPERTY:PFFFT,INCLUDE_DIRECTORIES>
)
target_compile_definitions(
    test_pffft_passes_float
    PRIVATE $<TARGET_PROPERTY:PFFFT,COMPILE_DEFINITIONS>
)
pffft_library_options(test_pffft_passes_float)
if(UNIX AND NOT APPLE)
    target_link_libraries(test_pffft_passes_float PRIVATE m)
endif()
pffft_link_backend_objects(test_pffft_passes_float)
if(TARGET pffft_wide_object)
    target_compile_definitions(test_pffft_wide PRIVATE PFFFT_WIDE_TU=1)
endif()
add_test(NAME test_pffft_passes_float COMMAND test_pffft_passes_float)

# The line-store transforms with their counters (PFFFT_TEST_HOOKS): the
# library's sources again, as an instrumented library of the tests only,
# so that the library itself has no counter, and test_pffft_accuracy's
# line-store checks run on it (T_LINES_ONLY), where they can see each
# line-store form run. Wherever the library compiles pffft_lines_tu.c;
# elsewhere the test is built against the library itself, which has no
# line stores. Without them (other targets and backends too) the test
# exits 77 (skipped), or fails with PFFFT_TEST_REQUIRE_LINES=1: it is
# always there for ctest to run.
if(TARGET pffft_lines_object)
    add_library(
        pffft_lines_instrumented
        STATIC
        ../src/pffft.c
        ../src/pffft_common.c
        ../src/pffft_lines_tu.c
    )
    pffft_target_options(pffft_lines_instrumented)
    # pffft_lines_tu.c is a translation unit of its own: in one with pffft.c
    # (a unity build) the include guards would leave its transforms out
    set_target_properties(pffft_lines_instrumented PROPERTIES UNITY_BUILD OFF)
    # the library's other objects, except its line-store one, which this
    # target compiles itself (8-lane objects exist only with MSVC, which
    # has no line stores)
    pffft_add_short_source(pffft_lines_instrumented)
    foreach(object IN ITEMS pffft_prefetch_object pffft_v3_object)
        if(TARGET ${object})
            target_sources(
                pffft_lines_instrumented
                PRIVATE $<TARGET_OBJECTS:${object}>
            )
        endif()
    endforeach()
    target_include_directories(
        pffft_lines_instrumented
        PRIVATE $<TARGET_PROPERTY:PFFFT,INCLUDE_DIRECTORIES>
    )
    target_compile_definitions(
        pffft_lines_instrumented
        PRIVATE $<TARGET_PROPERTY:PFFFT,COMPILE_DEFINITIONS> PFFFT_TEST_HOOKS=1
    )
    # the library's options, as its line-store object has them
    pffft_variant_options(pffft_lines_instrumented)
endif()
add_executable(test_pffft_accuracy_lines test_pffft_accuracy.c)
pffft_target_options(test_pffft_accuracy_lines)
target_include_directories(
    test_pffft_accuracy_lines
    PRIVATE ../src $<TARGET_PROPERTY:PFFFT,INTERFACE_INCLUDE_DIRECTORIES>
)
target_compile_definitions(
    test_pffft_accuracy_lines
    PRIVATE T_LINES_ONLY=1 $<TARGET_PROPERTY:PFFFT,COMPILE_DEFINITIONS>
)
if(TARGET pffft_lines_instrumented)
    target_link_libraries(
        test_pffft_accuracy_lines
        PRIVATE pffft_lines_instrumented
    )
    if(UNIX AND NOT APPLE)
        target_link_libraries(test_pffft_accuracy_lines PRIVATE m)
    endif()
else()
    target_link_libraries(test_pffft_accuracy_lines PRIVATE PFFFT)
endif()
add_test(NAME test_pffft_accuracy_lines COMMAND test_pffft_accuracy_lines)
set_tests_properties(test_pffft_accuracy_lines PROPERTIES SKIP_RETURN_CODE 77)

# The [re | im] kernels of the 4-lane FMA transforms with their counters
# (PFFFT_V3_RI_HOOKS): the library's sources again, as an instrumented
# library of the tests only, so that the library itself has no counter,
# and test_pffft_accuracy_v3ri (T_V3_RI_ONLY) runs on it, where it can see
# each kernel run. pffft_v3_tu.c is an object of its own, with the variant
# options of the library's (and /arch:AVX2 with MSVC, which the library's
# gives it as a property of the source file in the top directory);
# pffft.c and pffft_common.c take the library's options, without IPO, as
# pffft_lines_instrumented. It links the library's other variant objects.
# Wherever the library compiles pffft_v3_tu.c; elsewhere the test is built
# against the library itself and exits 77 (skipped), or fails with
# PFFFT_TEST_REQUIRE_V3=1, as it does where the 4-lane FMA transforms do
# not run (a fused baseline, a CPU without them).
if(TARGET pffft_v3_object)
    add_library(pffft_v3_ri_object OBJECT ../src/pffft_v3_tu.c)
    pffft_target_options(pffft_v3_ri_object)
    target_compile_definitions(
        pffft_v3_ri_object
        PRIVATE $<TARGET_PROPERTY:PFFFT,COMPILE_DEFINITIONS> PFFFT_V3_RI_HOOKS=1
    )
    target_include_directories(
        pffft_v3_ri_object
        PRIVATE $<TARGET_PROPERTY:PFFFT,INCLUDE_DIRECTORIES>
    )
    pffft_variant_options(pffft_v3_ri_object)
    if(PFFFT_MSVC_X64)
        target_compile_options(pffft_v3_ri_object PRIVATE /arch:AVX2)
    endif()
    add_library(
        pffft_v3_instrumented
        STATIC
        ../src/pffft.c
        ../src/pffft_common.c
        $<TARGET_OBJECTS:pffft_v3_ri_object>
    )
    pffft_target_options(pffft_v3_instrumented)
    set_target_properties(pffft_v3_instrumented PROPERTIES UNITY_BUILD OFF)
    pffft_add_short_source(pffft_v3_instrumented)
    foreach(
        object
        IN
        ITEMS pffft_prefetch_object pffft_lines_object pffft_wide_object
    )
        if(TARGET ${object})
            target_sources(
                pffft_v3_instrumented
                PRIVATE $<TARGET_OBJECTS:${object}>
            )
        endif()
    endforeach()
    target_include_directories(
        pffft_v3_instrumented
        PRIVATE $<TARGET_PROPERTY:PFFFT,INCLUDE_DIRECTORIES>
    )
    target_compile_definitions(
        pffft_v3_instrumented
        PRIVATE $<TARGET_PROPERTY:PFFFT,COMPILE_DEFINITIONS> PFFFT_V3_RI_HOOKS=1
    )
    pffft_variant_options(pffft_v3_instrumented)
endif()
add_executable(test_pffft_accuracy_v3ri test_pffft_accuracy.c)
pffft_target_options(test_pffft_accuracy_v3ri)
target_include_directories(
    test_pffft_accuracy_v3ri
    PRIVATE ../src $<TARGET_PROPERTY:PFFFT,INTERFACE_INCLUDE_DIRECTORIES>
)
target_compile_definitions(
    test_pffft_accuracy_v3ri
    PRIVATE T_V3_RI_ONLY=1 $<TARGET_PROPERTY:PFFFT,COMPILE_DEFINITIONS>
)
if(TARGET pffft_v3_instrumented)
    target_link_libraries(
        test_pffft_accuracy_v3ri
        PRIVATE pffft_v3_instrumented
    )
    # its test entries (pffft_internal_v3_ri_pass()) are there
    target_compile_definitions(test_pffft_accuracy_v3ri PRIVATE T_V3_RI_HOOKS=1)
    if(UNIX AND NOT APPLE)
        target_link_libraries(test_pffft_accuracy_v3ri PRIVATE m)
    endif()
else()
    target_link_libraries(test_pffft_accuracy_v3ri PRIVATE PFFFT)
endif()
add_test(NAME test_pffft_accuracy_v3ri COMMAND test_pffft_accuracy_v3ri)
set_tests_properties(test_pffft_accuracy_v3ri PROPERTIES SKIP_RETURN_CODE 77)

# The lines that the prefetching passes store to and prefetch: the test
# compiles their unit itself, with macros that record both
# (test_prefetch_lines.c), next to the library's other sources and objects.
if(TARGET pffft_prefetch_object)
    add_executable(
        test_prefetch_lines
        test_prefetch_lines.c
        ../src/pffft.c
        ../src/pffft_common.c
    )
    pffft_target_options(test_prefetch_lines)
    # the unit's transforms and pffft.c's cannot share a translation unit
    set_target_properties(test_prefetch_lines PROPERTIES UNITY_BUILD OFF)
    pffft_add_short_source(test_prefetch_lines)
    foreach(
        object
        IN
        ITEMS pffft_lines_object pffft_v3_object pffft_wide_object
    )
        if(TARGET ${object})
            target_sources(
                test_prefetch_lines
                PRIVATE $<TARGET_OBJECTS:${object}>
            )
        endif()
    endforeach()
    target_include_directories(
        test_prefetch_lines
        PRIVATE $<TARGET_PROPERTY:PFFFT,INCLUDE_DIRECTORIES>
    )
    target_compile_definitions(
        test_prefetch_lines
        PRIVATE $<TARGET_PROPERTY:PFFFT,COMPILE_DEFINITIONS>
    )
    pffft_variant_options(test_prefetch_lines)
    if(UNIX AND NOT APPLE)
        target_link_libraries(test_prefetch_lines PRIVATE m)
    endif()
    add_test(NAME test_prefetch_lines COMMAND test_prefetch_lines)
    set_tests_properties(test_prefetch_lines PROPERTIES SKIP_RETURN_CODE 77)
endif()

# Buffers in the caller's structs, with the library compiled together with
# the caller (test_struct_buffers.c): included into the test (unity) with
# every compiler, and linked with link-time optimization with GCC, the
# compiler that miscompiled these callers. The _scalar4 targets compile the
# four-lane scalar code whatever the build selects, so that every job runs
# it; the others compile the build's own backend, with the library's
# definitions and options (pffft_struct_buffers_test(), CMakeLists.txt).
foreach(variant IN ITEMS "" _scalar4)
    add_executable(
        test_struct_buffers${variant}
        test_struct_buffers.c
        ../src/pffft_common.c
    )
    target_compile_definitions(test_struct_buffers${variant} PRIVATE T_UNITY=1)
    if(variant STREQUAL "_scalar4")
        pffft_struct_buffers_test(test_struct_buffers${variant} ON)
    else()
        pffft_struct_buffers_test(test_struct_buffers${variant} OFF)
    endif()
endforeach()

# Only in the one case the build can vouch for: this project built on its
# own (a parent project's options, such as -fno-lto, would apply to the
# targets too), a single-configuration generator with CMAKE_BUILD_TYPE set,
# GCC, no CMake unity build (which would merge the test with the library
# sources), and an executable of two LTO objects that links with that
# configuration's compiler and linker flags and linker type (LLD, for one,
# cannot read GCC's LTO objects). Elsewhere the targets are left out; the
# unity targets above test the same cases in every build.
get_property(pffft_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
set(pffft_lto_links FALSE)
if(
    CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR
    AND NOT pffft_multi_config
    AND CMAKE_BUILD_TYPE
    AND CMAKE_C_COMPILER_ID STREQUAL "GNU"
    AND CMAKE_C_COMPILE_OPTIONS_IPO
    AND NOT CMAKE_UNITY_BUILD
)
    string(TOUPPER "${CMAKE_BUILD_TYPE}" pffft_config)
    set(pffft_lto_probe "${CMAKE_CURRENT_BINARY_DIR}/lto_probe")
    file(
        WRITE "${pffft_lto_probe}/main.c"
        "int pffft_lto_probe_value(void);\nint main(void) { return pffft_lto_probe_value(); }\n"
    )
    file(
        WRITE "${pffft_lto_probe}/value.c"
        "int pffft_lto_probe_value(void);\nint pffft_lto_probe_value(void) { return 0; }\n"
    )
    # an executable, built in this configuration (its CMAKE_C_FLAGS_<CONFIG>
    # reach compile and link, as for the targets) with CMake's own IPO
    set(pffft_saved_target_type "${CMAKE_TRY_COMPILE_TARGET_TYPE}")
    set(pffft_saved_configuration "${CMAKE_TRY_COMPILE_CONFIGURATION}")
    set(CMAKE_TRY_COMPILE_TARGET_TYPE EXECUTABLE)
    set(CMAKE_TRY_COMPILE_CONFIGURATION "${CMAKE_BUILD_TYPE}")
    try_compile(
        pffft_lto_links
        "${pffft_lto_probe}/build"
        SOURCES "${pffft_lto_probe}/main.c" "${pffft_lto_probe}/value.c"
        CMAKE_FLAGS
            "-DCMAKE_LINKER_TYPE=${CMAKE_LINKER_TYPE}"
            "-DCMAKE_EXE_LINKER_FLAGS_${pffft_config}=${CMAKE_EXE_LINKER_FLAGS_${pffft_config}}"
            "-DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON"
        OUTPUT_VARIABLE pffft_lto_output
    )
    set(CMAKE_TRY_COMPILE_TARGET_TYPE "${pffft_saved_target_type}")
    set(CMAKE_TRY_COMPILE_CONFIGURATION "${pffft_saved_configuration}")
    # the check must have compiled with LTO, or it proves nothing
    if(pffft_lto_links AND NOT pffft_lto_output MATCHES "-flto")
        set(pffft_lto_links FALSE)
    endif()
endif()
if(pffft_lto_links)
    foreach(variant IN ITEMS "" _scalar4)
        set(target test_struct_buffers${variant}_lto)
        add_executable(
            ${target}
            test_struct_buffers.c
            ../src/pffft.c
            ../src/pffft_common.c
        )
        # on whatever CMAKE_INTERPROCEDURAL_OPTIMIZATION_<CONFIG> says:
        # without LTO these tests would pass without testing anything
        set_target_properties(
            ${target}
            PROPERTIES
                INTERPROCEDURAL_OPTIMIZATION ON
                INTERPROCEDURAL_OPTIMIZATION_${pffft_config} ON
                UNITY_BUILD OFF
        )
        if(variant STREQUAL "_scalar4")
            pffft_struct_buffers_test(${target} ON)
        else()
            pffft_struct_buffers_test(${target} OFF)
        endif()
    endforeach()
else()
    message(
        STATUS
        "test_struct_buffers*_lto: left out (they need a top-level single-configuration GCC build with a build type, no unity build, and a linker for GCC's LTO objects)"
    )
endif()

# twiddle_cos_sin() in every rounding mode (test_pffft_passes.c --twiddles):
# the same source with floating-point semantics that keep the rounding mode
# set at run time, where the compiler supports them for the target with
# warnings as errors (Clang diagnoses -frounding-math as unsupported on
# 32-bit Arm, for one); the default-mode cases run in test_pffft_passes_float
# everywhere
if(MSVC)
    set(pffft_strict_fp_flags /fp:strict)
    set(pffft_strict_fp_werror /WX)
elseif(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    set(pffft_strict_fp_flags -frounding-math -fno-fast-math)
    set(pffft_strict_fp_werror -Werror)
endif()
if(DEFINED pffft_strict_fp_flags)
    include(CheckCSourceCompiles)
    list(JOIN pffft_strict_fp_flags " " pffft_strict_fp_joined)
    set(CMAKE_REQUIRED_FLAGS
        "${pffft_strict_fp_joined} ${pffft_strict_fp_werror}"
    )
    if(UNIX AND NOT APPLE)
        set(CMAKE_REQUIRED_LIBRARIES m)
    endif()
    check_c_source_compiles(
        "
    #include <fenv.h>
    #include <math.h>
    int main(void) {
        volatile double x = 0.5;
        (void)fesetround(FE_UPWARD);
        return (int)(cos(x) * 0.0);
    }
  "
        PFFFT_STRICT_FP_SUPPORTED
    )
    unset(CMAKE_REQUIRED_FLAGS)
    unset(CMAKE_REQUIRED_LIBRARIES)
endif()
if(PFFFT_STRICT_FP_SUPPORTED)
    add_executable(
        test_pffft_twiddles_strict
        test_pffft_passes.c
        ../src/pffft_common.c
    )
    pffft_target_options(test_pffft_twiddles_strict)
    target_include_directories(
        test_pffft_twiddles_strict
        PRIVATE $<TARGET_PROPERTY:PFFFT,INCLUDE_DIRECTORIES>
    )
    target_compile_definitions(
        test_pffft_twiddles_strict
        PRIVATE $<TARGET_PROPERTY:PFFFT,COMPILE_DEFINITIONS> T_STRICT_FP=1
    )
    pffft_library_options(test_pffft_twiddles_strict)
    target_compile_options(
        test_pffft_twiddles_strict
        PRIVATE ${pffft_strict_fp_flags}
    )
    if(UNIX AND NOT APPLE)
        target_link_libraries(test_pffft_twiddles_strict PRIVATE m)
    endif()
    pffft_link_backend_objects(test_pffft_twiddles_strict)
    add_test(
        NAME test_pffft_twiddles_strict
        COMMAND test_pffft_twiddles_strict --twiddles
    )
endif()

add_executable(test_pffft_pass_config test_pffft_pass_config.c)
pffft_target_options(test_pffft_pass_config)
target_include_directories(test_pffft_pass_config PRIVATE ../src)
add_test(NAME test_pffft_pass_config COMMAND test_pffft_pass_config)

# Fixture systems for the Arm CPU class tests (src/pffft_cpu_arm.h): for
# each, the 'possible' CPU list ("-" for none) and cpu:midr entries, the
# midr_el1 file of each CPU ("none": its directory without the file,
# "empty": an empty file). nulbyte and full are written by test_pffft_cpu_arm.
set(arm_fixtures "${CMAKE_CURRENT_BINARY_DIR}/arm_cpu_fixtures")
set(a53 0x00000000410fd034)
set(a55 0x00000000412fd050)
set(a72 0x00000000410fd083)
set(arm_fixture_a53
    "0-3\n"
    0:${a53}
    1:${a53}
    2:${a53}
    3:${a53}
)
set(arm_fixture_a55
    "0-3\n"
    0:${a55}
    1:${a55}
    2:${a55}
    3:${a55}
)
set(arm_fixture_mixed
    "0-3\n"
    0:${a53}
    1:${a53}
    2:${a72}
    3:${a72}
)
set(arm_fixture_offline
    "0-3\n"
    0:${a53}
    1:${a53}
    2:${a53}
    3:none
)
set(arm_fixture_sparse
    "0-2,8\n"
    0:${a53}
    1:${a53}
    2:${a53}
    8:${a72}
)
set(arm_fixture_empty "0-1\n" 0:${a53} 1:empty)
set(arm_fixture_garbage "0-1\nx" 0:${a53} 1:${a53})
set(arm_fixture_nulbyte - 0:none)
set(arm_fixture_full - 0:none)
foreach(
    name
    IN
    ITEMS a53 a55 mixed offline sparse empty garbage nulbyte full
)
    set(dir "${arm_fixtures}/${name}")
    set(entries ${arm_fixture_${name}})
    list(POP_FRONT entries possible)
    file(REMOVE_RECURSE "${dir}")
    file(MAKE_DIRECTORY "${dir}")
    # file(CONFIGURE) writes the LF line ends of sysfs on every platform
    # (file(WRITE) writes CRLF on Windows)
    if(NOT possible STREQUAL "-")
        file(
            CONFIGURE
            OUTPUT "${dir}/possible"
            CONTENT "${possible}"
            NEWLINE_STYLE UNIX
        )
    endif()
    foreach(entry IN LISTS entries)
        string(REPLACE ":" ";" parts "${entry}")
        list(GET parts 0 cpu)
        list(GET parts 1 midr)
        set(id "${dir}/cpu${cpu}/regs/identification")
        file(MAKE_DIRECTORY "${id}")
        if(midr STREQUAL "empty")
            file(WRITE "${id}/midr_el1" "")
        elseif(NOT midr STREQUAL "none")
            file(
                CONFIGURE
                OUTPUT "${id}/midr_el1"
                CONTENT "${midr}\n"
                NEWLINE_STYLE UNIX
            )
        endif()
    endforeach()
endforeach()

# _GNU_SOURCE for the system calls of pffft_cpu_arm.h's Linux readers (see
# pffft.c), whatever the flags of the build make of it: one group, of which
# CMake drops no part that a parent project's options have too
set(pffft_gnu_source
    "$<$<PLATFORM_ID:Linux,Android>:SHELL:-U_GNU_SOURCE -D_GNU_SOURCE=1>"
)
add_executable(test_pffft_cpu_arm test_pffft_cpu_arm.c)
pffft_target_options(test_pffft_cpu_arm)
target_compile_options(test_pffft_cpu_arm PRIVATE "${pffft_gnu_source}")
target_link_libraries(test_pffft_cpu_arm PRIVATE PFFFT)
target_include_directories(test_pffft_cpu_arm PRIVATE ../src)
target_compile_definitions(
    test_pffft_cpu_arm
    PRIVATE
        $<TARGET_PROPERTY:PFFFT,COMPILE_DEFINITIONS>
        "T_ARM_FIXTURES=\"${arm_fixtures}\""
)
if(Threads_FOUND)
    target_compile_definitions(test_pffft_cpu_arm PRIVATE PFFFT_TEST_THREADS)
    target_link_libraries(test_pffft_cpu_arm PRIVATE Threads::Threads)
endif()
add_test(NAME test_pffft_cpu_arm COMMAND test_pffft_cpu_arm)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(test_setup_alloc test_setup_alloc.c)
    pffft_target_options(test_setup_alloc)
    target_link_libraries(test_setup_alloc PRIVATE PFFFT)
    target_include_directories(test_setup_alloc PRIVATE ../src)
    # the library's definitions tell the test whether the build has the
    # Arm CPU probe
    target_compile_definitions(
        test_setup_alloc
        PRIVATE $<TARGET_PROPERTY:PFFFT,COMPILE_DEFINITIONS>
    )
    target_link_options(
        test_setup_alloc
        PRIVATE
            -Wl,--wrap=malloc
            -Wl,--wrap=calloc
            -Wl,--wrap=free
            -Wl,--wrap=syscall
    )
    target_compile_options(
        test_setup_alloc
        PRIVATE -fno-lto "${pffft_gnu_source}"
    )
    add_test(NAME test_setup_alloc COMMAND test_setup_alloc)
    # the setups' CPU class on fixture systems: the expected class (in
    # builds with the Arm CPU probe)
    foreach(
        case
        IN
        ITEMS a53:1 a55:1 mixed:0 offline:0 sparse:0
    )
        string(REPLACE ":" ";" parts "${case}")
        list(GET parts 0 name)
        list(GET parts 1 cls)
        add_test(
            NAME test_setup_arm_${name}
            COMMAND test_setup_alloc "${arm_fixtures}/${name}" ${cls}
        )
        # skipped where the build has no Arm CPU probe
        set_tests_properties(
            test_setup_arm_${name}
            PROPERTIES SKIP_RETURN_CODE 77
        )
    endforeach()
endif()

if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
    add_executable(test_simd_unfused test_simd_unfused.c)
    pffft_target_options(test_simd_unfused)
    target_include_directories(test_simd_unfused PRIVATE ../src)
    # PFFFT_DISABLE_FMA and assertions: set by the source itself
    target_compile_options(test_simd_unfused PRIVATE -ffp-contract=off)
    if(PFFFT_USE_SCALAR_VECT)
        target_compile_definitions(
            test_simd_unfused
            PRIVATE PFFFT_SCALVEC_ENABLED=1
        )
    endif()
    if(NOT PFFFT_USE_SIMD)
        target_compile_definitions(
            test_simd_unfused
            PRIVATE PFFFT_SIMD_DISABLE=1
        )
    endif()
    add_test(NAME test_simd_unfused COMMAND test_simd_unfused)
    set_tests_properties(test_simd_unfused PROPERTIES SKIP_RETURN_CODE 77)
endif()

find_package(Python3 3.8 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(
        NAME wide_size_table_selftest
        COMMAND
            ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/../tools/wide_size_table.py --self-test
    )
    add_test(
        NAME arm_bench_report_selftest
        COMMAND
            ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/../tools/test_arm_bench_report.py
    )
    include(isa_audit.cmake)
endif()
