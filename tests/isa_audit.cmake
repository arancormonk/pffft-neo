# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
# The instruction audit understands ELF and PE/COFF for x86-64. Whether
# the library was built for baseline x86-64 is the audit's to read from
# the library's marker (src/pffft_common.c), per build configuration.
include(CheckCSourceCompiles)
unset(PFFFT_BASELINE_X64 CACHE)
unset(PFFFT_TARGET_X64 CACHE)
check_c_source_compiles(
    "
  #if !(defined(__x86_64__) || defined(_M_X64)) || defined(_M_ARM64EC)
  #error requires an x86-64 compiler target
  #endif
  int main(void) { return 0; }
"
    PFFFT_TARGET_X64
)
if(NOT PFFFT_TARGET_X64)
    return()
endif()

set(audit
    "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/check_isa_baseline.py"
)

# The library's ISA record in probes compiled here, read from the objects'
# bytes without a disassembler, on every x86-64 target with GCC or Clang:
# the marker of pffft_common.c compiled with one extension each, which the
# compiler predefines a macro for without the instruction sets around it
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
    include(CheckCCompilerFlag)
    foreach(
        flag
        IN
        ITEMS -mcrc32 -maes -madx -mapxf -mcmpccxadd -mavxvnniint8 -musermsr
    )
        string(REPLACE "-m" "" name "${flag}")
        check_c_compiler_flag(${flag} PFFFT_HAVE_FLAG_${name})
        if(PFFFT_HAVE_FLAG_${name})
            add_library(pffft_isa_marker_${name} OBJECT ../src/pffft_common.c)
            pffft_target_options(pffft_isa_marker_${name})
            target_include_directories(
                pffft_isa_marker_${name}
                PRIVATE $<TARGET_PROPERTY:PFFFT,INCLUDE_DIRECTORIES>
            )
            target_compile_definitions(
                pffft_isa_marker_${name}
                PRIVATE PFFFT_STATIC_DEFINE
            )
            # machine code, not LTO bitcode, whose strings are not raw
            set_target_properties(
                pffft_isa_marker_${name}
                PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF
            )
            target_compile_options(
                pffft_isa_marker_${name}
                PRIVATE ${flag} -fno-lto
            )
            add_test(
                NAME check_isa_marker_${name}
                COMMAND
                    ${audit} --expect-marker above-baseline
                    $<TARGET_OBJECTS:pffft_isa_marker_${name}>
            )
        endif()
    endforeach()
    # the FMA part of the record: the record (src/pffft_isa_marker.h)
    # compiled by units that define and undefine PFFFT_DISABLE_FMA
    # themselves, right before they include it, so that no flag, definition
    # or forced header of the build changes it (tools/quality.sh forces
    # headers that do both)
    foreach(fma IN ITEMS on off)
        add_library(pffft_isa_marker_fma_${fma} OBJECT isa_marker/fma_${fma}.c)
        pffft_target_options(pffft_isa_marker_fma_${fma})
        target_include_directories(
            pffft_isa_marker_fma_${fma}
            PRIVATE $<TARGET_PROPERTY:PFFFT,INCLUDE_DIRECTORIES>
        )
        target_compile_definitions(
            pffft_isa_marker_fma_${fma}
            PRIVATE PFFFT_STATIC_DEFINE
        )
        set_target_properties(
            pffft_isa_marker_fma_${fma}
            PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF
        )
        target_compile_options(pffft_isa_marker_fma_${fma} PRIVATE -fno-lto)
        add_test(
            NAME check_isa_marker_fma_${fma}
            COMMAND
                ${audit} --expect-marker fma=${fma}
                $<TARGET_OBJECTS:pffft_isa_marker_fma_${fma}>
        )
    endforeach()
    # the record of a unit with its macro definitions in the debug
    # information (GCC -g3, Clang -fdebug-macro): what the audit reads as a
    # record is the record only, not the text of its macros (ELF, where the
    # compilers write it uncompressed with -gz=none, and into the object
    # itself with -gno-split-dwarf)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
            set(debug_macro -g3 -gz=none -gno-split-dwarf)
        else()
            set(debug_macro -g -fdebug-macro -gz=none -gno-split-dwarf)
        endif()
        add_library(pffft_isa_marker_debug_macro OBJECT isa_marker/fma_on.c)
        pffft_target_options(pffft_isa_marker_debug_macro)
        target_include_directories(
            pffft_isa_marker_debug_macro
            PRIVATE $<TARGET_PROPERTY:PFFFT,INCLUDE_DIRECTORIES>
        )
        target_compile_definitions(
            pffft_isa_marker_debug_macro
            PRIVATE PFFFT_STATIC_DEFINE
        )
        set_target_properties(
            pffft_isa_marker_debug_macro
            PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF
        )
        target_compile_options(
            pffft_isa_marker_debug_macro
            PRIVATE ${debug_macro} -fno-lto
        )
        add_test(
            NAME check_isa_marker_debug_macro
            COMMAND
                ${audit} --expect-marker fma=on
                $<TARGET_OBJECTS:pffft_isa_marker_debug_macro>
        )
        # (and the object does hold the macros' text)
        add_test(
            NAME check_isa_marker_debug_macro_text
            COMMAND
                "${CMAKE_COMMAND}"
                -DOBJECT=$<TARGET_OBJECTS:pffft_isa_marker_debug_macro>
                -DTEXT=PFFFT_ISA_CLASS -P
                "${CMAKE_CURRENT_SOURCE_DIR}/isa_marker/has_text.cmake"
        )
    endif()
