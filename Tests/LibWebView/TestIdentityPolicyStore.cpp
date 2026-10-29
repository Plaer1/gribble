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
