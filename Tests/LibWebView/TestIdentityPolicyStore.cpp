/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/LexicalPath.h>
#include <AK/StringBuilder.h>
#include <LibCore/Directory.h>
#include <LibCore/System.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/Identity/PolicyStore.h>
#include <LibWebView/Identity/Service.h>

using namespace WebView;
using Identity::IdentityService;

static ByteString test_directory()
{
    return ByteString::formatted("/tmp/ladybird-identity-policy-store-{}", Core::System::getpid());
}

static ByteString test_policy_path()
{
    return LexicalPath::join(test_directory(), "policy.json"sv).string();
}

static IdentityPolicyConfiguration initial_configuration()
{
    IdentityPolicyConfiguration configuration;
    configuration.profiles = seed_identity_profiles();
    configuration.default_profile_id = configuration.profiles[0].id;
    configuration.revision = 1;
    return configuration;
}

static IdentityPolicyConfiguration next_configuration(IdentityPolicyConfiguration const& current)
{
    auto candidate = current;
    ++candidate.revision;
    candidate.google_site_rules_override_context = !candidate.google_site_rules_override_context;
    return candidate;
}

static void reset_test_directory()
{
    (void)FileSystem::remove(test_directory(), FileSystem::RecursionMode::Allowed);
    MUST(Core::Directory::create(test_directory(), Core::Directory::CreateDirectories::Yes));
}

TEST_CASE(identity_policy_store_persists_replacement_and_reloads_valid_snapshot)
{
    reset_test_directory();
    auto cleanup = [&] { (void)FileSystem::remove(test_directory(), FileSystem::RecursionMode::Allowed); };
    auto store = MUST(IdentityPolicyStore::create_profile_file(test_policy_path(), initial_configuration()));
    auto candidate = next_configuration(store.configuration());
    MUST(store.replace(candidate));
    EXPECT_EQ(store.configuration().revision, 2u);
    EXPECT(store.configuration().google_site_rules_override_context);

    auto restarted = MUST(IdentityPolicyStore::create_profile_file(test_policy_path(), initial_configuration()));
    EXPECT_EQ(restarted.configuration().revision, 2u);
    EXPECT(restarted.configuration().google_site_rules_override_context);
    cleanup();
}

TEST_CASE(identity_remote_source_sidecar_is_separate_bounded_and_roundtrips)
{
    reset_test_directory();
    auto path = LexicalPath::join(test_directory(), "IdentityRemoteSource.json"sv).string();
    auto policy_path = test_policy_path();
    auto defaults = MUST(read_identity_remote_source_settings(path));
    EXPECT(defaults.endpoint.is_empty());
    EXPECT(!defaults.automatic_refresh);
    EXPECT_EQ(defaults.generation, 1u);

    auto settings = defaults;
    settings.endpoint = "https://identity.example.test/policy.json"_string;
    settings.format = IdentityRemotePolicyFormat::RayPreferences;
    settings.automatic_refresh = true;
    settings.generation = 7;
    MUST(write_identity_remote_source_settings(path, settings));
    auto restored = MUST(read_identity_remote_source_settings(path));
    EXPECT_EQ(restored.endpoint, settings.endpoint);
    EXPECT_EQ(restored.format, IdentityRemotePolicyFormat::RayPreferences);
    EXPECT(restored.automatic_refresh);
    EXPECT_EQ(restored.generation, 7u);

    auto policy = MUST(IdentityPolicyStore::create_profile_file(policy_path, initial_configuration()));
    MUST(policy.replace(next_configuration(policy.configuration())));
    auto restored_again = MUST(read_identity_remote_source_settings(path));
    EXPECT_EQ(restored_again.endpoint, settings.endpoint);
    EXPECT_EQ(restored_again.generation, 7u);
    (void)FileSystem::remove(test_directory(), FileSystem::RecursionMode::Allowed);
}