endif()

# The audit itself: ELF and PE/COFF
if(NOT (CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32))
    return()
endif()

# Prefer the toolchain's disassembler when it is GNU objdump. LLVM objdump
# uses different output conventions, including in Visual Studio toolchains.
if(WIN32)
    find_program(PFFFT_GNU_OBJDUMP NAMES x86_64-w64-mingw32-objdump objdump)
else()
    find_program(PFFFT_GNU_OBJDUMP NAMES objdump)
endif()
foreach(tool IN ITEMS "${CMAKE_OBJDUMP}" "${PFFFT_GNU_OBJDUMP}")
    if(tool)
        execute_process(
            COMMAND "${tool}" --version
            OUTPUT_VARIABLE version
            ERROR_QUIET
        )
        if(version MATCHES "^GNU objdump")
            set(objdump "${tool}")
            break()
        endif()
    endif()
endforeach()
if(NOT objdump)
    message(
        STATUS
        "Skipping x86-64 instruction audit (GNU objdump unavailable)"
    )
    return()
endif()

set(args --objdump "${objdump}" $<$<CONFIG:Debug>:--no-transitions>)
# FMA is rejected in the 8-lane backend with the option, and wherever the
# library's own record says PFFFT_DISABLE_FMA was defined, whatever the
# channel (src/pffft_common.c, MSVC's 8-lane object)
if(PFFFT_DISABLE_FMA)
    list(APPEND args --no-fma)
endif()
if(MSVC)
    # the map of the image, and out-of-line copies of the library's entries
    # in it, also where link-time code generation inlines them into their
    # callers: the image audit requires them, as the proof that it audited
    # the library's code
    target_link_options(
        test_pffft_wide
        PRIVATE /MAP /INCLUDE:pffft_new_setup /INCLUDE:pffft_transform
    )
    set(objects $<TARGET_OBJECTS:PFFFT>)
    if(TARGET pffft_prefetch_object)
        list(APPEND objects $<TARGET_OBJECTS:pffft_prefetch_object>)
    endif()
    # MSVC's 8-lane object (pffft_wide_tu.c, /arch:AVX2): its entries are
    # required in the image unless the object says it compiled no backend
    # (its marker: the definitions left the backend out, whatever the
    # channel that set them, or the compiler is older than the backend
    # needs; --require-if-wide), in which case it holds data only, which the
    # object audit skips (--wide-object)
    set(required_wide "")
    set(wide_object "")
    if(TARGET pffft_wide_object)
        list(APPEND objects $<TARGET_OBJECTS:pffft_wide_object>)
        list(APPEND args --wide-tu)
        set(wide_object --wide-object $<TARGET_OBJECTS:pffft_wide_object>)
        set(required_wide
            --require-if-wide
            pffft_w8_new_setup,pffft_w8_transform
            ${wide_object}
        )
    endif()
    # the 4-lane FMA transforms (pffft_v3_tu.c): MSVC compiles them with
    # /arch:AVX2, clang-cl with target pragmas (without an 8-lane object:
    # its 8-lane code is in pffft.c). Their entries are required in the
    # image where pffft.c says it uses them (its marker: its baseline code
    # is not fused; --require-if-v3). The object of a build without the
    # copy holds data only, which the object audit skips (--v3-object).
    set(required_v3 "")
    set(v3_object "")
    if(TARGET pffft_v3_object)
        list(APPEND objects $<TARGET_OBJECTS:pffft_v3_object>)
        set(required_v3
            --require-if-v3
            pffft_v3_transform,pffft_v3_transform_ordered
        )
        set(v3_object --v3-object $<TARGET_OBJECTS:pffft_v3_object>)
    endif()
    add_test(
        NAME check_isa_baseline
        COMMAND
            ${audit} ${args} ${v3_object} ${wide_object} ${objects} --skip-empty
            --all-il-ok
    )
    # the functions of the library's members (by its file name, which the
    # map writes without the last extension, also of a parent's SUFFIX such
    # as _static.lib) and, with link-time code generation, of the objects outside
    # a library, which the library's code may be inlined into
    add_test(
        NAME check_isa_baseline_image
        COMMAND
            ${audit} ${args} --map-library "$<TARGET_FILE_NAME:PFFFT>" --require
            pffft_new_setup,pffft_transform ${required_wide} ${required_v3}
            --ltcg-objects "${objects}" $<TARGET_FILE:test_pffft_wide> --map
            $<TARGET_FILE_DIR:test_pffft_wide>/test_pffft_wide.map
    )
    find_program(PFFFT_AUDIT_CLANG NAMES clang)
    if(PFFFT_AUDIT_CLANG)
        set(assembler
            "${PFFFT_AUDIT_CLANG}"
            --cc-arg
            --target=x86_64-pc-windows-msvc
            --linker
            "${CMAKE_LINKER}"
        )
    endif()
