// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
 */

/*
  MSVC: the 8-lane AVX2 float backend as its own translation unit. Compile
  this file with /arch:AVX2 and define PFFFT_WIDE_TU for it and for pffft.c
  (CMakeLists.txt does both for MSVC x64 builds). pffft.c then runs the
  backend only after its CPU check. With other compilers, or without
  PFFFT_WIDE_TU, this file is empty: GCC and Clang build the backend inside
  pffft.c. Where the definitions leave the backend out, the MSVC object
  holds only a marker that says so.
*/

#if defined(PFFFT_WIDE_TU) && defined(_MSC_VER) && !defined(__clang__)
#if !defined(__AVX2__)
#error "pffft_wide_tu.c must be compiled with /arch:AVX2"
#endif
#define PFFFT_WIDE_TU_PART 1
#include "pffft_impl.h"
/* what this object holds, for the instruction audit, which reads it here
   (tests/isa_audit.cmake, --wide-object), where pffft_common.c's record is
   out of its reach (LTCG): with the backend, whether it may use FMA
   (PFFFT_DISABLE_FMA); without it (PFFFT_DISABLE_WIDE, an MSVC older than
   the backend needs, or no SSE backend, whatever the channel that set
   them) that it compiled none, so that the audit skips this object, data
   only, and requires no 8-lane function in the image */
extern const char pffft_wide_tu_marker[];
#if PFFFT_WIDE && defined(PFFFT_DISABLE_FMA)
const char pffft_wide_tu_marker[] = "pffft-w8-object:fma=off";
#elif PFFFT_WIDE
const char pffft_wide_tu_marker[] = "pffft-w8-object:fma=on";
#else
const char pffft_wide_tu_marker[] = "pffft-w8-object:disabled";
#endif
#else
typedef int pffft_wide_tu_unused; /* ISO C: a translation unit is not empty */
#endif
