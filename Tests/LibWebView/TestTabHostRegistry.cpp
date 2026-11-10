/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibWebView/TabHostRegistry.h>

using namespace WebView;

class CountingTabHost final : public TabHost {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit CountingTabHost(size_t& count)
        : m_count(count)
    {
        ++m_count;
    }
    ~CountingTabHost() override { --m_count; }

private:
    size_t& m_count;
};

class ReentrantCountingTabHost final : public TabHost {
public:
    AK_ALLOC_WITH_KMALLOC;

    ReentrantCountingTabHost(size_t& count, Function<void()> on_destroy)
        : m_count(count)
        , m_on_destroy(move(on_destroy))
    {
        ++m_count;
    }
    ~ReentrantCountingTabHost() override
    {
        if (m_on_destroy)
            m_on_destroy();
        --m_count;
    }

private:
    size_t& m_count;
    Function<void()> m_on_destroy;
};

static NonnullOwnPtr<TabHost> make_counted_host(size_t& count)
{
    return make<CountingTabHost>(count).release_nonnull<TabHost>();
}

static NonnullOwnPtr<TabHost> make_reentrant_host(size_t& count, Function<void()> on_destroy)
{
    return make<ReentrantCountingTabHost>(count, move(on_destroy)).release_nonnull<TabHost>();
}

static void add_tab(TabModel& model, SessionTabId id, SessionWindowId window = 1, TabLifecycle lifecycle = TabLifecycle::Dormant, u64 generation = 0)
{
    MUST(model.insert_tab({ .id = id, .window_id = window, .lifecycle = lifecycle, .generation = generation }));
}

TEST_CASE(thousands_of_dormant_records_own_no_hosts_and_explicit_completion_creates_one)
{
    TabModel model;
    Vector<TabModelRecord> records;
    records.ensure_capacity(3000);
    for (SessionTabId id = 1; id <= 3000; ++id)
        records.append({ .id = id, .window_id = 1 });
    MUST(model.insert_tabs(move(records)));

    size_t hosts_alive = 0;
    TabHostRegistry registry(model);
    EXPECT_EQ(registry.host_count(), 0uz);
    EXPECT_EQ(hosts_alive, 0uz);

    auto started = MUST(registry.begin_load(1500));
    EXPECT_EQ(started.outcome, TabHostBeginLoadResult::Outcome::Started);
    ASSERT(started.ticket.has_value());
    EXPECT_EQ(model.tab(1500)->lifecycle, TabLifecycle::Loading);
    EXPECT(!model.active_tab(1).has_value());
    EXPECT(!model.selected_tab(1).has_value());

    auto repeated = MUST(registry.begin_load(1500));
    EXPECT_EQ(repeated.outcome, TabHostBeginLoadResult::Outcome::AlreadyPending);
    ASSERT(repeated.ticket.has_value());
    EXPECT(*repeated.ticket == *started.ticket);
    EXPECT_EQ(hosts_alive, 0uz);

    // The owner, not the registry, decides when to invoke its host factory.
    auto created_host = make_counted_host(hosts_alive);
    EXPECT_EQ(hosts_alive, 1uz);
    MUST(registry.complete(*started.ticket, move(created_host)));
    EXPECT_EQ(registry.host_count(), 1uz);
    EXPECT_EQ(registry.host(1500) != nullptr, true);
    EXPECT_EQ(model.tab(1500)->lifecycle, TabLifecycle::Live);
    EXPECT_EQ(model.tab(1500)->generation, started.ticket->generation);
    auto existing = MUST(registry.begin_load(1500));
    EXPECT_EQ(existing.outcome, TabHostBeginLoadResult::Outcome::ExistingHost);
    EXPECT(!existing.ticket.has_value());
    EXPECT_EQ(hosts_alive, 1uz);
}

