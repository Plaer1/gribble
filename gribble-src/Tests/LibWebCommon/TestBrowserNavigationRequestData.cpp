/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibCore/BrowserVersion.h>
#include <LibHTTP/Header.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibURL/Site.h>
#include <LibWebCommon/Loader/BrowserNavigationRequest.h>
#include <LibWebCommon/Loader/IdentityClientHints.h>
#include <LibWebCommon/Loader/SiteCompatibility.h>
#include <LibWebCommon/ReferrerPolicy/ReferrerPolicy.h>

using namespace Web::Loader;

static HTTP::Cookie::SameSiteContext same_site_top_level_get()
{
    return {
        .status = HTTP::Cookie::SameSiteStatus::SameSite,
        .is_top_level_navigation = true,
        .is_safe_method = true,
    };
}

static BrowserNavigationRequest make_request(StringView input = "https://example.com/path?q=1#frag"sv)
{
    auto url = URL::Parser::basic_parse(input);
    VERIFY(url.has_value());
    auto site = URL::Site::serialize_for_partitioning(url->origin());
    VERIFY(site.has_value());
    return {
        .url = url.release_value(),
        .headers = {},
        .cache_mode = HTTP::CacheMode::Default,
        .reload_navigation = false,
        .reloaded_document_same_site_status = {},
        .include_credentials = HTTP::Cookie::IncludeCredentials::Yes,
        .same_site_context = same_site_top_level_get(),
        .network_isolation_key = {
            .top_level_site = *site,
            .frame_site = *site,
            .is_subframe_document = false,
            .is_cross_site_main_frame_navigation = false,
            .has_cross_site_ancestor = false,
        },
    };
}

static String fingerprint(BrowserNavigationRequest const& request)
{
    return MUST(browser_navigation_request_fingerprint(request));
}

static Web::LoaderConfig make_loader_config(bool enable_gpc = false, Vector<String> preferred_languages = { "en-US"_string, "fr"_string })
{
    return {
        .user_agent = "Ladybird/1.0"_string,
        .site_compatibility = adopt_ref(*new Web::SharedSiteCompatibilityData(Web::SiteCompatibilityData {})),
        .preferred_languages = move(preferred_languages),
        .enable_global_privacy_control = enable_gpc,
    };
}

static URL::URL parse_url(StringView input)
{
    auto url = URL::Parser::basic_parse(input);
    VERIFY(url.has_value());
    return url.release_value();
}

static void expect_header(BrowserNavigationRequest const& request, size_t index, StringView name, StringView value)
{
    EXPECT(index < request.headers.size());
    if (index >= request.headers.size())
        return;
    EXPECT_EQ(request.headers[index].name.view(), name);
    EXPECT_EQ(request.headers[index].value.view(), value);
}

TEST_CASE(browser_navigation_request_builder_constructs_trustworthy_native_tuple)
{
    auto loader = make_loader_config(true, { "en-US"_string, "fr"_string });
    auto request = MUST(create_browser_navigation_request(parse_url("https://example.com/path"sv), loader, same_site_top_level_get(), true));
    EXPECT_EQ(request.cache_mode, HTTP::CacheMode::Default);
    EXPECT_EQ(request.include_credentials, HTTP::Cookie::IncludeCredentials::Yes);
    EXPECT_EQ(request.headers.size(), 9uz);
    expect_header(request, 0, "Accept"sv, "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8"sv);
    expect_header(request, 1, "Accept-Language"sv, "en-US,fr"sv);
    expect_header(request, 2, "Upgrade-Insecure-Requests"sv, "1"sv);
    expect_header(request, 3, "Sec-Fetch-Dest"sv, "document"sv);
    expect_header(request, 4, "Sec-Fetch-Mode"sv, "navigate"sv);
    expect_header(request, 5, "Sec-Fetch-Site"sv, "none"sv);
    expect_header(request, 6, "Sec-Fetch-User"sv, "?1"sv);
    expect_header(request, 7, "User-Agent"sv, "Ladybird/1.0"sv);
    expect_header(request, 8, "Sec-GPC"sv, "1"sv);
    EXPECT_EQ(request.network_isolation_key.top_level_site, "https://example.com"_utf16);
    EXPECT(request.network_isolation_key.frame_site.has_value());
    EXPECT_EQ(*request.network_isolation_key.frame_site, "https://example.com"_utf16);
    EXPECT(!request.network_isolation_key.is_subframe_document);
    EXPECT(request.network_isolation_key.is_cross_site_main_frame_navigation);
    EXPECT(!request.network_isolation_key.has_cross_site_ancestor);

    auto unactivated_request = MUST(create_browser_navigation_request(parse_url("https://example.com/path"sv), loader, same_site_top_level_get(), false));
    EXPECT_EQ(unactivated_request.headers.size() + 1, request.headers.size());
    EXPECT(unactivated_request.headers.find_if([](auto const& header) { return header.name.view() == "Sec-Fetch-User"sv; }) == unactivated_request.headers.end());
}

