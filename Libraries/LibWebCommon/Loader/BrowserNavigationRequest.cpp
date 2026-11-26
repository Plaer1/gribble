/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/Checked.h>
#include <AK/StringBuilder.h>
#include <LibHTTP/Port.h>
#include <LibURL/Site.h>
#include <LibWebCommon/Loader/BrowserNavigationRequest.h>
#include <LibWebCommon/Fetch/DocumentAccept.h>
#include <LibWebCommon/Loader/IdentityClientHints.h>
#include <LibWebCommon/RustFFI.h>
#include <LibWebCommon/SecureContexts/AbstractOperations.h>

namespace Web::Loader {

static constexpr size_t MAXIMUM_URL_BYTES = 16 * 1024;
static constexpr size_t MAXIMUM_HEADERS = 256;
static constexpr size_t MAXIMUM_HEADER_BYTES = 64 * 1024;

static bool valid_cache_mode(HTTP::CacheMode mode)
{
    switch (mode) {
    case HTTP::CacheMode::Default:
    case HTTP::CacheMode::NoStore:
    case HTTP::CacheMode::Reload:
    case HTTP::CacheMode::NoCache:
    case HTTP::CacheMode::ForceCache:
    case HTTP::CacheMode::OnlyIfCached:
        return true;
    }
    return false;
}

static bool valid_same_site_status(HTTP::Cookie::SameSiteStatus status)
{
    switch (status) {
    case HTTP::Cookie::SameSiteStatus::CrossSite:
    case HTTP::Cookie::SameSiteStatus::SameSite:
        return true;
    }
    return false;
}

static bool valid_credentials_mode(HTTP::Cookie::IncludeCredentials mode)
{
    switch (mode) {
    case HTTP::Cookie::IncludeCredentials::No:
    case HTTP::Cookie::IncludeCredentials::Yes:
        return true;
    }
    return false;
}

static ErrorOr<void> validate_request(BrowserNavigationRequest const& request)
{
    auto const& url = request.url;
    if (!url.scheme().is_one_of("http"sv, "https"sv) || !url.host().has_value() || url.includes_credentials()
        || (url.port().has_value() && HTTP::is_bad_port(*url.port())))
        return Error::from_string_literal("Request fingerprint requires a credential-free HTTP(S) URL");
    if (url.serialize().bytes().size() > MAXIMUM_URL_BYTES)
        return Error::from_string_literal("Request fingerprint URL exceeds its size limit");
    if (!valid_cache_mode(request.cache_mode) || !valid_credentials_mode(request.include_credentials) || !valid_same_site_status(request.same_site_context.status)
        || (request.reloaded_document_same_site_status.has_value() && !valid_same_site_status(*request.reloaded_document_same_site_status))
        || (request.reload_navigation != request.reloaded_document_same_site_status.has_value())
        || (request.reload_navigation && (!request.same_site_context.is_top_level_navigation || !request.same_site_context.is_safe_method
            || (request.cache_mode != HTTP::CacheMode::NoCache && request.cache_mode != HTTP::CacheMode::Reload && request.cache_mode != HTTP::CacheMode::NoStore))))
        return Error::from_string_literal("Request fingerprint has an invalid enum value");
    if (request.headers.size() > MAXIMUM_HEADERS)
        return Error::from_string_literal("Request fingerprint has too many headers");

    size_t combined_header_bytes = 0;
    for (auto const& header : request.headers) {
        auto name = header.name.view();
        auto value = header.value.view();
        if (!HTTP::is_header_name(name) || !HTTP::is_header_value(value))
            return Error::from_string_literal("Request fingerprint contains an invalid header");
        if (name.bytes().size() > MAXIMUM_HEADER_BYTES - combined_header_bytes)
            return Error::from_string_literal("Request fingerprint headers exceed their size limit");
        combined_header_bytes += name.bytes().size();
        if (value.bytes().size() > MAXIMUM_HEADER_BYTES - combined_header_bytes)
            return Error::from_string_literal("Request fingerprint headers exceed their size limit");
        combined_header_bytes += value.bytes().size();
    }

    auto expected_site = URL::Site::serialize_for_partitioning(url.origin());
    if (!expected_site.has_value())
        return Error::from_string_literal("Request fingerprint URL has no partitionable site");
    auto const& key = request.network_isolation_key;
    if (key.top_level_site != *expected_site || !key.frame_site.has_value() || *key.frame_site != *expected_site
        || key.is_subframe_document || key.has_cross_site_ancestor)
        return Error::from_string_literal("Request fingerprint network isolation key does not match its URL");
    return {};
}

ErrorOr<String> browser_navigation_request_fingerprint(BrowserNavigationRequest const& request)
{
    TRY(validate_request(request));

    // NB: The wire encoding lives in libwebcommon_rust; only the request-policy validation above stays here.
    auto serialized_url = request.url.serialize();
    Vector<FFI::FingerprintHeaderFFI> headers;
    headers.ensure_capacity(request.headers.size());
    for (auto const& header : request.headers) {
        auto name = header.name.view().bytes();
        auto value = header.value.view().bytes();
        headers.unchecked_append(FFI::FingerprintHeaderFFI {
            .name = AK::ReadonlySpan<u8> { name.data(), name.size() },
            .value = AK::ReadonlySpan<u8> { value.data(), value.size() },
        });
    }

    auto site_code_units = [](Utf16String const& site) {
        auto view = site.utf16_view();
        Vector<u16> units;
        units.ensure_capacity(view.length_in_code_units());
        for (size_t i = 0; i < view.length_in_code_units(); ++i)
            units.unchecked_append(view.code_unit_at(i));
        return units;
    };
    auto top_level_site = site_code_units(request.network_isolation_key.top_level_site);
    auto frame_site = site_code_units(*request.network_isolation_key.frame_site);

    FFI::FingerprintInputFFI input {
        .url = AK::ReadonlySpan<u8> { serialized_url.bytes().data(), serialized_url.bytes().size() },
        .headers = headers.data(),
        .header_count = headers.size(),
        .cache_mode = static_cast<u8>(request.cache_mode),
        .include_credentials = static_cast<u8>(request.include_credentials == HTTP::Cookie::IncludeCredentials::Yes),
        .same_site_status = static_cast<u8>(request.same_site_context.status),
        .is_top_level_navigation = static_cast<u8>(request.same_site_context.is_top_level_navigation),
        .is_safe_method = static_cast<u8>(request.same_site_context.is_safe_method),
        .reload_navigation = static_cast<u8>(request.reload_navigation),
        .has_reloaded_status = static_cast<u8>(request.reloaded_document_same_site_status.has_value()),
        .reloaded_document_same_site_status = static_cast<u8>(request.reloaded_document_same_site_status.value_or(HTTP::Cookie::SameSiteStatus::SameSite)),
        .top_level_site = AK::ReadonlySpan<u16> { top_level_site.data(), top_level_site.size() },
        .frame_site = AK::ReadonlySpan<u16> { frame_site.data(), frame_site.size() },
        .is_subframe_document = static_cast<u8>(request.network_isolation_key.is_subframe_document),
        .is_cross_site_main_frame_navigation = static_cast<u8>(request.network_isolation_key.is_cross_site_main_frame_navigation),
        .has_cross_site_ancestor = static_cast<u8>(request.network_isolation_key.has_cross_site_ancestor),
    };

    u8 digest[32];
    if (!FFI::browser_navigation_fingerprint(&input, digest))
        return Error::from_string_literal("Request fingerprint field is too large");

    static constexpr char hex[] = "0123456789abcdef";
    StringBuilder builder(sizeof(digest) * 2);
    for (auto byte : digest) {
        TRY(builder.try_append(hex[byte >> 4]));
        TRY(builder.try_append(hex[byte & 0x0f]));
    }
    return builder.to_string();
}

ErrorOr<BrowserNavigationRequest> create_browser_navigation_request(URL::URL const& url, LoaderConfig const& loader_config, HTTP::Cookie::SameSiteContext same_site_context, bool has_user_activation, Identity::SharedDocumentIdentity const* identity, Optional<HTTP::CacheMode> cache_mode_override, bool reload_navigation, Optional<HTTP::Cookie::SameSiteStatus> reloaded_document_same_site_status, bool user_agent_initiated, Optional<URL::Origin> request_origin, Optional<URL::URL> referrer_url)
{
    if (identity)
        TRY(Identity::DocumentIdentityCodec::validate(identity->identity));

    if (loader_config.preferred_languages.is_empty())
        return Error::from_string_literal("Browser navigation requires at least one preferred language");
    if (reload_navigation && !user_agent_initiated && !request_origin.has_value())
        return Error::from_string_literal("Browser reload fingerprint requires the native request origin");

    auto language_separator_count = loader_config.preferred_languages.size() - 1;
    if (language_separator_count > MAXIMUM_HEADER_BYTES)
        return Error::from_string_literal("Browser navigation Accept-Language exceeds its size limit");
    size_t accept_language_bytes = language_separator_count;
    for (auto const& language : loader_config.preferred_languages) {
        if (language.bytes().size() > MAXIMUM_HEADER_BYTES - accept_language_bytes)
            return Error::from_string_literal("Browser navigation Accept-Language exceeds its size limit");
        accept_language_bytes += language.bytes().size();
    }

    auto trustworthy = SecureContexts::is_url_potentially_trustworthy(url) == SecureContexts::Trustworthiness::PotentiallyTrustworthy;

    BrowserNavigationRequest request {
        .url = url,
        .headers = {},
        .cache_mode = reload_navigation && identity && identity->identity.mode == Identity::DocumentIdentityMode::Resolved
            ? HTTP::CacheMode::NoStore
            : cache_mode_override.value_or(identity && identity->identity.mode == Identity::DocumentIdentityMode::Resolved ? HTTP::CacheMode::NoStore : HTTP::CacheMode::Default),
        .reload_navigation = reload_navigation,
        .reloaded_document_same_site_status = reloaded_document_same_site_status,
        .include_credentials = HTTP::Cookie::IncludeCredentials::Yes,
        .same_site_context = same_site_context,
        .network_isolation_key = {},
    };
    size_t combined_header_bytes = 0;

    auto append_header = [&](HTTP::Header header) -> ErrorOr<void> {
        auto name = header.name.view();
        auto normalized_value = HTTP::normalize_header_value(header.value.view());
        if (!HTTP::is_header_name(name) || !HTTP::is_header_value(normalized_value))
            return Error::from_string_literal("Browser navigation header is invalid");
        if (name.bytes().size() > MAXIMUM_HEADER_BYTES - combined_header_bytes)
            return Error::from_string_literal("Browser navigation headers exceed their size limit");
        combined_header_bytes += name.bytes().size();
        if (normalized_value.bytes().size() > MAXIMUM_HEADER_BYTES - combined_header_bytes)
            return Error::from_string_literal("Browser navigation headers exceed their size limit");
        combined_header_bytes += normalized_value.bytes().size();
        header.value = ByteString::copy(normalized_value.bytes());
        request.headers.append(move(header));
        return {};
    };

    auto append_raw_header = [&](StringView name, StringView value) -> ErrorOr<void> {
        auto normalized_value = HTTP::normalize_header_value(value);
        if (!HTTP::is_header_name(name) || !HTTP::is_header_value(normalized_value))
            return Error::from_string_literal("Browser navigation header is invalid");
        if (name.bytes().size() > MAXIMUM_HEADER_BYTES - combined_header_bytes)
            return Error::from_string_literal("Browser navigation headers exceed their size limit");
        auto bytes_after_name = combined_header_bytes + name.bytes().size();
        if (normalized_value.bytes().size() > MAXIMUM_HEADER_BYTES - bytes_after_name)
            return Error::from_string_literal("Browser navigation headers exceed their size limit");
        return append_header({ .name = ByteString::copy(name.bytes()), .value = ByteString::copy(normalized_value.bytes()) });
    };
    auto append_isomorphic_header = [&](StringView name, StringView value) -> ErrorOr<void> {
        return append_header(HTTP::Header::isomorphic_encode(name, value));
    };

    TRY(append_isomorphic_header("Accept"sv, Fetch::Fetching::document_accept_header_value));

    StringBuilder accept_language(accept_language_bytes);
    accept_language.join(","sv, loader_config.preferred_languages);
    TRY(append_isomorphic_header("Accept-Language"sv, accept_language.string_view()));

    // Fetching navigations append this header after the language preferences.
    TRY(append_raw_header("Upgrade-Insecure-Requests"sv, "1"sv));

    if (referrer_url.has_value()) {
        auto serialized_referrer = referrer_url->serialize();
        TRY(append_raw_header("Referer"sv, serialized_referrer.bytes_as_string_view()));
    }

    if (trustworthy) {
        TRY(append_raw_header("Sec-Fetch-Dest"sv, "document"sv));
        TRY(append_raw_header("Sec-Fetch-Mode"sv, "navigate"sv));
        StringView sec_fetch_site = "none"sv;
        if (!user_agent_initiated && request_origin.has_value()) {
            sec_fetch_site = "same-origin"sv;
            if (!request_origin->is_same_origin(url.origin()))
                sec_fetch_site = request_origin->is_same_site(url.origin()) ? "same-site"sv : "cross-site"sv;
        }
        TRY(append_raw_header("Sec-Fetch-Site"sv, sec_fetch_site));
        if (has_user_activation)
            TRY(append_raw_header("Sec-Fetch-User"sv, "?1"sv));
    }

    auto wire_user_agent = identity && identity->identity.user_agent.has_value()
        ? *identity->identity.user_agent
        : loader_config.user_agent_for(url.origin(), url.origin());
    TRY(append_raw_header("User-Agent"sv, wire_user_agent));

    // Match Fetch's cache-control header generation for each cache mode.
    if (request.cache_mode == HTTP::CacheMode::NoCache) {
        TRY(append_raw_header("Cache-Control"sv, "max-age=0"sv));
    } else if (request.cache_mode == HTTP::CacheMode::NoStore || request.cache_mode == HTTP::CacheMode::Reload) {
        TRY(append_raw_header("Pragma"sv, "no-cache"sv));
        TRY(append_raw_header("Cache-Control"sv, "no-cache"sv));
    }

    if (loader_config.enable_global_privacy_control)
        TRY(append_raw_header("Sec-GPC"sv, "1"sv));

    if (trustworthy) {
        auto hints = Identity::user_agent_client_hints(identity, wire_user_agent);
        if (hints.has_value() && !hints->brands.is_empty()) {
            auto brands = Identity::serialize_client_hint_brand_list(hints->brands);
            TRY(append_raw_header("Sec-CH-UA"sv, brands.view()));
            TRY(append_raw_header("Sec-CH-UA-Mobile"sv, hints->mobile ? "?1"sv : "?0"sv));
            auto platform = ByteString::formatted("\"{}\"", hints->platform);
            TRY(append_raw_header("Sec-CH-UA-Platform"sv, platform.view()));
        }
    }

    auto site = URL::Site::serialize_for_partitioning(url.origin());
    if (!site.has_value())
        return Error::from_string_literal("Browser navigation URL has no partitionable site");
    request.network_isolation_key = {
        .top_level_site = *site,
        .frame_site = *site,
        .is_subframe_document = false,
        .is_cross_site_main_frame_navigation = true,
        .has_cross_site_ancestor = false,
    };

    TRY(browser_navigation_request_fingerprint(request));
    return request;
}

}