TEST_CASE(synchronous_model_callbacks_can_reenter_registry_without_duplicate_reservations)
{
    TabModel model;
    add_tab(model, 1);
    TabHostRegistry registry(model);
    bool saw_same_pending_ticket = false;
    model.set_change_callback([&](TabModelDelta const& delta) {
        auto result = registry.reconcile(delta);
        EXPECT(!result.is_error());
        auto* record = model.tab(1);
        if (record && record->lifecycle == TabLifecycle::Loading) {
            auto nested = registry.begin_load(1);
            ASSERT(!nested.is_error());
            saw_same_pending_ticket = nested.value().outcome == TabHostBeginLoadResult::Outcome::AlreadyPending;
        }
    });

    auto started = MUST(registry.begin_load(1));
    ASSERT(started.ticket.has_value());
    EXPECT(saw_same_pending_ticket);
    size_t hosts_alive = 0;
    MUST(registry.complete(*started.ticket, make_counted_host(hosts_alive)));
    EXPECT_EQ(hosts_alive, 1uz);
    EXPECT_EQ(model.tab(1)->lifecycle, TabLifecycle::Live);
}

TEST_CASE(model_callback_can_invalidate_a_reservation_without_leaving_a_stale_ticket)
{
    TabModel model;
    add_tab(model, 1);
    TabHostRegistry registry(model);
    bool invalidated_from_callback = false;
    model.set_change_callback([&](TabModelDelta const&) {
        auto const* record = model.tab(1);
        if (record && record->lifecycle == TabLifecycle::Loading && !invalidated_from_callback) {
            invalidated_from_callback = true;
            EXPECT(!registry.invalidate(1).is_error());
        }
    });

    EXPECT(registry.begin_load(1).is_error());
    EXPECT(invalidated_from_callback);
    EXPECT_EQ(model.tab(1)->lifecycle, TabLifecycle::Dormant);
    EXPECT_EQ(registry.pending_load_count(), 0uz);
}

TEST_CASE(failure_retry_invalidation_and_generation_overflow)
{
    TabModel model;
    add_tab(model, 1);
    TabHostRegistry registry(model);
    auto first = MUST(registry.begin_load(1));
    ASSERT(first.ticket.has_value());
    MUST(registry.fail(*first.ticket));
    EXPECT_EQ(model.tab(1)->lifecycle, TabLifecycle::Failed);
    EXPECT(!registry.has_pending_load(1));
    EXPECT(registry.fail(*first.ticket).is_error());

    auto retry = MUST(registry.begin_load(1));
    ASSERT(retry.ticket.has_value());
    EXPECT(retry.ticket->generation > first.ticket->generation);
    size_t hosts_alive = 0;
    MUST(registry.complete(*retry.ticket, make_counted_host(hosts_alive)));
    EXPECT_EQ(hosts_alive, 1uz);
    MUST(registry.invalidate(1));
    EXPECT_EQ(hosts_alive, 0uz);
    EXPECT_EQ(model.tab(1)->lifecycle, TabLifecycle::Failed);
    EXPECT_EQ(model.tab(1)->generation, retry.ticket->generation + 1);

    add_tab(model, 2, 1, TabLifecycle::Dormant, NumericLimits<u64>::max());
    EXPECT(registry.begin_load(2).is_error());
}

