/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NumericLimits.h>
#include <AK/JsonObject.h>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Customization/PendingDocumentScriptSnapshotCache.h>

using namespace Web::Customization;

static Web::HTML::CrossProcessId document_id(u64 id)
{
    return { .namespace_id = 17, .local_id = id };
}

static Web::HTML::CrossProcessId navigable_id(u64 id = 3)
{
    return { .namespace_id = 17, .local_id = id };
}

static Vector<WireDocumentScriptDescriptor> descriptors(bool include_value_script = false)
{
    Vector<WireDocumentScriptDescriptor> result;
    result.append({
        .installation_id = "plain-script"_string,
        .revision = 1,
        .source = "void 0"_string,
    });
    if (include_value_script) {
        result.append({
            .installation_id = "value-script"_string,
            .revision = 2,
            .source = "void 0"_string,
            .needs_values = true,
        });
    }
    return result;
}

static Vector<WireDocumentScriptValueSet> value_sets(size_t serialized_value_bytes)
{
    Vector<WireDocumentScriptStoredValue> values;
    values.append({ .key = "key"_string, .serialized_value = MUST(String::repeated('x', serialized_value_bytes)) });
    Vector<WireDocumentScriptValueSet> sets;
    sets.append({ .installation_id = "value-script"_string, .revision = 2, .values = move(values) });
    return sets;
}

static Utf16String navigation_id(StringView id)
{
    return Utf16String::from_utf8(id);
}

static String gm_payload(StringView installation_id, StringView incarnation)
{
    // Deliberately contains no capability token: incarnation gating applies to
    // unprivileged scripts as well as scripts that receive GM APIs.
    JsonObject data;
    data.set("installationId"sv, installation_id);
    data.set("installationIncarnation"sv, incarnation);
    JsonObject root;
    root.set("data"sv, move(data));
    return root.serialized();
}

static WireDocumentScriptDescriptor descriptor_with_incarnation(StringView id, StringView incarnation, u32 revision = 1, bool needs_values = false)
{
    return {
        .installation_id = MUST(String::from_utf8(id)),
        .revision = revision,
        .source = "void 0"_string,
        .needs_values = needs_values,
        .gm = gm_payload(id, incarnation),
    };
}

TEST_CASE(pending_snapshot_cache_enforces_eight_entry_limit_and_reports_omissions)
{
    PendingDocumentScriptSnapshotCache cache;
    for (u64 id = 1; id <= PendingDocumentScriptSnapshotCache::default_maximum_entries; ++id) {
        auto admission = cache.admit(document_id(id), navigable_id(), navigation_id("nav-a"sv), descriptors(), {}, {}, 128, 0);
        EXPECT_EQ(admission.result, PendingDocumentScriptSnapshotAdmission::Result::Stored);
    }
    EXPECT_EQ(cache.size(), 8u);

    auto admission = cache.admit(document_id(9), navigable_id(), navigation_id("nav-a"sv), descriptors(true), value_sets(4), {}, 128, 32);
    EXPECT_EQ(admission.result, PendingDocumentScriptSnapshotAdmission::Result::RejectedCapacity);
    EXPECT_EQ(admission.issues_to_report.size(), 2u);
    EXPECT(admission.issues_to_report.contains([](auto const& issue) {
        return issue.installation_id == "value-script"sv && issue.code == "pending-snapshot-capacity"sv;
    }));
    EXPECT(admission.issues_to_report.contains([](auto const& issue) {
        return issue.installation_id == "plain-script"sv && issue.code == "pending-snapshot-capacity"sv;
    }));
    EXPECT_EQ(cache.size(), 8u);
}

