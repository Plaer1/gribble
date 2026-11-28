/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/String.h>
#include <AK/Optional.h>
#include <AK/Types.h>
#include <AK/Utf16String.h>
#include <LibWebCommon/HTML/CrossProcessId.h>

namespace Web::Loader {

// Correlates a renderer Fetch with a browser-owned top-level navigation. It is
// deliberately only an identifier; possession of it grants no browser authority.
struct BrowserNavigationCorrelation {
    HTML::CrossProcessId navigable_id;
    Utf16String navigation_id;
    Optional<Utf16String> initial_top_level_site;
};

enum class BrowserNavigationDisposition : u8 {
    Declined = 0,
    Issued = 1,
    Failed = 2,
};

struct BrowserNavigationResult {
    BrowserNavigationDisposition disposition { BrowserNavigationDisposition::Declined };
    int request_server_client_id { -1 };
    u64 request_server_request_id { 0 };
};

}
