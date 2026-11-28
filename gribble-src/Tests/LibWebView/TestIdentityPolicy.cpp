/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibWebView/Identity/Policy.h>

using namespace WebView;

static IdentityProfile make_profile(StringView id)
{
    IdentityProfile profile;
    profile.id = MUST(String::from_utf8(id));
    profile.label = MUST(String::from_utf8(id));
    profile.group = "Test"_string;
    profile.mode = IdentityProfileMode::Replace;
    profile.user_agent = MUST(String::formatted("Agent/{}", id));
    return profile;
}

static IdentityOverride profile_override(i64 id, StringView profile_id)
{
    return { .context_id = id, .action = IdentityPolicyAction::Profile, .profile_id = MUST(String::from_utf8(profile_id)) };
}

static IdentitySiteRule profile_rule(StringView id, u32 order, StringView host, StringView profile_id)
{
    IdentitySiteRule rule;
    rule.id = MUST(String::from_utf8(id));
    rule.order = order;
    rule.host_pattern = MUST(String::from_utf8(host));
    rule.action = IdentityPolicyAction::Profile;
    rule.profile_id = MUST(String::from_utf8(profile_id));
    return rule;
}

static IdentityPolicyConfiguration base_configuration()
{
    IdentityPolicyConfiguration configuration;
    configuration.profiles.append(make_profile("default"sv));
    configuration.profiles.append(make_profile("window"sv));
    configuration.profiles.append(make_profile("tab"sv));
    configuration.profiles.append(make_profile("site"sv));
    configuration.default_profile_id = "default"_string;
    return configuration;
}

static IdentityPolicy make_policy(IdentityPolicyConfiguration configuration)
{
    return MUST(IdentityPolicy::create(move(configuration)));
}

TEST_CASE(identity_policy_precedence_and_explicit_native)
{
    auto configuration = base_configuration();
    configuration.window_overrides.append(profile_override(11, "window"sv));
    configuration.tab_overrides.append(profile_override(22, "tab"sv));
    configuration.site_rules.append(profile_rule("site-example"sv, 0, "example.com"sv, "site"sv));
    auto policy = make_policy(move(configuration));

    auto tab = policy.resolve("https://example.com/page"sv, 11, 22);
    EXPECT_EQ(tab.profile.id, "tab"_string);
    EXPECT_EQ(tab.provenance, IdentityProvenance::TabOverride);
    auto window = policy.resolve("https://example.com/page"sv, 11, 99);
    EXPECT_EQ(window.profile.id, "window"_string);
    EXPECT_EQ(window.provenance, IdentityProvenance::WindowOverride);
    auto site = policy.resolve("https://example.com/page"sv);
    EXPECT_EQ(site.profile.id, "site"_string);
    EXPECT_EQ(site.provenance, IdentityProvenance::SiteRule);
    EXPECT_EQ(site.matched_rule_id.value(), "site-example"_string);
    EXPECT_EQ(policy.resolve("https://elsewhere.test/"sv).profile.id, "default"_string);

    auto native_configuration = base_configuration();
    native_configuration.tab_overrides.append({ .context_id = 22, .action = IdentityPolicyAction::Native, .profile_id = {} });
    native_configuration.site_rules.append(profile_rule("site-example"sv, 0, "example.com"sv, "site"sv));
    auto native_policy = make_policy(move(native_configuration));
    auto explicit_native = native_policy.resolve("https://example.com/"sv, {}, 22);
    EXPECT_EQ(explicit_native.profile.mode, IdentityProfileMode::Native);
    EXPECT_EQ(explicit_native.provenance, IdentityProvenance::TabOverride);
}