TEST_CASE(pending_snapshot_cache_enforces_64_mib_budget_and_releases_it_on_take_and_discard)
{
    PendingDocumentScriptSnapshotCache cache;
    constexpr size_t first_size = PendingDocumentScriptSnapshotCache::default_maximum_retained_bytes - 64;
    auto first = cache.admit(document_id(1), navigable_id(), navigation_id("nav-a"sv), descriptors(), {}, {}, first_size, 0);
    EXPECT_EQ(first.result, PendingDocumentScriptSnapshotAdmission::Result::Stored);
    EXPECT_EQ(cache.retained_bytes(), first_size);

    auto rejected = cache.admit(document_id(2), navigable_id(), navigation_id("nav-a"sv), descriptors(true), value_sets(8), {}, 128, 32);
    EXPECT_EQ(rejected.result, PendingDocumentScriptSnapshotAdmission::Result::RejectedCapacity);
    EXPECT(cache.retained_bytes() <= PendingDocumentScriptSnapshotCache::default_maximum_retained_bytes);
    EXPECT(rejected.issues_to_report.contains([](auto const& issue) {
        return issue.installation_id == "value-script"sv && issue.code == "pending-value-budget"sv;
    }));
    EXPECT(rejected.issues_to_report.contains([](auto const& issue) {
        return issue.installation_id == "plain-script"sv && issue.code == "pending-snapshot-capacity"sv;
    }));

    auto taken = cache.take(document_id(1));
    EXPECT(taken.has_value());
    EXPECT_EQ(taken->navigable_id, navigable_id());
    EXPECT_EQ(taken->navigation_id, navigation_id("nav-a"sv));
    EXPECT_EQ(cache.retained_bytes(), 0u);
    auto next = cache.admit(document_id(3), navigable_id(), navigation_id("nav-a"sv), descriptors(), {}, {}, 128, 0);
    EXPECT_EQ(next.result, PendingDocumentScriptSnapshotAdmission::Result::Stored);
    EXPECT(cache.discard(document_id(3)));
    EXPECT_EQ(cache.size(), 0u);
    EXPECT_EQ(cache.retained_bytes(), 0u);
}

TEST_CASE(pending_snapshot_cache_omits_value_script_and_retains_plain_script_when_value_budget_is_exceeded)
{
    PendingDocumentScriptSnapshotCache cache(4, 256);
    auto admission = cache.admit(document_id(1), navigable_id(), navigation_id("nav-a"sv), descriptors(true), value_sets(200), {}, 128, 64);
    EXPECT_EQ(admission.result, PendingDocumentScriptSnapshotAdmission::Result::Stored);
    EXPECT(admission.issues_to_report.is_empty());
    EXPECT_EQ(cache.retained_bytes(), 128u);

    auto snapshot = cache.take(document_id(1));
    EXPECT(snapshot.has_value());
    EXPECT_EQ(snapshot->descriptors.size(), 1u);
    EXPECT_EQ(snapshot->descriptors[0].installation_id, "plain-script"sv);
    EXPECT(snapshot->value_sets.is_empty());
    EXPECT_EQ(snapshot->issues.size(), 1u);
    EXPECT_EQ(snapshot->issues[0].installation_id, "value-script"sv);
    EXPECT_EQ(snapshot->issues[0].code, "pending-value-budget"sv);
    EXPECT_EQ(cache.retained_bytes(), 0u);
}

TEST_CASE(pending_snapshot_cache_rejects_overflowing_encoded_size_without_accounting_it)
{
    PendingDocumentScriptSnapshotCache cache;
    auto admission = cache.admit(document_id(1), navigable_id(), navigation_id("nav-overflow"sv), descriptors(true), value_sets(1), {}, NumericLimits<size_t>::max(), 1);
    EXPECT_EQ(admission.result, PendingDocumentScriptSnapshotAdmission::Result::RejectedCapacity);
    EXPECT_EQ(cache.size(), 0u);
    EXPECT_EQ(cache.retained_bytes(), 0u);
    EXPECT(admission.issues_to_report.contains([](auto const& issue) {
        return issue.installation_id == "value-script"sv && issue.code == "pending-value-budget"sv;
    }));
    EXPECT(admission.issues_to_report.contains([](auto const& issue) {
        return issue.installation_id == "plain-script"sv && issue.code == "pending-snapshot-capacity"sv;
    }));
}

