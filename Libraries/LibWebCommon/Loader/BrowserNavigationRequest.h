/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibHTTP/Cache/CacheMode.h>
#include <LibHTTP/Cookie/Cookie.h>
#include <LibHTTP/Cookie/IncludeCredentials.h>
#include <LibHTTP/Header.h>
#include <LibHTTP/NetworkIsolationKey.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Export.h>
#include <LibWebCommon/Loader/DocumentIdentity.h>
#include <LibWebCommon/Loader/LoaderConfigSnapshot.h>

namespace Web::Loader {

// Bounded data for fingerprinting the browser's canonical, one-hop GET request. Method GET and an empty body are fixed
// by the fingerprint version; callers must validate the actual request method, body and response correlation separately.
struct WEBCOMMON_API BrowserNavigationRequest {
    URL::URL url;
    Vector<HTTP::Header> headers;
    HTTP::CacheMode cache_mode { HTTP::CacheMode::Default };
    HTTP::Cookie::IncludeCredentials include_credentials { HTTP::Cookie::IncludeCredentials::No };
    HTTP::Cookie::SameSiteContext same_site_context;
    HTTP::NetworkIsolationKey network_isolation_key;
};

// This bounded digest is only a comparison fingerprint. It is not a ticket, capability, or navigation authority.
WEBCOMMON_API ErrorOr<String> browser_navigation_request_fingerprint(BrowserNavigationRequest const&);

// Build the captured header/cache/partition/SameSite tuple for a source-less top-level GET. The caller supplies native
// navigation context explicitly. This constructs data only and does not issue a request or grant navigation authority.
WEBCOMMON_API ErrorOr<BrowserNavigationRequest> create_browser_navigation_request(URL::URL const&, LoaderConfig const&, HTTP::Cookie::SameSiteContext same_site_context, bool has_user_activation, Identity::SharedDocumentIdentity const* = nullptr);

}
