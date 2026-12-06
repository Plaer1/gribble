/*
 * Copyright (c) 2026-present, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Types.h>

namespace Web::ContentBlocking {

enum class RequestProtection : u8 {
    BlockRemoteFonts = 1 << 0,
    BlockCspReports = 1 << 1,
    DisablePrefetching = 1 << 2,
    BlockScripting = 1 << 3,
    DisableCosmetics = 1 << 4,
    IgnoreGenericCosmetics = 1 << 5,
};

}