TEST_CASE(pending_snapshot_cache_duplicate_and_navigation_cleanup_are_identity_scoped)
{
    PendingDocumentScriptSnapshotCache cache;
    auto first = cache.admit(document_id(1), navigable_id(1), navigation_id("nav-a"sv), descriptors(), {}, {}, 128, 0);
    auto second = cache.admit(document_id(2), navigable_id(2), navigation_id("nav-a"sv), descriptors(), {}, {}, 128, 0);
    auto third = cache.admit(document_id(3), navigable_id(1), navigation_id("nav-b"sv), descriptors(), {}, {}, 128, 0);
    EXPECT_EQ(first.result, PendingDocumentScriptSnapshotAdmission::Result::Stored);
    EXPECT_EQ(second.result, PendingDocumentScriptSnapshotAdmission::Result::Stored);
    EXPECT_EQ(third.result, PendingDocumentScriptSnapshotAdmission::Result::Stored);

    auto duplicate = cache.admit(document_id(1), navigable_id(1), navigation_id("nav-new"sv), descriptors(), {}, {}, 128, 0);
    EXPECT_EQ(duplicate.result, PendingDocumentScriptSnapshotAdmission::Result::DuplicateDocumentId);
    EXPECT_EQ(cache.size(), 2u);
    EXPECT_EQ(cache.retained_bytes(), 256u);
    EXPECT(!cache.take(document_id(99)).has_value());
    EXPECT_EQ(cache.size(), 2u);

    EXPECT_EQ(cache.remove_for_navigation(navigable_id(1), navigation_id("nav-a"sv)), 0u);
    EXPECT_EQ(cache.size(), 2u);
    EXPECT_EQ(cache.remove_for_navigation(navigable_id(2), navigation_id("nav-a"sv)), 1u);
    EXPECT_EQ(cache.size(), 1u);
    auto remaining = cache.take(document_id(3));
    EXPECT(remaining.has_value());
    EXPECT_EQ(remaining->navigable_id, navigable_id(1));
    EXPECT_EQ(remaining->navigation_id, navigation_id("nav-b"sv));
    EXPECT_EQ(cache.retained_bytes(), 0u);
}

TEST_CASE(pending_snapshot_cache_take_for_navigation_preserves_exact_terminal_identity)
{
    PendingDocumentScriptSnapshotCache cache;
    auto first = cache.admit(document_id(10), navigable_id(4), navigation_id("nav-abort"sv), descriptors(true), value_sets(4), {}, 64, 32);
    auto sibling = cache.admit(document_id(11), navigable_id(5), navigation_id("nav-abort"sv), descriptors(), {}, {}, 64, 0);
    auto newer = cache.admit(document_id(12), navigable_id(4), navigation_id("nav-new"sv), descriptors(), {}, {}, 64, 0);
    EXPECT_EQ(first.result, PendingDocumentScriptSnapshotAdmission::Result::Stored);
    EXPECT_EQ(sibling.result, PendingDocumentScriptSnapshotAdmission::Result::Stored);
    EXPECT_EQ(newer.result, PendingDocumentScriptSnapshotAdmission::Result::Stored);

    auto aborted = cache.take_for_navigation(navigable_id(4), navigation_id("nav-abort"sv));
    EXPECT_EQ(aborted.size(), 1u);
    EXPECT_EQ(aborted[0].document_id, document_id(10));
    EXPECT_EQ(aborted[0].navigable_id, navigable_id(4));
    EXPECT_EQ(aborted[0].navigation_id, navigation_id("nav-abort"sv));
    EXPECT_EQ(cache.size(), 2u);

    auto discarded = cache.discard_and_take(document_id(11));
    EXPECT(discarded.has_value());
    EXPECT_EQ(discarded->document_id, document_id(11));
    EXPECT_EQ(discarded->navigable_id, navigable_id(5));
    EXPECT(!cache.discard_and_take(document_id(11)).has_value());
    EXPECT_EQ(cache.size(), 1u);
    EXPECT_EQ(cache.retained_bytes(), 64u);
}

