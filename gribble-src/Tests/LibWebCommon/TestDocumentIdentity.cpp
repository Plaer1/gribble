/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibCore/BrowserVersion.h>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Loader/DocumentIdentity.h>
#include <LibWebCommon/Loader/IdentityClientHints.h>

using namespace Web::Identity;

TEST_CASE(document_identity_codec_preserves_absent_and_explicitly_empty_values)
{
    DocumentIdentity native {
        .policy_revision = 1,
        .mode = DocumentIdentityMode::Native,
        .user_agent = {},
        .navigator_overrides = {},
        .compatibility_mode = {},
        .client_hints = {},
    };
    auto native_json = MUST(DocumentIdentityCodec::encode(native));
    auto decoded_native = MUST(DocumentIdentityCodec::decode(native_json.bytes_as_string_view()));
    EXPECT_EQ(decoded_native.mode, DocumentIdentityMode::Native);
    EXPECT(!decoded_native.user_agent.has_value());

    DocumentIdentity resolved {
        .policy_revision = 42,
        .mode = DocumentIdentityMode::Resolved,
        .user_agent = ""_string,
        .navigator_overrides = {
            { NavigatorScalarProperty::Vendor, NavigatorScalarAction::Set, ""_string },
            { NavigatorScalarProperty::BuildID, NavigatorScalarAction::Delete, {} },
            { NavigatorScalarProperty::UserAgent, NavigatorScalarAction::Set, "JS-only UA"_string },
        },
        .compatibility_mode = {},
        .client_hints = {},
    };
    auto resolved_json = MUST(DocumentIdentityCodec::encode(resolved));
    auto decoded = MUST(DocumentIdentityCodec::decode(resolved_json.bytes_as_string_view()));
    EXPECT(decoded.user_agent.has_value());
    EXPECT(decoded.user_agent->is_empty());
    EXPECT_EQ(decoded.navigator_overrides.size(), 3u);
    EXPECT_EQ(decoded.navigator_overrides[0].action, NavigatorScalarAction::Set);
    EXPECT(decoded.navigator_overrides[0].value.is_empty());
    EXPECT_EQ(decoded.navigator_overrides[1].action, NavigatorScalarAction::Delete);
    EXPECT(decoded.navigator_overrides[1].value.is_empty());
    EXPECT_EQ(decoded.navigator_overrides[2].property, NavigatorScalarProperty::UserAgent);
    EXPECT_EQ(decoded.navigator_overrides[2].value, "JS-only UA"sv);
}

TEST_CASE(document_identity_codec_allows_long_javascript_user_agent_without_changing_http_user_agent)
{
    StringBuilder js_user_agent_builder;
    js_user_agent_builder.append_repeated('j', DocumentIdentityCodec::maximum_user_agent_bytes);
    auto js_user_agent = MUST(js_user_agent_builder.to_string());
    DocumentIdentity identity {
        .policy_revision = 3,
        .mode = DocumentIdentityMode::Resolved,
        .user_agent = "HTTP User-Agent"_string,
        .navigator_overrides = { { NavigatorScalarProperty::UserAgent, NavigatorScalarAction::Set, js_user_agent } },
        .compatibility_mode = {},
        .client_hints = {},
    };
    auto encoded = MUST(DocumentIdentityCodec::encode(identity));
    auto decoded = MUST(DocumentIdentityCodec::decode(encoded.bytes_as_string_view()));
    EXPECT_EQ(decoded.user_agent, "HTTP User-Agent"sv);
    EXPECT_EQ(decoded.navigator_override(NavigatorScalarProperty::UserAgent), js_user_agent);

    StringBuilder oversized_js_user_agent_builder;
    oversized_js_user_agent_builder.append_repeated('j', DocumentIdentityCodec::maximum_user_agent_bytes + 1);
    auto oversized_js_user_agent = MUST(oversized_js_user_agent_builder.to_string());
    EXPECT_EQ(oversized_js_user_agent.bytes_as_string_view().bytes().size(), DocumentIdentityCodec::maximum_user_agent_bytes + 1);
    identity.navigator_overrides[0].value = move(oversized_js_user_agent);
    EXPECT(DocumentIdentityCodec::validate(identity).is_error());
}

