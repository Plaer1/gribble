/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonValue.h>
#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Identity/GoogleConfiguration.h>

using namespace WebView;

static constexpr auto GOOGLE_FIXTURE = R"json({
  "UserAgents": [
    {
      "title": "Append sample",
      "ua_string": " Sample/1",
      "vendor": "Vendor",
      "badge": "AS",
      "append_to_default_ua": true,
      "append": false,
      "is_preset": false,
      "group": "Samples",
      "is_managed": true,
      "key": "ua_3",
      "vendor_version": { "channel": "beta" }
    },
    {
      "title": "Schema append",
      "ua_string": "Agent/2",
      "vendor": "",
      "badge": "S2",
      "append": true
    }
  ],
  "PermanentSpoofs": [
    {
      "domain": "example.test",
      "user_agent": {
        "title": "Use default",
        "ua_string": "",
        "vendor": "Vendor",
        "badge": "DF",
        "append_to_default_ua": false
      },
      "is_managed": true,
      "key": "sm_1"
    },
    {
      "domain": "^https://.*\\.example\\.test/.*$",
      "user_agent": { "title": "Pattern", "ua_string": "Pattern/1", "badge": "RX" }
    }
  ],
  "OtherSettings": {
    "hotlist_enabled": true,
    "spoof_override": false,
    "spoof_per_tab": true,
    "send_errors": false,
    "future_preference": { "preserve": [1, "yes"] }
  },
  "EditRights": {
    "user_agents": true,
    "permanent_spoofs": false,
    "other_settings": true
  },
  "futureSection": { "x": [true, null, "preserved"] }
})json"sv;

TEST_CASE(google_configuration_round_trips_managed_and_exported_shapes)
{
    auto configuration = MUST(GoogleIdentityConfiguration::parse(GOOGLE_FIXTURE));
    EXPECT(configuration.user_agents().has_value());
    EXPECT_EQ(configuration.user_agents()->size(), 2u);
    EXPECT_EQ(configuration.user_agents()->at(0).title.value(), "Append sample"_string);
    EXPECT_EQ(configuration.user_agents()->at(0).managed_schema_append.value(), false);
    EXPECT_EQ(configuration.user_agents()->at(0).append_to_default_ua.value(), true);
    EXPECT_EQ(configuration.user_agents()->at(0).group.value(), "Samples"_string);
    EXPECT_EQ(configuration.user_agents()->at(0).key.value(), "ua_3"_string);
    EXPECT(configuration.user_agents()->at(0).source_fields.has("vendor_version"sv));
    EXPECT_EQ(configuration.permanent_spoofs()->size(), 2u);
    EXPECT_EQ(configuration.permanent_spoofs()->at(0).domain_pattern.value(), "example.test"_string);
    EXPECT_EQ(configuration.permanent_spoofs()->at(0).user_agent->user_agent.value(), ""_string);
    EXPECT_EQ(configuration.permanent_spoofs()->at(0).key.value(), "sm_1"_string);
    EXPECT_EQ(configuration.other_settings()->spoof_override.value(), false);
    EXPECT_EQ(configuration.other_settings()->spoof_per_tab.value(), true);
    EXPECT(configuration.other_settings()->source_fields.has("future_preference"sv));
    EXPECT_EQ(configuration.edit_rights()->user_agents.value(), true);
    EXPECT_EQ(configuration.edit_rights()->permanent_spoofs.value(), false);
    EXPECT(any_of(configuration.diagnostics(), [](auto const& diagnostic) { return diagnostic.kind == GoogleIdentityDiagnosticKind::UnknownField; }));
    EXPECT(any_of(configuration.diagnostics(), [](auto const& diagnostic) { return diagnostic.kind == GoogleIdentityDiagnosticKind::UnconvertedSelector; }));

    auto encoded = MUST(configuration.serialize());
    auto reparsed = MUST(GoogleIdentityConfiguration::parse(encoded));
    auto original_value = MUST(JsonValue::from_string(GOOGLE_FIXTURE));
    auto encoded_value = MUST(JsonValue::from_string(encoded));
    EXPECT(original_value.equals(encoded_value));
    EXPECT_EQ(reparsed.user_agents()->at(0).append_to_default_ua.value(), true);
    EXPECT_EQ(reparsed.user_agents()->at(0).managed_schema_append.value(), false);
    EXPECT_EQ(reparsed.permanent_spoofs()->at(1).domain_pattern.value(), "^https://.*\\.example\\.test/.*$"_string);
    EXPECT(reparsed.permanent_spoofs()->at(1).source_fields.has("user_agent"sv));
    EXPECT(reparsed.other_settings()->source_fields.has("future_preference"sv));
}