else()
    # The archive must have pffft.c's code, so that the other objects' alone
    # cannot pass. With link-time optimization, which the audit sees in the
    # archive whatever turned it on (CMake's property, the C flags, a parent
    # project's compile options), the linker generates the code: the linked
    # program is audited too. It must hold the same functions, which it keeps
    # also where the optimization inlines every call of them (lld for MinGW
    # takes --undefined as optional; gold has no --require-defined).
    set(keep "LINKER:--undefined")
    if(WIN32)
        set(keep "LINKER:--require-defined")
    endif()
    target_link_options(
        test_pffft_wide
        PRIVATE ${keep}=pffft_new_setup ${keep}=pffft_transform
    )
    # its path goes through a file: CTest (CMake 4.4) does not run a test
    # before every target its command names is built, and without link-time
    # optimization the audit needs the library alone
    file(
        GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/lto_image_$<CONFIG>.txt"
        CONTENT "$<TARGET_FILE:test_pffft_wide>\n"
    )
    add_test(
        NAME check_isa_baseline
        COMMAND
            ${audit} ${args} --require pffft_new_setup,pffft_transform
            --lto-image "@${CMAKE_CURRENT_BINARY_DIR}/lto_image_$<CONFIG>.txt"
            $<TARGET_FILE:PFFFT>
    )
    set(assembler "${CMAKE_C_COMPILER}")
    # every function of the 4-lane FMA object is a pffft_v3_* one, which the
    # audit admits after the CPU check, its entries among them, or it has
    # none (no copy: PFFFT_DISABLE_V3 or PFFFT_DISABLE_FMA among the
    # library's definitions; PFFFT_TEST_REQUIRE_V3=1 requires the copy);
    # GCC's and Clang's coverage functions aside, which the audit holds to
    # baseline x86-64 (ELF objects; Clang with -finstrument-functions also
    # emits <immintrin.h>'s intrinsics out of line there, and in pffft.c's
    # 8-lane code, which neither check admits)
    if(TARGET pffft_v3_object AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_test(
            NAME check_v3_names
            COMMAND
                "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/check_v3_names.py" --objdump
                "${objdump}" $<TARGET_OBJECTS:pffft_v3_object>
        )
        # its verdicts on small objects: with the copy, without it, other
        # names, GCC's coverage functions
        add_test(
            NAME check_v3_names_selftest
            COMMAND
                "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/check_v3_names.py" --self-test --cc
                "${CMAKE_C_COMPILER}" --objdump "${objdump}"
        )
    endif()
endif()
# the audit exits 77 where the library's marker (src/pffft_common.c) says
# its baseline code was compiled for more than baseline x86-64
set_tests_properties(check_isa_baseline PROPERTIES SKIP_RETURN_CODE 77)
if(MSVC)
    set_tests_properties(
        check_isa_baseline_image
        PROPERTIES SKIP_RETURN_CODE 77
    )
endif()
if(assembler)
    add_test(
        NAME check_isa_baseline_selftest
        COMMAND ${audit} --self-test --objdump "${objdump}" --cc ${assembler}
    )
endif()
