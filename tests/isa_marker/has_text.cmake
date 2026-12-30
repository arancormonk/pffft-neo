# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
# cmake -DOBJECT=FILE -DTEXT=TEXT -P has_text.cmake: fails unless the file's
# bytes hold the text (tests/isa_audit.cmake: that an object has the macro
# definitions in its debug information which its test is about)
file(STRINGS "${OBJECT}" found REGEX "${TEXT}" LIMIT_COUNT 1)
if(NOT found)
    message(FATAL_ERROR "${OBJECT} does not hold ${TEXT}")
endif()