TEST_CASE(identity_policy_exclusion_and_google_precedence)
{
    auto configuration = base_configuration();
    configuration.tab_overrides.append(profile_override(22, "tab"sv));
    auto exclusion = profile_rule("exclude-example"sv, 0, "example.com"sv, "site"sv);
    exclusion.action = IdentityPolicyAction::Exclude;
    exclusion.profile_id.clear();
    configuration.site_rules.append(move(exclusion));
    auto policy = make_policy(move(configuration));
    auto excluded = policy.resolve("https://example.com/"sv, {}, 22);
    EXPECT_EQ(excluded.profile.mode, IdentityProfileMode::Native);
    EXPECT_EQ(excluded.provenance, IdentityProvenance::SiteExclusion);
    EXPECT_EQ(excluded.matched_rule_id.value(), "exclude-example"_string);

    auto always_excluded = base_configuration();
    always_excluded.site_rules.append(profile_rule("specific-site-profile"sv, 0, "shop.example.com"sv, "site"sv));
    auto broad_exclusion = profile_rule("broad-exclusion"sv, 1, "*.example.com"sv, "site"sv);
    broad_exclusion.action = IdentityPolicyAction::Exclude;
    broad_exclusion.profile_id.clear();
    always_excluded.site_rules.append(move(broad_exclusion));
    auto exclusion_policy = make_policy(move(always_excluded));
    EXPECT_EQ(exclusion_policy.resolve("https://shop.example.com/"sv).profile.mode, IdentityProfileMode::Native);

    auto compatible = base_configuration();
    compatible.google_site_rules_override_context = true;
    compatible.window_overrides.append(profile_override(11, "window"sv));
    compatible.tab_overrides.append(profile_override(22, "tab"sv));
    compatible.site_rules.append(profile_rule("site-example"sv, 0, "example.com"sv, "site"sv));
    auto compatible_policy = make_policy(move(compatible));
    auto result = compatible_policy.resolve("https://example.com/"sv, 11, 22);
    EXPECT_EQ(result.profile.id, "site"_string);
    EXPECT_EQ(result.provenance, IdentityProvenance::SiteRule);
}

TEST_CASE(identity_policy_host_case_boundary_scheme_ports_and_path_glob)
{
    auto configuration = base_configuration();
    configuration.profiles.append(make_profile("suffix"sv));
    configuration.profiles.append(make_profile("exact"sv));
    configuration.profiles.append(make_profile("port-path"sv));
    configuration.site_rules.append(profile_rule("suffix-rule"sv, 4, "*.example.com"sv, "suffix"sv));
    configuration.site_rules.append(profile_rule("exact-rule"sv, 5, "SHOP.Example.COM"sv, "exact"sv));
    auto port_rule = profile_rule("port-path-rule"sv, 6, "port.test"sv, "port-path"sv);
    port_rule.scheme = "https"_string;
    port_rule.port = 8443;
    port_rule.path_glob = "/admin/*"_string;
    configuration.site_rules.append(move(port_rule));
    auto policy = make_policy(move(configuration));

    EXPECT_EQ(policy.resolve("https://shop.example.com/"sv).profile.id, "exact"_string);
    EXPECT_EQ(policy.resolve("https://deep.shop.example.com/"sv).profile.id, "suffix"_string);
    EXPECT_EQ(policy.resolve("https://example.com/"sv).profile.id, "suffix"_string);
    EXPECT_EQ(policy.resolve("https://badexample.com/"sv).profile.id, "default"_string);
    EXPECT_EQ(policy.resolve("https://port.test:8443/admin/users"sv).profile.id, "port-path"_string);
    EXPECT_EQ(policy.resolve("https://port.test:8443/public/users"sv).profile.id, "default"_string);
    EXPECT_EQ(policy.resolve("http://port.test:8443/admin/users"sv).profile.id, "default"_string);
    EXPECT_EQ(policy.resolve("https://port.test/admin/users"sv).profile.id, "default"_string);
}

