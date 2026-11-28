/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NumericLimits.h>
#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/ContentBlockingLog.h>

using namespace WebView;

static Core::AnonymousBuffer test_policy_buffer(StringView policy)
{
    auto buffer = MUST(Core::AnonymousBuffer::create_with_size(policy.bytes().size()));
    policy.bytes().copy_to(Bytes { buffer.data<u8>(), buffer.size() });
    return buffer;
}

static ContentBlockingLogInput log_entry(StringView destination = "https://example.test/path?secret=1#fragment"sv)
{
    return {
        .action = ContentBlockingLogAction::Block,
        .request_type = ContentBlockingLogRequestType::Image,
        .tab_id = 7,
        .generation = 19,
        .destination_url = destination,
        .source_url = "https://source.test/page?private=1"sv,
        .matched_rule = "||example.test^$image"sv,
        .matched_list = "EasyList"sv,
    };
}

TEST_CASE(logging_is_opt_in_and_counter_totals_are_independent)
{
    ContentBlockingLog log;
    EXPECT(!log.enabled());
    EXPECT(!MUST(log.append(log_entry())).has_value());
    EXPECT_EQ(log.entry_count(), 0u);
    EXPECT_EQ(log.retained_text_bytes(), 0u);

    MUST(log.record_action(ContentBlockingLogAction::Block, ContentBlockingLogRequestType::Image));
    EXPECT_EQ(log.totals().total, 1u);
    EXPECT_EQ(log.totals().blocked, 1u);
    EXPECT_EQ(log.totals().images, 1u);
    EXPECT_EQ(log.entry_count(), 0u);
    log.record_dropped(12);
    EXPECT_EQ(log.totals().dropped, 12u);
    log.record_dropped(NumericLimits<u64>::max());
    EXPECT_EQ(log.totals().dropped, NumericLimits<u64>::max());

    log.set_enabled(true);
    auto sequence = MUST(log.append(log_entry()));
    EXPECT_EQ(sequence.value(), 1u);
    EXPECT_EQ(log.entry_count(), 1u);
}

TEST_CASE(url_sanitization_removes_credentials_queries_and_fragments)
{
    ContentBlockingLog log;
    log.set_enabled(true);
    auto input = log_entry("https://alice:secret@bücher.example:8443/a/über?token=private#section"sv);
    input.source_url = "http://bob:pw@source.example:8080/from?q=hidden#part"sv;
    auto sequence = MUST(log.append(input));
    auto page = MUST(log.page_after({}, 10));
    EXPECT_EQ(sequence.value(), 1u);
    ASSERT(page.entries.size() == 1u);
    EXPECT_EQ(page.entries[0].destination_url, "https://xn--bcher-kva.example:8443/a/%C3%BCber"sv);
    EXPECT_EQ(page.entries[0].source_url.value(), "http://source.example:8080/from"sv);
    EXPECT(!page.entries[0].destination_url.contains("alice"sv));
    EXPECT(!page.entries[0].destination_url.contains("token"sv));
    EXPECT(!page.entries[0].destination_url.contains("section"sv));
}

TEST_CASE(non_network_and_oversized_input_are_rejected_before_retention)
{
    ContentBlockingLog log;
    log.set_enabled(true);
    EXPECT(log.append(log_entry("data:text/plain,secret"sv)).is_error());
    EXPECT(log.append(log_entry("not a URL"sv)).is_error());

    StringBuilder oversized;
    oversized.append("https://example.test/"sv);
    oversized.append_repeated('x', ContentBlockingLog::maximum_url_bytes);
    auto oversized_url = MUST(oversized.to_string());
    EXPECT(log.append(log_entry(oversized_url)).is_error());

    StringBuilder oversized_attribution;
    oversized_attribution.append_repeated('r', ContentBlockingLog::maximum_attribution_bytes + 1);
    auto attribution = MUST(oversized_attribution.to_string());
    auto invalid_attribution = log_entry();
    invalid_attribution.matched_rule = attribution;
    EXPECT(log.append(invalid_attribution).is_error());
    EXPECT_EQ(log.entry_count(), 0u);
}

