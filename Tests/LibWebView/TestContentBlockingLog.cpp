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

TEST_CASE(browsing_sessions_own_independent_log_epochs_and_private_history)
{
    auto regular_session = BrowsingSession::create(IsPrivate::No);
    auto private_session = BrowsingSession::create(IsPrivate::Yes);
    EXPECT_EQ(regular_session->content_blocking_log_capture_epoch(), 1u);
    EXPECT_EQ(private_session->content_blocking_log_capture_epoch(), 1u);

    MUST(regular_session->set_content_blocking_log_enabled(true));
    MUST(private_session->set_content_blocking_log_enabled(true));
    EXPECT_EQ(regular_session->content_blocking_log_capture_epoch(), 2u);
    EXPECT_EQ(private_session->content_blocking_log_capture_epoch(), 2u);
    MUST(regular_session->content_blocking_log().append(log_entry()));
    MUST(private_session->content_blocking_log().append(log_entry()));

    MUST(regular_session->clear_content_blocking_log());
    EXPECT_EQ(regular_session->content_blocking_log_capture_epoch(), 3u);
    EXPECT_EQ(regular_session->content_blocking_log().entry_count(), 0u);
    EXPECT_EQ(private_session->content_blocking_log().entry_count(), 1u);

    MUST(regular_session->set_content_blocking_log_enabled(false));
    EXPECT_EQ(regular_session->content_blocking_log_capture_epoch(), 4u);
    EXPECT(!regular_session->content_blocking_log().enabled());
    EXPECT(private_session->content_blocking_log().enabled());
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
