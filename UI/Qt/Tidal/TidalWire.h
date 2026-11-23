/*
 * Copyright (c) 2026, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * SONE wire parity constants and request-shape helpers. Values mirror
 * references/sone/src-tauri/src/tidal_api.rs exactly; keep them in sync.
 * Header policy from authenticated_get (tidal_api.rs:1534): Authorization
 * Bearer, plus x-tidal-client-version on /v2/ URLs only.
 */

#pragma once

#include <QByteArray>
#include <QList>
#include <QPair>

namespace Ladybird::TidalWire {

// TIDAL_CLIENT_VERSION (tidal_api.rs:58). Sent as x-tidal-client-version on v2.
inline constexpr char kClientVersion[] = "2026.9.15";

// OAuth scope sent in token requests (refresh_token / device / auth-code).
inline constexpr char kAuthScope[] = "r_usr w_usr w_sub";

// The exact header set SONE puts on an authenticated catalog GET.
// v2 URLs carry x-tidal-client-version; v1 and auth do not. `accept` is the
// Accept value the caller wants (SONE's reqwest GETs send none; the caller
// passes {} to match byte-for-byte). Content-Type / If-None-Match are
// request-specific and applied separately by the transport.
[[nodiscard]] inline QList<QPair<QByteArray, QByteArray>> requestHeaders(bool v2, bool authenticated,
    QByteArray const& token, QByteArray const& accept)
{
    QList<QPair<QByteArray, QByteArray>> headers;
    if (!accept.isEmpty())
        headers.append(qMakePair(QByteArray("Accept"), accept));
    if (authenticated)
        headers.append(qMakePair(QByteArray("Authorization"), QByteArray("Bearer ") + token));
    if (v2)
        headers.append(qMakePair(QByteArray("x-tidal-client-version"), QByteArray(kClientVersion)));
    return headers;
}

// True when a request path is a TIDAL v2 API route (needs the client-version
// header). Matches SONE's `url.contains("/v2/")` test (tidal_api.rs:1552).
[[nodiscard]] inline bool isV2Path(QByteArray const& path)
{
    return path.contains("/v2/");
}

}
