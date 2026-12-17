// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
 */

/*
  The transforms of the native 4-lane SSE implementation compiled for AVX2
  and FMA (PFFFT_V3_BUILT: pffft_wide_config.h; pffft_impl.h), which
  pffft.c's public functions run for a setup with PFFFT_SETUP_V3, chosen
  after the CPU check. GCC and Clang compile them with target pragmas, so
  this file takes pffft.c's flags; MSVC needs /arch:AVX2 for it. Define
  PFFFT_V3_TU for this file and pffft.c (CMakeLists.txt does both). Its
  functions are all named pffft_v3_* (tests/check_v3_names.py): the
  instruction audit allows AVX2 and FMA in those alone. Without
  PFFFT_V3_BUILT (PFFFT_DISABLE_V3 or PFFFT_DISABLE_FMA among pffft.c's
  definitions, or a target without the 8-lane backend) this file has no
  function, only pffft_v3_tu_built. Where pffft.c's baseline code is fused
  already, only setups with a kernel of the last complex pass use the copy
  (PFFFT_V3_FUSED).
*/

#define PFFFT_V3_TU_PART 1
#include "pffft_impl.h"

#if PFFFT_V3_BUILT
/* the marker that this object has the copy: tests/check_v3_names.py then
   requires its entries, and the instruction audit of MSVC objects audits
   it (tests/isa_audit.cmake, --v3-object: without it and without code it
   is skipped) */
extern const char pffft_v3_tu_marker[];
const char pffft_v3_tu_marker[] = "pffft-v3-copy:built";

/* which [re | im] kernels of the last complex pass (pffft_passes_impl.h)
   this object has, for tests/check_v3_names.py: "pffft-v3-ri:" and '6'
   (radix 4, 8 and 6), '4' (radix 4 alone: PFFFT_TERMINAL_RADIX8 0) or
   '0' (none: a PFFFT_V3_RI_MIN_BYTES that no pass reaches, by the
   comparison the passes make, lets the compiler leave them out) */
#define PFFFT_V3_RI_TAG                                                                                                \
    ((unsigned long long)(PFFFT_V3_RI_MIN_BYTES) >= 8ull * (unsigned long long)(PFFFT_MAX_N) ? '0'                     \
     : PFFFT_TERMINAL_RADIX8                                                                 ? '6'                     \
                                                                                             : '4')
extern const char pffft_v3_ri_marker[];
const char pffft_v3_ri_marker[] = {'p', 'f', 'f', 'f', 't', '-', 'v', '3', '-', 'r', 'i', ':', PFFFT_V3_RI_TAG, '\0'};
#undef PFFFT_V3_RI_TAG
#endif

/* whether this file compiled the copy, which pffft.c reports
   (pffft_internal_v3_unit_built()) and the tests compare with its use of
   the copy. Data, in every build: a unit
   with a definition, as ISO C asks, and no function that runs before the
   CPU check. */
extern const int pffft_v3_tu_built;
const int pffft_v3_tu_built = PFFFT_V3_BUILT;