TEST_CASE(browser_navigation_request_builder_uses_resolved_wire_identity_and_cache_controls)
{
    Web::Identity::DocumentIdentity identity;
    identity.policy_revision = 1;
    identity.mode = Web::Identity::DocumentIdentityMode::Resolved;
    identity.user_agent = ""_string;
    identity.navigator_overrides.append({
        .property = Web::Identity::NavigatorScalarProperty::UserAgent,
        .action = Web::Identity::NavigatorScalarAction::Set,
        .value = "JS-only override"_string,
    });
    identity.client_hints.mode = Web::Identity::ClientHintsMode::Explicit;
    identity.client_hints.brands.append({ "TestBrand"_string, "7"_string });
    identity.client_hints.mobile = true;
    identity.client_hints.platform = "TestOS"_string;
    auto shared_identity = adopt_ref(*new Web::Identity::SharedDocumentIdentity(move(identity)));

    auto request = MUST(create_browser_navigation_request(parse_url("https://example.com/path"sv), make_loader_config(), same_site_top_level_get(), true, shared_identity.ptr()));
    EXPECT_EQ(request.cache_mode, HTTP::CacheMode::NoStore);
    EXPECT_EQ(request.headers.size(), 13uz);
    expect_header(request, 2, "Upgrade-Insecure-Requests"sv, "1"sv);
    expect_header(request, 7, "User-Agent"sv, ""sv);
    expect_header(request, 8, "Pragma"sv, "no-cache"sv);
    expect_header(request, 9, "Cache-Control"sv, "no-cache"sv);
    expect_header(request, 10, "Sec-CH-UA"sv, "\"TestBrand\";v=\"7\""sv);
    expect_header(request, 11, "Sec-CH-UA-Mobile"sv, "?1"sv);
    expect_header(request, 12, "Sec-CH-UA-Platform"sv, "\"TestOS\""sv);
}

TEST_CASE(browser_navigation_request_builder_honors_hint_omission_and_untrusted_http)
{
    Web::Identity::DocumentIdentity identity;
    identity.policy_revision = 1;
    identity.mode = Web::Identity::DocumentIdentityMode::Resolved;
    identity.user_agent = "Fallback/2.0"_string;
    identity.client_hints.mode = Web::Identity::ClientHintsMode::Omit;
    auto shared_identity = adopt_ref(*new Web::Identity::SharedDocumentIdentity(move(identity)));

    auto request = MUST(create_browser_navigation_request(parse_url("https://example.com/path"sv), make_loader_config(), same_site_top_level_get(), true, shared_identity.ptr()));
    EXPECT_EQ(request.headers.size(), 10uz);
    EXPECT_EQ(request.headers[2].name.view(), "Upgrade-Insecure-Requests"sv);
    EXPECT_EQ(request.headers[3].name.view(), "Sec-Fetch-Dest"sv);
    EXPECT_EQ(request.headers[7].name.view(), "User-Agent"sv);
    EXPECT_EQ(request.headers[8].name.view(), "Pragma"sv);
    EXPECT_EQ(request.headers[9].name.view(), "Cache-Control"sv);

    request = MUST(create_browser_navigation_request(parse_url("http://example.com/path"sv), make_loader_config(), same_site_top_level_get(), true, shared_identity.ptr()));
    EXPECT_EQ(request.headers.size(), 6uz);
    expect_header(request, 0, "Accept"sv, "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8"sv);
    expect_header(request, 1, "Accept-Language"sv, "en-US,fr"sv);
    expect_header(request, 2, "Upgrade-Insecure-Requests"sv, "1"sv);
    expect_header(request, 3, "User-Agent"sv, "Fallback/2.0"sv);
    EXPECT_EQ(request.headers[4].name.view(), "Pragma"sv);
    EXPECT_EQ(request.headers[5].name.view(), "Cache-Control"sv);
    EXPECT_EQ(request.cache_mode, HTTP::CacheMode::NoStore);
}

