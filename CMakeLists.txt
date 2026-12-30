# SPDX-License-Identifier: GPL-2.0-or-later AND LicenseRef-PFFFT
# Modifications: Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
# Derived in part from CMakeLists.txt of PFFFT
# (https://github.com/marton78/pffft).
# The file has no notice of its own there; those of PFFFT are:
# Copyright (c) 2020  Dario Mambro ( dario.mambro@gmail.com )
# Copyright (c) 2019  Hayati Ayguen ( h_ayguen@web.de )
# Copyright (c) 2013  Julien Pommier ( pommier@modartt.com )
# License terms and disclaimer: third_party/pffft/LicenseRef-PFFFT.txt
cmake_minimum_required(VERSION 3.18)
project(pffft-neo LANGUAGES C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(pffft_standalone OFF)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set(pffft_standalone ON)
    foreach(
        notice
        IN
        ITEMS
            README.md
            LICENSE
            third_party/pffft/LICENSE.txt
            third_party/pffft/LicenseRef-PFFFT.txt
    )
        configure_file("${notice}" "pffft-neo-licenses/${notice}" COPYONLY)
    endforeach()
endif()
option(PFFFT_BUILD_TESTS "Build the float FFT tests" ${pffft_standalone})
option(
    PFFFT_WARNINGS_AS_ERRORS
    "Treat compiler warnings as errors"
    ${pffft_standalone}
)
option(PFFFT_USE_SIMD "Use SIMD when supported by the target" ON)
option(
    PFFFT_USE_SCALAR_VECT
    "Use four scalar lanes when hardware SIMD is unavailable"
    ON
)
option(
    PFFFT_ENABLE_WIDE_DISPATCH
    "Build the runtime-selected x86-64 AVX2 backend"
    ON
)
option(PFFFT_DISABLE_FMA "Disable explicit FMA and compiler contraction" OFF)
option(
    PFFFT_DISABLE_PREFETCH
    "Leave out the prefetching passes that x86-64 builds use on Intel CPUs"
    OFF
)
option(
    PFFFT_DISABLE_LINE_STORES
    "Leave out the whole-line store passes that Linux AArch64 builds use on Cortex-A53 systems"
    OFF
)
option(
    PFFFT_DISABLE_V3
    "Leave out the 4-lane transforms compiled for AVX2 and FMA that x86-64 builds use where they are faster"
    OFF
)
option(
    PFFFT_DISABLE_SHORT
    "Leave out the functions that the shortest 4-lane transforms have of their own"
    OFF
)
option(
    PFFFT_DISABLE_ARM_CPU_PROBE
    "Leave out the Arm CPU identification of Linux AArch64 builds"
    OFF
)

# The warning options and definitions of every target of this directory
# and tests/, set on each target (pffft_target_options()): the library, its
# object libraries and the tests. A project that adds this directory keeps
# its own targets' flags.
set(pffft_target_compile_options "")
set(pffft_target_compile_definitions "")
if(MSVC)
    list(APPEND pffft_target_compile_options /W4 /wd4244 /wd4305)
    list(
        APPEND pffft_target_compile_definitions
        _CRT_SECURE_NO_WARNINGS
        _USE_MATH_DEFINES
    )
    if(PFFFT_WARNINGS_AS_ERRORS)
        list(APPEND pffft_target_compile_options /WX)
    endif()
elseif(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    list(
        APPEND pffft_target_compile_options
        -Wall
        -Wextra
        -Wpedantic
        -Wformat=2
        -Wstrict-prototypes
        -Wmissing-prototypes
        -Wold-style-definition
        -Wvla
    )
    if(PFFFT_WARNINGS_AS_ERRORS)
        list(APPEND pffft_target_compile_options -Werror)
    endif()
endif()
function(pffft_target_options target)
    target_compile_options(${target} PRIVATE ${pffft_target_compile_options})
    target_compile_definitions(
        ${target}
        PRIVATE ${pffft_target_compile_definitions}
    )
endfunction()

# The compile options of a target that compiles the library's code, or
# code linked with it, made exactly PFFFT's, in PFFFT's order (options
# added to the target afterwards come after them). A target starts with
# the options of its directory (add_compile_options()), which PFFFT has
# too, and CMake keeps only the first of repeated options: PFFFT's options
# added after those could come out in another order (a directory's
# -march=x86-64 ahead of an earlier -march=x86-64-v3 of PFFFT's own), and
# compile the target for another instruction set than pffft.c.
# tests/option_order checks it (tools/quality.sh). Call it after
# pffft_target_options(), whose options PFFFT has too.
function(pffft_library_options target)
    set_property(
        TARGET ${target}
        PROPERTY COMPILE_OPTIONS "$<TARGET_PROPERTY:PFFFT,COMPILE_OPTIONS>"
    )
endfunction()

add_library(PFFFT STATIC src/pffft.c src/pffft_common.c)
add_library(PFFFT::PFFFT ALIAS PFFFT)
pffft_target_options(PFFFT)
set_target_properties(
    PFFFT
    PROPERTIES
        OUTPUT_NAME pffft
        POSITION_INDEPENDENT_CODE ON
        C_VISIBILITY_PRESET hidden
)
target_include_directories(PFFFT PUBLIC include include/pffft PRIVATE src)
target_compile_definitions(PFFFT PUBLIC PFFFT_STATIC_DEFINE)
if(UNIX AND NOT APPLE)
    target_link_libraries(PFFFT PUBLIC m)
endif()

if(NOT PFFFT_USE_SIMD)
    target_compile_definitions(PFFFT PRIVATE PFFFT_SIMD_DISABLE=1)
endif()
if(PFFFT_USE_SCALAR_VECT)
    target_compile_definitions(PFFFT PRIVATE PFFFT_SCALVEC_ENABLED=1)
endif()
if(NOT PFFFT_ENABLE_WIDE_DISPATCH)
    target_compile_definitions(PFFFT PRIVATE PFFFT_DISABLE_WIDE=1)
endif()
if(PFFFT_DISABLE_PREFETCH)
    target_compile_definitions(PFFFT PRIVATE PFFFT_DISABLE_PREFETCH=1)
endif()
if(PFFFT_DISABLE_ARM_CPU_PROBE)
    target_compile_definitions(PFFFT PRIVATE PFFFT_DISABLE_ARM_CPU_PROBE=1)
endif()
if(PFFFT_DISABLE_LINE_STORES)
    target_compile_definitions(PFFFT PRIVATE PFFFT_DISABLE_LINE_STORES=1)
endif()
if(PFFFT_DISABLE_V3)
    target_compile_definitions(PFFFT PRIVATE PFFFT_DISABLE_V3=1)
endif()
if(PFFFT_DISABLE_SHORT)
    target_compile_definitions(PFFFT PRIVATE PFFFT_DISABLE_SHORT=1)
endif()
if(PFFFT_DISABLE_FMA)
    target_compile_definitions(PFFFT PRIVATE PFFFT_DISABLE_FMA=1)
    if(MSVC)
        target_compile_options(PFFFT PRIVATE /fp:strict)
    elseif(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(PFFFT PRIVATE -ffp-contract=off)
    endif()
endif()

# The scalar backends write their multiply-adds as plain C expressions.
# A compiler that contracts across expressions (-ffp-contract=fast) fuses
# them differently in each inlined copy of a pass, so copies of the same
# pass, and transforms that run the same arithmetic through other code,
# round differently. A configuration whose flags ask for that contraction
# and whose backend is scalar contracts within an expression only
# (-ffp-contract=on), which fuses the same products everywhere; other
# modes (on, off, or the compiler's default for ISO C) already do, and
# stay as they are. SIMD backends fuse explicitly. Decided per build
# configuration, from its flags (CMAKE_C_FLAGS and CMAKE_C_FLAGS_<CONFIG>)
# only. Where the options the library inherits from a parent project
# (add_compile_options()) name any -ffp-contract mode, the parent controls
# the mode and nothing is added (so the targets that copy the library's
# options, such as test_pffft_passes_float, compile with the same mode).
# Fast contraction, or a scalar backend, given through other channels
# (add_compile_definitions(), a compiler default such as GCC's for the
# gnu dialects) is not inspected; on scalar FMA builds such contraction
# can give the split and depth-first schedules last bits that differ from
# breadth first (docs/cpu-selection.md). So can targets that evaluate in
# excess precision (x87, FLT_EVAL_METHOD != 0, as -m32 -mno-sse), which no
# flag here changes.
# -ffp-contract=on for one configuration ("" without a build type)
function(pffft_contract_on_config target config)
    if(config STREQUAL "")
        target_compile_options(${target} PRIVATE ${pffft_contract_on})
    else()
        target_compile_options(
            ${target}
            PRIVATE $<$<CONFIG:${config}>:${pffft_contract_on}>
        )
    endif()
endfunction()
# The same for a target that compiles the scalar backend whatever the build
# selects (tests/): every configuration whose flags ask for fast contraction
# (pffft_fast_contract_configs, collected below).
function(pffft_scalar_contraction target)
    foreach(config IN LISTS pffft_fast_contract_configs)
        if(config STREQUAL "-")
            set(config "")
        endif()
        pffft_contract_on_config(${target} "${config}")
    endforeach()
endfunction()
set(pffft_fast_contract_configs "")
get_property(pffft_inherited_options DIRECTORY PROPERTY COMPILE_OPTIONS)
if(
    CMAKE_C_COMPILER_ID MATCHES "GNU|Clang"
    AND NOT PFFFT_DISABLE_FMA
    AND NOT pffft_inherited_options MATCHES "-ffp-contract"
)
    include(CheckCSourceCompiles)
    if(CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        set(pffft_contract_on /clang:-ffp-contract=on) # clang-cl
    else()
        set(pffft_contract_on -ffp-contract=on)
    endif()
    if(CMAKE_CONFIGURATION_TYPES)
        set(pffft_configs ${CMAKE_CONFIGURATION_TYPES})
    else()
        set(pffft_configs "${CMAKE_BUILD_TYPE}")
    endif()
    if(NOT pffft_configs)
        set(pffft_configs "-") # no build type: CMAKE_C_FLAGS alone
    endif()
    set(pffft_saved_required_definitions "${CMAKE_REQUIRED_DEFINITIONS}")
    set(pffft_saved_required_includes "${CMAKE_REQUIRED_INCLUDES}")
    set(pffft_saved_required_quiet "${CMAKE_REQUIRED_QUIET}")
    set(pffft_saved_try_configuration "${CMAKE_TRY_COMPILE_CONFIGURATION}")
    set(CMAKE_REQUIRED_INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/src")
    set(CMAKE_REQUIRED_DEFINITIONS "")
    if(NOT PFFFT_USE_SIMD)
        list(APPEND CMAKE_REQUIRED_DEFINITIONS -DPFFFT_SIMD_DISABLE=1)
    endif()
    if(PFFFT_USE_SCALAR_VECT)
        list(APPEND CMAKE_REQUIRED_DEFINITIONS -DPFFFT_SCALVEC_ENABLED=1)
    endif()
    set(CMAKE_REQUIRED_QUIET ON)
    foreach(pffft_config IN LISTS pffft_configs)
        string(TOUPPER "${pffft_config}" pffft_upper)
        if(pffft_config STREQUAL "-")
            set(pffft_config "")
            set(pffft_flags "${CMAKE_C_FLAGS}")
        else()
            set(pffft_flags "${CMAKE_C_FLAGS} ${CMAKE_C_FLAGS_${pffft_upper}}")
        endif()
        # the mode the compiler takes: the last one given
        string(
            REGEX MATCHALL "-ffp-contract=[a-z-]+"
            pffft_modes
            "${pffft_flags}"
        )
        set(pffft_mode "")
        if(NOT pffft_modes STREQUAL "")
            list(GET pffft_modes -1 pffft_mode)
        endif()
        if(NOT pffft_mode MATCHES "fast")
            continue()
        endif()
        if(pffft_config STREQUAL "")
            list(APPEND pffft_fast_contract_configs "-")
        else()
            list(APPEND pffft_fast_contract_configs "${pffft_config}")
        endif()
        # whether the backend is scalar with this configuration's flags;
        # one cached result per combination of them
        set(CMAKE_TRY_COMPILE_CONFIGURATION "${pffft_config}")
        string(
            MD5 pffft_backend_key
            "${pffft_flags};${PFFFT_USE_SIMD};${PFFFT_USE_SCALAR_VECT}"
        )
        set(pffft_simd_backend_var
            "PFFFT_HAVE_SIMD_BACKEND_${pffft_backend_key}"
        )
        check_c_source_compiles(
            "
    #define ALWAYS_INLINE(return_type) inline return_type
    #include \"simd/pf_float.h\"
    #if defined(PFFFT_SIMD_DISABLE)
    #error the scalar backend
    #endif
    int main(void) { return 0; }
  "
            ${pffft_simd_backend_var}
        )
        if(NOT ${pffft_simd_backend_var})
            pffft_contract_on_config(PFFFT "${pffft_config}")
        endif()
    endforeach()
    set(CMAKE_REQUIRED_DEFINITIONS "${pffft_saved_required_definitions}")
    set(CMAKE_REQUIRED_INCLUDES "${pffft_saved_required_includes}")
    set(CMAKE_REQUIRED_QUIET "${pffft_saved_required_quiet}")
    set(CMAKE_TRY_COMPILE_CONFIGURATION "${pffft_saved_try_configuration}")
endif()

# MSVC needs a separate AVX2 object. Keep /GL off for that object so IPO
# cannot move instructions from it into the baseline CPU detection code.
if(
    CMAKE_C_COMPILER_ID STREQUAL "MSVC"
    AND PFFFT_USE_SIMD
    AND PFFFT_ENABLE_WIDE_DISPATCH
)
    include(CheckCSourceCompiles)
    check_c_source_compiles(
        "
    #if !defined(_M_X64) || defined(_M_ARM64EC)
    #error requires an x64 target
    #endif
    int main(void) { return 0; }
  "
        PFFFT_MSVC_X64
    )
    if(PFFFT_MSVC_X64)
        add_library(pffft_wide_object OBJECT src/pffft_wide_tu.c)
        pffft_target_options(pffft_wide_object)
        set_target_properties(
            pffft_wide_object
            PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF
        )
        foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES CMAKE_BUILD_TYPE)
            string(TOUPPER "${config}" upper)
            set_property(
                TARGET pffft_wide_object
                PROPERTY INTERPROCEDURAL_OPTIMIZATION_${upper} OFF
            )
        endforeach()
        target_compile_definitions(PFFFT PRIVATE PFFFT_WIDE_TU=1)
        target_compile_definitions(
            pffft_wide_object
            PRIVATE $<TARGET_PROPERTY:PFFFT,COMPILE_DEFINITIONS>
        )
        target_include_directories(
            pffft_wide_object
            PRIVATE $<TARGET_PROPERTY:PFFFT,INCLUDE_DIRECTORIES>
        )
        pffft_library_options(pffft_wide_object)
        set_source_files_properties(
            src/pffft_wide_tu.c
            PROPERTIES COMPILE_OPTIONS "/arch:AVX2;/GL-"
        )
        target_sources(PFFFT PRIVATE $<TARGET_OBJECTS:pffft_wide_object>)
    endif()
endif()

# The compile options of a target that compiles one of the library's
# variant translation units (src/pffft_prefetch_tu.c, src/pffft_lines_tu.c;
# tests/ builds an instrumented copy of the second with this too): exactly
# the library's own, in its order (as pffft_library_options() gives
# them), without interprocedural optimization in any configuration, so
# that pffft.c's code stays that of a build without the variant. The
# options that turn link-time optimization on or off are left out of the
# ones it copies, and -fno-lto (/GL-) comes last: CMake keeps only the
# first of repeated options, so a -fno-lto copied ahead of a -flto would
# drop this one. Options inside generator
# expressions (a parent's "$<$<CONFIG:Release>:-flto>") are not seen by
# this filter and can still compile these units with LTO: their results
# keep their bits, only the separation of their code from pffft.c's is
# lost.
set(pffft_lto_option_regex "^(-flto(=.*)?|-fno-lto|[-/]GL-?)$")
function(pffft_variant_options target)
    set_target_properties(${target} PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)
    foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES CMAKE_BUILD_TYPE)
        string(TOUPPER "${config}" upper)
        set_property(
            TARGET ${target}
            PROPERTY INTERPROCEDURAL_OPTIMIZATION_${upper} OFF
        )
    endforeach()
    set_property(
        TARGET ${target}
        PROPERTY
            COMPILE_OPTIONS
                "$<FILTER:$<TARGET_PROPERTY:PFFFT,COMPILE_OPTIONS>,EXCLUDE,${pffft_lto_option_regex}>"
                $<$<C_COMPILER_ID:MSVC>:/GL->
                $<$<C_COMPILER_ID:GNU,Clang,AppleClang>:-fno-lto>
    )
endfunction()

# The transforms with prefetching passes for Intel CPUs, in a translation
# unit of their own (src/pffft_prefetch_tu.c), with pffft.c's flags and
# without IPO (pffft_variant_options()).
if(PFFFT_USE_SIMD AND PFFFT_ENABLE_WIDE_DISPATCH AND NOT PFFFT_DISABLE_PREFETCH)
    add_library(pffft_prefetch_object OBJECT src/pffft_prefetch_tu.c)
    pffft_target_options(pffft_prefetch_object)
    set_target_properties(
        pffft_prefetch_object
        PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden
    )
    target_compile_definitions(PFFFT PRIVATE PFFFT_PREFETCH_TU=1)
    target_compile_definitions(
        pffft_prefetch_object
        PRIVATE $<TARGET_PROPERTY:PFFFT,COMPILE_DEFINITIONS>
    )
    target_include_directories(
        pffft_prefetch_object
        PRIVATE $<TARGET_PROPERTY:PFFFT,INCLUDE_DIRECTORIES>
    )
    pffft_variant_options(pffft_prefetch_object)
    target_sources(PFFFT PRIVATE $<TARGET_OBJECTS:pffft_prefetch_object>)
endif()

# The functions of the shortest 4-lane transforms (src/pffft_short_tu.c), for a
# target that compiles pffft.c with PFFFT's definitions: a source like any
# other, with the target's options, but a file of its own in unity builds too.
# The sources decide whether they have them (PFFFT_SHORT, src/pffft_impl.h).
set(pffft_short_source "${CMAKE_CURRENT_SOURCE_DIR}/src/pffft_short_tu.c")
function(pffft_add_short_source target)
    if(NOT PFFFT_DISABLE_SHORT)
        target_sources(${target} PRIVATE "${pffft_short_source}")
        set_source_files_properties(
            "${pffft_short_source}"
            PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON
        )
    endif()
endfunction()
if(NOT PFFFT_DISABLE_SHORT)
    target_compile_definitions(PFFFT PRIVATE PFFFT_SHORT_TU=1)
endif()
pffft_add_short_source(PFFFT)

# The transforms with whole-line stores for Cortex-A53 systems, in a
# translation unit of their own (src/pffft_lines_tu.c), as the prefetching
# ones, also in unity builds. Built for GCC and Clang with a SIMD backend
# and the Arm CPU probe, unless CMake knows the target is not one: a
# system name other than Linux or Android, or an x86 processor name
# (x86_64, x86-64 and its levels x86-64-v2 to v4, AMD64, i686, ...). Any
# other processor name, or none, builds it (AArch64 toolchain files name
# the processor in many ways, aarch64, arm64, armv8-a, ...), and the
# sources decide whether it has them (PFFFT_LINES_TARGET,
# src/pffft_pass_config.h: Linux and Android AArch64 with the NEON
# backend); elsewhere it compiles to nothing. A cross build whose toolchain
# file leaves the host's x86 processor name gets no line stores.
set(pffft_lines_system TRUE)
if(
    (CMAKE_SYSTEM_NAME AND NOT CMAKE_SYSTEM_NAME MATCHES "^(Linux|Android)$")
    OR CMAKE_SYSTEM_PROCESSOR
        MATCHES
        "^(x86_64|x86-64(-v[2-4])?|AMD64|amd64|x64|X64|i[3-6]86|x86|X86)$"
)
    set(pffft_lines_system FALSE)
endif()
if(
    pffft_lines_system
    AND CMAKE_C_COMPILER_ID MATCHES "^(GNU|Clang)$"
    AND NOT CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC"
    AND PFFFT_USE_SIMD
    AND NOT PFFFT_DISABLE_LINE_STORES
    AND NOT PFFFT_DISABLE_ARM_CPU_PROBE
)
    add_library(pffft_lines_object OBJECT src/pffft_lines_tu.c)
    pffft_target_options(pffft_lines_object)
    set_target_properties(
        pffft_lines_object
        PROPERTIES
            POSITION_INDEPENDENT_CODE ON
            C_VISIBILITY_PRESET hidden
            UNITY_BUILD OFF
    )
    target_compile_definitions(PFFFT PRIVATE PFFFT_LINES_TU=1)
    target_compile_definitions(
        pffft_lines_object
        PRIVATE $<TARGET_PROPERTY:PFFFT,COMPILE_DEFINITIONS>
    )
    target_include_directories(
        pffft_lines_object
        PRIVATE $<TARGET_PROPERTY:PFFFT,INCLUDE_DIRECTORIES>
    )
    pffft_variant_options(pffft_lines_object)
    target_sources(PFFFT PRIVATE $<TARGET_OBJECTS:pffft_lines_object>)
endif()

# The 4-lane transforms compiled for AVX2 and FMA (src/pffft_v3_tu.c), in a
# translation unit of their own, which pffft.c runs after its CPU check.
# GCC and Clang compile them with target pragmas and pffft.c's flags; MSVC,
# which has no per-function targets, needs /arch:AVX2 for the whole file,
# as for pffft_wide_tu.c. Without IPO (pffft_variant_options()), so that no
# code moves between this object and the baseline code. On other targets
# the file has no code. The file compiles the copy whatever pffft.c's
# flags; where pffft.c's own baseline code is fused already, only complex
# transforms with a 256-bit last pass use it (PFFFT_V3_FUSED,
# src/pffft_wide_config.h).
if(
    PFFFT_USE_SIMD
    AND PFFFT_ENABLE_WIDE_DISPATCH
    AND NOT PFFFT_DISABLE_FMA
    AND NOT PFFFT_DISABLE_V3
)
    add_library(pffft_v3_object OBJECT src/pffft_v3_tu.c)
    pffft_target_options(pffft_v3_object)
    set_target_properties(
        pffft_v3_object
        PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden
    )
    target_compile_definitions(PFFFT PRIVATE PFFFT_V3_TU=1)
    target_compile_definitions(
        pffft_v3_object
        PRIVATE $<TARGET_PROPERTY:PFFFT,COMPILE_DEFINITIONS>
    )
    target_include_directories(
        pffft_v3_object
        PRIVATE $<TARGET_PROPERTY:PFFFT,INCLUDE_DIRECTORIES>
    )
    pffft_variant_options(pffft_v3_object)
    if(PFFFT_MSVC_X64)
        set_source_files_properties(
            src/pffft_v3_tu.c
            PROPERTIES COMPILE_OPTIONS "/arch:AVX2"
        )
    endif()
    target_sources(PFFFT PRIVATE $<TARGET_OBJECTS:pffft_v3_object>)
endif()

# The library's objects besides pffft.c, for the tests that compile
# pffft.c's implementation themselves (tests/CMakeLists.txt,
# pffft_struct_buffers_test()): the prefetching, line-store and 4-lane FMA
# transforms and MSVC's 8-lane backend; and the source of the functions of the
# shortest transforms.
function(pffft_link_backend_objects target)
    pffft_add_short_source(${target})
    foreach(
        object
        IN
        ITEMS
            pffft_prefetch_object
            pffft_lines_object
            pffft_v3_object
            pffft_wide_object
    )
        if(TARGET ${object})
            target_sources(${target} PRIVATE $<TARGET_OBJECTS:${object}>)
        endif()
    endforeach()
endfunction()

# A test of tests/test_struct_buffers.c with the library's definitions,
# options and include directories: of the four-lane scalar code if 'scalar'
# is ON, else of the build's backend, with its other objects.
function(pffft_struct_buffers_test target scalar)
    pffft_target_options(${target})
    target_include_directories(
        ${target}
        PRIVATE $<TARGET_PROPERTY:PFFFT,INCLUDE_DIRECTORIES>
    )
    target_compile_definitions(
        ${target}
        PRIVATE $<TARGET_PROPERTY:PFFFT,COMPILE_DEFINITIONS>
    )
    pffft_library_options(${target})
    if(scalar)
        target_compile_definitions(
            ${target}
            PRIVATE
                PFFFT_SIMD_DISABLE=1
                PFFFT_SCALVEC_ENABLED=1
                T_FORCED_SCALAR=1
        )
        pffft_scalar_contraction(${target})
    else()
        pffft_link_backend_objects(${target})
    endif()
    if(UNIX AND NOT APPLE)
        target_link_libraries(${target} PRIVATE m)
    endif()
    add_test(NAME ${target} COMMAND ${target})
endfunction()

if(PFFFT_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# Compiler options, definitions and include directories that a parent project
# sets on src/pffft.c itself (source-file properties) reach that file alone.
# The library's other units and the tests that compile its code take those of
# the PFFFT target, and would compile for another instruction set or, worse,
# for another pass plan than pffft.c. CMake cannot hand a source's properties
# to other targets as the compiler gets them for that source (their place
# among the options, what expressions evaluate to), so this names the place
# for them instead. Called at the end of the whole project's configuration,
# when a parent has set them.
function(pffft_reject_source_properties)
    set(root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    set(names COMPILE_FLAGS COMPILE_OPTIONS COMPILE_DEFINITIONS)
    list(APPEND names INCLUDE_DIRECTORIES)
    # the build configurations of this directory and, below, of the whole
    # project, and the one without a name
    set(configs "")
    foreach(variable IN ITEMS CMAKE_CONFIGURATION_TYPES CMAKE_BUILD_TYPE)
        get_directory_property(value DIRECTORY "${root}" DEFINITION ${variable})
        list(APPEND configs ${value})
    endforeach()
    foreach(
        config
        IN
        LISTS configs CMAKE_CONFIGURATION_TYPES CMAKE_BUILD_TYPE
        ITEMS ""
    )
        string(TOUPPER "COMPILE_DEFINITIONS_${config}" name)
        list(APPEND names "${name}")
    endforeach()
    list(REMOVE_DUPLICATES names)
    set(found "")
    foreach(name IN LISTS names)
        get_property(
            is_set
            SOURCE "${root}/src/pffft.c"
            TARGET_DIRECTORY PFFFT
            PROPERTY "${name}"
            SET
        )
        if(is_set)
            list(APPEND found "${name}")
        endif()
    endforeach()
    if(NOT found STREQUAL "")
        list(JOIN found ", " found)
        message(
            FATAL_ERROR
            "pffft-neo: src/pffft.c has compile properties of its own "
            "(${found}). The library's other units would not get them, and "
            "must compile as that file does. Set them on the PFFFT target: "
            "target_compile_options(PFFFT PRIVATE ...), "
            "target_compile_definitions(PFFFT PRIVATE ...) or "
            "target_include_directories(PFFFT PRIVATE ...)."
        )
    endif()
endfunction()
# (CMake 3.18 has no deferred calls: docs/building.md)
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.19)
    cmake_language(
        DEFER DIRECTORY "${CMAKE_SOURCE_DIR}"
        CALL pffft_reject_source_properties
    )
endif()
