// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
 */

/*
  The transforms of the native 4-lane NEON implementation whose radix-4
  passes and ordered complex finalize store each output stream in whole
  64-byte lines (PFFFT_LINES: pffft_impl.h, pffft_passes_impl.h), which
  pffft.c's transform functions run for a setup with PFFFT_SETUP_LN and
  64-byte-aligned buffers. A translation unit of its own, so that pffft.c
  compiles the code of a build without them: compile it with the flags of
  pffft.c, and define PFFFT_LINES_TU for both (CMakeLists.txt does).
  Without PFFFT_LINES (PFFFT_LINES_TARGET 0: other targets and backends)
  it compiles to no code: only the declarations of the headers.
*/

/* as pffft.c: the Arm CPU probe's system calls need it on Linux AArch64 */
#if defined(__linux__) && defined(__aarch64__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#define PFFFT_LINES_TU_PART 1
#include "pffft_impl.h"
