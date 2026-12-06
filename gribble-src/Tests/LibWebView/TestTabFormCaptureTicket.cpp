/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/TabFormCaptureTicket.h>
#include <type_traits>

using namespace WebView;

static_assert(!std::is_copy_constructible_v<TabFormCaptureTicket>);
static_assert(!std::is_copy_assignable_v<TabFormCaptureTicket>);
static_assert(std::is_move_constructible_v<TabFormCaptureTicket>);
static_assert(std::is_move_assignable_v<TabFormCaptureTicket>);

static URL::URL parse_url(StringView input)
{
    return URL::Parser::basic_parse(input).release_value();
}

static TabFormCaptureTicket::FrameBinding frame(u64 id, URL::Origin origin = URL::Origin::create_opaque())
{
    return {
        .navigable_id = { .namespace_id = 1, .local_id = id },
        .document_id = { .namespace_id = 2, .local_id = id + 100 },
        .history_entry_identity = {
            .document_state_id = { .namespace_id = 3, .local_id = id + 200 },
            .navigation_api_id = {},
        },
        .document_url = parse_url("https://example.test/frame"sv),
        .document_origin = move(origin),
        .traversal_ordinal = static_cast<u32>(id - 1),
    };
}

static TabFormCaptureTicket::Context context()
{
    return {
        .session_scope_id = 10,
        .window_id = 20,
        .tab_id = 30,
        .source_page_id = Web::PageId { 40 },
        .host_generation = 50,
        .operation_nonce = 60,
        .frames = { frame(1), frame(2) },
    };
}

static TabFormCaptureTicket::Context page_context(Web::PageId page, Vector<TabFormCaptureTicket::FrameBinding> frames)
{
    auto result = context();
    result.source_page_id = page;
    result.frames = move(frames);
    return result;
}

static TabFormCaptureTicket::Result accept(TabFormCaptureTicket& ticket, TabFormCaptureTicket::Context const& reply, Vector<TabFormCaptureTicket::FrameBinding> const& current)
{
    return ticket.accept_result(reply, current);
}

TEST_CASE(accepts_exact_ordered_claim_once)
{
    auto claimed = context();
    auto ticket = MUST(TabFormCaptureTicket::create(claimed));
    EXPECT_EQ(ticket.claimed_context().session_scope_id, 10u);
    EXPECT_EQ(ticket.claimed_context().window_id, 20);
    EXPECT_EQ(ticket.claimed_context().tab_id, 30);
    EXPECT_EQ(ticket.claimed_context().source_page_id, Web::PageId { 40 });
    auto accepted = accept(ticket, claimed, claimed.frames);
    EXPECT_EQ(accepted.disposition, TabFormCaptureTicket::Disposition::Accepted);
    EXPECT(ticket.is_terminal());
    EXPECT(ticket.was_accepted());

    auto replayed = accept(ticket, claimed, claimed.frames);
    EXPECT_EQ(replayed.disposition, TabFormCaptureTicket::Disposition::Rejected);
    EXPECT_EQ(replayed.rejection, TabFormCaptureTicket::Rejection::Replayed);
}

TEST_CASE(moved_from_ticket_cannot_accept_or_duplicate_result)
{
    auto claimed = context();
    auto source = MUST(TabFormCaptureTicket::create(claimed));
    auto destination = move(source);

    EXPECT(source.is_terminal());
    EXPECT(!source.was_accepted());
    auto moved_from_result = source.accept_result(claimed, claimed.frames);
    EXPECT_EQ(moved_from_result.disposition, TabFormCaptureTicket::Disposition::Rejected);
    EXPECT_EQ(moved_from_result.rejection, TabFormCaptureTicket::Rejection::Replayed);

    auto accepted = destination.accept_result(claimed, claimed.frames);
    EXPECT_EQ(accepted.disposition, TabFormCaptureTicket::Disposition::Accepted);
    EXPECT(destination.was_accepted());
}

TEST_CASE(stale_generation_and_nonce_are_ignored_without_consuming_ticket)
{
    auto claimed = context();
    auto ticket = MUST(TabFormCaptureTicket::create(claimed));

    auto stale_generation = claimed;
    stale_generation.host_generation++;
    auto generation_result = accept(ticket, stale_generation, claimed.frames);
    EXPECT_EQ(generation_result.disposition, TabFormCaptureTicket::Disposition::IgnoredStale);
    EXPECT_EQ(generation_result.rejection, TabFormCaptureTicket::Rejection::StaleGeneration);
    EXPECT(!ticket.is_terminal());

    auto stale_nonce = claimed;
    stale_nonce.operation_nonce++;
    auto nonce_result = accept(ticket, stale_nonce, claimed.frames);
    EXPECT_EQ(nonce_result.disposition, TabFormCaptureTicket::Disposition::IgnoredStale);
    EXPECT_EQ(nonce_result.rejection, TabFormCaptureTicket::Rejection::StaleNonce);
    EXPECT(!ticket.is_terminal());

    EXPECT_EQ(accept(ticket, claimed, claimed.frames).disposition, TabFormCaptureTicket::Disposition::Accepted);
}

