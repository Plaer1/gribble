/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Identity/GoogleConfigurationImport.h>

using namespace WebView;

TEST_CASE(google_import_preview_converts_safe_replace_rows_and_reports_omissions)
{
    auto source = MUST(GoogleIdentityConfiguration::parse(R"json({
        "UserAgents": [
            {"title":"First","ua_string":"Agent/1","badge":"F1","group":"Test","append_to_default_ua":false,"vendor":"Source vendor","is_managed":false,"is_preset":true,"key":"desktop"},
            {"title":"Append","ua_string":"suffix","append_to_default_ua":true},
            {"title":"Schema append","ua_string":"Agent/3","append":true},
            {"title":"No UA"},
            {"title":"Managed","ua_string":"Agent/5","is_managed":true}
        ],
        "PermanentSpoofs":[{"domain":"example.test"}],
        "OtherSettings":{"spoof_per_tab":true},
        "EditRights":{"user_agents":true}
    })json"sv));

    auto existing = seed_identity_profiles();
    auto preview = MUST(GoogleConfigurationImport::preview(source, existing));
    EXPECT_EQ(preview.profiles.size(), 2u);
    if (preview.profiles.size() == 2) {
        auto const& profile = preview.profiles[0];
        EXPECT_EQ(profile.id, "google-import-0"_string);
        EXPECT_EQ(profile.label, "First"_string);
        EXPECT_EQ(profile.group, "Test"_string);
        EXPECT_EQ(profile.badge.value(), "F1"_string);
        EXPECT_EQ(profile.mode, IdentityProfileMode::Replace);
        EXPECT_EQ(profile.user_agent.value(), "Agent/1"_string);
        EXPECT(!profile.navigator.has_value());
        EXPECT(!profile.client_hints.has_value());
        auto const& suffix = preview.profiles[1];
        EXPECT_EQ(suffix.id, "google-import-1"_string);
        EXPECT_EQ(suffix.label, "Append"_string);
        EXPECT_EQ(suffix.mode, IdentityProfileMode::Append);
        EXPECT_EQ(suffix.user_agent.value(), "suffix"_string);
        EXPECT(suffix.append_with_space);
    }
    EXPECT(source.user_agents()->at(0).is_managed.has_value() && !source.user_agents()->at(0).is_managed.value());
    EXPECT(source.user_agents()->at(4).is_managed.has_value() && source.user_agents()->at(4).is_managed.value());
    EXPECT(any_of(preview.diagnostics, [](auto const& diagnostic) {
        return diagnostic.kind == GoogleIdentityImportDiagnosticKind::SkippedProfile
            && diagnostic.path == "UserAgents[2]"_string
            && diagnostic.message.contains("schema-level append"sv);
    }));
    EXPECT(any_of(preview.diagnostics, [](auto const& diagnostic) {
        return diagnostic.kind == GoogleIdentityImportDiagnosticKind::SkippedProfile
            && diagnostic.path == "UserAgents[4]"_string
            && diagnostic.message.contains("explicitly marked managed"sv);
    }));

    EXPECT(any_of(preview.diagnostics, [](auto const& d) { return d.kind == GoogleIdentityImportDiagnosticKind::SkippedProfile; }));
    EXPECT(any_of(preview.diagnostics, [](auto const& d) { return d.kind == GoogleIdentityImportDiagnosticKind::IgnoredMetadata; }));
    EXPECT(any_of(preview.diagnostics, [](auto const& d) { return d.kind == GoogleIdentityImportDiagnosticKind::UnsupportedSection && d.path == "PermanentSpoofs"_string; }));
    EXPECT(any_of(preview.diagnostics, [](auto const& d) { return d.kind == GoogleIdentityImportDiagnosticKind::UnsupportedSection && d.path == "OtherSettings"_string; }));
    EXPECT(any_of(preview.diagnostics, [](auto const& d) { return d.kind == GoogleIdentityImportDiagnosticKind::UnsupportedSection && d.path == "EditRights"_string; }));

    // The caller retains source JSON for display/export; conversion is a pure preview.
    EXPECT(source.user_agents()->at(0).vendor.has_value());
    EXPECT(source.permanent_spoofs()->at(0).domain_pattern.value() == "example.test"_string);
}