TEST_CASE(incarnation_barrier_before_admission_rejects_stale_script_but_allows_new_generation)
{
    PendingDocumentScriptSnapshotCache cache;
    EXPECT(cache.set_installation_incarnation("script-a"sv, "incarnation-new"_string));

    Vector<WireDocumentScriptDescriptor> old_descriptors;
    old_descriptors.append(descriptor_with_incarnation("script-a"sv, "incarnation-old"sv));
    auto old_admission = cache.admit(document_id(1), navigable_id(), navigation_id("nav-old"sv), move(old_descriptors), {}, {}, 256, 0);
    EXPECT_EQ(old_admission.result, PendingDocumentScriptSnapshotAdmission::Result::Stored);
    auto stale = cache.take(document_id(1));
    EXPECT(stale.has_value());
    EXPECT(stale->descriptors.is_empty());
    EXPECT(stale->issues.contains([](auto const& issue) {
        return issue.installation_id == "script-a"sv && issue.code == "installation-incarnation-stale"sv;
    }));

    Vector<WireDocumentScriptDescriptor> current_descriptors;
    current_descriptors.append(descriptor_with_incarnation("script-a"sv, "incarnation-new"sv));
    auto current_admission = cache.admit(document_id(2), navigable_id(), navigation_id("nav-new"sv), move(current_descriptors), {}, {}, 256, 0);
    EXPECT_EQ(current_admission.result, PendingDocumentScriptSnapshotAdmission::Result::Stored);
    auto current = cache.take(document_id(2));
    EXPECT(current.has_value());
    EXPECT_EQ(current->descriptors.size(), 1u);
    EXPECT_EQ(current->descriptors[0].installation_id, "script-a"sv);
}

TEST_CASE(incarnation_barrier_after_admission_removes_only_matching_pending_script_and_sidecar)
{
    PendingDocumentScriptSnapshotCache cache;
    Vector<WireDocumentScriptDescriptor> pending_descriptors;
    pending_descriptors.append(descriptor_with_incarnation("script-a"sv, "incarnation-old"sv, 3, true));
    pending_descriptors.append(descriptor_with_incarnation("script-b"sv, "incarnation-b"sv, 1, true));
    Vector<WireDocumentScriptStoredValue> values;
    values.append({ .key = "k"_string, .serialized_value = "v"_string });
    Vector<WireDocumentScriptValueSet> value_sets;
    value_sets.append({ .installation_id = "script-a"_string, .revision = 3, .values = move(values) });
    Vector<WireDocumentScriptStoredValue> sibling_values;
    sibling_values.append({ .key = "sibling-key"_string, .serialized_value = "sibling-value"_string });
    value_sets.append({ .installation_id = "script-b"_string, .revision = 1, .values = move(sibling_values) });
    auto admitted = cache.admit(document_id(3), navigable_id(), navigation_id("nav-pending"sv), move(pending_descriptors), move(value_sets), {}, 1024, 64);
    EXPECT_EQ(admitted.result, PendingDocumentScriptSnapshotAdmission::Result::Stored);
    auto retained_before = cache.retained_bytes();

    EXPECT(cache.set_installation_incarnation("script-a"sv, "incarnation-new"_string));
    EXPECT(cache.retained_bytes() < retained_before);
    auto pending = cache.take(document_id(3));
    EXPECT(pending.has_value());
    EXPECT_EQ(pending->descriptors.size(), 1u);
    EXPECT_EQ(pending->descriptors[0].installation_id, "script-b"sv);
    EXPECT_EQ(pending->value_sets.size(), 1u);
    EXPECT_EQ(pending->value_sets[0].installation_id, "script-b"sv);
    EXPECT(pending->issues.contains([](auto const& issue) {
        return issue.installation_id == "script-a"sv && issue.revision == 3 && issue.code == "installation-incarnation-stale"sv;
    }));

    Vector<WireDocumentScriptDescriptor> newer_descriptors;
    newer_descriptors.append(descriptor_with_incarnation("script-a"sv, "incarnation-new"sv, 4));
    auto newer = cache.admit(document_id(4), navigable_id(), navigation_id("nav-after"sv), move(newer_descriptors), {}, {}, 256, 0);
    EXPECT_EQ(newer.result, PendingDocumentScriptSnapshotAdmission::Result::Stored);
    auto newer_snapshot = cache.take(document_id(4));
    EXPECT(newer_snapshot.has_value());
    EXPECT_EQ(newer_snapshot->descriptors.size(), 1u);
}