TEST_CASE(serialized_unicode_url_expansion_is_bounded)
{
    ContentBlockingLog log;
    log.set_enabled(true);

    StringBuilder url_builder;
    url_builder.append("https://example.test/"sv);
    for (size_t i = 0; i < 1300; ++i)
        url_builder.append("é"sv);
    auto raw_url = MUST(url_builder.to_string());
    ASSERT(raw_url.bytes().size() < ContentBlockingLog::maximum_url_bytes);

    EXPECT(log.append(log_entry(raw_url)).is_error());
    EXPECT_EQ(log.entry_count(), 0u);
    EXPECT_EQ(log.retained_text_bytes(), 0u);
    EXPECT_EQ(log.storage_text_bytes(), 0u);
}

TEST_CASE(nonpositive_tab_ids_are_rejected_without_retention)
{
    ContentBlockingLog log;
    log.set_enabled(true);
    auto input = log_entry();
    input.tab_id = 0;
    EXPECT(log.append(input).is_error());
    input.tab_id = -4;
    EXPECT(log.append(input).is_error());
    EXPECT_EQ(log.entry_count(), 0u);
    EXPECT_EQ(log.retained_text_bytes(), 0u);

    input.tab_id = 7;
    EXPECT(MUST(log.append(input)).has_value());
}

TEST_CASE(sequence_cursor_reports_eviction_and_clear_never_reuses_ids)
{
    ContentBlockingLog log;
    log.set_enabled(true);
    for (size_t i = 0; i < ContentBlockingLog::maximum_entries + 3; ++i)
        MUST(log.append(log_entry()));

    EXPECT_EQ(log.entry_count(), ContentBlockingLog::maximum_entries);
    EXPECT_EQ(log.storage_text_bytes(), log.retained_text_bytes());
    auto first_page = MUST(log.page_after(0, ContentBlockingLog::maximum_page_size));
    EXPECT(first_page.has_gap);
    EXPECT_EQ(first_page.entries.size(), ContentBlockingLog::maximum_page_size);
    EXPECT_EQ(first_page.entries.first().sequence, 4u);
    EXPECT(first_page.has_more);
    EXPECT(log.page_after({}, ContentBlockingLog::maximum_page_size + 1).is_error());

    auto last_page_sequence = first_page.entries.last().sequence;
    auto last_appended_sequence = ContentBlockingLog::maximum_entries + 3;
    log.record_dropped(9);
    log.clear();
    EXPECT_EQ(log.entry_count(), 0u);
    EXPECT_EQ(log.retained_text_bytes(), 0u);
    EXPECT_EQ(log.totals().dropped, 0u);
    auto after_clear = MUST(log.page_after(last_page_sequence, 10));
    EXPECT(after_clear.has_gap);
    EXPECT(!MUST(log.page_after(last_appended_sequence, 10)).has_gap);

    auto next = MUST(log.append(log_entry()));
    EXPECT_EQ(next.value(), ContentBlockingLog::maximum_entries + 4);
    auto incremental = MUST(log.page_after(last_appended_sequence, 10));
    EXPECT(!incremental.has_gap);
    ASSERT(incremental.entries.size() == 1u);
    EXPECT_EQ(incremental.entries[0].sequence, next.value());
}

TEST_CASE(aggregate_text_budget_evicts_oldest_rows)
{
    ContentBlockingLog log;
    log.set_enabled(true);
    StringBuilder attribution_builder;
    attribution_builder.append_repeated('f', ContentBlockingLog::maximum_attribution_bytes);
    auto attribution = MUST(attribution_builder.to_string());

    for (size_t i = 0; i < ContentBlockingLog::maximum_entries; ++i) {
        auto input = log_entry();
        input.matched_rule = attribution;
        MUST(log.append(input));
    }

    EXPECT(log.entry_count() < ContentBlockingLog::maximum_entries);
    EXPECT(log.retained_text_bytes() <= ContentBlockingLog::maximum_retained_text_bytes);
    EXPECT_EQ(log.storage_text_bytes(), log.retained_text_bytes());
    auto retained = MUST(log.page_after({}, 1));
    EXPECT(retained.entries.first().sequence > 1u);
}