TEST_CASE(google_import_deduplicates_only_matching_mode_and_separator_semantics)
{
    auto source = MUST(GoogleIdentityConfiguration::parse(R"({"UserAgents":[
        {"title":"Replacement","ua_string":"Shared/1"},
        {"title":"Spaced suffix","ua_string":"Shared/1","append_to_default_ua":true},
        {"title":"Duplicate spaced suffix","ua_string":"Shared/1","append_to_default_ua":true}
    ]})"sv));

    auto preview = MUST(GoogleConfigurationImport::preview(source, {}));
    EXPECT_EQ(preview.profiles.size(), 2u);
    if (preview.profiles.size() == 2) {
        EXPECT_EQ(preview.profiles[0].mode, IdentityProfileMode::Replace);
        EXPECT_EQ(preview.profiles[1].mode, IdentityProfileMode::Append);
        EXPECT(preview.profiles[1].append_with_space);
        EXPECT_EQ(preview.profiles[0].user_agent.value(), preview.profiles[1].user_agent.value());
    }
    EXPECT(any_of(preview.diagnostics, [](auto const& diagnostic) {
        return diagnostic.kind == GoogleIdentityImportDiagnosticKind::SkippedProfile
            && diagnostic.path == "UserAgents[2]"_string
            && diagnostic.message.contains("already represented"sv);
    }));

    IdentityProfile literal_append;
    literal_append.id = "literal-append"_string;
    literal_append.label = "Literal append"_string;
    literal_append.group = "Test"_string;
    literal_append.mode = IdentityProfileMode::Append;
    literal_append.user_agent = "Shared/1"_string;
    Vector<IdentityProfile> existing_profiles;
    existing_profiles.append(move(literal_append));
    auto existing_preview = MUST(GoogleConfigurationImport::preview(source, existing_profiles.span()));
    EXPECT_EQ(existing_preview.profiles.size(), 2u);
    if (existing_preview.profiles.size() == 2) {
        EXPECT_EQ(existing_preview.profiles[0].mode, IdentityProfileMode::Replace);
        EXPECT_EQ(existing_preview.profiles[1].mode, IdentityProfileMode::Append);
        EXPECT(existing_preview.profiles[1].append_with_space);
    }

    IdentityProfile advanced_replace;
    advanced_replace.id = "advanced-replace"_string;
    advanced_replace.label = "Advanced replacement"_string;
    advanced_replace.group = "Test"_string;
    advanced_replace.mode = IdentityProfileMode::Replace;
    advanced_replace.user_agent = "Shared/1"_string;
    IdentityNavigatorProperties navigator;
    navigator.platform = "custom platform"_string;
    advanced_replace.navigator = move(navigator);
    Vector<IdentityProfile> advanced_existing;
    advanced_existing.append(move(advanced_replace));
    auto advanced_preview = MUST(GoogleConfigurationImport::preview(source, advanced_existing.span()));
    EXPECT_EQ(advanced_preview.profiles.size(), 2u);
    EXPECT_EQ(advanced_preview.profiles[0].mode, IdentityProfileMode::Replace);
    EXPECT_EQ(advanced_preview.profiles[1].mode, IdentityProfileMode::Append);
}

