/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibIPC/Decoder.h>
#include <LibIPC/Encoder.h>
#include <LibWebCommon/Fetch/Infrastructure/HTTP/BodyLimits.h>
#include <LibWebCommon/HTML/NavigationParamsDescriptor.h>

namespace IPC {

template<>
ErrorOr<void> encode(Encoder& encoder, Web::HTML::BrowserOwnedNavigationResponseBodyHandle const& body)
{
    constexpr size_t max_top_level_site_code_units = 16 * 1024;
    if (body.handle.request_server_client_id < 0)
        return Error::from_string_literal("Invalid RequestServer client ID in browser-owned body handle");
    if (body.prefix.size() > Web::Fetch::Infrastructure::MAX_SNIFF_BYTES)
        return Error::from_string_literal("Browser-owned navigation body prefix exceeds its limit");
    if (body.handle.request_server_top_level_site.has_value()
        && body.handle.request_server_top_level_site->length_in_code_units() > max_top_level_site_code_units)
        return Error::from_string_literal("Browser-owned navigation body site exceeds its limit");

    TRY(encoder.encode(body.handle));
    TRY(encoder.encode(body.prefix));
    return {};
}

template<>
ErrorOr<Web::HTML::BrowserOwnedNavigationResponseBodyHandle> decode(Decoder& decoder)
{
    constexpr size_t max_top_level_site_code_units = 16 * 1024;
    auto client_id = TRY(decoder.decode<int>());
    if (client_id < 0)
        return Error::from_string_literal("Invalid RequestServer client ID in browser-owned body handle");

    auto request_id = TRY(decoder.decode<u64>());
    Optional<Utf16String> top_level_site;
    if (TRY(decoder.decode<bool>()))
        top_level_site = TRY(decoder.decode_with_max_size<Utf16String>(max_top_level_site_code_units));
    auto devtools_request_id = TRY(decoder.decode<Optional<u64>>());
    auto prefix = TRY(decoder.decode_with_max_size<ByteBuffer>(Web::Fetch::Infrastructure::MAX_SNIFF_BYTES));
    return Web::HTML::BrowserOwnedNavigationResponseBodyHandle {
        .handle = {
            .request_server_client_id = client_id,
            .request_server_request_id = request_id,
            .request_server_top_level_site = move(top_level_site),
            .devtools_request_id = devtools_request_id,
        },
        .prefix = move(prefix),
    };
}

}