TEST_CASE(disable_clears_rows_and_independent_sessions_do_not_share_history)
{
    ContentBlockingLog first_session;
    ContentBlockingLog second_session;
    first_session.set_enabled(true);
    second_session.set_enabled(true);
    MUST(first_session.append(log_entry()));
    MUST(second_session.append(log_entry()));
    EXPECT_EQ(first_session.entry_count(), 1u);
    EXPECT_EQ(second_session.entry_count(), 1u);

    MUST(first_session.record_action(ContentBlockingLogAction::Redirect, ContentBlockingLogRequestType::Script));
    first_session.set_enabled(false);
    EXPECT_EQ(first_session.entry_count(), 0u);
    EXPECT_EQ(first_session.retained_text_bytes(), 0u);
    EXPECT(!MUST(first_session.append(log_entry())).has_value());
    EXPECT_EQ(first_session.totals().total, 1u);
    EXPECT_EQ(first_session.totals().redirected, 1u);
    EXPECT_EQ(second_session.entry_count(), 1u);
}

TEST_CASE(action_handles_bind_session_epoch_and_retained_sequence)
{
    auto regular_session = BrowsingSession::create(IsPrivate::No);
    auto private_session = BrowsingSession::create(IsPrivate::Yes);
    MUST(regular_session->set_content_blocking_log_enabled(true));
    MUST(private_session->set_content_blocking_log_enabled(true));

    auto regular_sequence = MUST(regular_session->content_blocking_log().append(log_entry()));
    auto private_sequence = MUST(private_session->content_blocking_log().append(log_entry("https://private.example/path"sv)));
    ASSERT(regular_sequence.has_value() && private_sequence.has_value());
    EXPECT_EQ(regular_sequence.value(), private_sequence.value());

    auto regular_handle = MUST(regular_session->content_blocking_log_action_handle(regular_sequence.value()));
    EXPECT(regular_session->content_blocking_log_entry_for_action_handle(regular_handle).has_value());
    EXPECT(!private_session->content_blocking_log_entry_for_action_handle(regular_handle).has_value());
    EXPECT(!regular_session->content_blocking_log_entry_for_action_handle("01:1:1:nonce"sv).has_value());
    EXPECT(!regular_session->content_blocking_log_entry_for_action_handle("1:1:18446744073709551616:nonce"sv).has_value());
    EXPECT(!regular_session->content_blocking_log_entry_for_action_handle("1:1:1:nonce:extra"sv).has_value());
    EXPECT(!regular_session->content_blocking_log_entry_for_action_handle("1:2:1:forged"sv).has_value());

    auto old_epoch = regular_handle;
    MUST(regular_session->clear_content_blocking_log());
    EXPECT(!regular_session->content_blocking_log_entry_for_action_handle(old_epoch).has_value());

    auto next_sequence = MUST(regular_session->content_blocking_log().append(log_entry()));
    ASSERT(next_sequence.has_value());
    EXPECT(next_sequence.value() > regular_sequence.value());
    auto next_handle = MUST(regular_session->content_blocking_log_action_handle(next_sequence.value()));
    EXPECT(next_handle != old_epoch);
    EXPECT(regular_session->content_blocking_log_entry_for_action_handle(next_handle).has_value());

    for (size_t i = 0; i < ContentBlockingLog::maximum_entries; ++i)
        MUST(regular_session->content_blocking_log().append(log_entry()));
    EXPECT(!regular_session->content_blocking_log_entry_for_action_handle(next_handle).has_value());
}

