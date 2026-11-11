/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/LexicalPath.h>
#include <LibCore/Directory.h>
#include <LibCore/System.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Identity/PolicyStore.h>
#include <LibWebView/Identity/Service.h>

using namespace WebView;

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
