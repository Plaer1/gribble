/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/TabModel.h>
#include <UI/Qt/LogicalTabWidget.h>
#include <UI/Qt/TabStripView.h>

#include <QApplication>
#include <QStackedWidget>

using namespace WebView;

static URL::URL logical_tab_url()
{
    auto parsed = URL::Parser::basic_parse("https://logical-tab.test/"sv);
    VERIFY(parsed.has_value());
    return parsed.release_value();
}

TEST_CASE(logical_order_caches_all_leaves_without_per_tab_widgets)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1, .name = "Collapsed stack"_string, .collapsed = true }));
    Vector<TabModelRecord> records;
    records.ensure_capacity(3000);
    for (i64 id = 1; id <= 3000; ++id)
        records.append({ .id = id, .window_id = 1, .parent_stack = StackId { 10 }, .title = "Leaf"_string, .url = logical_tab_url(), .pinned = id == 1 || id == 3 });
    MUST(model.insert_tabs(move(records)));

    Ladybird::LogicalTabWidget widget(model, 1);
    EXPECT_EQ(widget.count(), 3000u);
    EXPECT_EQ(widget.live_host_count(), 0u);
    EXPECT_EQ(widget.live_page_stack().count(), 1);
    EXPECT_EQ(widget.live_toolbar_stack().count(), 0);
    EXPECT(widget.id_at_index(0) == Optional<SessionTabId> { 1 });
    EXPECT(widget.id_at_index(1) == Optional<SessionTabId> { 3 });
    EXPECT(widget.id_at_index(2) == Optional<SessionTabId> { 2 });
    EXPECT(widget.id_at_index(2999) == Optional<SessionTabId> { 3000 });
    EXPECT(widget.index_of(3) == Optional<size_t> { 1 });
    EXPECT_EQ(widget.record_for_id(20), model.tab(20));
    EXPECT(!widget.page_for_id(20));
    EXPECT(!widget.toolbar_for_id(20));

    MUST(model.set_pinned(4, true));
    EXPECT(widget.id_at_index(0) == Optional<SessionTabId> { 1 });
    EXPECT(widget.id_at_index(1) == Optional<SessionTabId> { 3 });
    EXPECT(widget.id_at_index(2) == Optional<SessionTabId> { 4 });
    EXPECT(widget.id_at_index(3) == Optional<SessionTabId> { 2 });
    EXPECT_EQ(widget.count(), 3000u);
    EXPECT_EQ(widget.live_host_count(), 0u);
}