TEST_CASE(browsing_sessions_own_independent_log_epochs_and_private_history)
{
    auto regular_session = BrowsingSession::create(IsPrivate::No);
    auto private_session = BrowsingSession::create(IsPrivate::Yes);
    EXPECT_EQ(regular_session->content_blocking_log_capture_epoch(), 1u);
    EXPECT_EQ(private_session->content_blocking_log_capture_epoch(), 1u);
    EXPECT_EQ(regular_session->content_blocking_statistics_epoch(), 1u);
    EXPECT_EQ(private_session->content_blocking_statistics_epoch(), 1u);
    EXPECT_EQ(regular_session->reported_blocked_decision_count(), 0u);
    EXPECT_EQ(private_session->reported_blocked_decision_count(), 0u);

    MUST(regular_session->set_content_blocking_log_enabled(true));
    MUST(private_session->set_content_blocking_log_enabled(true));
    EXPECT_EQ(regular_session->content_blocking_log_capture_epoch(), 2u);
    EXPECT_EQ(private_session->content_blocking_log_capture_epoch(), 2u);
    EXPECT_EQ(regular_session->content_blocking_statistics_epoch(), 1u);
    regular_session->add_reported_blocked_decision_count((1ull << 53) + 17);
    private_session->add_reported_blocked_decision_count(3);
    EXPECT_EQ(regular_session->reported_blocked_decision_count(), (1ull << 53) + 17);
    EXPECT_EQ(private_session->reported_blocked_decision_count(), 3u);
    MUST(regular_session->content_blocking_log().append(log_entry()));
    MUST(private_session->content_blocking_log().append(log_entry()));

    MUST(regular_session->clear_content_blocking_log());
    EXPECT_EQ(regular_session->content_blocking_log_capture_epoch(), 3u);
    EXPECT_EQ(regular_session->content_blocking_statistics_epoch(), 2u);
    EXPECT_EQ(regular_session->reported_blocked_decision_count(), 0u);
    EXPECT_EQ(regular_session->content_blocking_log().entry_count(), 0u);
    EXPECT_EQ(private_session->content_blocking_statistics_epoch(), 1u);
    EXPECT_EQ(private_session->reported_blocked_decision_count(), 3u);
    EXPECT_EQ(private_session->content_blocking_log().entry_count(), 1u);

    MUST(regular_session->set_content_blocking_log_enabled(false));
    EXPECT_EQ(regular_session->content_blocking_log_capture_epoch(), 4u);
    EXPECT_EQ(regular_session->content_blocking_statistics_epoch(), 2u);
    EXPECT(!regular_session->content_blocking_log().enabled());
    EXPECT(private_session->content_blocking_log().enabled());
}

TEST_CASE(reported_blocking_decision_count_saturates_without_wrapping)
{
    auto session = BrowsingSession::create(IsPrivate::No);
    session->add_reported_blocked_decision_count(NumericLimits<u64>::max() - 2);
    session->add_reported_blocked_decision_count(2);
    EXPECT_EQ(session->reported_blocked_decision_count(), NumericLimits<u64>::max());
    session->add_reported_blocked_decision_count(1);
    EXPECT_EQ(session->reported_blocked_decision_count(), NumericLimits<u64>::max());
}