TEST_CASE(google_configuration_preserves_export_sections_and_absence)
{
    auto export_only = MUST(GoogleIdentityConfiguration::parse(R"({"UserAgents":[],"PermanentSpoofs":[]})"sv));
    EXPECT(export_only.user_agents().has_value());
    EXPECT(export_only.user_agents()->is_empty());
    EXPECT(export_only.permanent_spoofs().has_value());
    EXPECT(!export_only.other_settings().has_value());
    EXPECT(!export_only.edit_rights().has_value());
    EXPECT_EQ(MUST(export_only.serialize()), R"({"UserAgents":[],"PermanentSpoofs":[]})"_string);

    auto empty = MUST(GoogleIdentityConfiguration::parse("{}"sv));
    EXPECT(!empty.user_agents().has_value());
    EXPECT(!empty.permanent_spoofs().has_value());
    EXPECT(!empty.other_settings().has_value());
    EXPECT(!empty.edit_rights().has_value());
}

TEST_CASE(google_configuration_rejects_wrong_types_duplicate_keys_and_controls)
{
    EXPECT(GoogleIdentityConfiguration::parse(R"({"UserAgents":{}})"sv).is_error());
    EXPECT(GoogleIdentityConfiguration::parse(R"({"UserAgents":[{"append":"yes"}]})"sv).is_error());
    EXPECT(GoogleIdentityConfiguration::parse(R"({"PermanentSpoofs":[{"domain":7}]})"sv).is_error());
    EXPECT(GoogleIdentityConfiguration::parse(R"({"PermanentSpoofs":[{"user_agent":false}]})"sv).is_error());
    EXPECT(GoogleIdentityConfiguration::parse(R"({"OtherSettings":{"spoof_override":1}})"sv).is_error());
    EXPECT(GoogleIdentityConfiguration::parse(R"({"EditRights":{"user_agents":"true"}})"sv).is_error());
    EXPECT(GoogleIdentityConfiguration::parse(R"({"UserAgents":[{"key":"ua_1"},{"key":"ua_1"}]})"sv).is_error());
    EXPECT(GoogleIdentityConfiguration::parse(R"({"UserAgents":[{"ua_string":"Agent\r\nInjected: yes"}]})"sv).is_error());
}

TEST_CASE(google_configuration_enforces_size_depth_and_count_limits)
{
    StringBuilder oversized;
    oversized.append(R"({"UserAgents":[{"ua_string":" )"sv);
    oversized.append_repeated('x', GoogleIdentityConfiguration::maximum_string_bytes + 1);
    oversized.append(R"("}]})"sv);
    EXPECT(GoogleIdentityConfiguration::parse(oversized.string_view()).is_error());

    auto nested_document = [](size_t nested_array_count) {
        StringBuilder deep;
        deep.append(R"({"future":)"sv);
        for (size_t i = 0; i < nested_array_count; ++i)
            deep.append('[');
        deep.append("null"sv);
        for (size_t i = 0; i < nested_array_count; ++i)
            deep.append(']');
        deep.append('}');
        return MUST(deep.to_string());
    };
    EXPECT(!GoogleIdentityConfiguration::parse(nested_document(GoogleIdentityConfiguration::maximum_nesting_depth - 1)).is_error());
    EXPECT(GoogleIdentityConfiguration::parse(nested_document(GoogleIdentityConfiguration::maximum_nesting_depth)).is_error());

    StringBuilder too_large;
    too_large.append(R"({"future":" )"sv);
    too_large.append_repeated('x', GoogleIdentityConfiguration::maximum_document_bytes);
    too_large.append(R"("})"sv);
    EXPECT(GoogleIdentityConfiguration::parse(too_large.string_view()).is_error());
}

TEST_CASE(google_configuration_preserves_many_unknown_fields_with_bounded_diagnostics)
{
    StringBuilder document;
    document.append(R"({"UserAgents":[)"sv);
    for (size_t i = 0; i < 300; ++i) {
        if (i)
            document.append(',');
        document.append(R"({"title":"row","futureSetting":{"preserve":[1,"yes"]}})"sv);
    }
    document.append("]}"sv);

    auto configuration = MUST(GoogleIdentityConfiguration::parse(document.string_view()));
    EXPECT_EQ(configuration.user_agents()->size(), 300u);
    EXPECT_EQ(configuration.diagnostics().size(), GoogleIdentityConfiguration::maximum_diagnostics);
    EXPECT_EQ(configuration.diagnostics().last().kind, GoogleIdentityDiagnosticKind::DiagnosticsTruncated);
    EXPECT_EQ(configuration.diagnostics().last().omitted_diagnostic_count, 45u);

    auto serialized = MUST(configuration.serialize());
    auto value = MUST(JsonValue::from_string(serialized));
    auto agents = value.as_object().get("UserAgents"sv).value().as_array();
    auto const& final_agent = agents.at(agents.size() - 1).as_object();
    EXPECT(final_agent.has("futureSetting"sv));
    EXPECT_EQ(final_agent.get("futureSetting"sv).value().as_object().get("preserve"sv).value().as_array().size(), 2u);
}