TEST_CASE(invalidation_preflight_preserves_host_and_pending_work)
{
    TabModel model;
    add_tab(model, 1);
    TabHostRegistry registry(model);

    auto pending = MUST(registry.begin_load(1));
    ASSERT(pending.ticket.has_value());
    add_tab(model, 2, 1, TabLifecycle::Dormant, NumericLimits<u64>::max() - 1);
    auto max_generation_pending = MUST(registry.begin_load(2));
    ASSERT(max_generation_pending.ticket.has_value());
    EXPECT_EQ(max_generation_pending.ticket->generation, NumericLimits<u64>::max());
    EXPECT(registry.invalidate(2).is_error());
    EXPECT(registry.has_pending_load(2));
    EXPECT_EQ(model.tab(2)->lifecycle, TabLifecycle::Loading);
    EXPECT(registry.has_pending_load(1));

    size_t hosts_alive = 0;
    MUST(registry.fail(*pending.ticket));
    MUST(registry.fail(*max_generation_pending.ticket));
    auto live_attempt = MUST(registry.begin_load(1));
    ASSERT(live_attempt.ticket.has_value());
    MUST(registry.complete(*live_attempt.ticket, make_counted_host(hosts_alive)));
    auto live_generation = model.tab(1)->generation;
    MUST(model.update_lifecycle(1, TabLifecycle::Hibernating, live_generation, live_generation));
    EXPECT(registry.invalidate(1).is_error());
    EXPECT_EQ(registry.host_count(), 1uz);
    EXPECT_EQ(hosts_alive, 1uz);
    MUST(model.update_lifecycle(1, TabLifecycle::Live, live_generation, live_generation));
    MUST(registry.invalidate(1));
    EXPECT_EQ(hosts_alive, 0uz);
}

TEST_CASE(begin_load_discards_pending_ticket_that_no_longer_matches_the_model)
{
    TabModel model;
    add_tab(model, 1);
    TabHostRegistry registry(model);
    auto old = MUST(registry.begin_load(1));
    ASSERT(old.ticket.has_value());
    MUST(model.update_lifecycle(1, TabLifecycle::Failed, old.ticket->generation, old.ticket->generation));
    auto retry = MUST(registry.begin_load(1));
    ASSERT(retry.ticket.has_value());
    EXPECT_EQ(retry.outcome, TabHostBeginLoadResult::Outcome::Started);
    EXPECT(retry.ticket->serial != old.ticket->serial);
    EXPECT_EQ(registry.pending_load_count(), 1uz);
    EXPECT(registry.fail(*old.ticket).is_error());
    MUST(registry.fail(*retry.ticket));
}

TEST_CASE(cross_registry_ticket_rejected_even_when_all_numeric_fields_match)
{
    TabModel first_model;
    TabModel second_model;
    add_tab(first_model, 1, 7);
    add_tab(second_model, 1, 7);
    TabHostRegistry first_registry(first_model);
    TabHostRegistry second_registry(second_model);
    auto first = MUST(first_registry.begin_load(1));
    auto second = MUST(second_registry.begin_load(1));
    ASSERT(first.ticket.has_value());
    ASSERT(second.ticket.has_value());
    EXPECT_EQ(first.ticket->tab_id, second.ticket->tab_id);
    EXPECT_EQ(first.ticket->window_id, second.ticket->window_id);
    EXPECT_EQ(first.ticket->generation, second.ticket->generation);
    EXPECT_EQ(first.ticket->serial, second.ticket->serial);
    EXPECT(!(*first.ticket == *second.ticket));

    size_t hosts_alive = 0;
    EXPECT(second_registry.complete(*first.ticket, make_counted_host(hosts_alive)).is_error());
    EXPECT_EQ(hosts_alive, 0uz);
    MUST(first_registry.fail(*first.ticket));
    MUST(second_registry.fail(*second.ticket));
}

