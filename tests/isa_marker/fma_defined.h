// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
 */

/* a header a build forces on every unit (tools/quality.sh), which defines
   PFFFT_DISABLE_FMA after the command line's definitions */
#undef PFFFT_DISABLE_FMA
#define PFFFT_DISABLE_FMA 1
