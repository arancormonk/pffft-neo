# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
cmake_minimum_required(VERSION 3.18)
project(pffft_benchmarks LANGUAGES C CXX)

# Use the same driver when comparing different library checkouts.
set(PFFFT_SOURCE_DIR
    "${CMAKE_CURRENT_LIST_DIR}/.."
    CACHE PATH
    "pffft-neo source directory"
)
add_subdirectory("${PFFFT_SOURCE_DIR}" pffft)

# Layout control for tools/bench_compare.py --pads: bench_fft-padN links N
# bytes of code between the driver and the library, which moves the library's
# code. Every executable of the family links the same driver object and writes
# a linker map, and the manifest names them for the tool, which checks where
# the linker put the code.
option(
    PFFFT_BENCH_PADS
    "Also build bench_fft-padN with the library's code moved (Linux, GCC or Clang)"
    OFF
)
set(pads_manifest "${CMAKE_CURRENT_BINARY_DIR}/bench_fft-pads.txt")
if(NOT PFFFT_BENCH_PADS)
    add_executable(bench_fft bench_fft.cpp)
    target_compile_features(bench_fft PRIVATE cxx_std_11)
    target_link_libraries(bench_fft PRIVATE PFFFT::PFFFT)
    # the internal header of the library it is built against (BACKEND requests)
    target_include_directories(bench_fft PRIVATE "${PFFFT_SOURCE_DIR}/src")
    # A tree switched back to OFF keeps its old variants; without the
    # manifest, --pads refuses it.
    file(REMOVE "${pads_manifest}")