TEST_CASE(moved_pending_load_is_canceled_and_live_host_requires_explicit_rebind)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1, .name = "moving"_string }));
    MUST(model.insert_tab({ .id = 1, .window_id = 1, .parent_stack = StackId { 10 } }));
    TabHostRegistry registry(model);
    model.set_change_callback([&](TabModelDelta const& delta) { EXPECT(!registry.reconcile(delta).is_error()); });

    auto pending = MUST(registry.begin_load(1));
    ASSERT(pending.ticket.has_value());
    MUST(model.move_items({ ModelItemId::stack({ 10 }) }, 2, {}, 0));
    EXPECT(!registry.has_pending_load(1));
    EXPECT_EQ(model.tab(1)->window_id, 2);
    EXPECT_EQ(model.tab(1)->lifecycle, TabLifecycle::Dormant);
    size_t canceled_hosts_alive = 0;
    EXPECT(registry.complete(*pending.ticket, make_counted_host(canceled_hosts_alive)).is_error());
    EXPECT_EQ(canceled_hosts_alive, 0uz);

    auto started = MUST(registry.begin_load(1));
    ASSERT(started.ticket.has_value());
    size_t hosts_alive = 0;
    MUST(registry.complete(*started.ticket, make_counted_host(hosts_alive)));
    EXPECT_EQ(hosts_alive, 1uz);
    MUST(model.move_items({ ModelItemId::stack({ 10 }) }, 3, {}, 0));
    EXPECT_EQ(model.tab(1)->lifecycle, TabLifecycle::Live);
    EXPECT_EQ(hosts_alive, 1uz);
    EXPECT(registry.host(1) == nullptr);
    EXPECT(registry.rebind_to_current_window(1, started.ticket->generation - 1).is_error());
    MUST(registry.rebind_to_current_window(1, started.ticket->generation));
    EXPECT(registry.host(1) != nullptr);
    EXPECT_EQ(hosts_alive, 1uz);
}

TEST_CASE(same_window_reparent_preserves_pending_load_and_dormant_lifecycle)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .lifecycle = TabLifecycle::Dormant },
        { .id = 2, .window_id = 1, .lifecycle = TabLifecycle::Dormant },
    }));
    TabHostRegistry registry(model);
    model.set_change_callback([&](TabModelDelta const& delta) { EXPECT(!registry.reconcile(delta).is_error()); });

    auto pending = MUST(registry.begin_load(1));
    ASSERT(pending.ticket.has_value());
    auto revision_before_move = model.revision();
    MUST(model.create_stack_with_tabs({ .id = { 10 }, .window_id = 1, .name = "same window"_string }, { 1, 2 }));

    EXPECT_EQ(model.revision(), revision_before_move + 1);
    EXPECT(registry.has_pending_load(1));
    EXPECT_EQ(model.tab(1)->lifecycle, TabLifecycle::Loading);
    EXPECT_EQ(model.tab(1)->generation, pending.ticket->generation);
    EXPECT_EQ(model.tab(2)->lifecycle, TabLifecycle::Dormant);
    EXPECT_EQ(model.tab(2)->generation, 0u);

    size_t hosts_alive = 0;
    MUST(registry.complete(*pending.ticket, make_counted_host(hosts_alive)));
    EXPECT_EQ(model.tab(1)->lifecycle, TabLifecycle::Live);
    EXPECT_EQ(hosts_alive, 1uz);
}

TEST_CASE(reparenting_three_thousand_pending_loads_emits_only_the_structure_delta)
{
    TabModel model;
    Vector<TabModelRecord> records;
    records.ensure_capacity(3000);
    for (SessionTabId id = 1; id <= 3000; ++id)
        records.append({ .id = id, .window_id = 1 });
    MUST(model.insert_tabs(AK::move(records)));

    TabHostRegistry registry(model);
    model.set_change_callback([&](TabModelDelta const& delta) { EXPECT(!registry.reconcile(delta).is_error()); });
    Optional<TabHostActivationTicket> first_ticket;
    for (SessionTabId id = 1; id <= 3000; ++id) {
        auto pending = MUST(registry.begin_load(id));
        ASSERT(pending.ticket.has_value());
        if (id == 1)
            first_ticket = pending.ticket.value();
    }

    size_t delivered_deltas = 0;
    auto observer_id = MUST(model.add_change_observer([&](TabModelDelta const&) { ++delivered_deltas; }));
    Vector<SessionTabId> ids;
    ids.ensure_capacity(3000);
    for (SessionTabId id = 1; id <= 3000; ++id)
        ids.append(id);
    auto revision_before_move = model.revision();
    MUST(model.create_stack_with_tabs({ .id = { 10 }, .window_id = 1, .name = "large same-window move"_string }, AK::move(ids)));
    model.remove_change_observer(observer_id);

    EXPECT_EQ(delivered_deltas, 1uz);
    EXPECT_EQ(model.revision(), revision_before_move + 1);
    EXPECT_EQ(model.children(1, StackId { 10 }).size(), 3000uz);
    EXPECT_EQ(registry.pending_load_count(), 3000uz);
    for (SessionTabId id = 1; id <= 3000; ++id) {
        EXPECT_EQ(model.tab(id)->lifecycle, TabLifecycle::Loading);
        EXPECT_EQ(model.tab(id)->generation, 1u);
    }

    ASSERT(first_ticket.has_value());
    size_t hosts_alive = 0;
    MUST(registry.complete(first_ticket.value(), make_counted_host(hosts_alive)));
    EXPECT_EQ(model.tab(1)->lifecycle, TabLifecycle::Live);
    EXPECT(registry.has_pending_load(2));
}