TEST_CASE(incarnation_barriers_are_isolated_to_each_page_cache)
{
    PendingDocumentScriptSnapshotCache first_page;
    PendingDocumentScriptSnapshotCache second_page;
    EXPECT(first_page.set_installation_incarnation("script-a"sv, "incarnation-new"_string));

    Vector<WireDocumentScriptDescriptor> descriptors_on_first;
    descriptors_on_first.append(descriptor_with_incarnation("script-a"sv, "incarnation-old"sv));
    EXPECT_EQ(first_page.admit(document_id(5), navigable_id(), navigation_id("first"sv), move(descriptors_on_first), {}, {}, 256, 0).result, PendingDocumentScriptSnapshotAdmission::Result::Stored);
    auto first = first_page.take(document_id(5));
    EXPECT(first.has_value());
    EXPECT(first->descriptors.is_empty());

    Vector<WireDocumentScriptDescriptor> descriptors_on_second;
    descriptors_on_second.append(descriptor_with_incarnation("script-a"sv, "incarnation-old"sv));
    EXPECT_EQ(second_page.admit(document_id(6), navigable_id(4), navigation_id("second"sv), move(descriptors_on_second), {}, {}, 256, 0).result, PendingDocumentScriptSnapshotAdmission::Result::Stored);
    auto second = second_page.take(document_id(6));
    EXPECT(second.has_value());
    EXPECT_EQ(second->descriptors.size(), 1u);
}

TEST_CASE(incarnation_tombstone_blocks_removed_install_until_same_id_reinstall_has_new_identity)
{
    PendingDocumentScriptSnapshotCache cache;
    EXPECT(cache.set_installation_incarnation("reused-id"sv, "incarnation-before-remove"_string));
    Vector<WireDocumentScriptDescriptor> old_descriptor;
    old_descriptor.append(descriptor_with_incarnation("reused-id"sv, "incarnation-before-remove"sv));
    EXPECT_EQ(cache.admit(document_id(10), navigable_id(), navigation_id("before-remove"sv), move(old_descriptor), {}, {}, 256, 0).result, PendingDocumentScriptSnapshotAdmission::Result::Stored);

    EXPECT(cache.set_installation_incarnation("reused-id"sv, {}));
    auto removed_pending = cache.take(document_id(10));
    EXPECT(removed_pending.has_value());
    EXPECT(removed_pending->descriptors.is_empty());

    Vector<WireDocumentScriptDescriptor> delayed_old;
    delayed_old.append(descriptor_with_incarnation("reused-id"sv, "incarnation-before-remove"sv));
    EXPECT_EQ(cache.admit(document_id(11), navigable_id(), navigation_id("late-old"sv), move(delayed_old), {}, {}, 256, 0).result, PendingDocumentScriptSnapshotAdmission::Result::Stored);
    auto late_old_pending = cache.take(document_id(11));
    EXPECT(late_old_pending.has_value());
    EXPECT(late_old_pending->descriptors.is_empty());

    EXPECT(cache.set_installation_incarnation("reused-id"sv, "incarnation-after-reinstall"_string));
    Vector<WireDocumentScriptDescriptor> new_descriptor;
    new_descriptor.append(descriptor_with_incarnation("reused-id"sv, "incarnation-after-reinstall"sv, 1));
    EXPECT_EQ(cache.admit(document_id(12), navigable_id(), navigation_id("new-install"sv), move(new_descriptor), {}, {}, 256, 0).result, PendingDocumentScriptSnapshotAdmission::Result::Stored);
    auto new_pending = cache.take(document_id(12));
    EXPECT(new_pending.has_value());
    EXPECT_EQ(new_pending->descriptors.size(), 1u);
}