TEST_CASE(browser_navigation_request_builder_derives_hints_from_final_wire_user_agent)
{
    auto loader = make_loader_config();
    loader.user_agent = "Mozilla/5.0 (X11; Linux x86_64) Chrome/120.0.0.0 Safari/537.36 " BROWSER_NAME "/120.3.0"_string;
    auto request = MUST(create_browser_navigation_request(parse_url("https://example.com/"sv), loader, same_site_top_level_get(), true));
    EXPECT_EQ(request.headers.size(), 11uz);
    expect_header(request, 2, "Upgrade-Insecure-Requests"sv, "1"sv);
    expect_header(request, 7, "User-Agent"sv, "Mozilla/5.0 (X11; Linux x86_64) Chrome/120.0.0.0 Safari/537.36 " BROWSER_NAME "/120.3.0"sv);
    expect_header(request, 8, "Sec-CH-UA"sv, "\"Not_A Brand\";v=\"8\", \"Chromium\";v=\"120\", \"" BROWSER_NAME "\";v=\"120\""sv);
    expect_header(request, 9, "Sec-CH-UA-Mobile"sv, "?0"sv);
    expect_header(request, 10, "Sec-CH-UA-Platform"sv, "\"Linux\""sv);
}

TEST_CASE(browser_navigation_request_builder_keeps_raw_wire_bytes_distinct_from_isomorphic_language)
{
    auto loader = make_loader_config(false, { "é"_string });
    loader.user_agent = "Brøwser/1"_string;
    auto request = MUST(create_browser_navigation_request(parse_url("http://example.com/"sv), loader, same_site_top_level_get(), true));

    auto const& accept_language = request.headers[1].value;
    EXPECT_EQ(accept_language.bytes().size(), 1uz);
    EXPECT_EQ(accept_language.bytes()[0], 0xE9);

    expect_header(request, 2, "Upgrade-Insecure-Requests"sv, "1"sv);
    auto const& user_agent = request.headers[3].value;
    auto expected_user_agent = "Brøwser/1"_string;
    EXPECT_EQ(user_agent.bytes().size(), expected_user_agent.bytes().size());
    EXPECT_EQ(user_agent.bytes()[2], 0xC3);
    EXPECT_EQ(user_agent.bytes()[3], 0xB8);
}

TEST_CASE(browser_navigation_request_builder_uses_site_compatibility_for_native_and_fallback)
{
    auto site_data = Web::SiteCompatibilityData {};
    site_data.add_rule(MUST(Web::SiteCompatibilityRule::create({ "https://example.com"_string }, { Web::UserAgentTransformation::HideLadybird })));
    auto loader = Web::LoaderConfig {
        .user_agent = "Ladybird/1.0 Chrome/120.0.0.0"_string,
        .site_compatibility = adopt_ref(*new Web::SharedSiteCompatibilityData(move(site_data))),
        .preferred_languages = { "en-US"_string },
    };

    auto native_request = MUST(create_browser_navigation_request(parse_url("https://example.com/"sv), loader, same_site_top_level_get(), true));
    EXPECT_EQ(native_request.cache_mode, HTTP::CacheMode::Default);
    EXPECT_EQ(native_request.headers[2].name.view(), "Upgrade-Insecure-Requests"sv);
    EXPECT_EQ(native_request.headers[3].name.view(), "Sec-Fetch-Dest"sv);
    EXPECT_EQ(native_request.headers[7].value.view(), "Chrome/120.0.0.0"sv);

    Web::Identity::DocumentIdentity fallback;
    fallback.policy_revision = 1;
    fallback.mode = Web::Identity::DocumentIdentityMode::Fallback;
    auto shared_fallback = adopt_ref(*new Web::Identity::SharedDocumentIdentity(move(fallback)));
    auto fallback_request = MUST(create_browser_navigation_request(parse_url("https://example.com/"sv), loader, same_site_top_level_get(), true, shared_fallback.ptr()));
    EXPECT_EQ(fallback_request.cache_mode, HTTP::CacheMode::Default);
    EXPECT_EQ(fallback_request.headers[7].value.view(), "Chrome/120.0.0.0"sv);
}