TEST_CASE(identity_policy_exact_url_and_regex_selectors_are_typed_and_bounded)
{
    auto configuration = base_configuration();
    configuration.profiles.append(make_profile("exact-url"sv));
    configuration.profiles.append(make_profile("regex-url"sv));

    auto exact = profile_rule("exact-url-rule"sv, 10, "*"sv, "exact-url"sv);
    exact.match_kind = IdentitySiteRuleMatchKind::ExactURL;
    exact.selector = "https://example.test/Case?Q=One"_string;
    configuration.site_rules.append(move(exact));

    auto regex = profile_rule("regex-url-rule"sv, 11, "*"sv, "regex-url"sv);
    regex.match_kind = IdentitySiteRuleMatchKind::RegularExpression;
    regex.selector = R"(^https://regex\.example\.test/Private(?:/|$))"_string;
    configuration.site_rules.append(move(regex));

    auto policy = make_policy(move(configuration));
    auto exact_match = policy.resolve("https://user:secret@example.test/Case?Q=One#section"sv);
    EXPECT_EQ(exact_match.profile.id, "exact-url"_string);
    EXPECT_EQ(policy.resolve("https://example.test/case?Q=One"sv).profile.id, "default"_string);
    EXPECT_EQ(policy.resolve("https://example.test/Case?Q=one"sv).profile.id, "default"_string);
    EXPECT_EQ(policy.resolve("https://regex.example.test/PRIVATE/page"sv).profile.id, "regex-url"_string);
    EXPECT_EQ(policy.resolve("https://regex.example.test/private.evil"sv).profile.id, "default"_string);

    auto invalid_exact = base_configuration();
    auto missing_selector = profile_rule("missing-selector"sv, 1, "*"sv, "site"sv);
    missing_selector.match_kind = IdentitySiteRuleMatchKind::ExactURL;
    invalid_exact.site_rules.append(move(missing_selector));
    EXPECT(IdentityPolicy::create(move(invalid_exact)).is_error());

    auto incompatible_host_selector = base_configuration();
    auto host_with_selector = profile_rule("host-with-selector"sv, 1, "example.test"sv, "site"sv);
    host_with_selector.selector = "https://example.test/"_string;
    incompatible_host_selector.site_rules.append(move(host_with_selector));
    EXPECT(IdentityPolicy::create(move(incompatible_host_selector)).is_error());

    auto invalid_regex = base_configuration();
    auto malformed = profile_rule("malformed-regex"sv, 1, "*"sv, "site"sv);
    malformed.match_kind = IdentitySiteRuleMatchKind::RegularExpression;
    malformed.selector = "["_string;
    invalid_regex.site_rules.append(move(malformed));
    EXPECT(IdentityPolicy::create(move(invalid_regex)).is_error());

    auto too_many_regexes = base_configuration();
    for (u32 index = 0; index <= IdentityPolicy::maximum_regex_site_rules; ++index) {
        auto rule_id = MUST(String::formatted("regex-{}", index));
        auto rule = profile_rule(rule_id.bytes_as_string_view(), index, "*"sv, "site"sv);
        rule.match_kind = IdentitySiteRuleMatchKind::RegularExpression;
        rule.selector = "example"_string;
        too_many_regexes.site_rules.append(move(rule));
    }
    EXPECT(IdentityPolicy::create(move(too_many_regexes)).is_error());
}

TEST_CASE(identity_policy_regex_limit_fails_closed_with_terminal_diagnostic)
{
    auto configuration = base_configuration();
    auto regex = profile_rule("bounded-regex"sv, 1, "*"sv, "site"sv);
    regex.match_kind = IdentitySiteRuleMatchKind::RegularExpression;
    regex.selector = R"(^https://limit\.example\.test/(a+)+$)"_string;
    configuration.site_rules.append(move(regex));
    auto policy = make_policy(move(configuration));

    StringBuilder url;
    url.append("https://limit.example.test/"sv);
    url.append_repeated('a', 64);
    url.append('!');
    auto result = policy.resolve(url.string_view());
    EXPECT_EQ(result.provenance, IdentityProvenance::EvaluationLimit);
    EXPECT(result.profile.mode == IdentityProfileMode::Native);
    EXPECT(result.diagnostic.has_value() && result.diagnostic->contains("regular expression"sv));
}

TEST_CASE(identity_policy_specificity_ties_and_non_web_urls)
{
    auto configuration = base_configuration();
    configuration.profiles.append(make_profile("first"sv));
    configuration.profiles.append(make_profile("second"sv));
    configuration.site_rules.append(profile_rule("later-saved"sv, 9, "*.example.test"sv, "second"sv));
    configuration.site_rules.append(profile_rule("earlier-saved"sv, 2, "*.example.test"sv, "first"sv));
    auto policy = make_policy(move(configuration));
    auto matched = policy.resolve("https://sub.example.test/"sv);
    EXPECT_EQ(matched.profile.id, "first"_string);
    EXPECT_EQ(matched.matched_rule_id.value(), "earlier-saved"_string);
    for (auto url : { "about:blank"sv, "resource://ladybird/newtab.html"sv, "file:///tmp/page.html"sv, "wss://example.test/socket"sv })
        EXPECT_EQ(policy.resolve(url).profile.mode, IdentityProfileMode::Native);
}

