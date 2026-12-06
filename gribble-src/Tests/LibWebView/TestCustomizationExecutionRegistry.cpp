/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Customization/ExecutionRegistry.h>

using namespace WebView::Customization;

static ExecutionContext context(u64 document = 30)
{
    return { .tab_id = 10, .frame_id = { .namespace_id = 2, .local_id = 20 }, .document_id = { .namespace_id = 3, .local_id = document }, .generation = 1 };
}

static bool context_is_current(ExecutionContext const&)
{
    return true;
}

static ExecutionRegistry make_registry()
{
    return ExecutionRegistry(context_is_current);
}

static CapabilityToken issue_value_read(ExecutionRegistry& registry, NonnullRefPtr<ExecutionOwner> const& owner, StringView installation = "script-a"sv, ExecutionContext execution_context = context())
{
    auto grants = Array { Capability::ValueRead };
    return MUST(registry.issue(owner, MUST(String::from_utf8(installation)), 7, execution_context, grants));
}

TEST_CASE(authorization_is_bound_to_owner_profile_context_and_grant)
{
    size_t current_context_checks = 0;
    ExecutionRegistry first_profile([&](ExecutionContext const&) {
        ++current_context_checks;
        return true;
    });
    auto second_profile = make_registry();
    auto owner = ExecutionOwner::create();
    auto other_owner = ExecutionOwner::create();
    auto token = issue_value_read(first_profile, owner);

    auto authorization = MUST(first_profile.validate(token, *owner, Capability::ValueRead));
    EXPECT_EQ(current_context_checks, 1u);
    EXPECT_EQ(authorization.installation_id, "script-a"_string);
    EXPECT_EQ(authorization.revision, 7u);
    EXPECT_EQ(authorization.context, context());
    EXPECT_EQ(authorization.capability, Capability::ValueRead);

    auto wrong_owner = first_profile.validate(token, *other_owner, Capability::ValueRead);
    EXPECT(wrong_owner.is_error());
    EXPECT_EQ(current_context_checks, 2u);
    auto cross_profile = second_profile.validate(token, *owner, Capability::ValueRead);
    EXPECT(cross_profile.is_error());
    auto forged_token = token;
    forged_token.bytes[31] ^= 0x80;
    EXPECT(first_profile.validate(forged_token, *owner, Capability::ValueRead).is_error());
}

TEST_CASE(lifecycle_check_runs_for_missing_grant_and_denies_stale_context)
{
    bool context_current = true;
    size_t checks = 0;
    ExecutionRegistry registry([&](ExecutionContext const&) {
        ++checks;
        return context_current;
    });
    auto owner = ExecutionOwner::create();
    auto token = issue_value_read(registry, owner);
    EXPECT(registry.validate(token, *owner, Capability::Network).is_error());
    EXPECT_EQ(checks, 1u);

    context_current = false;
    auto result = registry.validate(token, *owner, Capability::ValueRead);
    EXPECT(result.is_error());
    if (result.is_error())
        EXPECT_EQ(result.error(), ValidationError::StaleContext);
}

TEST_CASE(tab_storage_has_a_dedicated_registry_capability)
{
    bool current = true;
    ExecutionRegistry registry([&](ExecutionContext const&) { return current; });
    auto owner = ExecutionOwner::create();
    auto tab_storage_grant = Array { Capability::TabStorage };
    auto token = MUST(registry.issue(owner, "script-a"_string, 7, context(), tab_storage_grant));
    EXPECT(!registry.validate(token, *owner, Capability::TabStorage).is_error());
    EXPECT(registry.validate(token, *owner, Capability::OpenTab).is_error());
    current = false;
    EXPECT(registry.validate(token, *owner, Capability::TabStorage).is_error());
}

TEST_CASE(reentrant_revocation_returns_no_authorization_snapshot)
{
    CapabilityToken token;
    ExecutionRegistry* registry_pointer = nullptr;
    ExecutionRegistry registry([&](ExecutionContext const&) {
        registry_pointer->revoke(token);
        return true;
    });
    registry_pointer = &registry;
    auto owner = ExecutionOwner::create();
    token = issue_value_read(registry, owner);
    auto result = registry.validate(token, *owner, Capability::ValueRead);
    EXPECT(result.is_error());
    if (result.is_error())
        EXPECT_EQ(result.error(), ValidationError::RevokedDuringValidation);
    EXPECT_EQ(registry.live_handle_count(), 0u);
}

TEST_CASE(revocation_by_document_installation_and_owner_is_idempotent)
{
    auto registry = make_registry();
    auto owner = ExecutionOwner::create();
    auto first = issue_value_read(registry, owner, "script-a"sv, context(30));
    auto second = issue_value_read(registry, owner, "script-b"sv, context(31));
    registry.revoke_document(context(30).document_id);
    registry.revoke(first);
    EXPECT(registry.validate(first, *owner, Capability::ValueRead).is_error());
    EXPECT_EQ(registry.live_handle_count(), 1u);

    registry.revoke_installation("script-b"sv);
    registry.revoke_installation("script-b"sv);
    EXPECT(registry.validate(second, *owner, Capability::ValueRead).is_error());
    EXPECT_EQ(registry.live_handle_count(), 0u);

    auto third = issue_value_read(registry, owner);
    registry.revoke_owner(*owner);
    registry.revoke_owner(*owner);
    EXPECT(registry.validate(third, *owner, Capability::ValueRead).is_error());
}

TEST_CASE(issue_rejects_invalid_identity_revision_context_and_grants)
{
    auto registry = make_registry();
    auto owner = ExecutionOwner::create();
    auto grant = Array { Capability::ValueRead };
    EXPECT(registry.issue(owner, ""_string, 1, context(), grant).is_error());
    EXPECT(registry.issue(owner, "bad/id"_string, 1, context(), grant).is_error());
    EXPECT(registry.issue(owner, "script"_string, 0, context(), grant).is_error());
    EXPECT(registry.issue(owner, "script"_string, 1, {}, grant).is_error());
    auto duplicate_grants = Array { Capability::ValueRead, Capability::ValueRead };
    auto duplicate = registry.issue(owner, "script"_string, 1, context(), duplicate_grants);
    EXPECT(duplicate.is_error());
    if (duplicate.is_error())
        EXPECT_EQ(duplicate.error(), IssueError::DuplicateCapability);
    auto unknown_grants = Array { static_cast<Capability>(255) };
    auto unknown = registry.issue(owner, "script"_string, 1, context(), unknown_grants);
    EXPECT(unknown.is_error());
    if (unknown.is_error())
        EXPECT_EQ(unknown.error(), IssueError::UnknownCapability);
    EXPECT_EQ(registry.live_handle_count(), 0u);
}

TEST_CASE(profile_handle_capacity_is_bounded)
{
    auto registry = make_registry();
    auto owner = ExecutionOwner::create();
    auto grant = Array { Capability::ValueRead };
    for (size_t i = 0; i < ExecutionRegistry::maximum_live_handles; ++i) {
        auto execution_context = context(static_cast<u64>(100 + i));
        MUST(registry.issue(owner, "script"_string, 1, execution_context, grant));
    }
    auto over_limit = registry.issue(owner, "script"_string, 1, context(99999), grant);
    EXPECT(over_limit.is_error());
    if (over_limit.is_error())
        EXPECT_EQ(over_limit.error(), IssueError::CapacityExceeded);
    EXPECT_EQ(registry.live_handle_count(), ExecutionRegistry::maximum_live_handles);
}