TEST_CASE(browser_navigation_request_builder_rejects_missing_language_and_invalid_urls)
{
    auto loader = make_loader_config(false, {});
    EXPECT(create_browser_navigation_request(parse_url("https://example.com/"sv), loader, same_site_top_level_get(), true).is_error());
    loader = make_loader_config();
    EXPECT(create_browser_navigation_request(parse_url("ftp://example.com/"sv), loader, same_site_top_level_get(), true).is_error());
    EXPECT(create_browser_navigation_request(parse_url("https://user:secret@example.com/"sv), loader, same_site_top_level_get(), true).is_error());
    EXPECT(create_browser_navigation_request(parse_url("https://example.com:22/"sv), loader, same_site_top_level_get(), true).is_error());
    loader.user_agent = "bad\r\nheader"_string;
    EXPECT(create_browser_navigation_request(parse_url("https://example.com/"sv), loader, same_site_top_level_get(), true).is_error());

    Web::Identity::DocumentIdentity invalid_identity;
    invalid_identity.mode = Web::Identity::DocumentIdentityMode::Resolved;
    auto shared_invalid = adopt_ref(*new Web::Identity::SharedDocumentIdentity(move(invalid_identity)));
    EXPECT(create_browser_navigation_request(parse_url("https://example.com/"sv), make_loader_config(), same_site_top_level_get(), true, shared_invalid.ptr()).is_error());
}

TEST_CASE(browser_navigation_request_fingerprint_has_stable_versioned_vector)
{
    auto request = make_request();
    request.headers.append(HTTP::Header::isomorphic_encode("X-Test"sv, "a,b:c"sv));
    auto actual = fingerprint(request);
    EXPECT_EQ(actual.bytes().size(), 64uz);
    EXPECT_EQ(actual, "8667fcc779734ef114e1060a323eaf57297c97deb63330d2712e73e59a95ca8d"sv);
}

TEST_CASE(browser_navigation_reload_request_fingerprints_reload_controls_without_changing_ordinary_fingerprint)
{
    auto loader = make_loader_config();
    auto url = parse_url("https://example.com/path"sv);
    auto ordinary = MUST(create_browser_navigation_request(url, loader, same_site_top_level_get(), false));
    auto reload = MUST(create_browser_navigation_request(url, loader, same_site_top_level_get(), false, nullptr,
        HTTP::CacheMode::NoCache, true, HTTP::Cookie::SameSiteStatus::SameSite, false, url.origin()));
    auto bypass_reload = MUST(create_browser_navigation_request(url, loader, same_site_top_level_get(), false, nullptr,
        HTTP::CacheMode::Reload, true, HTTP::Cookie::SameSiteStatus::SameSite, false, url.origin()));

    EXPECT_EQ(ordinary.cache_mode, HTTP::CacheMode::Default);
    EXPECT(!ordinary.reload_navigation);
    EXPECT(!ordinary.reloaded_document_same_site_status.has_value());
    EXPECT_EQ(reload.cache_mode, HTTP::CacheMode::NoCache);
    EXPECT(reload.reload_navigation);
    EXPECT(reload.reloaded_document_same_site_status == Optional<HTTP::Cookie::SameSiteStatus> { HTTP::Cookie::SameSiteStatus::SameSite });
    EXPECT_EQ(bypass_reload.cache_mode, HTTP::CacheMode::Reload);
    EXPECT(fingerprint(reload) != fingerprint(ordinary));
    EXPECT(fingerprint(bypass_reload) != fingerprint(reload));

    auto reload_cache_control = reload.headers.find_if([](auto const& header) { return header.name.view() == "Cache-Control"sv; });
    EXPECT(reload_cache_control != reload.headers.end());
    if (reload_cache_control == reload.headers.end())
        return;
    EXPECT_EQ(reload_cache_control->value.view(), "max-age=0"sv);

    auto bypass_pragma = bypass_reload.headers.find_if([](auto const& header) { return header.name.view() == "Pragma"sv; });
    auto bypass_cache_control = bypass_reload.headers.find_if([](auto const& header) { return header.name.view() == "Cache-Control"sv; });
    EXPECT(bypass_pragma != bypass_reload.headers.end());
    EXPECT(bypass_cache_control != bypass_reload.headers.end());
    if (bypass_pragma == bypass_reload.headers.end() || bypass_cache_control == bypass_reload.headers.end())
        return;
    EXPECT_EQ(bypass_pragma->value.view(), "no-cache"sv);
    EXPECT_EQ(bypass_cache_control->value.view(), "no-cache"sv);

    auto changed_reload_header = reload;
    auto changed_cache_control = changed_reload_header.headers.find_if([](auto const& header) { return header.name.view() == "Cache-Control"sv; });
    EXPECT(changed_cache_control != changed_reload_header.headers.end());
    if (changed_cache_control == changed_reload_header.headers.end())
        return;
    changed_cache_control->value = ByteString::copy("max-age=1"sv.bytes());
    EXPECT(fingerprint(changed_reload_header) != fingerprint(reload));

    auto malformed = reload;
    malformed.reload_navigation = false;
    EXPECT(browser_navigation_request_fingerprint(malformed).is_error());
}