TEST_CASE(identity_private_service_copy_has_no_persistent_remote_source)
{
    auto normal_store = MUST(IdentityPolicyStore::create_private_memory(initial_configuration()));
    auto normal = MUST(IdentityService::create_with_store(move(normal_store)));
    IdentityRemoteSourceSettings settings;
    settings.endpoint = "file:///etc/passwd"_string;
    settings.automatic_refresh = true;
    EXPECT(normal->replace_remote_source_settings(settings, 1).is_error());
    EXPECT_EQ(normal->remote_source_settings().generation, 1u);
    settings.endpoint = "https://identity.example.test/policy.json"_string;
    MUST(normal->replace_remote_source_settings(settings, 1));
    EXPECT(normal->replace_remote_source_settings(settings, 1).is_error());
    auto private_copy = MUST(IdentityService::create_private_copy(*normal));
    EXPECT(!private_copy->has_persistent_policy_store());
    EXPECT(private_copy->remote_source_settings().endpoint.is_empty());
    EXPECT(!private_copy->remote_source_settings().automatic_refresh);
}

TEST_CASE(identity_policy_store_private_mode_keeps_updates_in_memory_only)
{
    reset_test_directory();
    auto store = MUST(IdentityPolicyStore::create_private_memory(initial_configuration()));
    EXPECT_EQ(store.mode(), IdentityPolicyStoreMode::PrivateMemory);
    MUST(store.replace(next_configuration(store.configuration())));
    EXPECT_EQ(store.configuration().revision, 2u);
    EXPECT(!FileSystem::exists(test_policy_path()));
    (void)FileSystem::remove(test_directory(), FileSystem::RecursionMode::Allowed);
}

TEST_CASE(identity_policy_service_private_copy_does_not_write_normal_profile)
{
    reset_test_directory();
    auto path = test_policy_path();
    auto configuration = initial_configuration();
    auto first_profile_id = configuration.profiles[0].id;
    auto second_profile_id = configuration.profiles[1].id;
    configuration.window_overrides = {
        { 41, IdentityPolicyAction::Profile, first_profile_id },
        { 73, IdentityPolicyAction::Native, {} },
    };
    configuration.tab_overrides = {
        { 901, IdentityPolicyAction::Profile, second_profile_id },
    };
    configuration.site_rules = {
        {
            .id = "private-copy-site-rule"_string,
            .order = 0,
            .enabled = true,
            .host_pattern = "example.com"_string,
            .scheme = {},
            .port = {},
            .path_glob = "*"_string,
            .action = IdentityPolicyAction::Profile,
            .profile_id = second_profile_id,
            .selector = {},
        },
    };
    auto normal_store = MUST(IdentityPolicyStore::create_profile_file(path, initial_configuration()));
    configuration.revision = normal_store.configuration().revision + 1;
    MUST(normal_store.replace(move(configuration)));
    EXPECT(FileSystem::exists(path));
    auto normal_service = MUST(Identity::IdentityService::create_with_store(move(normal_store)));
    auto normal_revision = normal_service->revision();
    auto normal_default = normal_service->configuration().default_profile_id;
    auto normal_profiles = normal_service->configuration().profiles;
    auto normal_window_override_count = normal_service->configuration().window_overrides.size();
    auto normal_tab_override_count = normal_service->configuration().tab_overrides.size();
    auto normal_site_rules = normal_service->configuration().site_rules;
    EXPECT_EQ(normal_window_override_count, 2u);
    EXPECT_EQ(normal_tab_override_count, 1u);
    EXPECT_EQ(normal_service->configuration().window_overrides[0].context_id, 41);
    EXPECT_EQ(normal_service->configuration().window_overrides[1].context_id, 73);
    EXPECT_EQ(normal_service->configuration().tab_overrides[0].context_id, 901);

    auto private_service = MUST(Identity::IdentityService::create_private_copy(*normal_service));
    EXPECT_EQ(private_service->configuration().default_profile_id, normal_default);
    auto private_configuration = private_service->configuration();
    EXPECT(private_configuration.window_overrides.is_empty());
    EXPECT(private_configuration.tab_overrides.is_empty());
    EXPECT_EQ(private_configuration.profiles.size(), normal_profiles.size());
    for (size_t index = 0; index < normal_profiles.size(); ++index)
        EXPECT_EQ(private_configuration.profiles[index].id, normal_profiles[index].id);
    EXPECT_EQ(private_configuration.site_rules.size(), normal_site_rules.size());
    EXPECT_EQ(private_configuration.site_rules[0].id, normal_site_rules[0].id);
    EXPECT_EQ(private_configuration.site_rules[0].profile_id, normal_site_rules[0].profile_id);
    private_configuration.google_site_rules_override_context = !private_configuration.google_site_rules_override_context;
    MUST(private_service->replace_configuration(move(private_configuration), private_service->revision()));

    EXPECT(private_service->revision() > normal_revision);
    EXPECT_EQ(normal_service->revision(), normal_revision);
    EXPECT_EQ(normal_service->configuration().default_profile_id, normal_default);
    EXPECT_EQ(normal_service->configuration().window_overrides.size(), normal_window_override_count);
    EXPECT_EQ(normal_service->configuration().tab_overrides.size(), normal_tab_override_count);
    auto restarted_normal = MUST(IdentityPolicyStore::create_profile_file(path, initial_configuration()));
    EXPECT_EQ(restarted_normal.configuration().revision, normal_revision);
    EXPECT_EQ(restarted_normal.configuration().default_profile_id, normal_default);
    EXPECT_EQ(restarted_normal.configuration().window_overrides.size(), normal_window_override_count);
    EXPECT_EQ(restarted_normal.configuration().tab_overrides.size(), normal_tab_override_count);
    EXPECT_EQ(restarted_normal.configuration().window_overrides[0].context_id, 41);
    EXPECT_EQ(restarted_normal.configuration().window_overrides[1].context_id, 73);
    EXPECT_EQ(restarted_normal.configuration().tab_overrides[0].context_id, 901);
    EXPECT_EQ(restarted_normal.configuration().site_rules.size(), normal_site_rules.size());
    EXPECT(!restarted_normal.configuration().google_site_rules_override_context);
    (void)FileSystem::remove(test_directory(), FileSystem::RecursionMode::Allowed);
}