TEST_CASE(incarnation_gate_saturation_prunes_all_untracked_pending_installations_once)
{
    PendingDocumentScriptSnapshotCache cache;
    String known_id;
    for (size_t i = 0; i < PendingDocumentScriptSnapshotCache::maximum_installation_incarnation_entries; ++i) {
        known_id = MUST(String::formatted("tracked-{}", i));
        EXPECT(cache.set_installation_incarnation(known_id, MUST(String::formatted("inc-{}", i))));
    }

    Vector<WireDocumentScriptDescriptor> first_descriptors;
    first_descriptors.append(descriptor_with_incarnation("untracked-a"sv, "old-a"sv, 1, true));
    Vector<WireDocumentScriptStoredValue> first_values;
    first_values.append({ .key = "a-key"_string, .serialized_value = "a-value"_string });
    Vector<WireDocumentScriptValueSet> first_sets;
    first_sets.append({ .installation_id = "untracked-a"_string, .revision = 1, .values = move(first_values) });
    auto first = cache.admit(document_id(7), navigable_id(), navigation_id("before-a"sv), move(first_descriptors), move(first_sets), {}, 512, 64);
    EXPECT_EQ(first.result, PendingDocumentScriptSnapshotAdmission::Result::Stored);

    Vector<WireDocumentScriptDescriptor> second_descriptors;
    second_descriptors.append(descriptor_with_incarnation("untracked-b"sv, "old-b"sv, 1, true));
    second_descriptors.append(descriptor_with_incarnation(known_id, "inc-9999"sv, 1, true));
    Vector<WireDocumentScriptStoredValue> second_unknown_values;
    second_unknown_values.append({ .key = "b-key"_string, .serialized_value = "b-value"_string });
    Vector<WireDocumentScriptStoredValue> tracked_values;
    tracked_values.append({ .key = "tracked-key"_string, .serialized_value = "tracked-value"_string });
    Vector<WireDocumentScriptValueSet> second_sets;
    second_sets.append({ .installation_id = "untracked-b"_string, .revision = 1, .values = move(second_unknown_values) });
    second_sets.append({ .installation_id = known_id, .revision = 1, .values = move(tracked_values) });
    auto second = cache.admit(document_id(8), navigable_id(), navigation_id("before-b"sv), move(second_descriptors), move(second_sets), {}, 1024, 128);
    EXPECT_EQ(second.result, PendingDocumentScriptSnapshotAdmission::Result::Stored);
    auto retained_before = cache.retained_bytes();

    EXPECT(!cache.set_installation_incarnation("overflow-install"sv, "overflow-incarnation"_string));
    EXPECT(cache.retained_bytes() < retained_before);

    auto first_pending = cache.take(document_id(7));
    EXPECT(first_pending.has_value());
    EXPECT(first_pending->descriptors.is_empty());
    EXPECT(first_pending->value_sets.is_empty());
    EXPECT(first_pending->issues.contains([](auto const& issue) {
        return issue.installation_id == "untracked-a"sv && issue.code == "installation-incarnation-gate-full"sv;
    }));

    auto second_pending = cache.take(document_id(8));
    EXPECT(second_pending.has_value());
    EXPECT_EQ(second_pending->descriptors.size(), 1u);
    EXPECT_EQ(second_pending->descriptors[0].installation_id, known_id);
    EXPECT_EQ(second_pending->value_sets.size(), 1u);
    EXPECT_EQ(second_pending->value_sets[0].installation_id, known_id);
    EXPECT_EQ(second_pending->value_sets[0].values.size(), 1u);
    EXPECT_EQ(second_pending->value_sets[0].values[0].key, "tracked-key"sv);
    EXPECT_EQ(second_pending->value_sets[0].values[0].serialized_value, "tracked-value"sv);
    EXPECT(second_pending->issues.contains([](auto const& issue) {
        return issue.installation_id == "untracked-b"sv && issue.code == "installation-incarnation-gate-full"sv;
    }));

    Vector<WireDocumentScriptDescriptor> late_unknown;
    late_unknown.append(descriptor_with_incarnation("untracked-c"sv, "old-c"sv));
    auto rejected = cache.admit(document_id(9), navigable_id(), navigation_id("after-saturation"sv), move(late_unknown), {}, {}, 512, 0);
    EXPECT_EQ(rejected.result, PendingDocumentScriptSnapshotAdmission::Result::Stored);
    auto late_pending = cache.take(document_id(9));
    EXPECT(late_pending.has_value());
    EXPECT(late_pending->descriptors.is_empty());
    EXPECT(late_pending->issues.contains([](auto const& issue) {
        return issue.installation_id == "untracked-c"sv && issue.code == "installation-incarnation-gate-full"sv;
    }));
    EXPECT(!cache.set_installation_incarnation("another-overflow-install"sv, "another-incarnation"_string));
    EXPECT(cache.retained_bytes() <= cache.maximum_retained_bytes());
    EXPECT_EQ(cache.retained_bytes(), 0u);
}