TEST_CASE(browser_navigation_reload_preserves_resolved_identity_no_store_policy)
{
    Web::Identity::DocumentIdentity identity;
    identity.policy_revision = 1;
    identity.mode = Web::Identity::DocumentIdentityMode::Resolved;
    identity.user_agent = "Resolved/2.0"_string;
    auto shared_identity = adopt_ref(*new Web::Identity::SharedDocumentIdentity(move(identity)));
    auto loader = make_loader_config();
    auto url = parse_url("https://example.com/reload"sv);

    for (auto reload_cache_intent : { HTTP::CacheMode::NoCache, HTTP::CacheMode::Reload }) {
        auto request = MUST(create_browser_navigation_request(url, loader, same_site_top_level_get(), false, shared_identity.ptr(),
            reload_cache_intent, true, HTTP::Cookie::SameSiteStatus::SameSite, false, url.origin()));
        EXPECT(request.reload_navigation);
        EXPECT_EQ(request.cache_mode, HTTP::CacheMode::NoStore);
        EXPECT(!browser_navigation_request_fingerprint(request).is_error());
        auto pragma = request.headers.find_if([](auto const& header) { return header.name.view() == "Pragma"sv; });
        auto cache_control = request.headers.find_if([](auto const& header) { return header.name.view() == "Cache-Control"sv; });
        EXPECT(pragma != request.headers.end());
        EXPECT(cache_control != request.headers.end());
        if (pragma != request.headers.end())
            EXPECT_EQ(pragma->value.view(), "no-cache"sv);
        if (cache_control != request.headers.end())
            EXPECT_EQ(cache_control->value.view(), "no-cache"sv);
    }
}

