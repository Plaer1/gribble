/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/Checked.h>
#include <AK/Debug.h>
#include <AK/StringBuilder.h>
#include <LibCrypto/Hash/SHA2.h>
#include <LibHTTP/Port.h>
#include <LibURL/Site.h>
#include <LibWebCommon/Loader/BrowserNavigationRequest.h>
#include <LibWebCommon/Fetch/DocumentAccept.h>
#include <LibWebCommon/Loader/IdentityClientHints.h>
#include <LibWebCommon/SecureContexts/AbstractOperations.h>

namespace Web::Loader {

static constexpr size_t MAXIMUM_URL_BYTES = 16 * 1024;
static constexpr size_t MAXIMUM_HEADERS = 256;
static constexpr size_t MAXIMUM_HEADER_BYTES = 64 * 1024;
static constexpr size_t MAXIMUM_ENCODED_FIELD_BYTES = NumericLimits<u32>::max();

static void update_u8(Crypto::Hash::SHA256& hash, u8 value)
{
    hash.update(&value, sizeof(value));
}

static void update_u32_le(Crypto::Hash::SHA256& hash, u32 value)
{
    Array<u8, 4> bytes { static_cast<u8>(value), static_cast<u8>(value >> 8), static_cast<u8>(value >> 16), static_cast<u8>(value >> 24) };
    hash.update(bytes.data(), bytes.size());
}

static void update_u64_le(Crypto::Hash::SHA256& hash, u64 value)
{
    Array<u8, 8> bytes {};
    for (size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = static_cast<u8>(value >> (i * 8));
    hash.update(bytes.data(), bytes.size());
}

static ErrorOr<void> update_length(Crypto::Hash::SHA256& hash, size_t length)
{
    if (length > MAXIMUM_ENCODED_FIELD_BYTES)
        return Error::from_string_literal("Request fingerprint field is too large");
    update_u32_le(hash, static_cast<u32>(length));
    return {};
}

static ErrorOr<void> update_string(Crypto::Hash::SHA256& hash, StringView value)
{
    TRY(update_length(hash, value.bytes().size()));
    hash.update(value.bytes());
    return {};
}

static ErrorOr<String> diagnostic_sha256_hex(StringView value)
{
    auto hash = Crypto::Hash::SHA256::create();
    hash->update(value.bytes());
    auto digest = hash->digest();
    static constexpr char hex[] = "0123456789abcdef";
    StringBuilder builder(digest.data_length() * 2);
    for (auto byte : digest.bytes()) {
        TRY(builder.try_append(hex[byte >> 4]));
        TRY(builder.try_append(hex[byte & 0x0f]));
    }
    return builder.to_string();
}

static ErrorOr<String> diagnostic_sha256_hex(Utf16String const& value)
{
    auto hash = Crypto::Hash::SHA256::create();
    auto view = value.utf16_view();
    Array<u8, 256> buffer {};
    size_t offset = 0;
    while (offset < view.length_in_code_units()) {
        auto units = min(buffer.size() / 2, view.length_in_code_units() - offset);
        for (size_t i = 0; i < units; ++i) {
            auto code_unit = view.code_unit_at(offset + i);
            buffer[i * 2] = static_cast<u8>(code_unit);
            buffer[i * 2 + 1] = static_cast<u8>(code_unit >> 8);
        }
        hash->update(buffer.data(), units * 2);
        offset += units;
    }
    auto digest = hash->digest();
    static constexpr char hex[] = "0123456789abcdef";
    StringBuilder builder(digest.data_length() * 2);
    for (auto byte : digest.bytes()) {
        TRY(builder.try_append(hex[byte >> 4]));
        TRY(builder.try_append(hex[byte & 0x0f]));
    }
    return builder.to_string();
}

static ErrorOr<void> log_reload_fingerprint_components(BrowserNavigationRequest const& request, StringView fingerprint)
{
    auto serialized_url = request.url.serialize();
    auto url_hash = TRY(diagnostic_sha256_hex(serialized_url.bytes_as_string_view()));
    dbgln("TEMP_RELOAD_TUPLE fingerprint={} url_bytes={} url_sha256={}", fingerprint, serialized_url.bytes().size(), url_hash);
    dbgln("TEMP_RELOAD_TUPLE cache_mode={} reload={} reload_status_present={} reload_status={} credentials={} same_site_status={} top_level={} safe_method={}",
        to_underlying(request.cache_mode), request.reload_navigation, request.reloaded_document_same_site_status.has_value(),
        request.reloaded_document_same_site_status.has_value() ? to_underlying(*request.reloaded_document_same_site_status) : 0,
        to_underlying(request.include_credentials), to_underlying(request.same_site_context.status),
        request.same_site_context.is_top_level_navigation, request.same_site_context.is_safe_method);
    for (size_t index = 0; index < request.headers.size(); ++index) {
        auto const& header = request.headers[index];
        auto name = header.name.view();
        auto value = header.value.view();
        auto name_hash = TRY(diagnostic_sha256_hex(name));
        auto value_hash = TRY(diagnostic_sha256_hex(value));
        dbgln("TEMP_RELOAD_TUPLE header_index={} name_bytes={} name_sha256={} value_bytes={} value_sha256={}", index,
            name.bytes().size(), name_hash, value.bytes().size(), value_hash);
    }
    auto const& key = request.network_isolation_key;
    auto top_site_hash = TRY(diagnostic_sha256_hex(key.top_level_site));
    String frame_site_hash = "none"_string;
    if (key.frame_site.has_value())
        frame_site_hash = TRY(diagnostic_sha256_hex(*key.frame_site));
    dbgln("TEMP_RELOAD_TUPLE nik_top_bytes={} nik_top_sha256={} nik_frame_present={} nik_frame_bytes={} nik_frame_sha256={} subframe={} cross_site_main_frame={} cross_site_ancestor={}",
        key.top_level_site.length_in_code_units(), top_site_hash, key.frame_site.has_value(),
        key.frame_site.has_value() ? key.frame_site->length_in_code_units() : 0, frame_site_hash,
        key.is_subframe_document, key.is_cross_site_main_frame_navigation, key.has_cross_site_ancestor);
    return {};
}

static ErrorOr<void> update_utf16_string(Crypto::Hash::SHA256& hash, Utf16String const& value)
{
    auto view = value.utf16_view();
    TRY(update_length(hash, view.length_in_code_units()));
    Array<u8, 256> buffer {};
    size_t offset = 0;
    while (offset < view.length_in_code_units()) {
        auto units = min(buffer.size() / 2, view.length_in_code_units() - offset);
        for (size_t i = 0; i < units; ++i) {
            auto code_unit = view.code_unit_at(offset + i);
            buffer[i * 2] = static_cast<u8>(code_unit);
            buffer[i * 2 + 1] = static_cast<u8>(code_unit >> 8);
        }
        hash.update(buffer.data(), units * 2);
        offset += units;
    }
    return {};
}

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

    auto hash = Crypto::Hash::SHA256::create();
    // Versioned binary domain, fixed GET method and zero-length body.
    static constexpr u8 prefix[] { 'L', 'B', 'N', 'R', 2, 0, 'G', 'E', 'T', 0 };
    static constexpr u8 reload_prefix[] { 'L', 'B', 'N', 'R', 3, 0, 'G', 'E', 'T', 0 };
    if (request.reload_navigation)
        hash->update(reload_prefix, sizeof(reload_prefix));
    else
        hash->update(prefix, sizeof(prefix));
    update_u64_le(*hash, 0);

    TRY(update_string(*hash, request.url.serialize().bytes_as_string_view()));
    update_u32_le(*hash, static_cast<u32>(request.headers.size()));
    for (auto const& header : request.headers) {
        auto name = header.name.view();
        TRY(update_length(*hash, name.bytes().size()));
        Array<u8, 128> lowercase_buffer {};
        size_t offset = 0;
        while (offset < name.bytes().size()) {
            auto count = min(lowercase_buffer.size(), name.bytes().size() - offset);
            for (size_t i = 0; i < count; ++i) {
                auto character = static_cast<u8>(name[offset + i]);
                if (character >= 'A' && character <= 'Z')
                    character += 'a' - 'A';
                lowercase_buffer[i] = character;
            }
            hash->update(lowercase_buffer.data(), count);
            offset += count;
        }
        TRY(update_string(*hash, header.value.view()));
    }
    update_u8(*hash, static_cast<u8>(request.cache_mode));
    if (request.reload_navigation) {
        update_u8(*hash, 1);
        update_u8(*hash, static_cast<u8>(*request.reloaded_document_same_site_status));
    }
    update_u8(*hash, static_cast<u8>(request.include_credentials));
    update_u8(*hash, static_cast<u8>(request.same_site_context.status));
    update_u8(*hash, request.same_site_context.is_top_level_navigation ? 1 : 0);
    update_u8(*hash, request.same_site_context.is_safe_method ? 1 : 0);
    TRY(update_utf16_string(*hash, request.network_isolation_key.top_level_site));
    // URL-bound HTTP(S) requests require a non-opaque frame site; retain an explicit presence bit in the wire digest.
    update_u8(*hash, request.network_isolation_key.frame_site.has_value() ? 1 : 0);
    TRY(update_utf16_string(*hash, *request.network_isolation_key.frame_site));
    update_u8(*hash, request.network_isolation_key.is_subframe_document ? 1 : 0);
    update_u8(*hash, request.network_isolation_key.is_cross_site_main_frame_navigation ? 1 : 0);
    update_u8(*hash, request.network_isolation_key.has_cross_site_ancestor ? 1 : 0);

    auto digest = hash->digest();
    static constexpr char hex[] = "0123456789abcdef";
    StringBuilder builder(digest.data_length() * 2);
    for (auto byte : digest.bytes()) {
        TRY(builder.try_append(hex[byte >> 4]));
        TRY(builder.try_append(hex[byte & 0x0f]));
    }
    auto fingerprint = TRY(builder.to_string());
    if (request.reload_navigation)
        TRY(log_reload_fingerprint_components(request, fingerprint));
    return fingerprint;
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
        : loader_config.user_agent_for_url(url);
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