TEST_CASE(document_identity_codec_round_trips_fallback_and_scalar_snapshot)
{
    DocumentIdentity fallback {
        .policy_revision = 9,
        .mode = DocumentIdentityMode::Fallback,
        .user_agent = {},
        .navigator_overrides = {},
        .compatibility_mode = {},
        .client_hints = {},
    };
    auto fallback_json = MUST(DocumentIdentityCodec::encode(fallback));
    auto fallback_decoded = MUST(DocumentIdentityCodec::decode(fallback_json.bytes_as_string_view()));
    EXPECT_EQ(fallback_decoded.mode, DocumentIdentityMode::Fallback);

    DocumentIdentity resolved {
        .policy_revision = 10,
        .mode = DocumentIdentityMode::Resolved,
        .user_agent = "Mozilla/5.0 Example"_string,
        .navigator_overrides = {
            { NavigatorScalarProperty::AppVersion, NavigatorScalarAction::Set, "5.0 Example"_string },
            { NavigatorScalarProperty::Platform, NavigatorScalarAction::Set, "Linux x86_64"_string },
        },
        .compatibility_mode = {},
        .client_hints = {},
    };
    auto encoded = MUST(DocumentIdentityCodec::encode(resolved));
    auto decoded = MUST(DocumentIdentityCodec::decode(encoded.bytes_as_string_view()));
    EXPECT_EQ(decoded.policy_revision, resolved.policy_revision);
    EXPECT_EQ(decoded.user_agent, resolved.user_agent);
    EXPECT_EQ(decoded.navigator_overrides.size(), resolved.navigator_overrides.size());
    EXPECT_EQ(decoded.navigator_overrides[1].property, NavigatorScalarProperty::Platform);
    EXPECT_EQ(decoded.navigator_overrides[1].value, "Linux x86_64"sv);
}

TEST_CASE(document_identity_codec_rejects_unknown_fields_types_duplicates_and_bad_versions)
{
    EXPECT(DocumentIdentityCodec::decode(R"json({"version":1,"policyRevision":1,"mode":"native","navigator":[],"future":true})json"sv).is_error());
    EXPECT(DocumentIdentityCodec::decode(R"json({"version":3,"policyRevision":1,"mode":"native","navigator":[]})json"sv).is_error());
    EXPECT(DocumentIdentityCodec::decode(R"json({"version":1,"version":1,"policyRevision":1,"mode":"native","navigator":[]})json"sv).is_error());
    EXPECT(DocumentIdentityCodec::decode(R"json({"version":1,"policyRevision":1,"mode":"resolved","userAgent":"x","navigator":[{"property":"platform","property":"vendor","action":"set","value":"x"}]})json"sv).is_error());
    EXPECT(DocumentIdentityCodec::decode(R"json({"version":1,"policyRevision":1,"mode":"native","navigator":[{"property":"toString","action":"set","value":"x"}]})json"sv).is_error());
    EXPECT(DocumentIdentityCodec::decode(R"json({"version":1,"policyRevision":1,"mode":"resolved","navigator":[]})json"sv).is_error());
}

TEST_CASE(document_identity_codec_rejects_invalid_modes_duplicates_controls_and_limits)
{
    DocumentIdentity duplicate {
        .policy_revision = 2,
        .mode = DocumentIdentityMode::Resolved,
        .user_agent = "UA"_string,
        .navigator_overrides = {
            { NavigatorScalarProperty::Platform, NavigatorScalarAction::Set, "x"_string },
            { NavigatorScalarProperty::Platform, NavigatorScalarAction::Delete, {} },
        },
        .compatibility_mode = {},
        .client_hints = {},
    };
    EXPECT(DocumentIdentityCodec::validate(duplicate).is_error());
    duplicate.navigator_overrides.clear();
    duplicate.user_agent = "bad\r\nvalue"_string;
    EXPECT(DocumentIdentityCodec::validate(duplicate).is_error());
    duplicate.user_agent = "UA"_string;
    duplicate.mode = DocumentIdentityMode::Native;
    EXPECT(DocumentIdentityCodec::validate(duplicate).is_error());

    StringBuilder oversized;
    oversized.append_repeated(' ', DocumentIdentityCodec::maximum_document_bytes + 1);
    auto large = MUST(oversized.to_string());
    EXPECT(DocumentIdentityCodec::decode(large.bytes_as_string_view()).is_error());
    EXPECT(DocumentIdentityCodec::decode("not json"sv).is_error());
}

