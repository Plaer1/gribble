/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteString.h>
#include <AK/String.h>
#include <LibCore/EventLoop.h>
#include <LibCore/System.h>
#include <LibDatabase/Database.h>
#include <LibMain/Main.h>
#include <LibURL/Parser.h>
#include <LibWebView/TabModelSnapshot.h>
#include <UI/Qt/SessionStore.h>

using namespace Ladybird;
using namespace WebView;

static ErrorOr<String> create_seed_stack_snapshot(SessionWindowId window_id, StringView mode, size_t window_index, URL::URL const& dashboard_url,
    ReadonlySpan<SessionTabId> new_tab_ids, ReadonlySpan<LogicalTabIdentity> new_tab_identities,
    ReadonlySpan<SessionTabId> existing_tab_ids, ReadonlySpan<LogicalTabIdentity> existing_tab_identities,
    ReadonlySpan<URL::URL> new_tab_urls)
{
    if (existing_tab_ids.size() != 1 || existing_tab_identities.size() != 1 || new_tab_ids.size() != new_tab_urls.size() || new_tab_ids.size() != new_tab_identities.size())
        return Error::from_string_literal("Seed session rows do not match their native identities");

    Optional<StackId> root_stack;
    Optional<StackId> nested_stack;
    if (mode == "stack"sv)
        root_stack = StackId { 1 };
    else if (mode == "multi"sv) {
        constexpr i64 large_stack_id = 9'007'199'254'740'992LL;
        root_stack = StackId { large_stack_id };
        nested_stack = StackId { large_stack_id + 1 };
    } else if (mode == "root-stack-scale"sv) {
        root_stack = StackId { 9'007'199'254'741'001LL };
        nested_stack = StackId { 9'007'199'254'741'002LL };
    }

    TabModel model;
    Vector<Variant<TabModelStack, TabModelRecord>> items;
    auto append_root_stack = [&] {
        items.append(TabModelStack {
            .id = *root_stack,
            .window_id = window_id,
            .name = mode == "root-stack-scale"sv ? "Three thousand tab transfer root"_string : (mode == "multi"sv ? (window_index == 0 ? "First window root"_string : "Second window root"_string) : "Three thousand tabs"_string),
        });
    };
    if (root_stack.has_value() && mode != "root-stack-scale"sv)
        append_root_stack();

    Optional<StackId> dashboard_parent = mode == "root-stack-scale"sv ? Optional<StackId> {} : root_stack;
    items.append(TabModelRecord {
        .id = existing_tab_ids[0],
        .window_id = window_id,
        .parent_stack = dashboard_parent,
        .title = "Dashboard"_string,
        .url = dashboard_url,
    });
    if (root_stack.has_value() && mode == "root-stack-scale"sv)
        append_root_stack();

    auto append_seed_tab = [&](size_t index, Optional<StackId> parent_stack, String title) -> ErrorOr<void> {
        items.append(TabModelRecord {
            .id = new_tab_ids[index],
            .window_id = window_id,
            .parent_stack = parent_stack,
            .title = move(title),
            .url = new_tab_urls[index],
        });
        return {};
    };

    if (mode == "multi"sv) {
        items.append(TabModelStack {
            .id = *nested_stack,
            .window_id = window_id,
            .parent_stack = root_stack,
            .name = window_index == 0 ? "First window nested"_string : "Second window nested"_string,
        });
        for (size_t i = 0; i < new_tab_ids.size(); ++i)
            TRY(append_seed_tab(i, nested_stack, TRY(String::formatted("Window {} fixture tab {}", window_index, i))));
    } else if (mode == "root-stack-scale"sv) {
        auto direct_count = new_tab_ids.size() / 2;
        for (size_t i = 0; i < direct_count; ++i)
            TRY(append_seed_tab(i, root_stack, TRY(String::formatted("Scale direct tab {}", i))));
        items.append(TabModelStack {
            .id = *nested_stack,
            .window_id = window_id,
            .parent_stack = root_stack,
            .name = "Three thousand tab transfer nested"_string,
        });
        for (size_t i = direct_count; i < new_tab_ids.size(); ++i)
            TRY(append_seed_tab(i, nested_stack, TRY(String::formatted("Scale nested tab {}", i - direct_count))));
    } else {
        for (size_t i = 0; i < new_tab_ids.size(); ++i)
            TRY(append_seed_tab(i, root_stack, TRY(String::formatted("Fixture tab {}", i))));
    }

    TRY(model.insert_tree(move(items)));
    TRY(model.restore_window_state(window_id, existing_tab_ids[0], existing_tab_ids[0]));
    auto native_snapshot = TRY(TabModelSnapshot::capture(model, window_id));

    Vector<LogicalTabIdentity> identities;
    identities.ensure_capacity(existing_tab_identities.size() + new_tab_identities.size());
    for (auto const& identity : existing_tab_identities)
        identities.append(identity);
    for (auto const& identity : new_tab_identities)
        identities.append(identity);
    auto stack_snapshot = TRY(TabModelStackSnapshot::from_snapshot(native_snapshot, identities));
    return stack_snapshot.encode();
}

static ErrorOr<Vector<SessionTabId>> append_seed_tabs(SessionStore& store, SessionWindowId window_id, SessionTabId dashboard_id, URL::URL const& dashboard_url,
    StringView mode, size_t window_index, Vector<URL::URL> new_tab_urls)
{
    auto dashboard_identity = TRY(store.logical_tab_identity(dashboard_id));
    if (!dashboard_identity.has_value())
        return Error::from_string_literal("Dashboard is missing its native logical identity");
    Vector<LogicalTabIdentity> existing_identities;
    existing_identities.append(dashboard_identity.release_value());
    auto snapshot_urls = new_tab_urls;

    return store.append_tabs_with_typed_stack_snapshot(window_id, move(new_tab_urls),
        [&, snapshot_urls = move(snapshot_urls)](ReadonlySpan<SessionTabId> new_tab_ids, ReadonlySpan<LogicalTabIdentity> new_tab_identities,
            ReadonlySpan<SessionTabId> existing_tab_ids, ReadonlySpan<LogicalTabIdentity> existing_tab_identities,
            Optional<StringView> previous_snapshot) -> ErrorOr<String> {
            if (previous_snapshot.has_value())
                return Error::from_string_literal("Seed utility requires a fresh session window");
            if (existing_tab_identities.size() != existing_identities.size() || existing_tab_identities[0] != existing_identities[0])
                return Error::from_string_literal("Dashboard logical identity changed during seeding");
            return create_seed_stack_snapshot(window_id, mode, window_index, dashboard_url,
                new_tab_ids, new_tab_identities, existing_tab_ids, existing_tab_identities, snapshot_urls);
        });
}

static ErrorOr<SessionTabId> create_dashboard(SessionStore& store, SessionWindowId window_id, URL::URL const& dashboard_url)
{
    return store.tab_opened({ .window_id = window_id, .initial_url = dashboard_url, .insertion_index = {}, .is_active = SessionStore::IsActive::Yes });
}

static ErrorOr<void> seed_two_window_nested_topologies(SessionStore& store, StringView url_prefix, size_t tab_count)
{
    auto dashboard_url = URL::Parser::basic_parse("about:newtab"sv).release_value();
    for (size_t window_index = 0; window_index < 2; ++window_index) {
        auto window_id = TRY(store.window_opened());
        auto dashboard_id = TRY(create_dashboard(store, window_id, dashboard_url));
        Vector<URL::URL> urls;
        urls.ensure_capacity(tab_count - 1);
        for (size_t tab_index = 1; tab_index < tab_count; ++tab_index) {
            auto text = TRY(String::formatted("{}multi-{}-{}", url_prefix, window_index, tab_index));
            urls.append(URL::Parser::basic_parse(text).release_value());
        }
        TRY(append_seed_tabs(store, window_id, dashboard_id, dashboard_url, "multi"sv, window_index, move(urls)));
        store.active_tab_changed(dashboard_id);
    }
    return {};
}

// Fixture utility, not a shipping browser option. Refuse an existing directory,
// so a performance run cannot accidentally replace the user's session database.
ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    if (arguments.strings.size() != 5)
        return Error::from_string_literal("Usage: SeedQtTabSession NEW_DATA_DIRECTORY TAB_COUNT URL_PREFIX flat|stack|multi|root-stack-scale");
    auto count = arguments.strings[2].to_number<size_t>();
    if (!count.has_value() || *count < 2 || *count > 10000)
        return Error::from_string_literal("Fixture tab count must be between 2 and 10000");
    auto mode = arguments.strings[4];
    if (!mode.is_one_of("flat"sv, "stack"sv, "multi"sv, "root-stack-scale"sv))
        return Error::from_string_literal("Fixture mode must be flat, stack, multi or root-stack-scale");
    auto background = URL::Parser::basic_parse(arguments.strings[3]);
    if (!background.has_value() || !background->scheme().is_one_of("http"sv, "https"sv))
        return Error::from_string_literal("Fixture URL prefix must be HTTP(S)");

    Core::EventLoop loop;
    TRY(Core::System::mkdir(arguments.strings[1], 0700));
    auto database = TRY(Database::Database::create(ByteString(arguments.strings[1]), "Sessions"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
    TRY(SessionStore::migrate_schema(*database));
    auto store = TRY(SessionStore::create(*database));

    if (mode == "multi"sv) {
        TRY(seed_two_window_nested_topologies(*store, arguments.strings[3], *count));
        store->flush_dirty_state();
        store->mark_clean_exit();
        outln("Seeded two windows with colliding local nested stack IDs and {} tabs each", *count);
        return 0;
    }

    auto window_id = TRY(store->window_opened());
    auto dashboard_url = URL::Parser::basic_parse("about:newtab"sv).release_value();
    auto dashboard_id = TRY(create_dashboard(*store, window_id, dashboard_url));
    Vector<URL::URL> urls;
    urls.ensure_capacity(*count - 1);
    for (size_t i = 1; i < *count; ++i) {
        auto text = TRY(String::formatted("{}{}", arguments.strings[3], i));
        urls.append(URL::Parser::basic_parse(text).release_value());
    }
    auto ids = TRY(append_seed_tabs(*store, window_id, dashboard_id, dashboard_url, mode, 0, move(urls)));
    store->active_tab_changed(dashboard_id);
    store->flush_dirty_state();
    store->mark_clean_exit();
    outln("Seeded {} dormant records in {} topology", ids.size() + 1, mode);
    return 0;
}