TEST_CASE(browser_reload_request_replays_sec_fetch_metadata_and_referrer_policy)
{
    auto source_url = parse_url("https://example.com/source?q=1#fragment"sv);
    auto target_url = parse_url("https://example.com/reload"sv);
    auto referrer = Web::ReferrerPolicy::determine_requests_referrer(Optional<URL::URL> { source_url }, target_url, Web::ReferrerPolicy::ReferrerPolicy::StrictOriginWhenCrossOrigin);
    EXPECT(referrer.has_value());
    if (!referrer.has_value())
        return;
    EXPECT_EQ(referrer->serialize(), "https://example.com/source?q=1"sv);

    auto source_origin = source_url.origin();
    auto request = MUST(create_browser_navigation_request(target_url, make_loader_config(), same_site_top_level_get(), true, nullptr,
        HTTP::CacheMode::NoCache, true, HTTP::Cookie::SameSiteStatus::SameSite, false, source_origin, referrer));
    auto site_header = request.headers.find_if([](auto const& header) { return header.name.view() == "Sec-Fetch-Site"sv; });
    auto user_header = request.headers.find_if([](auto const& header) { return header.name.view() == "Sec-Fetch-User"sv; });
    auto referrer_header = request.headers.find_if([](auto const& header) { return header.name.view() == "Referer"sv; });
    EXPECT(site_header != request.headers.end() && user_header != request.headers.end() && referrer_header != request.headers.end());
    if (site_header == request.headers.end() || user_header == request.headers.end() || referrer_header == request.headers.end())
        return;
    EXPECT_EQ(site_header->value.view(), "same-origin"sv);
    EXPECT_EQ(user_header->value.view(), "?1"sv);
    EXPECT_EQ(referrer_header->value.view(), "https://example.com/source?q=1"sv);

    auto cross_site_referrer = Web::ReferrerPolicy::determine_requests_referrer(Optional<URL::URL> { source_url }, parse_url("https://other.test/"sv), Web::ReferrerPolicy::ReferrerPolicy::StrictOriginWhenCrossOrigin);
    EXPECT(cross_site_referrer.has_value());
    if (!cross_site_referrer.has_value())
        return;
    EXPECT_EQ(cross_site_referrer->serialize(), "https://example.com/"sv);
    EXPECT(!Web::ReferrerPolicy::determine_requests_referrer(Optional<URL::URL> { source_url }, parse_url("http://example.com/"sv), Web::ReferrerPolicy::ReferrerPolicy::StrictOriginWhenCrossOrigin).has_value());
}

TEST_CASE(browser_navigation_request_fingerprint_is_canonical_and_ordered)
{
    auto base = make_request();
    base.headers.append(HTTP::Header::isomorphic_encode("X-Test"sv, "first:part,second"sv));
    base.headers.append(HTTP::Header::isomorphic_encode("X-Empty"sv, ""sv));
    auto expected = fingerprint(base);

    auto lower_header_name = base;
    lower_header_name.headers[0].name = ByteString::copy("x-test"sv.bytes());
    EXPECT_EQ(fingerprint(lower_header_name), expected);

    auto different_url = base;
    different_url.url = make_request("https://example.com/path?q=1#other"sv).url;
    EXPECT(fingerprint(different_url) != expected);

    auto different_value = base;
    different_value.headers[0].value = ByteString::copy("first:part,other"sv.bytes());
    EXPECT(fingerprint(different_value) != expected);

    auto reversed_headers = base;
    swap(reversed_headers.headers[0], reversed_headers.headers[1]);
    EXPECT(fingerprint(reversed_headers) != expected);

    auto duplicate_header = base;
    duplicate_header.headers.append(HTTP::Header::isomorphic_encode("X-Test"sv, "first:part,second"sv));
    EXPECT(fingerprint(duplicate_header) != expected);

    auto empty_headers = make_request();
    auto empty_value_header = empty_headers;
    empty_value_header.headers.append(HTTP::Header::isomorphic_encode("X-Empty"sv, ""sv));
    EXPECT(fingerprint(empty_headers) != fingerprint(empty_value_header));

    auto different_cache = base;
    different_cache.cache_mode = HTTP::CacheMode::NoCache;
    EXPECT(fingerprint(different_cache) != expected);

    auto different_credentials = base;
    different_credentials.include_credentials = HTTP::Cookie::IncludeCredentials::No;
    EXPECT(fingerprint(different_credentials) != expected);

    auto different_navigation_flag = base;
    different_navigation_flag.network_isolation_key.is_cross_site_main_frame_navigation = true;
    EXPECT(fingerprint(different_navigation_flag) != expected);

    auto different_same_site_status = base;
    different_same_site_status.same_site_context.status = HTTP::Cookie::SameSiteStatus::CrossSite;
    EXPECT(fingerprint(different_same_site_status) != expected);

    auto different_top_level_context = base;
    different_top_level_context.same_site_context.is_top_level_navigation = false;
    EXPECT(fingerprint(different_top_level_context) != expected);

    auto different_safe_method_context = base;
    different_safe_method_context.same_site_context.is_safe_method = false;
    EXPECT(fingerprint(different_safe_method_context) != expected);
}