TEST_CASE(identity_policy_store_rejects_malformed_and_stale_updates_without_mutation)
{
    reset_test_directory();
    auto store = MUST(IdentityPolicyStore::create_profile_file(test_policy_path(), initial_configuration()));
    auto previous = store.configuration();
    EXPECT(store.replace_from_json("not json"sv).is_error());
    EXPECT_EQ(store.configuration().revision, previous.revision);
    EXPECT_EQ(store.configuration().default_profile_id, previous.default_profile_id);

    auto same_revision = previous;
    EXPECT(store.replace(move(same_revision)).is_error());
    auto stale = previous;
    stale.revision = 0;
    EXPECT(store.replace(move(stale)).is_error());
    EXPECT_EQ(store.configuration().revision, previous.revision);
    (void)FileSystem::remove(test_directory(), FileSystem::RecursionMode::Allowed);
}

TEST_CASE(identity_policy_store_write_failure_keeps_last_good_memory_and_file)
{
    reset_test_directory();
    auto path = test_policy_path();
    auto store = MUST(IdentityPolicyStore::create_profile_file(path, initial_configuration()));
    MUST(store.replace(next_configuration(store.configuration())));
    auto last_good_revision = store.configuration().revision;
    auto last_good_google_setting = store.configuration().google_site_rules_override_context;

    // The destination directory is made non-writable after the valid file exists.
    // This forces same-directory temporary creation to fail before replacement.
    MUST(Core::System::chmod(test_directory(), 0500));
    auto candidate = next_configuration(store.configuration());
    auto result = store.replace(move(candidate));
    MUST(Core::System::chmod(test_directory(), 0700));
    EXPECT(result.is_error());
    EXPECT_EQ(store.configuration().revision, last_good_revision);
    EXPECT_EQ(store.configuration().google_site_rules_override_context, last_good_google_setting);

    auto restarted = MUST(IdentityPolicyStore::create_profile_file(path, initial_configuration()));
    EXPECT_EQ(restarted.configuration().revision, last_good_revision);
    EXPECT_EQ(restarted.configuration().google_site_rules_override_context, last_good_google_setting);
    (void)FileSystem::remove(test_directory(), FileSystem::RecursionMode::Allowed);
}