TEST_CASE(close_and_same_id_recreation_cannot_resurrect_a_stale_completion)
{
    TabModel model;
    add_tab(model, 1);
    TabHostRegistry registry(model);
    model.set_change_callback([&](TabModelDelta const& delta) { EXPECT(!registry.reconcile(delta).is_error()); });
    auto old = MUST(registry.begin_load(1));
    ASSERT(old.ticket.has_value());
    auto closed = MUST(model.close_snapshot({ 1 }));
    EXPECT_EQ(closed.size(), 1uz);
    EXPECT(!registry.has_pending_load(1));
    add_tab(model, 1);

    auto fresh = MUST(registry.begin_load(1));
    ASSERT(fresh.ticket.has_value());
    EXPECT(fresh.ticket->serial != old.ticket->serial);
    size_t hosts_alive = 0;
    EXPECT(registry.complete(*old.ticket, make_counted_host(hosts_alive)).is_error());
    EXPECT_EQ(hosts_alive, 0uz);
    MUST(registry.complete(*fresh.ticket, make_counted_host(hosts_alive)));
    EXPECT_EQ(hosts_alive, 1uz);
}

TEST_CASE(registry_destruction_releases_all_owned_hosts)
{
    TabModel model;
    add_tab(model, 1);
    size_t hosts_alive = 0;
    {
        TabHostRegistry registry(model);
        auto started = MUST(registry.begin_load(1));
        ASSERT(started.ticket.has_value());
        MUST(registry.complete(*started.ticket, make_counted_host(hosts_alive)));
        EXPECT_EQ(hosts_alive, 1uz);
    }
    EXPECT_EQ(hosts_alive, 0uz);
}

TEST_CASE(host_destructor_can_reenter_after_registry_slot_is_removed)
{
    TabModel model;
    add_tab(model, 1);
    TabHostRegistry registry(model);
    auto started = MUST(registry.begin_load(1));
    ASSERT(started.ticket.has_value());
    size_t hosts_alive = 0;
    bool reentered_after_removal = false;
    MUST(registry.complete(*started.ticket, make_reentrant_host(hosts_alive, [&] {
        reentered_after_removal = registry.host_count() == 0 && registry.host(1) == nullptr && registry.begin_load(1).is_error();
    })));
    MUST(registry.invalidate(1));
    EXPECT(reentered_after_removal);
    EXPECT_EQ(hosts_alive, 0uz);
}

TEST_CASE(registry_destruction_blocks_host_destructor_reentry_and_releases_each_slot)
{
    TabModel model;
    add_tab(model, 1);
    add_tab(model, 2);
    size_t hosts_alive = 0;
    TabHostRegistry* registry_pointer = nullptr;
    bool destructing_seen = false;
    {
        TabHostRegistry registry(model);
        registry_pointer = &registry;
        for (SessionTabId id = 1; id <= 2; ++id) {
            auto started = MUST(registry.begin_load(id));
            ASSERT(started.ticket.has_value());
            MUST(registry.complete(*started.ticket, make_reentrant_host(hosts_alive, [&] {
                destructing_seen = registry_pointer->begin_load(id).is_error() && registry_pointer->host_count() < 2;
            })));
        }
        EXPECT_EQ(hosts_alive, 2uz);
    }
    EXPECT(destructing_seen);
    EXPECT_EQ(hosts_alive, 0uz);
}