TEST_CASE(foreign_session_window_tab_or_page_rejects_terminally)
{
    auto assert_foreign_rejected = [](auto mutate, TabFormCaptureTicket::Rejection expected) {
        auto claimed = context();
        auto ticket = MUST(TabFormCaptureTicket::create(claimed));
        auto foreign = claimed;
        mutate(foreign);
        auto result = ticket.accept_result(foreign, claimed.frames);
        EXPECT_EQ(result.disposition, TabFormCaptureTicket::Disposition::Rejected);
        EXPECT_EQ(result.rejection, expected);
        EXPECT(ticket.is_terminal());
        EXPECT(!ticket.was_accepted());
    };

    assert_foreign_rejected([](auto& value) { value.session_scope_id++; }, TabFormCaptureTicket::Rejection::ForeignSession);
    assert_foreign_rejected([](auto& value) { value.window_id++; }, TabFormCaptureTicket::Rejection::ForeignWindow);
    assert_foreign_rejected([](auto& value) { value.tab_id++; }, TabFormCaptureTicket::Rejection::ForeignTab);
    assert_foreign_rejected([](auto& value) { value.source_page_id = Web::PageId { 41 }; }, TabFormCaptureTicket::Rejection::ForeignPage);
}

TEST_CASE(changed_reply_or_current_frame_inventory_rejects)
{
    auto claimed = context();
    auto ticket = MUST(TabFormCaptureTicket::create(claimed));
    auto reordered_reply = claimed;
    reordered_reply.frames = { claimed.frames[1], claimed.frames[0] };
    auto changed_reply = ticket.accept_result(reordered_reply, claimed.frames);
    EXPECT_EQ(changed_reply.disposition, TabFormCaptureTicket::Disposition::Rejected);
    EXPECT_EQ(changed_reply.rejection, TabFormCaptureTicket::Rejection::ChangedFrameBindings);

    auto current_ticket = MUST(TabFormCaptureTicket::create(claimed));
    Vector<TabFormCaptureTicket::FrameBinding> changed_current { claimed.frames[0], frame(3) };
    auto changed_inventory = current_ticket.accept_result(claimed, changed_current);
    EXPECT_EQ(changed_inventory.disposition, TabFormCaptureTicket::Disposition::Rejected);
    EXPECT_EQ(changed_inventory.rejection, TabFormCaptureTicket::Rejection::ChangedFrameBindings);

    auto reordered_current_ticket = MUST(TabFormCaptureTicket::create(claimed));
    Vector<TabFormCaptureTicket::FrameBinding> reordered_current { claimed.frames[1], claimed.frames[0] };
    auto reordered_inventory = reordered_current_ticket.accept_result(claimed, reordered_current);
    EXPECT_EQ(reordered_inventory.disposition, TabFormCaptureTicket::Disposition::Rejected);
    EXPECT_EQ(reordered_inventory.rejection, TabFormCaptureTicket::Rejection::ChangedFrameBindings);

    auto url_claim = context();
    auto url_ticket = MUST(TabFormCaptureTicket::create(url_claim));
    auto changed_url = url_claim;
    changed_url.frames[0].document_url = parse_url("https://other.test/frame"sv);
    EXPECT_EQ(url_ticket.accept_result(changed_url, url_claim.frames).rejection, TabFormCaptureTicket::Rejection::ChangedFrameBindings);

    auto origin_claim = context();
    auto origin_ticket = MUST(TabFormCaptureTicket::create(origin_claim));
    auto changed_origin = origin_claim;
    changed_origin.frames[0].document_origin = URL::Origin::create_opaque();
    EXPECT(!(changed_origin.frames[0].document_origin == origin_claim.frames[0].document_origin));
    EXPECT_EQ(origin_ticket.accept_result(changed_origin, origin_claim.frames).rejection, TabFormCaptureTicket::Rejection::ChangedFrameBindings);
}

TEST_CASE(ticket_preserves_opaque_origin_identity_and_bounds_url_bytes)
{
    auto opaque_origin = URL::Origin::create_opaque();
    auto claimed = context();
    claimed.frames[0].document_origin = opaque_origin;
    auto ticket = MUST(TabFormCaptureTicket::create(claimed));
    EXPECT(ticket.accept_result(claimed, claimed.frames).disposition == TabFormCaptureTicket::Disposition::Accepted);

    auto other_opaque_origin = URL::Origin::create_opaque();
    EXPECT(!(other_opaque_origin == opaque_origin));
    auto distinct_origin_claim = context();
    distinct_origin_claim.frames[0].document_origin = other_opaque_origin;
    auto distinct_origin_ticket = MUST(TabFormCaptureTicket::create(claimed));
    EXPECT_EQ(distinct_origin_ticket.accept_result(distinct_origin_claim, claimed.frames).rejection,
        TabFormCaptureTicket::Rejection::ChangedFrameBindings);

    auto oversized_url = context();
    auto long_path = MUST(String::repeated('a', 16 * 1024));
    oversized_url.frames[0].document_url = parse_url(MUST(String::formatted("https://example.test/{}/x", long_path)));
    EXPECT(TabFormCaptureTicket::create(move(oversized_url)).is_error());

    auto tiny_aggregate_limit = context();
    EXPECT(TabFormCaptureTicket::create(move(tiny_aggregate_limit), { .max_total_identity_bytes = 1 }).is_error());
}