TEST_CASE(document_identity_codec_round_trips_compatibility_mode_and_client_hints)
{
    DocumentIdentity firefox {
        .policy_revision = 3,
        .mode = DocumentIdentityMode::Resolved,
        .user_agent = "Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:140.0) Gecko/20100101 Firefox/140.0"_string,
        .navigator_overrides = {},
        .compatibility_mode = Web::NavigatorCompatibilityMode::Gecko,
        .client_hints = { .mode = ClientHintsMode::Omit, .brands = {}, .mobile = false, .platform = {}, .full_version_list = {}, .platform_version = {}, .architecture = {}, .bitness = {}, .model = {}, .wow64 = false, .form_factors = {} },
    };
    auto decoded_firefox = MUST(DocumentIdentityCodec::decode(MUST(DocumentIdentityCodec::encode(firefox))));
    EXPECT(decoded_firefox.compatibility_mode == Web::NavigatorCompatibilityMode::Gecko);
    EXPECT_EQ(decoded_firefox.client_hints.mode, ClientHintsMode::Omit);

    DocumentIdentity chrome {
        .policy_revision = 4,
        .mode = DocumentIdentityMode::Resolved,
        .user_agent = "Mozilla/5.0 Chrome"_string,
        .navigator_overrides = {},
        .compatibility_mode = Web::NavigatorCompatibilityMode::Chrome,
        .client_hints = {
            .mode = ClientHintsMode::Explicit,
            .brands = { { "Not.A/Brand"_string, "99"_string }, { "Chromium"_string, "140"_string } },
            .mobile = true,
            .platform = "Android"_string,
            .full_version_list = { { "Chromium"_string, "140.0.7339.80"_string } },
            .platform_version = "14.0.0"_string,
            .architecture = ""_string,
            .bitness = ""_string,
            .model = "Pixel 9"_string,
            .wow64 = false,
            .form_factors = Vector<String> { "Phone"_string, "Foldable"_string },
        },
    };
    auto decoded_chrome = MUST(DocumentIdentityCodec::decode(MUST(DocumentIdentityCodec::encode(chrome))));
    EXPECT(decoded_chrome.client_hints == chrome.client_hints);

    // Version-1 snapshots written before formFactors existed remain valid and preserve the absent state.
    auto legacy_explicit = MUST(DocumentIdentityCodec::decode(R"json({"version":1,"policyRevision":5,"mode":"resolved","userAgent":"Chrome/1","navigator":[],"clientHints":{"mode":"explicit","brands":[{"brand":"Chromium","version":"1"}],"fullVersionList":[],"mobile":false,"platform":"Windows","platformVersion":"","architecture":"","bitness":"","model":"","wow64":false}})json"sv));
    EXPECT(!legacy_explicit.client_hints.form_factors.has_value());
    auto legacy_round_trip = MUST(DocumentIdentityCodec::decode(MUST(DocumentIdentityCodec::encode(legacy_explicit))));
    EXPECT(!legacy_round_trip.client_hints.form_factors.has_value());
    auto empty_factors = chrome;
    empty_factors.client_hints.form_factors = Vector<String> {};
    auto empty_round_trip = MUST(DocumentIdentityCodec::decode(MUST(DocumentIdentityCodec::encode(empty_factors))));
    EXPECT(empty_round_trip.client_hints.form_factors.has_value());
    EXPECT(empty_round_trip.client_hints.form_factors->is_empty());

    // Hint values never carry quotes, a derived identity never carries values, and native identities never carry hints.
    auto quoted = chrome;
    quoted.client_hints.brands[0].brand = "Bad\"Brand"_string;
    EXPECT(DocumentIdentityCodec::validate(quoted).is_error());
    auto quoted_factor = chrome;
    quoted_factor.client_hints.form_factors = Vector<String> { "bad\"factor"_string };
    EXPECT(DocumentIdentityCodec::validate(quoted_factor).is_error());
    auto factors_without_brands = chrome;
    factors_without_brands.client_hints.brands.clear();
    factors_without_brands.client_hints.form_factors = Vector<String> { "Phone"_string };
    EXPECT(DocumentIdentityCodec::validate(factors_without_brands).is_error());
    auto too_many_factors = chrome;
    too_many_factors.client_hints.form_factors = Vector<String> {};
    for (size_t i = 0; i <= DocumentIdentityCodec::maximum_form_factors; ++i)
        too_many_factors.client_hints.form_factors->append("Factor"_string);
    EXPECT(DocumentIdentityCodec::validate(too_many_factors).is_error());
    auto overlong_factor = chrome;
    StringBuilder factor_builder;
    factor_builder.append_repeated('x', DocumentIdentityCodec::maximum_client_hint_value_bytes + 1);
    overlong_factor.client_hints.form_factors = Vector<String> { MUST(factor_builder.to_string()) };
    EXPECT(DocumentIdentityCodec::validate(overlong_factor).is_error());
    auto derived_with_values = chrome;
    derived_with_values.client_hints.mode = ClientHintsMode::Derive;
    EXPECT(DocumentIdentityCodec::validate(derived_with_values).is_error());
    DocumentIdentity native_with_hints {
        .policy_revision = 1,
        .mode = DocumentIdentityMode::Native,
        .user_agent = {},
        .navigator_overrides = {},
        .compatibility_mode = {},
        .client_hints = { .mode = ClientHintsMode::Omit, .brands = {}, .mobile = false, .platform = {}, .full_version_list = {}, .platform_version = {}, .architecture = {}, .bitness = {}, .model = {}, .wow64 = false, .form_factors = {} },
    };
    EXPECT(DocumentIdentityCodec::validate(native_with_hints).is_error());
    EXPECT(DocumentIdentityCodec::decode(R"json({"version":1,"policyRevision":1,"mode":"resolved","userAgent":"x","navigator":[],"clientHints":{"mode":"derive"}})json"sv).is_error());
    EXPECT(DocumentIdentityCodec::decode(R"json({"version":1,"policyRevision":1,"mode":"resolved","userAgent":"x","navigator":[],"compatibilityMode":"presto"})json"sv).is_error());
}