TEST_CASE(temporary_dynamic_rules_are_session_local_and_revert_to_latest_permanent_cell)
{
    auto regular_session = BrowsingSession::create(IsPrivate::No);
    auto private_session = BrowsingSession::create(IsPrivate::Yes);
    auto permanent_rules = "source.test ads.test * block\n"sv;

    auto temporary_allow = MUST(regular_session->prepare_temporary_dynamic_blocking_rule("source.test"sv, "ads.test"sv, "*"sv, Web::DynamicBlockingAction::Allow, permanent_rules));
    ASSERT(temporary_allow.did_change);
    auto temporary_handle = temporary_allow.action_handle;
    EXPECT(temporary_allow.effective_rules.contains("source.test ads.test * allow"sv));
    EXPECT(regular_session->temporary_dynamic_blocking_rules().is_empty());
    MUST(regular_session->commit_temporary_dynamic_blocking_rule_change(move(temporary_allow), test_policy_buffer("source.test ads.test * allow\n"sv), 1));

    Web::DynamicContentBlockingRules regular_effective;
    auto regular_import = MUST(regular_effective.replace_rules(MUST(regular_session->effective_dynamic_blocking_rules(permanent_rules))));
    EXPECT(regular_import.diagnostics.is_empty());
    EXPECT_EQ(regular_effective.evaluate("https://source.test/"sv, "https://ads.test/pixel"sv, "image"sv).action, Web::DynamicBlockingAction::Allow);
    EXPECT(regular_session->content_blocking_log().entry_count() == 0);
    EXPECT(regular_session->is_private() == IsPrivate::No);

    auto private_block = MUST(private_session->prepare_temporary_dynamic_blocking_rule("source.test"sv, "ads.test"sv, "*"sv, Web::DynamicBlockingAction::Block, permanent_rules));
    auto private_handle = private_block.action_handle;
    MUST(private_session->commit_temporary_dynamic_blocking_rule_change(move(private_block), test_policy_buffer("source.test ads.test * block\n"sv), 2));
    Web::DynamicContentBlockingRules private_effective;
    MUST(private_effective.replace_rules(MUST(private_session->effective_dynamic_blocking_rules(permanent_rules))));
    EXPECT_EQ(private_effective.evaluate("https://source.test/"sv, "https://ads.test/pixel"sv, "image"sv).action, Web::DynamicBlockingAction::Block);
    EXPECT(private_session->prepare_revert_temporary_dynamic_blocking_rule(temporary_handle, permanent_rules).is_error());
    EXPECT(regular_session->prepare_revert_temporary_dynamic_blocking_rule(private_handle, permanent_rules).is_error());

    auto replacement = MUST(regular_session->prepare_temporary_dynamic_blocking_rule("source.test"sv, "ads.test"sv, "*"sv, Web::DynamicBlockingAction::Noop, permanent_rules));
    ASSERT(replacement.did_change && replacement.replaced_temporary_cell);
    EXPECT(replacement.action_handle != temporary_handle);
    // Preparing a replacement is read-only. The current overlay and its handle remain valid until
    // the replacement's effective policy has been committed atomically.
    auto old_handle_revert = MUST(regular_session->prepare_revert_temporary_dynamic_blocking_rule(temporary_handle, permanent_rules));
    EXPECT(old_handle_revert.did_change);
    EXPECT_EQ(regular_session->temporary_dynamic_blocking_rules().first().handle, temporary_handle);
    EXPECT(replacement.overrides_permanent_cell);
    MUST(regular_session->commit_temporary_dynamic_blocking_rule_change(move(replacement), test_policy_buffer("source.test ads.test * noop\n"sv), 3));
    EXPECT(regular_session->prepare_revert_temporary_dynamic_blocking_rule(temporary_handle, permanent_rules).is_error());

    // Revert uses the current base, not the base present when the temporary cell was created.
    auto updated_permanent = "source.test ads.test * allow\n"sv;
    auto revert = MUST(regular_session->prepare_revert_temporary_dynamic_blocking_rule(regular_session->temporary_dynamic_blocking_rules().first().handle, updated_permanent));
    ASSERT(revert.did_change);
    EXPECT(revert.rules.is_empty());
    Web::DynamicContentBlockingRules after_revert;
    MUST(after_revert.replace_rules(revert.effective_rules));
    EXPECT_EQ(after_revert.evaluate("https://source.test/"sv, "https://ads.test/pixel"sv, "image"sv).action, Web::DynamicBlockingAction::Allow);
    MUST(regular_session->commit_temporary_dynamic_blocking_rule_change(move(revert), test_policy_buffer(""sv), 4));
    EXPECT(regular_session->temporary_dynamic_blocking_rules().is_empty());
    EXPECT_EQ(MUST(regular_session->effective_dynamic_blocking_rules(updated_permanent)), "source.test ads.test * allow\n"_string);
}

TEST_CASE(temporary_dynamic_rule_changes_reject_stale_preparations_and_effective_rule_limit_overflow)
{
    auto session = BrowsingSession::create(IsPrivate::No);
    auto base = "source.test ads.test * block\n"sv;
    auto first = MUST(session->prepare_temporary_dynamic_blocking_rule("source.test"sv, "one.test"sv, "*"sv, Web::DynamicBlockingAction::Block, base));
    auto stale = MUST(session->prepare_temporary_dynamic_blocking_rule("source.test"sv, "two.test"sv, "*"sv, Web::DynamicBlockingAction::Block, base));
    MUST(session->commit_temporary_dynamic_blocking_rule_change(move(first), test_policy_buffer("source.test ads.test * block\nsource.test one.test * block\n"sv), 1));
    EXPECT(session->commit_temporary_dynamic_blocking_rule_change(move(stale), test_policy_buffer("source.test ads.test * block\nsource.test two.test * block\n"sv), 2).is_error());
    EXPECT_EQ(session->temporary_dynamic_blocking_rules().size(), 1u);

    StringBuilder full_rules;
    for (size_t index = 0; index < Web::DynamicContentBlockingRules::maximum_rules; ++index)
        full_rules.appendff("source.test destination-{}.test * block\n", index);
    auto full_base = MUST(full_rules.to_string());
    auto overflow = session->prepare_temporary_dynamic_blocking_rule("source.test"sv, "extra.test"sv, "*"sv, Web::DynamicBlockingAction::Allow, full_base);
    EXPECT(overflow.is_error());
    EXPECT_EQ(session->temporary_dynamic_blocking_rules().size(), 1u);
}