TEST_CASE(browser_navigation_request_fingerprint_rejects_invalid_request_shapes)
{
    auto request = make_request("ftp://example.com/path"sv);
    EXPECT(browser_navigation_request_fingerprint(request).is_error());

    request = make_request("https://user:secret@example.com/path"sv);
    EXPECT(browser_navigation_request_fingerprint(request).is_error());

    request = make_request("https://example.com:22/path"sv);
    EXPECT(browser_navigation_request_fingerprint(request).is_error());

    request = make_request();
    request.cache_mode = static_cast<HTTP::CacheMode>(255);
    EXPECT(browser_navigation_request_fingerprint(request).is_error());
    request = make_request();
    request.include_credentials = static_cast<HTTP::Cookie::IncludeCredentials>(255);
    EXPECT(browser_navigation_request_fingerprint(request).is_error());
    request = make_request();
    request.same_site_context.status = static_cast<HTTP::Cookie::SameSiteStatus>(255);
    EXPECT(browser_navigation_request_fingerprint(request).is_error());

    request = make_request();
    request.headers.append(HTTP::Header::isomorphic_encode("bad name"sv, "x"sv));
    EXPECT(browser_navigation_request_fingerprint(request).is_error());

    request = make_request();
    request.headers.append({ .name = ByteString::copy("x-test"sv.bytes()), .value = ByteString::copy("bad\r\nvalue"sv.bytes()) });
    EXPECT(browser_navigation_request_fingerprint(request).is_error());

    request = make_request();
    auto other_site = URL::Parser::basic_parse("https://other.example/"sv);
    VERIFY(other_site.has_value());
    request.network_isolation_key.top_level_site = *URL::Site::serialize_for_partitioning(other_site->origin());
    EXPECT(browser_navigation_request_fingerprint(request).is_error());
    request = make_request();
    request.network_isolation_key.frame_site = URL::Site::serialize_for_partitioning(other_site->origin());
    EXPECT(browser_navigation_request_fingerprint(request).is_error());

    request = make_request();
    request.network_isolation_key.has_cross_site_ancestor = true;
    EXPECT(browser_navigation_request_fingerprint(request).is_error());
    request = make_request();
    request.network_isolation_key.is_subframe_document = true;
    EXPECT(browser_navigation_request_fingerprint(request).is_error());
}

TEST_CASE(browser_navigation_request_fingerprint_enforces_url_header_count_and_byte_bounds)
{
    StringBuilder url_builder;
    url_builder.append("https://example.com/"sv);
    url_builder.append_repeated('a', 16 * 1024 - url_builder.length());
    auto at_limit = make_request(url_builder.string_view());
    EXPECT_EQ(at_limit.url.serialize().bytes().size(), 16 * 1024uz);
    EXPECT(!browser_navigation_request_fingerprint(at_limit).is_error());

    url_builder.append('a');
    auto over_url_limit = make_request(url_builder.string_view());
    EXPECT_EQ(over_url_limit.url.serialize().bytes().size(), 16 * 1024 + 1uz);
    EXPECT(browser_navigation_request_fingerprint(over_url_limit).is_error());

    auto max_headers = make_request();
    for (size_t i = 0; i < 256; ++i)
        max_headers.headers.append(HTTP::Header::isomorphic_encode("x"sv, ""sv));
    EXPECT(!browser_navigation_request_fingerprint(max_headers).is_error());
    max_headers.headers.append(HTTP::Header::isomorphic_encode("x"sv, ""sv));
    EXPECT(browser_navigation_request_fingerprint(max_headers).is_error());

    auto max_header_bytes = make_request();
    StringBuilder value_builder;
    value_builder.append_repeated('v', 64 * 1024 - 1);
    max_header_bytes.headers.append(HTTP::Header::isomorphic_encode("x"sv, value_builder.string_view()));
    EXPECT(!browser_navigation_request_fingerprint(max_header_bytes).is_error());
    value_builder.append('v');
    auto over_header_bytes = make_request();
    over_header_bytes.headers.append(HTTP::Header::isomorphic_encode("x"sv, value_builder.string_view()));
    EXPECT(browser_navigation_request_fingerprint(over_header_bytes).is_error());
}