TEST_CASE(google_import_preview_uses_deterministic_collision_safe_ids)
{
    auto source = MUST(GoogleIdentityConfiguration::parse(R"({"UserAgents":[
        {"title":"A","ua_string":"Agent/A"},
        {"title":"B","ua_string":"Agent/B"},
        {"title":"C","ua_string":"Agent/C"}
    ]})"sv));
    Vector<IdentityProfile> existing;
    IdentityProfile collision;
    collision.id = "google-import-0"_string;
    collision.label = "Existing"_string;
    collision.group = "Existing"_string;
    collision.mode = IdentityProfileMode::Native;
    existing.append(move(collision));

    auto first = MUST(GoogleConfigurationImport::preview(source, existing));
    auto second = MUST(GoogleConfigurationImport::preview(source, existing));
    EXPECT_EQ(first.profiles.size(), 3u);
    EXPECT_EQ(second.profiles.size(), 3u);
    if (first.profiles.size() == 3 && second.profiles.size() == 3) {
        EXPECT_EQ(first.profiles[0].id, "google-import-0-2"_string);
        EXPECT_EQ(first.profiles[0].group, "Imported"_string);
        EXPECT_EQ(first.profiles[1].id, "google-import-1"_string);
        EXPECT_EQ(first.profiles[2].id, "google-import-2"_string);
        for (size_t i = 0; i < first.profiles.size(); ++i)
            EXPECT_EQ(first.profiles[i].id, second.profiles[i].id);
    }
}

TEST_CASE(google_import_preview_skips_invalid_or_oversized_rows)
{
    StringBuilder document;
    document.append(R"({"UserAgents":[{"title":"","ua_string":"Agent/1"},{"title":"Empty group","ua_string":"Agent/0","group":""},)"sv);
    document.append(R"({"title":"Missing UA"},{"title":"Large UA","ua_string":" )"sv);
    document.append_repeated('x', 4097);
    document.append(R"("}]})"sv);
    auto source = MUST(GoogleIdentityConfiguration::parse(document.string_view()));
    auto preview = MUST(GoogleConfigurationImport::preview(source, {}));
    EXPECT(preview.profiles.is_empty());
    size_t skipped_rows = 0;
    for (auto const& diagnostic : preview.diagnostics) {
        if (diagnostic.kind == GoogleIdentityImportDiagnosticKind::SkippedProfile)
            ++skipped_rows;
    }
    EXPECT_EQ(skipped_rows, 4u);
}

TEST_CASE(google_import_configuration_parser_rejects_ambiguous_is_managed_type)
{
    auto malformed = GoogleIdentityConfiguration::parse(R"({"UserAgents":[{"title":"Maybe managed","ua_string":"Agent/1","is_managed":"false"}]})"sv);
    EXPECT(malformed.is_error());
}

TEST_CASE(google_import_preview_skips_rows_with_unknown_fields_but_preserves_source)
{
    auto source = MUST(GoogleIdentityConfiguration::parse(R"({"UserAgents":[
        {"title":"Known","ua_string":"Agent/1"},
        {"title":"Unknown behavior","ua_string":"Agent/2","url_patterns":["https://example.test/*"]}
    ]})"sv));
    auto preview = MUST(GoogleConfigurationImport::preview(source, {}));

    EXPECT_EQ(preview.profiles.size(), 1u);
    if (preview.profiles.size() == 1)
        EXPECT_EQ(preview.profiles[0].label, "Known"_string);
    EXPECT(any_of(preview.diagnostics, [](auto const& diagnostic) {
        return diagnostic.kind == GoogleIdentityImportDiagnosticKind::SkippedProfile
            && diagnostic.path == "UserAgents[1]"_string
            && diagnostic.message.contains("unrecognized source fields"sv);
    }));
    EXPECT(source.user_agents()->at(1).source_fields.has("url_patterns"sv));
}