TEST_CASE(temporary_dynamic_rule_cells_are_replaced_after_host_canonicalization)
{
    auto session = BrowsingSession::create(IsPrivate::No);
    auto base = ""sv;
    auto first = MUST(session->prepare_temporary_dynamic_blocking_rule("SOURCE.TEST"sv, "ADS.TEST"sv, "*"sv, Web::DynamicBlockingAction::Block, base));
    auto first_handle = first.action_handle;
    MUST(session->commit_temporary_dynamic_blocking_rule_change(move(first), test_policy_buffer("source.test ads.test * block\n"sv), 1));

    auto replacement = MUST(session->prepare_temporary_dynamic_blocking_rule("source.test"sv, "ads.test"sv, "*"sv, Web::DynamicBlockingAction::Allow, base));
    ASSERT(replacement.did_change);
    EXPECT(replacement.replaced_temporary_cell);
    EXPECT(replacement.action_handle != first_handle);
    EXPECT_EQ(replacement.rules.size(), 1u);
    EXPECT_EQ(replacement.rules.first().rule.source_host, "source.test"sv);
    EXPECT_EQ(replacement.rules.first().rule.destination_host, "ads.test"sv);
    MUST(session->commit_temporary_dynamic_blocking_rule_change(move(replacement), test_policy_buffer("source.test ads.test * allow\n"sv), 2));
    EXPECT_EQ(session->temporary_dynamic_blocking_rules().size(), 1u);
}

TEST_CASE(temporary_dynamic_rule_preparations_are_bound_to_the_current_effective_policy_revision)
{
    auto session = BrowsingSession::create(IsPrivate::No);
    auto base = "source.test ads.test * block\n"sv;

    auto stale_change = MUST(session->prepare_temporary_dynamic_blocking_rule("source.test"sv, "one.test"sv, "*"sv, Web::DynamicBlockingAction::Allow, base));
    session->set_content_blocking_policy_revision(1); // A permanent-policy rebase can advance this without changing the overlay revision.
    EXPECT(session->commit_temporary_dynamic_blocking_rule_change(move(stale_change), test_policy_buffer("source.test ads.test * block\nsource.test one.test * allow\n"sv), 2).is_error());
    EXPECT(session->temporary_dynamic_blocking_rules().is_empty());

    auto current = MUST(session->prepare_temporary_dynamic_blocking_rule("source.test"sv, "one.test"sv, "*"sv, Web::DynamicBlockingAction::Allow, base));
    MUST(session->commit_temporary_dynamic_blocking_rule_change(move(current), test_policy_buffer("source.test ads.test * block\nsource.test one.test * allow\n"sv), 2));
    auto stale_noop = MUST(session->prepare_temporary_dynamic_blocking_rule("source.test"sv, "one.test"sv, "*"sv, Web::DynamicBlockingAction::Allow, base));
    EXPECT(!stale_noop.did_change);
    session->set_content_blocking_policy_revision(3);
    EXPECT(session->commit_temporary_dynamic_blocking_rule_change(move(stale_noop), {}, 3).is_error());
    EXPECT_EQ(session->temporary_dynamic_blocking_rules().size(), 1u);
}

