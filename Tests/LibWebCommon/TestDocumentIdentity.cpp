/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Loader/DocumentIdentity.h>

using namespace Web::Identity;

TEST_CASE(document_identity_codec_preserves_absent_and_explicitly_empty_values)
{
    DocumentIdentity native {
        .policy_revision = 1,
        .mode = DocumentIdentityMode::Native,
        .user_agent = {},
        .navigator_overrides = {},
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
        },
    };
    auto resolved_json = MUST(DocumentIdentityCodec::encode(resolved));
    auto decoded = MUST(DocumentIdentityCodec::decode(resolved_json.bytes_as_string_view()));
    EXPECT(decoded.user_agent.has_value());
    EXPECT(decoded.user_agent->is_empty());
    EXPECT_EQ(decoded.navigator_overrides.size(), 2u);
    EXPECT_EQ(decoded.navigator_overrides[0].action, NavigatorScalarAction::Set);
    EXPECT(decoded.navigator_overrides[0].value.is_empty());
    EXPECT_EQ(decoded.navigator_overrides[1].action, NavigatorScalarAction::Delete);
    EXPECT(decoded.navigator_overrides[1].value.is_empty());
}

TEST_CASE(document_identity_codec_round_trips_fallback_and_scalar_snapshot)
{
    DocumentIdentity fallback {
        .policy_revision = 9,
        .mode = DocumentIdentityMode::Fallback,
        .user_agent = {},
        .navigator_overrides = {},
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
    EXPECT(DocumentIdentityCodec::decode(R"json({"version":2,"policyRevision":1,"mode":"native","navigator":[]})json"sv).is_error());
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