TEST_CASE(identity_policy_rejects_invalid_batches_without_changing_existing_instance)
{
    auto valid = base_configuration();
    valid.site_rules.append(profile_rule("test"sv, 1, "example.test"sv, "site"sv));
    auto policy = make_policy(move(valid));
    auto baseline = policy.resolve("https://example.test/"sv);
    EXPECT_EQ(baseline.profile.id, "site"_string);

    auto dangling = base_configuration();
    dangling.default_profile_id = "missing"_string;
    EXPECT(IdentityPolicy::create(move(dangling)).is_error());
    auto duplicate_rules = base_configuration();
    duplicate_rules.site_rules.append(profile_rule("same"sv, 1, "a.test"sv, "site"sv));
    duplicate_rules.site_rules.append(profile_rule("same"sv, 2, "b.test"sv, "site"sv));
    EXPECT(IdentityPolicy::create(move(duplicate_rules)).is_error());
    auto invalid_pattern = base_configuration();
    invalid_pattern.site_rules.append(profile_rule("bad"sv, 1, "bad*host"sv, "site"sv));
    EXPECT(IdentityPolicy::create(move(invalid_pattern)).is_error());
    for (auto host : { "*."sv, "*.bad*host.test"sv, "bad%2Ahost.test"sv, "bad%0Ahost.test"sv, "example.test:8080"sv }) {
        auto malformed_host = base_configuration();
        malformed_host.site_rules.append(profile_rule("bad-host"sv, 1, host, "site"sv));
        EXPECT(IdentityPolicy::create(move(malformed_host)).is_error());
    }
    EXPECT_EQ(policy.resolve("https://example.test/"sv).profile.id, "site"_string);
}

TEST_CASE(identity_policy_bounds_aggregate_glob_comparisons)
{
    auto configuration = base_configuration();
    StringBuilder pattern_builder;
    pattern_builder.append('/');
    pattern_builder.append_repeated('a', 64);
    pattern_builder.append('*');
    pattern_builder.append_repeated('a', 64);
    pattern_builder.append('b');
    auto pattern = MUST(pattern_builder.to_string());
    for (u32 index = 0; index < 12; ++index) {
        auto id = MUST(String::formatted("budget-{}", index));
        auto rule = profile_rule(id, index, "budget.test"sv, "site"sv);
        rule.path_glob = pattern;
        configuration.site_rules.append(move(rule));
    }
    auto policy = make_policy(move(configuration));

    StringBuilder url_builder;
    url_builder.append("https://budget.test/"sv);
    url_builder.append_repeated('a', 8000);
    url_builder.append('c');
    auto url = MUST(url_builder.to_string());
    auto result = policy.resolve(url);
    EXPECT_EQ(result.provenance, IdentityProvenance::EvaluationLimit);
    EXPECT_EQ(result.profile.mode, IdentityProfileMode::Native);
    EXPECT(result.diagnostic.has_value());
}

TEST_CASE(identity_policy_resolution_owns_its_profile_snapshot)
{
    IdentityResolution snapshot;
    {
        auto configuration = base_configuration();
        configuration.default_profile_id = "site"_string;
        configuration.revision = 42;
        auto policy = make_policy(move(configuration));
        snapshot = policy.resolve("https://site.test/"sv);
    }
    EXPECT_EQ(snapshot.profile.id, "site"_string);
    EXPECT_EQ(snapshot.profile.user_agent.value(), "Agent/site"_string);
    EXPECT_EQ(snapshot.revision, 42u);
    EXPECT_EQ(snapshot.provenance, IdentityProvenance::ProfileDefault);
}

