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

TEST_CASE(google_selector_preview_converts_host_exact_and_regex_without_prefix_host_matching)
{
    auto source = MUST(GoogleIdentityConfiguration::parse(R"json({
        "PermanentSpoofs": [
            {"domain":"Host.Example.Test","user_agent":{"title":"Host persona","ua_string":"Host/1"}},
            {"domain":"https://user:secret@Example.Test/Path?Query=Yes#section","user_agent":{"title":"Exact persona","ua_string":"Exact/1"}},
            {"domain":"^https://regex\\.example\\.test/private(?:/|$)","user_agent":{"title":"Regex persona","ua_string":"Regex/1"}},
            {"domain":"[","user_agent":{"title":"Invalid selector persona","ua_string":"Invalid/1"}},
            {"domain":"managed.example","is_managed":true,"user_agent":{"title":"Managed persona","ua_string":"Managed/1"}}
        ],
        "OtherSettings":{"spoof_override":true,"hotlist_enabled":true,"spoof_per_tab":true},
        "EditRights":{"permanent_spoofs":true}
    })json"sv));

    auto current = IdentityPolicyConfiguration {};
    current.profiles = seed_identity_profiles();
    auto preview = MUST(GoogleConfigurationImport::preview_with_selectors(source, current));
    EXPECT_EQ(preview.profiles.size(), 4u);
    EXPECT_EQ(preview.site_rules.size(), 3u);
    EXPECT(all_of(preview.site_rules, [](auto const& rule) { return rule.ordering == IdentitySiteRuleOrdering::ImportedSourceOrder; }));
    EXPECT(preview.google_site_rules_override_context.has_value());
    EXPECT(preview.google_site_rules_override_context.value());
    EXPECT(any_of(preview.diagnostics, [](auto const& diagnostic) {
        return diagnostic.path == "PermanentSpoofs[1].domain"_string
            && diagnostic.message.contains("credentials and fragment are ignored"sv)
            && diagnostic.message.contains("Path?Query=Yes"sv);
    }));
    EXPECT(any_of(preview.diagnostics, [](auto const& diagnostic) {
        return diagnostic.path == "OtherSettings"_string && diagnostic.message.contains("hotlist"sv);
    }));
    EXPECT(any_of(preview.diagnostics, [](auto const& diagnostic) {
        return diagnostic.path == "EditRights"_string && diagnostic.message.contains("never grant"sv);
    }));

    IdentityPolicyConfiguration candidate = current;
    for (auto const& profile : preview.profiles)
        candidate.profiles.append(profile);
    for (auto const& rule : preview.site_rules)
        candidate.site_rules.append(rule);
    candidate.google_site_rules_override_context = *preview.google_site_rules_override_context;
    auto policy = MUST(IdentityPolicy::create(move(candidate)));
    EXPECT_EQ(policy.resolve("https://host.example.test/"sv).profile.id, "google-permanent-spoof-0"_string);
    EXPECT_EQ(policy.resolve("https://shop.host.example.test/"sv).profile.id, "google-permanent-spoof-0"_string);
    EXPECT_EQ(policy.resolve("https://badexample.test/"sv).profile.mode, IdentityProfileMode::Native);
    EXPECT_EQ(policy.resolve("https://user:secret@example.test/Path?Query=Yes#other"sv).profile.id, "google-permanent-spoof-1"_string);
    EXPECT_EQ(policy.resolve("https://example.test/path?Query=Yes"sv).profile.mode, IdentityProfileMode::Native);
    EXPECT_EQ(policy.resolve("https://regex.example.test/PRIVATE/page"sv).profile.id, "google-permanent-spoof-2"_string);
    EXPECT_EQ(policy.resolve("https://regex.example.test/private.evil"sv).profile.mode, IdentityProfileMode::Native);
}

TEST_CASE(google_selector_import_preserves_first_match_order_across_selector_kinds)
{
    auto source = MUST(GoogleIdentityConfiguration::parse(R"json({"PermanentSpoofs":[
        {"domain":"example.test","user_agent":{"title":"Earlier host","ua_string":"Host/1"}},
        {"domain":"https://example.test/specific","user_agent":{"title":"Later exact","ua_string":"Exact/1"}}
    ]})json"sv));
    auto current = IdentityPolicyConfiguration {};
    current.profiles = seed_identity_profiles();
    auto preview = MUST(GoogleConfigurationImport::preview_with_selectors(source, current));
    EXPECT_EQ(preview.site_rules.size(), 2u);
    if (preview.site_rules.size() == 2) {
        EXPECT_EQ(preview.site_rules[0].order, 0u);
        EXPECT_EQ(preview.site_rules[1].order, 1u);
        EXPECT_EQ(preview.site_rules[0].ordering, IdentitySiteRuleOrdering::ImportedSourceOrder);
        EXPECT_EQ(preview.site_rules[1].ordering, IdentitySiteRuleOrdering::ImportedSourceOrder);
    }
    for (auto const& profile : preview.profiles)
        current.profiles.append(profile);
    for (auto const& rule : preview.site_rules)
        current.site_rules.append(rule);

    auto policy = MUST(IdentityPolicy::create(move(current)));
    EXPECT_EQ(policy.resolve("https://example.test/specific"sv).profile.id, "google-permanent-spoof-0"_string);

    IdentityPolicyConfiguration with_native_rule;
    with_native_rule.profiles = seed_identity_profiles();
    for (auto const& profile : preview.profiles)
        with_native_rule.profiles.append(profile);
    for (auto const& rule : preview.site_rules)
        with_native_rule.site_rules.append(rule);
    IdentitySiteRule native_exact;
    native_exact.id = "native-exact"_string;
    native_exact.order = 100;
    native_exact.host_pattern = "*"_string;
    native_exact.path_glob = "*"_string;
    native_exact.match_kind = IdentitySiteRuleMatchKind::ExactURL;
    native_exact.selector = "https://example.test/specific"_string;
    native_exact.action = IdentityPolicyAction::Profile;
    native_exact.profile_id = with_native_rule.profiles[0].id;
    with_native_rule.site_rules.append(move(native_exact));
    auto native_first = MUST(IdentityPolicy::create(move(with_native_rule)));
    EXPECT_EQ(native_first.resolve("https://example.test/specific"sv).profile.id, seed_identity_profiles()[0].id);
}

