# SPDX-License-Identifier: GPL-2.0-or-later
cmake_minimum_required(VERSION 3.18)
project(pffft_benchmarks LANGUAGES C CXX)

# Use the same driver when comparing different library checkouts.
set(PFFFT_SOURCE_DIR
    "${CMAKE_CURRENT_LIST_DIR}/.."
    CACHE PATH
    "pffft-neo source directory"
)
add_subdirectory("${PFFFT_SOURCE_DIR}" pffft)
add_executable(bench_fft bench_fft.cpp)
target_compile_features(bench_fft PRIVATE cxx_std_11)
target_link_libraries(bench_fft PRIVATE PFFFT::PFFFT)

# Layout control for tools/bench_compare.py --pads: bench_fft-padN links N
# bytes of code between the driver and the library, which moves the library's
# code. Every executable of the family writes a linker map, and the manifest
# names them for the tool, which checks where the linker put the code.
option(
    PFFFT_BENCH_PADS
    "Also build bench_fft-padN with the library's code moved (Linux, GCC or Clang)"
    OFF
)
set(pads_manifest "${CMAKE_CURRENT_BINARY_DIR}/bench_fft-pads.txt")
if(PFFFT_BENCH_PADS)
    get_property(multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    set(pads_supported TRUE)
    foreach(lang C CXX)
        if(
            NOT CMAKE_${lang}_COMPILER_ID MATCHES "^(GNU|Clang)$"
            OR CMAKE_${lang}_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC"
        )
            set(pads_supported FALSE)
        endif()
    endforeach()
    if(
        NOT pads_supported
        OR NOT CMAKE_SYSTEM_NAME STREQUAL "Linux"
        OR NOT CMAKE_EXECUTABLE_FORMAT STREQUAL "ELF"
        OR NOT CMAKE_CURRENT_BINARY_DIR STREQUAL CMAKE_BINARY_DIR
        OR multi_config
        OR CMAKE_RUNTIME_OUTPUT_DIRECTORY
    )
        message(
            FATAL_ERROR
            "PFFFT_BENCH_PADS needs Linux (ELF) with GCC or Clang as C and C++ "
            "compiler, benchmarks/ as the top-level project, a single-configuration "
            "generator and the executables in the build directory"
        )
    endif()
    enable_language(ASM)
    set(manifest
        "archive\t$<TARGET_FILE:PFFFT>\nlinkdir\t${CMAKE_BINARY_DIR}\n"
    )
    # Pad 0 is bench_fft itself. Over the eight pads, bits 4-6 take every value,
    # and each of bits 4-10 is set in four pads and balanced against the others.
    set(pads
        480
        720
        816
        1136
        1424
        1696
        1856
    )
    foreach(pad IN ITEMS 0 ${pads})
        if(pad EQUAL 0)
            set(target bench_fft)
        else()
            set(target bench_fft-pad${pad})
            # The driver first, then the pad, then the library: the order of
            # a target's own sources is the link order.
            add_executable(${target} bench_fft.cpp layout_pad.S)
            target_compile_features(${target} PRIVATE cxx_std_11)
            target_compile_definitions(
                ${target}
                PRIVATE "$<$<COMPILE_LANGUAGE:ASM>:PFFFT_BENCH_PAD=${pad}>"
            )
            target_link_libraries(${target} PRIVATE PFFFT::PFFFT)
        endif()
        target_link_options(
            ${target}
            PRIVATE "LINKER:-Map=$<TARGET_FILE:${target}>.map"
        )
        string(
            APPEND manifest
            "exe\t${pad}\t$<TARGET_FILE:${target}>\t$<TARGET_FILE:${target}>.map\t"
            "$<JOIN:$<TARGET_OBJECTS:${target}>,\t>\n"
        )
    endforeach()
    file(GENERATE OUTPUT "${pads_manifest}" CONTENT "${manifest}")
else()
    # A tree switched back to OFF keeps its old variants; without the
    # manifest, --pads refuses it.
    file(REMOVE "${pads_manifest}")
endif()

enable_testing()
add_test(
    NAME benchmark_smoke
    COMMAND bench_fft real pipeline 96 1 0.002
)

# The accuracy A/B driver; tools/accuracy_compare.py runs two builds of it.
# Its reference and helpers come from this tree's tests, the internal header
# from the library it is built against.
add_executable(fft_accuracy fft_accuracy.c)
target_compile_features(fft_accuracy PRIVATE c_std_99)
target_include_directories(
    fft_accuracy
    PRIVATE "${PFFFT_SOURCE_DIR}/src" "${CMAKE_CURRENT_LIST_DIR}/../tests"
)
target_link_libraries(fft_accuracy PRIVATE PFFFT::PFFFT)
add_test(
    NAME accuracy_smoke
    COMMAND fft_accuracy --max 512 --seeds 1
)
find_package(Python3 3.8 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    set(tools "${CMAKE_CURRENT_LIST_DIR}/../tools")
    add_test(
        NAME accuracy_compare_smoke
        COMMAND
            Python3::Interpreter "${tools}/accuracy_compare.py"
            $<TARGET_FILE:fft_accuracy> $<TARGET_FILE:fft_accuracy> --bits --max
            1024 --jobs 2
    )
    add_test(
        NAME accuracy_compare_selftest
        COMMAND Python3::Interpreter "${tools}/test_accuracy_compare.py"
    )
    add_test(
        NAME bench_compare_selftest
        COMMAND Python3::Interpreter "${tools}/test_bench_compare.py"
    )
endif()