else()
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
    # The manifest and the maps lie beside the executables in the build
    # directory, which is also where the linker runs.
    get_cmake_property(variables VARIABLES)
    foreach(variable IN LISTS variables)
        if(
            variable
                MATCHES
                "^(CMAKE_RUNTIME_OUTPUT_DIRECTORY(_.*)?|EXECUTABLE_OUTPUT_PATH)$"
        )
            if(NOT "${${variable}}" STREQUAL "")
                set(pads_supported FALSE)
            endif()
        endif()
    endforeach()
    # Identical-code folding moves code between objects, which the layout
    # check cannot follow: any --icf option (even --icf=none) is refused.
    string(TOUPPER "${CMAKE_BUILD_TYPE}" config)
    # The check reads these CMake variables only; options that reach the link
    # another way (response files, inherited link options) are not seen.
    separate_arguments(
        link_flags
        UNIX_COMMAND
        "${CMAKE_EXE_LINKER_FLAGS} ${CMAKE_EXE_LINKER_FLAGS_${config}} ${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${config}} ${CMAKE_CXX_STANDARD_LIBRARIES} ${CMAKE_CXX_COMPILER_ARG1}"
    )
    foreach(flag IN LISTS link_flags)
        if(flag MATCHES "(^|[,:])--?icf([=,]|$)")
            set(pads_supported FALSE)
        endif()
    endforeach()
    # The compiler's target, whatever CMAKE_SYSTEM_PROCESSOR says: x86 or AArch64.
    include(CheckCSourceCompiles)
    unset(PFFFT_BENCH_PADS_TARGET CACHE)
    check_c_source_compiles(
        "
  #if !(defined(__i386__) || defined(__x86_64__) || defined(__aarch64__))
  #error the pads support x86 and AArch64 targets
  #endif
  int main(void) { return 0; }
"
        PFFFT_BENCH_PADS_TARGET
    )
    if(NOT PFFFT_BENCH_PADS_TARGET)
        set(pads_supported FALSE)
    endif()
    if(
        NOT pads_supported
        OR NOT CMAKE_SYSTEM_NAME STREQUAL "Linux"
        OR NOT CMAKE_EXECUTABLE_FORMAT STREQUAL "ELF"
        OR NOT CMAKE_CURRENT_BINARY_DIR STREQUAL CMAKE_BINARY_DIR
        OR multi_config
    )
        message(
            FATAL_ERROR
            "PFFFT_BENCH_PADS needs Linux (ELF) on x86 or AArch64 with GCC or "
            "Clang as C and C++ compiler, no identical-code folding (--icf), "
            "benchmarks/ as the top-level project, a single-configuration "
            "generator and the executables in the build directory"
        )
    endif()
    # Unity builds would give the archive two members named unity_0_c.c.o.
    foreach(library PFFFT pffft_prefetch_object)
        if(TARGET ${library})
            set_target_properties(${library} PROPERTIES UNITY_BUILD OFF)
        endif()
    endforeach()
    # Assemble the pad with the C compiler (with its arguments, such as the
    # -m32 of CC="gcc -m32") and target, and with the machine, ABI and
    # protection options of the C flags (-m..., -fcf-protection, --target), so
    # that it is built for the same machine and gets the same GNU property
    # notes as the rest. Other C flags, such as -include, are not for it.
    if(NOT CMAKE_ASM_COMPILER)
        set(CMAKE_ASM_COMPILER "${CMAKE_C_COMPILER}")
        set(CMAKE_ASM_COMPILER_ARG1 "${CMAKE_C_COMPILER_ARG1}")
    endif()
    foreach(setting COMPILER_TARGET COMPILER_EXTERNAL_TOOLCHAIN)
        if(NOT CMAKE_ASM_${setting} AND CMAKE_C_${setting})
            set(CMAKE_ASM_${setting} "${CMAKE_C_${setting}}")
        endif()
    endforeach()
    enable_language(ASM)
    separate_arguments(
        c_flags
        UNIX_COMMAND
        "${CMAKE_C_FLAGS} ${CMAKE_C_FLAGS_${config}}"
    )
    set(pad_flags "")
    set(take_next FALSE)
    set(skip_next FALSE)
    foreach(flag IN LISTS c_flags)
        if(skip_next)
            set(skip_next FALSE)
        elseif(flag STREQUAL "-mllvm")
            # A code generator option and its operand: not for the pad.
            set(skip_next TRUE)
        elseif(take_next OR flag MATCHES "^(-m|-fcf-protection|--target=)")
            list(APPEND pad_flags "${flag}")
            set(take_next FALSE)
        elseif(flag STREQUAL "-target")
            list(APPEND pad_flags "${flag}")
            set(take_next TRUE)
        endif()
    endforeach()
    # A new stamp at every configure, compiled into the shared driver: every
    # reconfigure rebuilds the driver and relinks the whole family, and the
    # check refuses an executable without the manifest's stamp.
    string(TIMESTAMP stamp "%Y%m%dT%H%M%SZ" UTC)
    string(RANDOM LENGTH 16 ALPHABET 0123456789abcdef random)
    string(APPEND stamp "-${random}")
    file(
        WRITE "${CMAKE_BINARY_DIR}/bench_fft_stamp.c"
        "/* Generated at configure time by benchmarks/CMakeLists.txt. */\n"
        "extern const char pffft_bench_layout_stamp[];\n"
        "__attribute__((used)) const char pffft_bench_layout_stamp[] = \"${stamp}\";\n"
    )
    # Links run in the C locale: GNU ld translates the headings of its map.
    get_property(launch GLOBAL PROPERTY RULE_LAUNCH_LINK)
    set(launch
        "\"${CMAKE_COMMAND}\" -E env --unset=LANGUAGE LC_ALL=C ${launch}"
    )
    # One compiled driver for the whole family: every pad times the same code.
    add_library(
        bench_fft_driver
        OBJECT
        bench_fft.cpp
        "${CMAKE_BINARY_DIR}/bench_fft_stamp.c"
    )
    target_compile_features(bench_fft_driver PRIVATE cxx_std_11)
    target_link_libraries(bench_fft_driver PRIVATE PFFFT::PFFFT)
    target_include_directories(
        bench_fft_driver
        PRIVATE "${PFFFT_SOURCE_DIR}/src"
    )
    set(manifest
        "archive\t$<TARGET_FILE:PFFFT>\nlinkdir\t${CMAKE_BINARY_DIR}\nstamp\t${stamp}\n"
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
        set(objects "$<TARGET_OBJECTS:bench_fft_driver>")
        if(pad EQUAL 0)
            set(target bench_fft)
        else()
            set(target bench_fft-pad${pad})
            add_library(bench_fft_pad${pad} OBJECT layout_pad.S)
            target_compile_definitions(
                bench_fft_pad${pad}
                PRIVATE PFFFT_BENCH_PAD=${pad}
            )
            target_compile_options(bench_fft_pad${pad} PRIVATE ${pad_flags})
            # The driver first, then the pad, then the library.
            list(APPEND objects "$<TARGET_OBJECTS:bench_fft_pad${pad}>")
        endif()
        add_executable(${target} ${objects})
        set_target_properties(
            ${target}
            PROPERTIES LINKER_LANGUAGE CXX RULE_LAUNCH_LINK "${launch}"
        )
        if(pad)
            # Building bench_fft builds the whole family.
            add_dependencies(bench_fft ${target})
        endif()
        target_link_libraries(${target} PRIVATE PFFFT::PFFFT)
        # A relative map path: the linker runs in the build directory, and
        # GCC's -Wl, would split an absolute path at a comma. The no-op step
        # declares the map, so a build restores a deleted one.
        target_link_options(${target} PRIVATE "LINKER:-Map=${target}.map")
        add_custom_command(
            TARGET ${target}
            POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E true
            BYPRODUCTS "${CMAKE_BINARY_DIR}/${target}.map"
            VERBATIM
        )
        string(
            APPEND manifest
            "exe\t${pad}\t$<TARGET_FILE:${target}>\t${CMAKE_BINARY_DIR}/${target}.map\t"
            "$<JOIN:${objects},\t>\n"
        )
    endforeach()
    file(GENERATE OUTPUT "${pads_manifest}" CONTENT "${manifest}")
endif()

enable_testing()
add_test(
    NAME benchmark_smoke
    COMMAND bench_fft real pipeline 96 1 0.002
)
# +ri and +no-ri (ri_smoke.cmake: PASS always, CONTROL only where
# PFFFT_TEST_REQUIRE_V3=1 does not require the 4-lane FMA transforms: no
# setup where the CPU has none, no +ri where the library predates it).
# +ri where the operation times no transform that runs a [re | im] kernel
# (complex 80 runs one in each direction): refused
set(ri_smoke "${CMAKE_CURRENT_LIST_DIR}/ri_smoke.cmake")
set(ri_control "no FFT setup|needs a library with")
foreach(
    case
    "complex;zconv;80"
    "complex;reorder;80"
    "complex;setup;80"
    "real;forward;128"
)
    list(GET case 0 kind)
    list(GET case 1 op)
    list(GET case 2 n)
    add_test(
        NAME benchmark_ri_refused_${kind}_${op}
        COMMAND
            ${CMAKE_COMMAND} -DBENCH=$<TARGET_FILE:bench_fft>
            "-DARGS=${kind} ${op} ${n} 1 0.002 native+ri"
            "-DPASS=no \\[re \\| im\\] kernel runs" "-DCONTROL=${ri_control}" -P
            ${ri_smoke}
    )
endforeach()
# and run where the timed transform runs one: complex 80 has a last pass of
# 640 bytes, which takes a kernel at the default threshold; a build with a
# threshold of 640 bytes or more (a control build) refuses, citing it
add_test(
    NAME benchmark_ri_forward
    COMMAND
        ${CMAKE_COMMAND} -DBENCH=$<TARGET_FILE:bench_fft>
        "-DARGS=complex forward 80 1 0.002 native+ri" "-DPASS=\\+ri-x4,"
        "-DCONTROL=more than (6[4-9][0-9]|[7-9][0-9][0-9]|[1-9][0-9][0-9][0-9]+) bytes take them|${ri_control}"
        -P ${ri_smoke}
)
# the setup's choice as requested: +no-ri must leave the kernels out, also
# where no kernel would run (a real transform)
add_test(
    NAME benchmark_no_ri
    COMMAND
        ${CMAKE_COMMAND} -DBENCH=$<TARGET_FILE:bench_fft>
        "-DARGS=real forward 1024 1 0.002 native+no-ri" "-DPASS=-x[0-9]+,"
        "-DCONTROL=${ri_control}" -P ${ri_smoke}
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
    if(PFFFT_BENCH_PADS)
        add_test(
            NAME bench_compare_selftest
            COMMAND Python3::Interpreter "${tools}/test_bench_compare.py"
        )
    endif()
endif()