TEST_CASE(google_supported_configuration_export_import_round_trip_preserves_overlap_order)
{
    auto source = MUST(GoogleIdentityConfiguration::parse(R"json({"PermanentSpoofs":[
        {"domain":"example.test","user_agent":{"title":"Earlier host","ua_string":"PortableHost/1"}},
        {"domain":"https://example.test/specific","user_agent":{"title":"Later exact","ua_string":"PortableExact/1"}}
    ]})json"sv));
    IdentityPolicyConfiguration native;
    native.profiles = seed_identity_profiles();
    auto first_import = MUST(GoogleConfigurationImport::preview_with_selectors(source, native));
    for (auto const& profile : first_import.profiles)
        native.profiles.append(profile);
    for (auto const& rule : first_import.site_rules)
        native.site_rules.append(rule);
    native.google_site_rules_override_context = true;
    native.default_profile_id = native.profiles[0].id;
    native.window_overrides.append({ .context_id = 123, .action = IdentityPolicyAction::Profile, .profile_id = native.profiles[0].id });

    IdentitySiteRule native_only_rule;
    native_only_rule.id = "native-specificity-only"_string;
    native_only_rule.order = 100;
    native_only_rule.host_pattern = "*"_string;
    native_only_rule.path_glob = "*"_string;
    native_only_rule.match_kind = IdentitySiteRuleMatchKind::ExactURL;
    native_only_rule.selector = "https://unrelated.test/"_string;
    native_only_rule.action = IdentityPolicyAction::Profile;
    native_only_rule.profile_id = native.profiles[0].id;
    native.site_rules.append(move(native_only_rule));

    auto exported = MUST(GoogleConfigurationImport::export_supported_configuration(native));
    EXPECT_EQ(exported.selector_count, 2u);
    EXPECT(any_of(exported.diagnostics, [](auto const& diagnostic) {
        return diagnostic.path == "siteRules.native-specificity-only"_string
            && diagnostic.message.contains("specificity precedence"sv);
    }));
    EXPECT(any_of(exported.diagnostics, [](auto const& diagnostic) {
        return diagnostic.path == "defaultProfileId"_string;
    }));
    EXPECT(any_of(exported.diagnostics, [](auto const& diagnostic) {
        return diagnostic.path == "contextOverrides"_string;
    }));

    auto exported_google = MUST(GoogleIdentityConfiguration::parse(exported.json.bytes_as_string_view()));
    EXPECT(exported_google.other_settings().has_value());
    if (exported_google.other_settings().has_value())
        EXPECT(exported_google.other_settings()->spoof_override.value_or(false));
    EXPECT(exported_google.permanent_spoofs().has_value());
    if (exported_google.permanent_spoofs().has_value() && exported_google.permanent_spoofs()->size() == 2) {
        EXPECT_EQ(exported_google.permanent_spoofs()->at(0).domain_pattern.value(), "example.test"_string);
        EXPECT_EQ(exported_google.permanent_spoofs()->at(1).domain_pattern.value(), "https://example.test/specific"_string);
    } else {
        EXPECT(false);
    }

    IdentityPolicyConfiguration reimported;
    reimported.profiles = seed_identity_profiles();
    auto second_import = MUST(GoogleConfigurationImport::preview_with_selectors(exported_google, reimported));
    for (auto const& profile : second_import.profiles)
        reimported.profiles.append(profile);
    for (auto const& rule : second_import.site_rules)
        reimported.site_rules.append(rule);
    reimported.google_site_rules_override_context = second_import.google_site_rules_override_context.value_or(false);
    auto round_tripped_policy = MUST(IdentityPolicy::create(move(reimported)));
    auto overlap = round_tripped_policy.resolve("https://example.test/specific"sv);
    EXPECT_EQ(overlap.profile.user_agent.value(), "PortableHost/1"_string);
}

TEST_CASE(google_selector_preview_limits_regexes_and_skips_managed_or_invalid_selectors)
{
    StringBuilder source_text;
    source_text.append(R"({"PermanentSpoofs":[)"sv);
    for (size_t index = 0; index < IdentityPolicy::maximum_regex_site_rules + 1; ++index) {
        if (index)
            source_text.append(',');
        auto row = MUST(String::formatted(R"json({{"domain":"^https://host{}.test/.*$","user_agent":{{"title":"Persona {}","ua_string":"Agent/{}"}}}})json", index, index, index));
        source_text.append(row);
    }
    source_text.append(R"(]})"sv);
    auto source = MUST(GoogleIdentityConfiguration::parse(source_text.string_view()));
    IdentityPolicyConfiguration current;
    current.profiles = seed_identity_profiles();
    auto preview = MUST(GoogleConfigurationImport::preview_with_selectors(source, current));
    EXPECT_EQ(preview.site_rules.size(), IdentityPolicy::maximum_regex_site_rules);
    EXPECT(any_of(preview.diagnostics, [](auto const& diagnostic) {
        return diagnostic.kind == GoogleIdentityImportDiagnosticKind::UnsupportedSection
            && diagnostic.message.contains("maximum of 16"sv);
    }));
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