TEST_CASE(hibernation_releases_one_host_and_wake_creates_exactly_one_replacement)
{
    TabModel model;
    Vector<TabModelRecord> records;
    for (SessionTabId id = 1; id <= 3000; ++id)
        records.append({ .id = id, .window_id = 1 });
    MUST(model.insert_tabs(move(records)));
    TabHostRegistry registry(model);
    model.set_change_callback([&](TabModelDelta const& delta) { EXPECT(!registry.reconcile(delta).is_error()); });

    size_t hosts_alive = 0;
    auto started = MUST(registry.begin_load(42));
    ASSERT(started.ticket.has_value());
    MUST(registry.complete(*started.ticket, make_counted_host(hosts_alive)));
    auto live_generation = model.tab(42)->generation;
    EXPECT_EQ(hosts_alive, 1uz);

    // Stale generations and non-live records are rejected without touching the host.
    EXPECT(registry.begin_hibernate(42, live_generation + 1).is_error());
    EXPECT(registry.begin_hibernate(7, 0).is_error());
    EXPECT(registry.commit_hibernate(42, live_generation).is_error());

    // An aborted hibernation leaves the live host usable, and host lookups during the transition keep it.
    MUST(registry.begin_hibernate(42, live_generation));
    EXPECT_EQ(model.tab(42)->lifecycle, TabLifecycle::Hibernating);
    EXPECT(registry.host(42) != nullptr);
    EXPECT(registry.begin_load(42).is_error());
    MUST(registry.abort_hibernate(42, live_generation));
    EXPECT_EQ(model.tab(42)->lifecycle, TabLifecycle::Live);
    EXPECT_EQ(hosts_alive, 1uz);

    for (size_t cycle = 0; cycle < 3; ++cycle) {
        live_generation = model.tab(42)->generation;
        MUST(registry.begin_hibernate(42, live_generation));
        MUST(registry.commit_hibernate(42, live_generation));
        EXPECT_EQ(hosts_alive, 0uz);
        EXPECT_EQ(registry.host_count(), 0uz);
        EXPECT_EQ(model.tab(42)->lifecycle, TabLifecycle::Hibernated);
        EXPECT_EQ(model.tab(42)->generation, live_generation + 1);
        EXPECT_EQ(model.lifecycle_counts().hibernated_tab_count, 1uz);
        EXPECT_EQ(model.lifecycle_counts().dormant_tab_count, 2999uz);

        // Repeated activation reserves one ticket; the second request sees it pending.
        auto wake = MUST(registry.begin_load(42));
        EXPECT_EQ(wake.outcome, TabHostBeginLoadResult::Outcome::Started);
        auto repeated = MUST(registry.begin_load(42));
        EXPECT_EQ(repeated.outcome, TabHostBeginLoadResult::Outcome::AlreadyPending);
        MUST(registry.complete(*wake.ticket, make_counted_host(hosts_alive)));
        EXPECT_EQ(hosts_alive, 1uz);
        EXPECT_EQ(registry.host_count(), 1uz);
    }

    // Closing during a hibernation releases the host and cannot resurrect the record.
    live_generation = model.tab(42)->generation;
    MUST(registry.begin_hibernate(42, live_generation));
    (void)MUST(model.close_snapshot({ 42 }));
    EXPECT_EQ(hosts_alive, 0uz);
    EXPECT(registry.commit_hibernate(42, live_generation).is_error());
    EXPECT(registry.abort_hibernate(42, live_generation).is_error());
    EXPECT(!model.tab(42));
}