TEST_CASE(transport_budget_bounds_batches_and_flushes_drop_only_events)
{
    using Limits = WebCommon::ContentBlockingLogTransportLimits;
    WebCommon::ContentBlockingLogBatchBudget budget;
    EXPECT(!budget.needs_flush());

    auto regular_event_size = WebCommon::content_blocking_log_event_byte_budget(64, 32, 20);
    for (size_t i = 0; i < Limits::maximum_events_per_batch; ++i)
        EXPECT(budget.try_queue(regular_event_size));
    EXPECT_EQ(budget.event_count(), Limits::maximum_events_per_batch);
    EXPECT(budget.bytes() <= Limits::maximum_bytes_per_batch);
    EXPECT(!budget.try_queue(regular_event_size));

    budget.clear_pending();
    EXPECT(!budget.needs_flush());
    EXPECT(budget.try_queue(Limits::maximum_bytes_per_batch));
    EXPECT_EQ(budget.bytes(), Limits::maximum_bytes_per_batch);
    EXPECT(!budget.try_queue(1));
    budget.clear_pending();

    budget.record_drop();
    EXPECT(budget.needs_flush());
    EXPECT_EQ(budget.event_count(), 0u);
    EXPECT_EQ(budget.dropped_count(), 1u);
    budget.clear_pending();
    EXPECT(!budget.needs_flush());

    auto escaped_filter_bytes = WebCommon::content_blocking_log_event_byte_budget(64, 0, Limits::maximum_attribution_bytes);
    EXPECT(escaped_filter_bytes > 6 * Limits::maximum_attribution_bytes);
    EXPECT(!budget.try_queue(Limits::maximum_bytes_per_batch + 1));
}

TEST_CASE(transport_receiver_rejects_zero_and_replayed_batches_by_epoch)
{
    WebCommon::ContentBlockingLogBatchSequence sequence;
    sequence.set_epoch(4);
    EXPECT(!sequence.accept(4, 0));
    EXPECT(sequence.accept(4, 1));
    EXPECT(sequence.accept(4, 2));
    EXPECT(!sequence.accept(4, 2));
    EXPECT(!sequence.accept(4, 1));
    EXPECT(!sequence.accept(3, 3));

    sequence.set_epoch(5);
    EXPECT_EQ(sequence.last_batch_id(), 0u);
    EXPECT(!sequence.accept(4, 3));
    EXPECT(sequence.accept(5, 1));
    EXPECT(!sequence.accept(5, 1));
}

TEST_CASE(transport_sender_acknowledgement_allows_only_one_in_flight_batch)
{
    WebCommon::ContentBlockingLogBatchAcknowledgement acknowledgement;
    EXPECT_EQ(acknowledgement.in_flight_batch_id(), 0u);
    EXPECT(!acknowledgement.begin(0));
    EXPECT(acknowledgement.begin(17));
    EXPECT(!acknowledgement.begin(18));
    EXPECT(!acknowledgement.acknowledge(18));
    EXPECT_EQ(acknowledgement.in_flight_batch_id(), 17u);
    EXPECT(acknowledgement.acknowledge(17));
    EXPECT_EQ(acknowledgement.in_flight_batch_id(), 0u);
    EXPECT(!acknowledgement.acknowledge(17));
    EXPECT(acknowledgement.begin(18));
    acknowledgement.reset();
    EXPECT_EQ(acknowledgement.in_flight_batch_id(), 0u);
}

TEST_CASE(reported_blocking_count_sequence_is_monotonic_exact_and_epoch_scoped)
{
    WebCommon::ReportedContentBlockingCountSequence sequence;
    auto large_count = (1ull << 53) + 37;

    EXPECT(!sequence.accept_delta(4, 3, 100).has_value());
    EXPECT_EQ(sequence.epoch(), 0u);
    EXPECT(!sequence.accept_delta(4, 4, 0).has_value());
    EXPECT_EQ(sequence.epoch(), 4u);
    EXPECT_EQ(sequence.last_count(), 0u);
    auto initial = sequence.accept_delta(4, 4, large_count);
    ASSERT(initial.has_value());
    EXPECT_EQ(*initial, large_count);
    EXPECT(!sequence.accept_delta(4, 4, large_count).has_value());
    EXPECT(!sequence.accept_delta(4, 4, large_count - 1).has_value());
    EXPECT(!sequence.accept_delta(5, 4, large_count + 1).has_value());
    EXPECT_EQ(sequence.last_count(), large_count);

    auto after_epoch_change = sequence.accept_delta(5, 5, 11);
    ASSERT(after_epoch_change.has_value());
    EXPECT_EQ(*after_epoch_change, 11u);
    EXPECT_EQ(sequence.epoch(), 5u);
    EXPECT(!sequence.accept_delta(5, 4, NumericLimits<u64>::max()).has_value());
    auto next = sequence.accept_delta(5, 5, 19);
    ASSERT(next.has_value());
    EXPECT_EQ(*next, 8u);
}