TEST_CASE(live_host_attach_selection_detach_and_validation)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .url = logical_tab_url() },
        { .id = 2, .window_id = 1, .url = logical_tab_url() },
        { .id = 9, .window_id = 2, .url = logical_tab_url() },
    }));
    Ladybird::LogicalTabWidget widget(model, 1);
    Vector<SessionTabId> activation_requests;
    widget.set_on_activate([&](auto id) { activation_requests.append(id); });

    QWidget page_one;
    QWidget toolbar_one;
    QWidget page_two;
    QWidget toolbar_two;
    EXPECT(widget.preflight_live_host_attachment(9, page_two, toolbar_two).is_error());
    EXPECT(widget.preflight_live_host_attachment(1, page_one, page_one).is_error());
    EXPECT(widget.attach_live_host(9, page_two, toolbar_two).is_error());
    EXPECT(widget.attach_live_host(1, page_one, page_one).is_error());
    MUST(widget.attach_live_host(1, page_one, toolbar_one));
    EXPECT_EQ(widget.live_host_count(), 1u);
    EXPECT_EQ(widget.live_page_stack().count(), 2);
    EXPECT_EQ(widget.live_toolbar_stack().count(), 1);
    EXPECT(!widget.has_visible_host());
    EXPECT_EQ(widget.page_for_id(1), &page_one);
    EXPECT_EQ(widget.toolbar_for_id(1), &toolbar_one);

    EXPECT(widget.attach_live_host(1, page_two, toolbar_two).is_error());
    EXPECT(widget.attach_live_host(2, page_one, toolbar_two).is_error());
    EXPECT(widget.attach_live_host(2, page_two, page_two).is_error());
    EXPECT_EQ(widget.live_host_count(), 1u);

    widget.request_activation(1);
    widget.request_activation(9);
    EXPECT_EQ(activation_requests.size(), 1u);
    EXPECT_EQ(activation_requests[0], 1);
    EXPECT(!widget.current_tab_id().has_value());

    widget.set_current_tab(1);
    EXPECT(widget.current_tab_id() == Optional<SessionTabId> { 1 });
    EXPECT(widget.live_page_stack().currentWidget() == &page_one);
    EXPECT(widget.live_toolbar_stack().currentWidget() == &toolbar_one);
    widget.set_current_tab(2);
    EXPECT(widget.current_tab_id() == Optional<SessionTabId> { 2 });
    EXPECT(!widget.has_visible_host());
    EXPECT(!widget.live_toolbar_stack().isVisible());
    widget.set_current_tab(9);
    EXPECT(!widget.current_tab_id().has_value());
    EXPECT(!widget.has_visible_host());

    widget.set_current_tab(1);
    auto detached = widget.detach_live_host(1);
    ASSERT(detached.has_value());
    EXPECT_EQ(detached->page, &page_one);
    EXPECT_EQ(detached->toolbar, &toolbar_one);
    EXPECT(!page_one.parentWidget());
    EXPECT_EQ(toolbar_one.parentWidget(), &page_one);
    EXPECT_EQ(widget.live_host_count(), 0u);
    EXPECT_EQ(widget.live_page_stack().count(), 1);
    EXPECT(!widget.has_visible_host());
    EXPECT(!widget.detach_live_host(1).has_value());
}

TEST_CASE(detached_host_connections_do_not_detach_replacement_with_same_id)
{
    TabModel model;
    MUST(model.insert_tab({ .id = 1, .window_id = 1, .url = logical_tab_url() }));
    Ladybird::LogicalTabWidget widget(model, 1);
    auto* old_page = new QWidget;
    auto* old_toolbar = new QWidget;
    QPointer<QWidget> old_toolbar_lifetime = old_toolbar;
    MUST(widget.attach_live_host(1, *old_page, *old_toolbar));
    auto detached = widget.detach_live_host(1);
    ASSERT(detached.has_value());
    EXPECT(!old_page->isVisible());
    EXPECT(!old_toolbar->isVisible());

    QWidget replacement_page;
    QWidget replacement_toolbar;
    MUST(widget.attach_live_host(1, replacement_page, replacement_toolbar));
    delete old_page;
    EXPECT(!old_toolbar_lifetime);
    EXPECT_EQ(widget.live_host_count(), 1u);
    EXPECT_EQ(widget.page_for_id(1), &replacement_page);
    EXPECT_EQ(widget.toolbar_for_id(1), &replacement_toolbar);
}

TEST_CASE(attachment_rejects_ancestor_and_widgets_managed_by_other_stacks)
{
    TabModel model;
    MUST(model.insert_tab({ .id = 1, .window_id = 1, .url = logical_tab_url() }));
    QWidget parent_container;
    Ladybird::LogicalTabWidget first(model, 1, &parent_container);
    Ladybird::LogicalTabWidget second(model, 1);
    QWidget toolbar;
    EXPECT(first.attach_live_host(1, parent_container, toolbar).is_error());

    QStackedWidget foreign_stack;
    QWidget foreign_page;
    foreign_stack.addWidget(&foreign_page);
    QWidget another_toolbar;
    EXPECT(first.attach_live_host(1, foreign_page, another_toolbar).is_error());
    EXPECT_EQ(foreign_stack.indexOf(&foreign_page), 0);

    QWidget shared_page;
    QWidget shared_toolbar;
    MUST(first.attach_live_host(1, shared_page, shared_toolbar));
    EXPECT(second.preflight_live_host_attachment(1, shared_page, shared_toolbar).is_error());
    EXPECT(second.attach_live_host(1, shared_page, shared_toolbar).is_error());
    EXPECT_EQ(first.live_host_count(), 1u);
    EXPECT_EQ(second.live_host_count(), 0u);
    EXPECT(first.detach_live_host(1).has_value());
    MUST(second.attach_live_host(1, shared_page, shared_toolbar));
}