TEST_CASE(identity_client_hints_common_derivation_preserves_native_chromium_outputs)
{
    auto chrome_ua = "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36 " BROWSER_NAME "/120.3.0"sv;
    auto chrome = user_agent_client_hints(nullptr, chrome_ua);
    VERIFY(chrome.has_value());
    EXPECT_EQ(chrome->platform, "Linux"sv);
    EXPECT_EQ(chrome->architecture, "x86"sv);
    EXPECT_EQ(chrome->bitness, "64"sv);
    // Chrome/120 uses GREASE seed 120: punctuation slots 10 and 0 yield "Not_A Brand"; version slot 0 yields 8.
    EXPECT_EQ(serialize_client_hint_brand_list(chrome->brands), "\"Not_A Brand\";v=\"8\", \"Chromium\";v=\"120\", \"" BROWSER_NAME "\";v=\"120\""sv);

    auto edge = user_agent_client_hints(nullptr, "Mozilla/5.0 (Windows NT 10.0; Win64; x64) Chrome/125.0.0.0 Edg/125.0.2535.92"sv);
    VERIFY(edge.has_value());
    EXPECT(edge->brands.size() == 3);
    EXPECT(edge->full_version_list.size() == 3);
    EXPECT(any_of(edge->brands, [](auto const& brand) { return brand.brand == "Microsoft Edge"sv && brand.version == "125"sv; }));
    EXPECT(any_of(edge->full_version_list, [](auto const& brand) { return brand.brand == "Microsoft Edge"sv && brand.version == "125.0.2535.92"sv; }));

    EXPECT(!user_agent_client_hints(nullptr, "Mozilla/5.0 Firefox/140.0"sv).has_value());

    DocumentIdentity explicit_identity {
        .policy_revision = 1,
        .mode = DocumentIdentityMode::Resolved,
        .user_agent = "Custom/1"_string,
        .navigator_overrides = {},
        .compatibility_mode = {},
        .client_hints = {
            .mode = ClientHintsMode::Explicit,
            .brands = { { "Example"_string, "7"_string } },
            .mobile = false,
            .platform = ""_string,
            .full_version_list = {},
            .platform_version = ""_string,
            .architecture = ""_string,
            .bitness = ""_string,
            .model = ""_string,
            .wow64 = false,
            .form_factors = Vector<String> {},
        },
    };
    auto shared_identity = adopt_ref(*new SharedDocumentIdentity(move(explicit_identity)));
    auto explicit_hints = user_agent_client_hints(shared_identity.ptr(), "Mozilla/5.0 Firefox/140.0"sv);
    VERIFY(explicit_hints.has_value());
    EXPECT_EQ(explicit_hints->full_version_list, explicit_hints->brands);
    EXPECT(explicit_hints->form_factors.has_value());
    EXPECT(explicit_hints->form_factors->is_empty());

    DocumentIdentity omitted_identity {
        .policy_revision = 2,
        .mode = DocumentIdentityMode::Resolved,
        .user_agent = "Chrome/120.0.0.0"_string,
        .navigator_overrides = {},
        .compatibility_mode = {},
        .client_hints = { .mode = ClientHintsMode::Omit, .brands = {}, .mobile = false, .platform = {}, .full_version_list = {}, .platform_version = {}, .architecture = {}, .bitness = {}, .model = {}, .wow64 = false, .form_factors = {} },
    };
    auto omitted_shared = adopt_ref(*new SharedDocumentIdentity(move(omitted_identity)));
    EXPECT(!user_agent_client_hints(omitted_shared.ptr(), "Chrome/120.0.0.0"sv).has_value());
}