TEST_CASE(google_import_preview_imports_nested_spoof_personas_without_applying_selectors)
{
    auto source = MUST(GoogleIdentityConfiguration::parse(R"json({
        "UserAgents":[{"title":"Top level","ua_string":"Top/1"}],
        "PermanentSpoofs":[
            {"domain":"example.test","group":"Imported spoof","user_agent":{"title":"Nested persona","ua_string":"Nested/1","group":"Nested group","badge":"N1"}},
            {"domain":"https://example.test/path","user_agent":{"title":"URL selector persona","ua_string":"URL/1"}},
            {"domain":"nested.append.test","user_agent":{"title":"Nested spaced persona","ua_string":"NestedSuffix/1","append_to_default_ua":true}},
            {"domain":"regex:example","is_managed":true,"user_agent":{"title":"Managed persona","ua_string":"Managed/1"}},
            {"domain":"bad.example","user_agent":{"title":"","ua_string":"Invalid/1"}}
        ]
    })json"sv));

    auto preview = MUST(GoogleConfigurationImport::preview(source, {}));
    EXPECT_EQ(preview.profiles.size(), 4u);
    if (preview.profiles.size() == 4) {
        EXPECT_EQ(preview.profiles[0].id, "google-import-0"_string);
        EXPECT_EQ(preview.profiles[0].label, "Top level"_string);
        EXPECT_EQ(preview.profiles[1].id, "google-permanent-spoof-0"_string);
        EXPECT_EQ(preview.profiles[1].label, "Nested persona"_string);
        EXPECT_EQ(preview.profiles[1].group, "Nested group"_string);
        EXPECT_EQ(preview.profiles[1].badge.value(), "N1"_string);
        EXPECT_EQ(preview.profiles[1].mode, IdentityProfileMode::Replace);
        EXPECT_EQ(preview.profiles[1].user_agent.value(), "Nested/1"_string);
        EXPECT_EQ(preview.profiles[2].label, "URL selector persona"_string);
        EXPECT_EQ(preview.profiles[2].user_agent.value(), "URL/1"_string);
        EXPECT_EQ(preview.profiles[3].label, "Nested spaced persona"_string);
        EXPECT_EQ(preview.profiles[3].mode, IdentityProfileMode::Append);
        EXPECT_EQ(preview.profiles[3].user_agent.value(), "NestedSuffix/1"_string);
        EXPECT(preview.profiles[3].append_with_space);
    }

    size_t unapplied_selector_reports = 0;
    for (auto const& diagnostic : preview.diagnostics) {
        if (diagnostic.kind == GoogleIdentityImportDiagnosticKind::UnsupportedSection
            && diagnostic.path.bytes_as_string_view().starts_with("PermanentSpoofs["sv)
            && diagnostic.path.bytes_as_string_view().ends_with(".domain"sv)
            && diagnostic.message.contains("not imported or applied"sv))
            ++unapplied_selector_reports;
    }
    EXPECT_EQ(unapplied_selector_reports, 5u);
    EXPECT(any_of(preview.diagnostics, [](auto const& diagnostic) {
        return diagnostic.kind == GoogleIdentityImportDiagnosticKind::SkippedProfile
            && diagnostic.path == "PermanentSpoofs[3].user_agent"_string
            && diagnostic.message.contains("managed"sv);
    }));
    EXPECT(any_of(preview.diagnostics, [](auto const& diagnostic) {
        return diagnostic.kind == GoogleIdentityImportDiagnosticKind::SkippedProfile
            && diagnostic.path == "PermanentSpoofs[4].user_agent"_string
            && diagnostic.message.contains("invalid title"sv);
    }));
    EXPECT(!preview.profiles[1].navigator.has_value());
    EXPECT(!preview.profiles[1].client_hints.has_value());
    EXPECT(source.permanent_spoofs()->at(0).domain_pattern.value() == "example.test"_string);
}

