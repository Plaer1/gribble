/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonValue.h>
#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/TabModelSnapshot.h>

using namespace WebView;

static URL::URL parse_url(StringView input)
{
    auto parsed = URL::Parser::basic_parse(input);
    VERIFY(parsed.has_value());
    return parsed.release_value();
}

TEST_CASE(round_trip_large_mixed_hierarchy_and_exact_ids)
{
    constexpr SessionWindowId window = 9'007'199'254'741'111;
    constexpr SessionTabId root_tab = 9'007'199'254'741'000;
    constexpr SessionTabId first_tab = 9'007'199'254'742'000;
    constexpr StackId outer { 9'007'199'254'740'100 };
    constexpr StackId inner { 9'007'199'254'740'101 };

    TabModel original;
    MUST(original.create_stack({ .id = outer, .window_id = window, .name = "Outer"_string, .color = "blue"_string, .collapsed = true, .keep_awake = true }));
    MUST(original.create_stack({ .id = inner, .window_id = window, .parent_stack = outer, .name = "Inner"_string, .color = "green"_string }));
    MUST(original.insert_tab({ .id = root_tab, .window_id = window, .url = parse_url("https://example.test/root"sv) }));

    Vector<TabModelRecord> records;
    records.ensure_capacity(3000);
    for (i64 index = 0; index < 3000; ++index) {
        auto lifecycle = TabLifecycle::Dormant;
        switch (index % 4) {
        case 0:
            lifecycle = TabLifecycle::Live;
            break;
        case 1:
            lifecycle = TabLifecycle::Loading;
            break;
        case 2:
            lifecycle = TabLifecycle::Hibernating;
            break;
        case 3:
            lifecycle = TabLifecycle::Hibernated;
            break;
        }
        records.append({
            .id = first_tab + index,
            .window_id = window,
            .parent_stack = index % 2 == 0 ? outer : inner,
            .title = "duplicate URL"_string,
            .url = parse_url("https://example.test/duplicate"sv),
            .pinned = index % 7 == 0,
            .keep_awake = index == 6,
            .lifecycle = lifecycle,
            .generation = index == 9 ? NumericLimits<u64>::max() : static_cast<u64>(index),
            .last_active = UnixDateTime::from_milliseconds_since_epoch(9'007'199'254'740'993),
        });
    }
    MUST(original.insert_tabs(move(records)));
    MUST(original.move_items({ ModelItemId::tab(root_tab) }, window, {}, 0, true));
    MUST(original.move_items({ ModelItemId::tab(first_tab) }, window, outer, 0, true));
    MUST(original.select_tab(root_tab));
    MUST(original.activate_tab(first_tab + 1));

    auto snapshot = MUST(TabModelSnapshot::capture(original, window));
    auto encoded = MUST(snapshot.encode());
    auto decoded = MUST(TabModelSnapshot::decode(encoded));
    auto restored = MUST(decoded.restore());

    EXPECT_EQ(restored.tab_count(), 3001u);
    EXPECT_EQ(restored.stack_count(), 2u);
    EXPECT_EQ(restored.children(window), original.children(window));
    EXPECT_EQ(restored.children(window, outer), original.children(window, outer));
    EXPECT_EQ(restored.children(window, inner), original.children(window, inner));
    EXPECT_EQ(restored.descendant_count(outer), 3000u);
    EXPECT_EQ(restored.descendant_count(inner), 1500u);
    EXPECT_EQ(restored.selected_tab(window).value(), root_tab);
    EXPECT_EQ(restored.active_tab(window).value(), first_tab + 1);
    EXPECT_EQ(restored.stack(outer)->last_active_tab.value(), first_tab + 1);
    EXPECT_EQ(restored.stack(inner)->last_active_tab.value(), first_tab + 1);
    EXPECT(restored.stack(outer)->collapsed);
    EXPECT(restored.stack(outer)->keep_awake);
    EXPECT(restored.tab(first_tab + 6)->keep_awake);
    EXPECT(restored.tab(first_tab)->pinned);
    EXPECT_EQ(restored.tab(first_tab)->url, restored.tab(first_tab + 2)->url);
    EXPECT_EQ(restored.tab(first_tab + 9)->generation, NumericLimits<u64>::max());
    EXPECT_EQ(restored.tab(first_tab + 9)->last_active.milliseconds_since_epoch(), 9'007'199'254'740'993);
    EXPECT_EQ(restored.tab(first_tab)->lifecycle, TabLifecycle::Dormant);
    EXPECT_EQ(restored.tab(first_tab + 1)->lifecycle, TabLifecycle::Dormant);
    EXPECT_EQ(restored.tab(first_tab + 2)->lifecycle, TabLifecycle::Dormant);
    EXPECT_EQ(restored.tab(first_tab + 3)->lifecycle, TabLifecycle::Hibernated);
}

static StringView simple_snapshot = R"({"version":1,"window":"1","children":[{"type":"tab","id":"2"}],"tabs":[{"id":"2","window":"1","title":"t","url":"https://example.test/","pinned":false,"keepAwake":false,"lifecycle":"live","generation":"0","lastActive":"0"}],"stacks":[]})"sv;

TEST_CASE(malformed_duplicate_cycle_url_window_and_depth_are_rejected)
{
    EXPECT(TabModelSnapshot::decode("{"sv).is_error());
    EXPECT(TabModelSnapshot::decode(R"({"version":1,"window":"1","children":[],"tabs":[],"stacks":[{"id":"10","window":"1","parent":"11","name":"a","color":"","collapsed":false,"keepAwake":false,"children":[{"type":"stack","id":"11"}]},{"id":"11","window":"1","parent":"10","name":"b","color":"","collapsed":false,"keepAwake":false,"children":[{"type":"stack","id":"10"}]}]})"sv).is_error());
    EXPECT(TabModelSnapshot::decode(R"({"version":1,"window":"1","children":[{"type":"tab","id":"2"},{"type":"tab","id":"2"}],"tabs":[{"id":"2","window":"1","title":"t","url":"https://example.test/","pinned":false,"keepAwake":false,"lifecycle":"dormant","generation":"0","lastActive":"0"},{"id":"2","window":"1","title":"t","url":"https://example.test/","pinned":false,"keepAwake":false,"lifecycle":"dormant","generation":"0","lastActive":"0"}],"stacks":[]})"sv).is_error());
    EXPECT(TabModelSnapshot::decode(R"({"version":1,"window":"1","children":[{"type":"tab","id":"2"}],"tabs":[{"id":"2","window":"2","title":"t","url":"https://example.test/","pinned":false,"keepAwake":false,"lifecycle":"dormant","generation":"0","lastActive":"0"}],"stacks":[]})"sv).is_error());
    EXPECT(TabModelSnapshot::decode(R"({"version":1,"window":"1","children":[{"type":"tab","id":"2"}],"tabs":[{"id":"2","window":"1","title":"t","url":"https://example.test/","pinned":false,"keepAwake":false,"lifecycle":"running","generation":"0","lastActive":"0"}],"stacks":[]})"sv).is_error());
    EXPECT(TabModelSnapshot::decode(R"({"version":1,"window":"1","children":[{"type":"tab","id":"2"}],"tabs":[{"id":"2","window":"1","title":"t","url":"http://[broken","pinned":false,"keepAwake":false,"lifecycle":"dormant","generation":"0","lastActive":"0"}],"stacks":[]})"sv).is_error());

    StringBuilder deep_json;
    for (size_t i = 0; i < TabModelSnapshot::maximum_depth + 1; ++i)
        deep_json.append('[');
    for (size_t i = 0; i < TabModelSnapshot::maximum_depth + 1; ++i)
        deep_json.append(']');
    EXPECT(TabModelSnapshot::decode(MUST(deep_json.to_string())).is_error());
}

TEST_CASE(restore_returns_candidate_and_normalizes_unsafe_states)
{
    auto parsed = MUST(TabModelSnapshot::decode(simple_snapshot));
    auto restored = MUST(parsed.restore());
    EXPECT_EQ(restored.tab(2)->lifecycle, TabLifecycle::Dormant);

    TabModel existing;
    MUST(existing.insert_tab({ .id = 99, .window_id = 9, .url = parse_url("https://unchanged.test/"sv) }));
    auto invalid = parsed;
    invalid.tabs[0].record.id = -1;
    EXPECT(invalid.restore().is_error());
    EXPECT_EQ(existing.tab_count(), 1u);
    EXPECT(existing.tab(99));
}

TEST_CASE(canonical_identifiers_reject_precision_loss_and_overflow)
{
    EXPECT(TabModelSnapshot::decode(R"({"version":1,"window":"01","children":[],"tabs":[],"stacks":[]})"sv).is_error());
    EXPECT(TabModelSnapshot::decode(R"({"version":1,"window":"9223372036854775808","children":[],"tabs":[],"stacks":[]})"sv).is_error());
}