TEST_CASE(global_traversal_ordinals_distinguish_interleaved_page_participants)
{
    // The page-local participant order is identical in both inventories:
    // page A contains a1,a2 and page B contains b1. The traversal order differs.
    auto a_first = page_context(Web::PageId { 40 }, { frame(1), frame(3) });
    a_first.frames[0].traversal_ordinal = 0;
    a_first.frames[1].traversal_ordinal = 2;
    auto b_middle = page_context(Web::PageId { 41 }, { frame(2) });
    b_middle.frames[0].traversal_ordinal = 1;

    auto a_adjacent = page_context(Web::PageId { 40 }, { frame(1), frame(3) });
    a_adjacent.frames[0].traversal_ordinal = 0;
    a_adjacent.frames[1].traversal_ordinal = 1;
    auto b_last = page_context(Web::PageId { 41 }, { frame(2) });
    b_last.frames[0].traversal_ordinal = 2;

    // Local frame identities remain equal, but the ordinal-bearing signature rejects
    // a changed global A/B interleaving on either page.
    EXPECT_EQ(a_first.frames[0].navigable_id, a_adjacent.frames[0].navigable_id);
    EXPECT_EQ(a_first.frames[1].navigable_id, a_adjacent.frames[1].navigable_id);
    auto a_ticket = MUST(TabFormCaptureTicket::create(a_first));
    auto changed_a_order = a_ticket.accept_result(a_first, a_adjacent.frames);
    EXPECT_EQ(changed_a_order.disposition, TabFormCaptureTicket::Disposition::Rejected);
    EXPECT_EQ(changed_a_order.rejection, TabFormCaptureTicket::Rejection::ChangedFrameBindings);

    auto b_ticket = MUST(TabFormCaptureTicket::create(b_middle));
    auto changed_b_order = b_ticket.accept_result(b_middle, b_last.frames);
    EXPECT_EQ(changed_b_order.disposition, TabFormCaptureTicket::Disposition::Rejected);
    EXPECT_EQ(changed_b_order.rejection, TabFormCaptureTicket::Rejection::ChangedFrameBindings);

    auto exact_a = MUST(TabFormCaptureTicket::create(a_first));
    EXPECT_EQ(exact_a.accept_result(a_first, a_first.frames).disposition, TabFormCaptureTicket::Disposition::Accepted);
}

TEST_CASE(frame_ordinals_must_be_bounded_and_increasing)
{
    auto repeated = context();
    repeated.frames[1].traversal_ordinal = repeated.frames[0].traversal_ordinal;
    EXPECT(TabFormCaptureTicket::create(move(repeated)).is_error());

    auto out_of_order = context();
    out_of_order.frames[0].traversal_ordinal = 2;
    out_of_order.frames[1].traversal_ordinal = 1;
    EXPECT(TabFormCaptureTicket::create(move(out_of_order)).is_error());

    auto outside_bound = context();
    outside_bound.frames[0].traversal_ordinal = 4096;
    EXPECT(TabFormCaptureTicket::create(move(outside_bound)).is_error());
}

TEST_CASE(invalid_duplicate_and_oversized_claimed_frames_reject)
{
    auto invalid = context();
    invalid.session_scope_id = 0;
    EXPECT(TabFormCaptureTicket::create(move(invalid)).is_error());

    auto duplicate = context();
    duplicate.frames.append(duplicate.frames[0]);
    EXPECT(TabFormCaptureTicket::create(move(duplicate)).is_error());

    auto oversized = context();
    oversized.frames.clear();
    for (u64 id = 1; id <= 4097; ++id)
        oversized.frames.append(frame(id));
    EXPECT(TabFormCaptureTicket::create(move(oversized)).is_error());

    auto custom_limit = context();
    auto ticket = TabFormCaptureTicket::create(move(custom_limit), { .max_frames = 1 });
    EXPECT(ticket.is_error());

    auto long_navigation_id = context();
    long_navigation_id.frames[0].history_entry_identity.navigation_api_id = "four"_utf16;
    auto string_limited = TabFormCaptureTicket::create(move(long_navigation_id), {
                                                                                     .max_frames = 4096,
                                                                                     .max_navigation_api_id_code_units = 3,
                                                                                 });
    EXPECT(string_limited.is_error());

    auto invalid_limits = TabFormCaptureTicket::create(context(), { .max_frames = 4097 });
    EXPECT(invalid_limits.is_error());
}