TEST_CASE(detached_live_host_preflight_allows_same_widgets_after_model_window_move)
{
    TabModel model;
    MUST(model.insert_tab({ .id = 1, .window_id = 1, .url = logical_tab_url() }));
    Ladybird::LogicalTabWidget source(model, 1);
    Ladybird::LogicalTabWidget target(model, 2);
    QWidget page;
    QWidget toolbar;
    MUST(source.attach_live_host(1, page, toolbar));

    auto detached = source.detach_live_host(1);
    ASSERT(detached.has_value());
    MUST(model.move_items({ ModelItemId::tab(1) }, 2, {}, 0));
    MUST(target.preflight_live_host_attachment(1, page, toolbar));
    MUST(target.attach_live_host(1, page, toolbar));
    EXPECT_EQ(source.live_host_count(), 0u);
    EXPECT_EQ(target.live_host_count(), 1u);
    EXPECT_EQ(target.page_for_id(1), &page);
    EXPECT_EQ(target.toolbar_for_id(1), &toolbar);
}

TEST_CASE(toolbar_stack_uses_attached_toolbar_size_hint)
{
    TabModel model;
    MUST(model.insert_tab({ .id = 1, .window_id = 1, .url = logical_tab_url() }));
    Ladybird::LogicalTabWidget widget(model, 1);
    QWidget page;
    QWidget toolbar;
    toolbar.setMinimumHeight(88);
    MUST(widget.attach_live_host(1, page, toolbar));
    widget.set_current_tab(1);
    widget.resize(800, 600);
    widget.show();
    QApplication::processEvents();
    EXPECT(widget.live_toolbar_stack().height() >= 88);
}

TEST_CASE(externally_destroyed_page_does_not_reparent_surviving_toolbar_under_it)
{
    TabModel model;
    MUST(model.insert_tab({ .id = 1, .window_id = 1, .url = logical_tab_url() }));
    Ladybird::LogicalTabWidget widget(model, 1);
    auto* page = new QWidget;
    auto* toolbar = new QWidget;
    QPointer<QWidget> page_lifetime = page;
    QPointer<QWidget> toolbar_lifetime = toolbar;
    MUST(widget.attach_live_host(1, *page, *toolbar));
    widget.set_current_tab(1);

    delete page;
    EXPECT(!page_lifetime);
    ASSERT(toolbar_lifetime);
    EXPECT(!toolbar->parentWidget());
    EXPECT(!toolbar->isVisible());
    EXPECT_EQ(widget.live_host_count(), 0u);
    EXPECT_EQ(widget.live_page_stack().count(), 1);
    EXPECT_EQ(widget.live_toolbar_stack().count(), 0);
    delete toolbar;
}