TEST_CASE(google_import_preview_deduplicates_exact_user_agent_values_and_reports_omissions)
{
    auto source = MUST(GoogleIdentityConfiguration::parse(R"json({
        "UserAgents":[
            {"title":"First","ua_string":"Same/1"},
            {"title":"Duplicate top-level","ua_string":"Same/1"}
        ],
        "PermanentSpoofs":[
            {"domain":"one.example","user_agent":{"title":"Duplicate nested","ua_string":"Same/1"}},
            {"domain":"two.example","user_agent":{"title":"Distinct nested","ua_string":"Other/1"}}
        ]
    })json"sv));

    auto preview = MUST(GoogleConfigurationImport::preview(source, {}));
    EXPECT_EQ(preview.profiles.size(), 2u);
    if (preview.profiles.size() == 2) {
        EXPECT_EQ(preview.profiles[0].label, "First"_string);
        EXPECT_EQ(preview.profiles[0].user_agent.value(), "Same/1"_string);
        EXPECT_EQ(preview.profiles[1].label, "Distinct nested"_string);
        EXPECT_EQ(preview.profiles[1].user_agent.value(), "Other/1"_string);
    }
    size_t duplicate_reports = 0;
    for (auto const& diagnostic : preview.diagnostics) {
        if (diagnostic.kind == GoogleIdentityImportDiagnosticKind::SkippedProfile
            && diagnostic.message.contains("already represented"sv))
            ++duplicate_reports;
    }
    EXPECT_EQ(duplicate_reports, 2u);
}

TEST_CASE(google_import_preview_skips_native_empty_and_template_control_syntax)
{
    auto source = MUST(GoogleIdentityConfiguration::parse(R"json({
        "UserAgents":[
            {"title":"Empty control","ua_string":"empty"},
            {"title":"Template control","ua_string":"${platform}"},
            {"title":"Literal accepted","ua_string":"Browser/1"}
        ],
        "PermanentSpoofs":[
            {"domain":"example.test","user_agent":{"title":"Nested empty","ua_string":"empty"}},
            {"domain":"other.test","user_agent":{"title":"Nested template","ua_string":"Agent/${platform}"}}
        ]
    })json"sv));

    auto preview = MUST(GoogleConfigurationImport::preview(source, {}));
    EXPECT_EQ(preview.profiles.size(), 1u);
    if (preview.profiles.size() == 1) {
        EXPECT_EQ(preview.profiles[0].label, "Literal accepted"_string);
        EXPECT_EQ(preview.profiles[0].user_agent.value(), "Browser/1"_string);
    }
    size_t control_syntax_skips = 0;
    for (auto const& diagnostic : preview.diagnostics) {
        if (diagnostic.kind == GoogleIdentityImportDiagnosticKind::SkippedProfile
            && diagnostic.message.contains("empty/template syntax"sv))
            ++control_syntax_skips;
    }
    EXPECT_EQ(control_syntax_skips, 4u);
}

TEST_CASE(google_import_rejects_duplicate_json_member_names_before_preview)
{
    // Duplicate names at the root and inside nested persona objects are rejected. Escaped
    // spellings decode to the same member name and must not reintroduce last-value-wins.
    EXPECT(GoogleIdentityConfiguration::parse(R"json({"UserAgents":[],"UserAgents":[{"title":"later"}]})json"sv).is_error());
    EXPECT(GoogleIdentityConfiguration::parse(R"json({"UserAgents":[{"title":"first","ti\u0074le":"later","ua_string":"Agent/1"}]})json"sv).is_error());
    EXPECT(GoogleIdentityConfiguration::parse(R"json({"PermanentSpoofs":[{"domain":"one.test","user_agent":{"title":"one","ua_string":"One/1","ua_\u0073tring":"Two/1"}}]})json"sv).is_error());

    // Equal names in separate object scopes are valid, and key-like text in a string is
    // content rather than an object member.
    EXPECT(!GoogleIdentityConfiguration::parse(R"json({"UserAgents":[{"title":"UA","ua_string":"text containing \"title\": value"}],"PermanentSpoofs":[{"domain":"one.test","user_agent":{"title":"Nested","ua_string":"Nested/1"}}]})json"sv).is_error());
}