TEST_CASE(identity_policy_blacklist_whitelist_and_protected_literals)
{
    auto blacklist_configuration = base_configuration();
    blacklist_configuration.selector_mode = IdentitySelectorMode::Blacklist;
    blacklist_configuration.blacklist_hosts.append("*.private.test"_string);
    blacklist_configuration.tab_overrides.append(profile_override(33, "tab"sv));
    blacklist_configuration.protected_url_keywords.append("login.example.test/secure"_string);
    blacklist_configuration.site_rules.append(profile_rule("login-rule"sv, 1, "login.example.test"sv, "site"sv));
    auto blacklist = make_policy(move(blacklist_configuration));

    EXPECT_EQ(blacklist.resolve("https://public.test/"sv).profile.id, "default"_string);
    EXPECT_EQ(blacklist.resolve("https://sub.private.test/"sv).profile.mode, IdentityProfileMode::Native);
    EXPECT_EQ(blacklist.resolve("https://sub.private.test/"sv, {}, 33).profile.id, "tab"_string);
    auto protected_match = blacklist.resolve("https://login.example.test/secure/profile"sv, {}, 33);
    EXPECT_EQ(protected_match.profile.mode, IdentityProfileMode::Native);
    EXPECT_EQ(protected_match.provenance, IdentityProvenance::ProtectedUrl);
    EXPECT_EQ(blacklist.resolve("https://login.example.test/Secure/profile"sv, {}, 33).profile.id, "tab"_string);

    auto whitelist_configuration = base_configuration();
    whitelist_configuration.selector_mode = IdentitySelectorMode::Whitelist;
    whitelist_configuration.whitelist_hosts.append("allowed.test"_string);
    auto whitelist = make_policy(move(whitelist_configuration));
    EXPECT_EQ(whitelist.resolve("https://allowed.test/"sv).profile.id, "default"_string);
    EXPECT_EQ(whitelist.resolve("https://child.allowed.test/"sv).profile.mode, IdentityProfileMode::Native);
    EXPECT_EQ(whitelist.resolve("https://other.test/"sv).profile.mode, IdentityProfileMode::Native);
}

TEST_CASE(identity_policy_custom_groups_use_service_choices_and_wildcard_fallback)
{
    auto configuration = base_configuration();
    configuration.selector_mode = IdentitySelectorMode::Custom;
    configuration.custom_pools.append({
        .id = "shared-group"_string,
        .host_patterns = { "one.test"_string, "two.test"_string },
        .profile_ids = { "window"_string, "site"_string },
    });
    configuration.custom_pools.append({
        .id = "wildcard"_string,
        .host_patterns = { "*"_string },
        .profile_ids = { "tab"_string, "site"_string },
    });
    configuration.custom_fallback_profile_ids = { "window"_string, "default"_string };
    configuration.site_rules.append(profile_rule("explicit-site"sv, 0, "explicit.test"sv, "site"sv));
    Vector<IdentityPoolChoice> choices {
        { "shared-group"_string, "site"_string },
        { "wildcard"_string, "tab"_string },
        { ""_string, "default"_string },
    };
    auto policy = MUST(IdentityPolicy::create(move(configuration), move(choices)));

    auto one = policy.resolve("https://one.test/"sv);
    auto two = policy.resolve("https://two.test/"sv);
    EXPECT_EQ(one.profile.id, "site"_string);
    EXPECT_EQ(two.profile.id, "site"_string);
    EXPECT_EQ(one.matched_rule_id, Optional<String> { "shared-group"_string });
    EXPECT_EQ(policy.resolve("https://other.test/"sv).profile.id, "tab"_string);
    EXPECT_EQ(policy.resolve("https://explicit.test/"sv).profile.id, "site"_string);

    auto global_fallback_configuration = base_configuration();
    global_fallback_configuration.selector_mode = IdentitySelectorMode::Custom;
    global_fallback_configuration.custom_pools.append({
        .id = "one-host"_string,
        .host_patterns = { "one.test"_string },
        .profile_ids = { "site"_string },
    });
    global_fallback_configuration.custom_fallback_profile_ids = { "window"_string, "tab"_string };
    auto global_fallback = MUST(IdentityPolicy::create(move(global_fallback_configuration), Vector<IdentityPoolChoice> { { ""_string, "window"_string } }));
    EXPECT_EQ(global_fallback.resolve("https://other.test/"sv).profile.id, "window"_string);

    auto invalid = base_configuration();
    invalid.selector_mode = IdentitySelectorMode::Custom;
    invalid.custom_pools.append({
        .id = "bad-wildcard"_string,
        .host_patterns = { "*"_string, "one.test"_string },
        .profile_ids = { "site"_string },
    });
    EXPECT(IdentityPolicy::create(move(invalid)).is_error());

    auto duplicate_candidates = base_configuration();
    duplicate_candidates.selector_mode = IdentitySelectorMode::Custom;
    duplicate_candidates.custom_pools.append({
        .id = "duplicates"_string,
        .host_patterns = { "one.test"_string },
        .profile_ids = { "site"_string, "site"_string },
    });
    EXPECT(IdentityPolicy::create(move(duplicate_candidates)).is_error());
}