TEST_CASE(model_removal_and_cross_window_move_detach_hosts_without_selecting_survivors)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .url = logical_tab_url() },
        { .id = 2, .window_id = 1, .url = logical_tab_url() },
        { .id = 3, .window_id = 1, .url = logical_tab_url() },
    }));
    Ladybird::LogicalTabWidget widget(model, 1);
    QWidget page_one;
    QWidget toolbar_one;
    QWidget page_two;
    QWidget toolbar_two;
    QWidget page_three;
    QWidget toolbar_three;
    MUST(widget.attach_live_host(1, page_one, toolbar_one));
    MUST(widget.attach_live_host(2, page_two, toolbar_two));
    MUST(widget.attach_live_host(3, page_three, toolbar_three));
    widget.set_current_tab(1);

    MUST(model.move_items({ ModelItemId::tab(1) }, 2, {}, 0));
    EXPECT_EQ(widget.count(), 2u);
    EXPECT_EQ(widget.live_host_count(), 2u);
    EXPECT(!widget.current_tab_id().has_value());
    EXPECT(!widget.has_visible_host());
    EXPECT(!page_one.parentWidget());

    widget.set_current_tab(2);
    EXPECT(widget.live_page_stack().currentWidget() == &page_two);
    MUST(model.close_snapshot({ 2 }));
    EXPECT_EQ(widget.count(), 1u);
    EXPECT(widget.id_at_index(0) == Optional<SessionTabId> { 3 });
    EXPECT_EQ(widget.live_host_count(), 1u);
    EXPECT(!widget.current_tab_id().has_value());
    EXPECT(!widget.has_visible_host());
    EXPECT(widget.live_page_stack().indexOf(&page_three) > 0);
}

TEST_CASE(widget_unsubscribes_and_detaches_registry_owned_widgets_on_destruction)
{
    TabModel model;
    MUST(model.insert_tab({ .id = 1, .window_id = 1, .url = logical_tab_url() }));
    QPointer<QWidget> page;
    QPointer<QWidget> toolbar;
    {
        auto* widget = new Ladybird::LogicalTabWidget(model, 1);
        page = new QWidget;
        toolbar = new QWidget;
        MUST(widget->attach_live_host(1, *page, *toolbar));
        delete widget;
    }
    ASSERT(page);
    ASSERT(toolbar);
    EXPECT(!page->parentWidget());
    EXPECT_EQ(toolbar->parentWidget(), page.data());
    MUST(model.set_tab_metadata(1, "updated"_string, logical_tab_url()));
    EXPECT(page);
    delete page.data();
    EXPECT(!page);
    EXPECT(!toolbar);
}

TEST_CASE(horizontal_and_vertical_layouts_keep_strip_viewport_usable)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1, .name = "Group"_string }));
    MUST(model.insert_tab({ .id = 1, .window_id = 1, .parent_stack = StackId { 10 }, .url = logical_tab_url() }));
    Ladybird::LogicalTabWidget widget(model, 1);
    widget.resize(800, 600);
    widget.show();
    QApplication::processEvents();
    EXPECT(widget.tab_strip().primary_strip().viewport()->height() > 0);
    EXPECT(widget.live_page_stack().height() > widget.tab_strip().height());

    widget.set_mode(Ladybird::TabStackStrip::Mode::Vertical);
    QApplication::processEvents();
    EXPECT(widget.tab_strip().primary_strip().viewport()->height() > 100);
    EXPECT(widget.live_page_stack().width() > 0);
    EXPECT(widget.tab_strip().width() < widget.width());
}

TEST_CASE(vertical_position_moves_sidebar_without_changing_current_selection)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .url = logical_tab_url() },
        { .id = 2, .window_id = 1, .url = logical_tab_url() },
    }));
    Ladybird::LogicalTabWidget widget(model, 1);
    widget.resize(800, 600);
    widget.set_current_tab(2);
    widget.set_mode(Ladybird::TabStackStrip::Mode::Vertical);
    widget.set_vertical_position(Ladybird::LogicalTabWidget::VerticalPosition::Right);
    widget.show();
    QApplication::processEvents();
    EXPECT(widget.tab_strip().mapTo(&widget, QPoint {}).x() > widget.live_page_stack().mapTo(&widget, QPoint {}).x());
    EXPECT(widget.current_tab_id() == Optional<SessionTabId> { 2 });

    widget.set_vertical_position(Ladybird::LogicalTabWidget::VerticalPosition::Left);
    QApplication::processEvents();
    EXPECT(widget.tab_strip().mapTo(&widget, QPoint {}).x() < widget.live_page_stack().mapTo(&widget, QPoint {}).x());
    EXPECT(widget.current_tab_id() == Optional<SessionTabId> { 2 });
}
