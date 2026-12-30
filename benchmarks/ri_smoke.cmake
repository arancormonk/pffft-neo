# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
# A smoke test of bench_fft's +ri and +no-ri (CMakeLists.txt): runs
# BENCH with the arguments ARGS (separated by spaces) and passes where its
# output matches PASS, or CONTROL where the 4-lane FMA transforms are not
# required: CONTROL holds the outcomes of builds or CPUs without them, or
# with another threshold, which PFFFT_TEST_REQUIRE_V3=1 in the environment
# (the CI jobs that require the copy) does not accept.
separate_arguments(args UNIX_COMMAND "${ARGS}")
execute_process(
    COMMAND "${BENCH}" ${args}
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err
    RESULT_VARIABLE rc
)
set(all "${out}${err}")
if(all MATCHES "${PASS}")
    return()
endif()
if(NOT "$ENV{PFFFT_TEST_REQUIRE_V3}" STREQUAL "1" AND all MATCHES "${CONTROL}")
    return()
endif()
message(
    FATAL_ERROR
    "bench_fft ${ARGS} (exit ${rc}) matched neither ${PASS} nor, where the copy is not required, ${CONTROL}:\n${all}"
)
