/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/String.h>
#include <AK/Types.h>

namespace UserCSSCompiler {

struct Result {
    bool success { false };
    String css;
    String error_code;
    u32 line { 0 };
    u32 column { 0 };
    String compiler_identity {};
};

}
