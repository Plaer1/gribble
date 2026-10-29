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
#include <LibWebView/SessionStore.h>
#include <LibWebView/TabModelSnapshot.h>

static ErrorOr<void> seed_two_window_nested_topologies(WebView::SessionStore& store, StringView url_prefix, size_t tab_count)
{
    auto dashboard_url = URL::Parser::basic_parse("about:newtab"sv).release_value();
    for (size_t window_index = 0; window_index < 2; ++window_index) {
        auto window = TRY(store.window_opened());
        auto dashboard_id = TRY(store.tab_opened({ .window_id = window, .initial_url = dashboard_url, .insertion_index = {}, .is_active = WebView::SessionStore::IsActive::Yes }));
        Vector<URL::URL> urls;
        urls.ensure_capacity(tab_count - 1);
        for (size_t tab_index = 1; tab_index < tab_count; ++tab_index) {
            auto text = TRY(String::formatted("{}multi-{}-{}", url_prefix, window_index, tab_index));
            urls.append(URL::Parser::basic_parse(text).release_value());
        }

        TRY(store.append_tabs_with_model_snapshot(window, move(urls), [&](ReadonlySpan<WebView::SessionTabId> new_ids) -> ErrorOr<String> {
            WebView::TabModel model;
            Vector<Variant<WebView::TabModelStack, WebView::TabModelRecord>> items;
            WebView::StackId root_stack { 1 };
            WebView::StackId nested_stack { 2 };
            items.append(WebView::TabModelStack { .id = root_stack, .window_id = window, .name = window_index == 0 ? "First window root"_string : "Second window root"_string });

            auto dashboard_parent = window_index == 0 ? nested_stack : root_stack;
            if (window_index == 0)
                items.append(WebView::TabModelStack { .id = nested_stack, .window_id = window, .parent_stack = root_stack, .name = "First window nested"_string });
            items.append(WebView::TabModelRecord { .id = dashboard_id, .window_id = window, .parent_stack = dashboard_parent, .title = "Dashboard"_string, .url = dashboard_url });
            if (window_index == 1)
                items.append(WebView::TabModelStack { .id = nested_stack, .window_id = window, .parent_stack = root_stack, .name = "Second window nested"_string });

            for (size_t i = 0; i < new_ids.size(); ++i) {
                items.append(WebView::TabModelRecord {
                    .id = new_ids[i],
                    .window_id = window,
                    .parent_stack = nested_stack,
                    .title = TRY(String::formatted("Window {} fixture tab {}", window_index, i)),
                    .url = URL::Parser::basic_parse(TRY(String::formatted("{}multi-{}-{}", url_prefix, window_index, i + 1))).release_value(),
                });
            }

            TRY(model.insert_tree(move(items)));
            TRY(model.restore_window_state(window, dashboard_id, dashboard_id));
            return TRY(WebView::TabModelSnapshot::capture(model, window)).encode();
        }));
        store.active_tab_changed(dashboard_id);
    }
    return {};
}

// Fixture utility, not a shipping browser option. Refuse an existing directory,
// so a performance run cannot accidentally replace the user's session database.
ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    if (arguments.strings.size() != 5)
        return Error::from_string_literal("Usage: SeedQtTabSession NEW_DATA_DIRECTORY TAB_COUNT URL_PREFIX flat|stack|multi");
    auto count = arguments.strings[2].to_number<size_t>();
    if (!count.has_value() || *count < 2 || *count > 10000)
        return Error::from_string_literal("Fixture tab count must be between 2 and 10000");
    auto mode = arguments.strings[4];
    if (!mode.is_one_of("flat"sv, "stack"sv, "multi"sv))
        return Error::from_string_literal("Fixture mode must be flat, stack or multi");
    auto background = URL::Parser::basic_parse(arguments.strings[3]);
    if (!background.has_value() || !background->scheme().is_one_of("http"sv, "https"sv))
        return Error::from_string_literal("Fixture URL prefix must be HTTP(S)");

    Core::EventLoop loop;
    TRY(Core::System::mkdir(arguments.strings[1], 0700));
    auto database = TRY(Database::Database::create(ByteString(arguments.strings[1]), "Sessions"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
    TRY(WebView::SessionStore::migrate_schema(*database));
    auto store = TRY(WebView::SessionStore::create(*database));
    if (mode == "multi"sv) {
        TRY(seed_two_window_nested_topologies(*store, arguments.strings[3], *count));
        store->flush_dirty_state();
        store->mark_clean_exit();
        outln("Seeded two windows with colliding local nested stack IDs and {} tabs each", *count);
        return 0;
    }
    auto window = TRY(store->window_opened());
    auto dashboard_url = URL::Parser::basic_parse("about:newtab"sv).release_value();
    auto dashboard_id = TRY(store->tab_opened({ .window_id = window, .initial_url = dashboard_url, .insertion_index = {}, .is_active = WebView::SessionStore::IsActive::Yes }));
    Vector<URL::URL> urls;
    urls.ensure_capacity(*count - 1);
    for (size_t i = 1; i < *count; ++i) {
        auto text = TRY(String::formatted("{}{}", arguments.strings[3], i));
        urls.append(URL::Parser::basic_parse(text).release_value());
    }
    auto ids = TRY(store->append_tabs_with_model_snapshot(window, urls, [&](ReadonlySpan<WebView::SessionTabId> ids) -> ErrorOr<String> {
        WebView::TabModel model;
        Vector<Variant<WebView::TabModelStack, WebView::TabModelRecord>> items;
        Optional<WebView::StackId> parent;
        if (mode == "stack"sv) {
            parent = WebView::StackId { 1 };
            items.append(WebView::TabModelStack { .id = *parent, .window_id = window, .name = "Three thousand tabs"_string });
        }
        items.append(WebView::TabModelRecord { .id = dashboard_id, .window_id = window, .parent_stack = parent, .title = "Dashboard"_string, .url = dashboard_url });
        for (size_t i = 0; i < ids.size(); ++i) {
            items.append(WebView::TabModelRecord {
                .id = ids[i],
                .window_id = window,
                .parent_stack = parent,
                .title = TRY(String::formatted("Fixture tab {}", i)),
                .url = urls[i],
            });
        }
        TRY(model.insert_tree(move(items)));
        TRY(model.restore_window_state(window, dashboard_id, dashboard_id));
        return TRY(WebView::TabModelSnapshot::capture(model, window)).encode();
    }));
    store->active_tab_changed(dashboard_id);
    store->flush_dirty_state();
    store->mark_clean_exit();
    outln("Seeded {} dormant records in {} topology", ids.size() + 1, mode);
    return 0;
}
