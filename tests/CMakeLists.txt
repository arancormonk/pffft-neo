# SPDX-License-Identifier: GPL-2.0-or-later AND LicenseRef-PFFFT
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
add_test(NAME test_pffft_simd_macros COMMAND test_pffft_float --test-simd)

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

# test_pffft_wide checks that the prefetching passes are there or not
if(PFFFT_DISABLE_PREFETCH)
    target_compile_definitions(test_pffft_wide PRIVATE PFFFT_DISABLE_PREFETCH=1)
endif()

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
target_compile_options(
    test_pffft_passes_float
    PRIVATE $<TARGET_PROPERTY:PFFFT,COMPILE_OPTIONS>
)
if(UNIX AND NOT APPLE)
    target_link_libraries(test_pffft_passes_float PRIVATE m)
endif()
if(TARGET pffft_prefetch_object)
    target_sources(
        test_pffft_passes_float
        PRIVATE $<TARGET_OBJECTS:pffft_prefetch_object>
    )
endif()
if(TARGET pffft_wide_object)
    target_sources(
        test_pffft_passes_float
        PRIVATE $<TARGET_OBJECTS:pffft_wide_object>
    )
    target_compile_definitions(test_pffft_wide PRIVATE PFFFT_WIDE_TU=1)
endif()
add_test(NAME test_pffft_passes_float COMMAND test_pffft_passes_float)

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
    target_compile_options(
        test_pffft_twiddles_strict
        PRIVATE $<TARGET_PROPERTY:PFFFT,COMPILE_OPTIONS>
    )
    target_compile_options(
        test_pffft_twiddles_strict
        PRIVATE ${pffft_strict_fp_flags}
    )
    if(UNIX AND NOT APPLE)
        target_link_libraries(test_pffft_twiddles_strict PRIVATE m)
    endif()
    if(TARGET pffft_prefetch_object)
        target_sources(
            test_pffft_twiddles_strict
            PRIVATE $<TARGET_OBJECTS:pffft_prefetch_object>
        )
    endif()
    if(TARGET pffft_wide_object)
        target_sources(
            test_pffft_twiddles_strict
            PRIVATE $<TARGET_OBJECTS:pffft_wide_object>
        )
    endif()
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

add_executable(test_pffft_cpu_arm test_pffft_cpu_arm.c)
pffft_target_options(test_pffft_cpu_arm)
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
        PRIVATE -Wl,--wrap=malloc -Wl,--wrap=free -Wl,--wrap=syscall
    )
    target_compile_options(test_setup_alloc PRIVATE -UNDEBUG -fno-lto)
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
    target_compile_definitions(test_simd_unfused PRIVATE PFFFT_DISABLE_FMA=1)
    target_compile_options(test_simd_unfused PRIVATE -ffp-contract=off -UNDEBUG)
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
