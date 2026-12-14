// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
 */

/* the library's ISA record (src/pffft_isa_marker.h, as pffft_common.c
   compiles it) with PFFFT_DISABLE_FMA defined here, whatever the build's
   flags, definitions or forced headers say: it must say fma=off
   (check_isa_marker_fma_off, tests/isa_audit.cmake) */
#undef PFFFT_DISABLE_FMA
#define PFFFT_DISABLE_FMA 1
#include "pffft_isa_marker.h"