TEST_CASE(identity_managed_site_policy_precedes_user_rules_and_survives_private_copy)
{
    auto user_configuration = initial_configuration();
    auto user_profile_id = user_configuration.profiles[0].id;
    auto user_default_user_agent = user_configuration.profiles[0].user_agent;
    user_configuration.site_rules = {
        {
            .id = "user-conflicting-rule"_string,
            .order = 0,
            .enabled = true,
            .host_pattern = "managed.example.test"_string,
            .scheme = {},
            .port = {},
            .path_glob = "*"_string,
            .action = IdentityPolicyAction::Profile,
            .profile_id = user_profile_id,
            .selector = {},
        },
    };

    auto managed_configuration = initial_configuration();
    managed_configuration.protected_url_keywords.append("managed-locked"_string);
    auto managed_profile = managed_configuration.profiles[1];
    managed_profile.id = "managed-profile"_string;
    managed_profile.label = "Managed profile"_string;
    managed_profile.user_agent = "Managed-UA/1.0"_string;
    managed_configuration.profiles.append(move(managed_profile));
    managed_configuration.site_rules = {
        {
            .id = "locked-managed-rule"_string,
            .order = 0,
            .enabled = true,
            .host_pattern = "managed.example.test"_string,
            .scheme = {},
            .port = {},
            .path_glob = "*"_string,
            .action = IdentityPolicyAction::Profile,
            .profile_id = "managed-profile"_string,
            .selector = {},
        },
    };

    auto user_store = MUST(IdentityPolicyStore::create_private_memory(move(user_configuration)));
    auto service = MUST(IdentityService::create_with_store(move(user_store), Optional<IdentityPolicyConfiguration> { managed_configuration }, false, "admin-policy.json"_string));
    auto managed_url = URL::Parser::basic_parse("https://managed.example.test/path"sv).value();
    auto user_url = URL::Parser::basic_parse("https://user.example.test/path"sv).value();

    auto managed = MUST(service->resolve({}, managed_url));
    EXPECT_EQ(managed.provenance, IdentityProvenance::ManagedPolicy);
    EXPECT_EQ(managed.snapshot.user_agent, Optional<String> { "Managed-UA/1.0"_string });

    auto managed_protected_url = URL::Parser::basic_parse("https://managed.example.test/managed-locked/path"sv).value();
    auto managed_protected = MUST(service->resolve({}, managed_protected_url));
    EXPECT_EQ(managed_protected.provenance, IdentityProvenance::ProtectedUrl);
    EXPECT_EQ(managed_protected.snapshot.mode, Web::Identity::DocumentIdentityMode::Native);
    EXPECT(!managed_protected.snapshot.user_agent.has_value());

    auto user = MUST(service->resolve({}, user_url));
    EXPECT_EQ(user.provenance, IdentityProvenance::ProfileDefault);
    EXPECT_EQ(user.snapshot.user_agent, user_default_user_agent);

    // A user policy replacement cannot change the separate immutable overlay.
    auto attempted_override = service->configuration();
    attempted_override.site_rules[0].action = IdentityPolicyAction::Exclude;
    attempted_override.site_rules[0].profile_id = {};
    MUST(service->replace_configuration(move(attempted_override), service->revision()));
    auto still_managed = MUST(service->resolve({}, managed_url));
    EXPECT_EQ(still_managed.provenance, IdentityProvenance::ManagedPolicy);
    EXPECT_EQ(still_managed.snapshot.user_agent, Optional<String> { "Managed-UA/1.0"_string });

    auto private_service = MUST(IdentityService::create_private_copy(*service));
    auto private_managed = MUST(private_service->resolve({}, managed_url));
    EXPECT_EQ(private_managed.provenance, IdentityProvenance::ManagedPolicy);
    EXPECT_EQ(private_managed.snapshot.user_agent, Optional<String> { "Managed-UA/1.0"_string });
    EXPECT_EQ(private_service->managed_policy_source(), "admin-policy.json"sv);

    // If a managed regex exceeds its execution budget, the user rule must not take over the uncertain URL.
    auto bounded_managed_configuration = managed_configuration;
    IdentitySiteRule bounded_regex {
        .id = "managed-bounded-regex"_string,
        .order = 1,
        .enabled = true,
        .host_pattern = "*"_string,
        .scheme = {},
        .port = {},
        .path_glob = "*"_string,
        .action = IdentityPolicyAction::Profile,
        .profile_id = "managed-profile"_string,
        .match_kind = IdentitySiteRuleMatchKind::RegularExpression,
        .selector = R"(^https://managed\.example\.test/(a+)+$)"_string,
        .ordering = IdentitySiteRuleOrdering::NativeSpecificity,
    };
    bounded_managed_configuration.site_rules.append(move(bounded_regex));
    auto bounded_store = MUST(IdentityPolicyStore::create_private_memory(initial_configuration()));
    auto bounded_service = MUST(IdentityService::create_with_store(move(bounded_store), Optional<IdentityPolicyConfiguration> { move(bounded_managed_configuration) }, false, "admin-policy.json"_string));
    StringBuilder bounded_url;
    bounded_url.append("https://managed.example.test/"sv);
    bounded_url.append_repeated('a', 64);
    bounded_url.append('!');
    auto limited = MUST(bounded_service->resolve({}, URL::Parser::basic_parse(bounded_url.string_view()).value()));
    EXPECT_EQ(limited.provenance, IdentityProvenance::EvaluationLimit);
    EXPECT_EQ(limited.snapshot.mode, Web::Identity::DocumentIdentityMode::Fallback);
    EXPECT(limited.diagnostic.has_value());

    // An explicitly enforced managed default governs otherwise-unmatched URLs before user defaults.
    auto enforced_managed_configuration = managed_configuration;
    enforced_managed_configuration.default_profile_id = "managed-profile"_string;
    auto default_store = MUST(IdentityPolicyStore::create_private_memory(initial_configuration()));
    auto default_service = MUST(IdentityService::create_with_store(move(default_store), Optional<IdentityPolicyConfiguration> { move(enforced_managed_configuration) }, true, "admin-policy.json"_string));
    auto enforced_default = MUST(default_service->resolve({}, user_url));
    EXPECT_EQ(enforced_default.provenance, IdentityProvenance::ManagedPolicy);
    EXPECT_EQ(enforced_default.snapshot.user_agent, Optional<String> { "Managed-UA/1.0"_string });

    auto missing_default_configuration = managed_configuration;
    missing_default_configuration.default_profile_id = {};
    auto missing_default_store = MUST(IdentityPolicyStore::create_private_memory(initial_configuration()));
    EXPECT(IdentityService::create_with_store(move(missing_default_store), Optional<IdentityPolicyConfiguration> { move(missing_default_configuration) }, true, "admin-policy.json"_string).is_error());
}

TEST_CASE(identity_managed_policy_rejects_non_structured_selector_mode)
{
    auto configuration = initial_configuration();
    configuration.selector_mode = IdentitySelectorMode::Blacklist;
    auto store = MUST(IdentityPolicyStore::create_private_memory(initial_configuration()));
    EXPECT(IdentityService::create_with_store(move(store), Optional<IdentityPolicyConfiguration> { move(configuration) }, false, "managed.json"_string).is_error());
}
