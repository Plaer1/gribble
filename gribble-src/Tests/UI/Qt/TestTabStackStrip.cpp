/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/TabModel.h>
#include <UI/Qt/TabStackStrip.h>
#include <UI/Qt/TabStripView.h>
#include <UI/Qt/TabWindowDragRegistry.h>

#include <QApplication>
#include <QAbstractScrollArea>
#include <QHBoxLayout>
#include <QEventLoop>
#include <QImage>
#include <QIcon>
#include <QPixmap>
#include <QLabel>
#include <QPointer>
#include <QMouseEvent>
#include <QMimeData>
#include <QScrollBar>
#include <QSizePolicy>
#include <QTimer>
#include <QToolButton>
#include <QObject>

using namespace WebView;

static Optional<QPoint> position_of_item(Ladybird::TabStripView&, ModelItemId, bool vertical = false);
static void wait_for_qt_timers(int duration_ms);

namespace Ladybird {
class TabStripViewTestAccess {
public:
    static Optional<size_t> index_of(TabStripView const& view, ModelItemId item)
    {
        return view.index_of(item);
    }

    static QRect close_button_rect(TabStripView const& view, size_t index)
    {
        return view.close_button_rect(index);
    }

    static QRect audio_button_rect(TabStripView const& view, size_t index)
    {
        return view.audio_button_rect(index);
    }

    static bool dispatch(TabStripView& target, QObject const* source, QMimeData const& mime, QPoint global_position, Optional<ModelItemId> item, bool is_drop)
    {
        return target.dispatch_native_drag_payload(source, mime, global_position, item, is_drop);
    }
};
}

static URL::URL stack_strip_url()
{
    auto parsed = URL::Parser::basic_parse("https://stack-strip.test/"sv);
    VERIFY(parsed.has_value());
    return parsed.release_value();
}


TEST_CASE(nested_projection_audio_provider_toggles_exact_leaf_without_activation)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 91 }, .window_id = 1, .name = "Audio stack"_string }));
    MUST(model.insert_tab({ .id = 92, .window_id = 1, .parent_stack = StackId { 91 }, .title = "Silent sibling"_string, .url = stack_strip_url(), .lifecycle = TabLifecycle::Live }));
    MUST(model.insert_tab({ .id = 93, .window_id = 1, .parent_stack = StackId { 91 }, .title = "Muted audio"_string, .url = stack_strip_url(), .lifecycle = TabLifecycle::Live }));

    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(480, 180);
    strip.show();
    strip.set_current_tab(93);
    QPixmap icon_pixmap(16, 16);
    icon_pixmap.fill(Qt::darkGreen);
    size_t provider_requests = 0;
    strip.set_audio_provider([&](SessionTabId id) -> Optional<Ladybird::TabStripView::AudioState> {
        ++provider_requests;
        if (id != 93)
            return {};
        return Ladybird::TabStripView::AudioState { .icon = QIcon(icon_pixmap), .tooltip = QStringLiteral("Muted by policy"), .accessible_state = QStringLiteral("Muted") };
    });
    SessionTabId toggled = 0;
    size_t activations = 0;
    strip.set_on_audio_toggle([&](SessionTabId id) { toggled = id; });
    strip.set_on_activate([&](SessionTabId) { ++activations; });
    QApplication::processEvents();

    Ladybird::TabStripView* child_row = nullptr;
    Optional<size_t> index;
    for (auto* projection : strip.visible_projection_views()) {
        auto maybe_index = Ladybird::TabStripViewTestAccess::index_of(*projection, ModelItemId::tab(93));
        if (maybe_index.has_value()) {
            child_row = projection;
            index = maybe_index;
            break;
        }
    }
    ASSERT(child_row && index.has_value());
    // Selecting a nested tab reveals the secondary row with its normal extent animation.
    // Wait until the viewport can receive the synthetic click instead of sending it into
    // the partially expanded row.
    wait_for_qt_timers(240);
    EXPECT(child_row->height() >= 36);
    auto point = Ladybird::TabStripViewTestAccess::audio_button_rect(*child_row, index.value()).center();
    auto global = child_row->viewport()->mapToGlobal(point);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(point), QPointF(point), QPointF(global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(child_row->viewport(), &press);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(point), QPointF(point), QPointF(global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(child_row->viewport(), &release);

    EXPECT(provider_requests > 0);
    EXPECT_EQ(toggled, 93u);
    EXPECT_EQ(activations, 0u);
    EXPECT(strip.current_tab() == Optional<SessionTabId> { 93 });
}

TEST_CASE(native_cross_window_drag_ticket_is_process_local_one_shot_and_session_bound)
{
    auto& registry = Ladybird::TabWindowDragRegistry::the();
    QObject source_owner;
    auto ticket = MUST(registry.begin(source_owner, 71, 12, ModelItemId::tab(44)));
    EXPECT(!ticket.nonce.is_empty());
    EXPECT_EQ(registry.pending_count(), 1u);

    bool validator_called = false;
    auto foreign_session = registry.consume(ticket, 72, [&](QObject&, auto, auto) {
        validator_called = true;
        return true;
    });
    EXPECT(!foreign_session.has_value());
    EXPECT(!validator_called);
    EXPECT(!registry.consume(ticket, 71, [](QObject&, auto, auto) { return true; }).has_value());
    EXPECT_EQ(registry.pending_count(), 0u);

    auto valid_ticket = MUST(registry.begin(source_owner, 71, 12, ModelItemId::tab(45)));
    auto resolved = registry.consume(valid_ticket, 71, [&](QObject& owner, auto window, auto item) {
        validator_called = &owner == &source_owner && window == 12 && item == ModelItemId::tab(45);
        return validator_called;
    });
    EXPECT(resolved.has_value());
    if (resolved.has_value()) {
        EXPECT(resolved->owner.data() == &source_owner);
        EXPECT_EQ(resolved->session_id, 71u);
        EXPECT_EQ(resolved->window_id, 12u);
        EXPECT_EQ(resolved->item, ModelItemId::tab(45));
    }
    EXPECT(validator_called);
    EXPECT(!registry.consume(valid_ticket, 71, [](QObject&, auto, auto) { return true; }).has_value());
}

TEST_CASE(native_cross_window_drag_ticket_rejects_stale_source_and_cleans_up)
{
    auto& registry = Ladybird::TabWindowDragRegistry::the();
    QObject source_owner;
    auto stale_ticket = MUST(registry.begin(source_owner, 81, 22, ModelItemId::tab(54)));
    auto rejected = registry.consume(stale_ticket, 81, [](QObject&, auto, auto) { return false; });
    EXPECT(!rejected.has_value());
    EXPECT_EQ(registry.pending_count(), 0u);

    auto canceled_ticket = MUST(registry.begin(source_owner, 81, 22, ModelItemId::tab(55)));
    registry.cancel(canceled_ticket);
    EXPECT_EQ(registry.pending_count(), 0u);
    EXPECT(!registry.consume(canceled_ticket, 81, [](QObject&, auto, auto) { return true; }).has_value());

    auto* expiring_owner = new QObject;
    auto expiring_ticket = MUST(registry.begin(*expiring_owner, 81, 22, ModelItemId::tab(56)));
    delete expiring_owner;
    EXPECT_EQ(registry.pending_count(), 0u);
    EXPECT(!registry.consume(expiring_ticket, 81, [](QObject&, auto, auto) { return true; }).has_value());

    EXPECT(registry.begin(source_owner, 0, 22, ModelItemId::tab(57)).is_error());
    EXPECT(registry.begin(source_owner, 81, 0, ModelItemId::tab(57)).is_error());
    EXPECT(registry.begin(source_owner, 81, 22, ModelItemId::tab(0)).is_error());
}

TEST_CASE(native_cross_window_drag_ticket_expiry_recovers_capacity)
{
    Ladybird::TabWindowDragRegistry registry(1, 1);
    QObject source_owner;
    auto expired_ticket = MUST(registry.begin(source_owner, 91, 32, ModelItemId::tab(64)));
    EXPECT(registry.begin(source_owner, 91, 32, ModelItemId::tab(65)).is_error());

    QEventLoop wait;
    QTimer::singleShot(5, &wait, &QEventLoop::quit);
    wait.exec();

    auto fresh_ticket = registry.begin(source_owner, 91, 32, ModelItemId::tab(65));
    EXPECT(!fresh_ticket.is_error());
    EXPECT(!registry.consume(expired_ticket, 91, [](QObject&, auto, auto) { return true; }).has_value());
    if (!fresh_ticket.is_error())
        registry.cancel(fresh_ticket.value());
    EXPECT_EQ(registry.pending_count(), 0u);
}

TEST_CASE(native_cross_window_drag_ticket_preserves_root_stack_identity)
{
    Ladybird::TabWindowDragRegistry registry(60'000, 4);
    QObject source_owner;
    auto ticket = MUST(registry.begin(source_owner, 92, 33, ModelItemId::stack({ 66 })));
    auto source = registry.consume(ticket, 92, [&](QObject& owner, SessionWindowId window, ModelItemId item) {
        return &owner == &source_owner && window == 33 && item == ModelItemId::stack({ 66 });
    });
    ASSERT(source.has_value());
    EXPECT_EQ(source->item, ModelItemId::stack({ 66 }));
}

TEST_CASE(native_drag_event_adapter_uses_registry_for_same_window_drop)
{
    TabModel model;
    Vector<TabModelRecord> tabs;
    tabs.append({ .id = 901, .window_id = 1, .title = "source"_string, .url = stack_strip_url() });
    tabs.append({ .id = 902, .window_id = 1, .title = "target"_string, .url = stack_strip_url() });
    MUST(model.insert_tabs(move(tabs)));
    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(500, 100);
    strip.show();
    QApplication::processEvents();

    auto& registry = Ladybird::TabWindowDragRegistry::the();
    Optional<Ladybird::TabWindowDragRegistry::Ticket> ticket;
    ticket = MUST(registry.begin(strip, 9001, 1, ModelItemId::tab(901)));
    strip.set_native_drag_callbacks(
        [&](ModelItemId item) -> Optional<String> {
            return item == ModelItemId::tab(901) && ticket.has_value() ? Optional<String> { ticket->nonce } : Optional<String> {};
        },
        [&](StringView nonce, bool consume) -> Optional<Ladybird::TabWindowDragRegistry::Source> {
            auto parsed = String::from_utf8(nonce);
            if (parsed.is_error())
                return {};
            auto const& selected_ticket = parsed.release_value();
            Ladybird::TabWindowDragRegistry::Ticket registry_ticket { selected_ticket };
            auto validator = [&](QObject& owner, SessionWindowId window, ModelItemId item) { return &owner == &strip && window == 1 && (item == ModelItemId::tab(901) || item == ModelItemId::tab(902)); };
            if (consume)
                return registry.consume(registry_ticket, 9001, move(validator));
            return registry.inspect(registry_ticket, 9001, move(validator));
        }, {}, {});
    size_t drops = 0;
    strip.set_on_drop_requested([&](auto const& intent) {
        ++drops;
        EXPECT_EQ(intent.kind, Ladybird::TabStackDragIntent::DropKind::Reorder);
        EXPECT_EQ(intent.source, ModelItemId::tab(901));
        EXPECT_EQ(intent.target, ModelItemId::tab(902));
    });

    auto& source_view = strip.primary_strip();
    auto source_position = position_of_item(source_view, ModelItemId::tab(901));
    auto target_position = position_of_item(source_view, ModelItemId::tab(902));
    ASSERT(source_position.has_value());
    ASSERT(target_position.has_value());
    auto source_global = source_view.viewport()->mapToGlobal(*source_position);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(*source_position), QPointF(*source_position), QPointF(source_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(source_view.viewport(), &press);
    auto moved_position = *source_position + QPoint { 10, 0 };
    auto moved_global = source_view.viewport()->mapToGlobal(moved_position);
    QMouseEvent move_event(QEvent::MouseMove, QPointF(moved_position), QPointF(moved_position), QPointF(moved_global), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(source_view.viewport(), &move_event);
    ASSERT(ticket.has_value());

    QMimeData mime;
    auto bytes = ticket->nonce.bytes();
    mime.setData("application/x-ladybird-tab-drag", QByteArray(reinterpret_cast<char const*>(bytes.data()), static_cast<qsizetype>(bytes.size())));
    auto target_global = source_view.viewport()->mapToGlobal(*target_position);
    EXPECT(Ladybird::TabStripViewTestAccess::dispatch(source_view, &source_view, mime, target_global, ModelItemId::tab(902), true));
    EXPECT_EQ(drops, 1u);
    EXPECT_EQ(registry.pending_count(), 0u);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(moved_position), QPointF(moved_position), QPointF(moved_global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(source_view.viewport(), &release);
}

TEST_CASE(native_drag_event_adapter_rejects_foreign_widget_and_cross_routes_primary)
{
    TabModel model;
    Vector<TabModelRecord> tabs;
    tabs.append({ .id = 911, .window_id = 1, .title = "source"_string, .url = stack_strip_url() });
    tabs.append({ .id = 912, .window_id = 2, .title = "target"_string, .url = stack_strip_url() });
    MUST(model.insert_tabs(move(tabs)));
    Ladybird::TabStackStrip source_strip(model, 1);
    Ladybird::TabStackStrip target_strip(model, 2);
    source_strip.resize(400, 100);
    target_strip.resize(400, 100);
    source_strip.show();
    target_strip.show();
    QApplication::processEvents();
    auto& registry = Ladybird::TabWindowDragRegistry::the();
    auto ticket = MUST(registry.begin(source_strip, 9002, 1, ModelItemId::tab(911)));
    size_t cross_checks = 0;
    target_strip.set_native_drag_callbacks({},
        [&](StringView nonce, bool consume) -> Optional<Ladybird::TabWindowDragRegistry::Source> {
            auto parsed = String::from_utf8(nonce);
            if (parsed.is_error())
                return {};
            Ladybird::TabWindowDragRegistry::Ticket key { parsed.release_value() };
            auto validator = [&](QObject& owner, SessionWindowId window, ModelItemId item) { return &owner == &source_strip && window == 1 && item == ModelItemId::tab(911); };
            if (consume)
                return registry.consume(key, 9002, move(validator));
            return registry.inspect(key, 9002, move(validator));
        },
        [&](auto const& source, QPoint, bool is_primary, bool is_drop) {
            ++cross_checks;
            return source.owner.data() == &source_strip && source.item == ModelItemId::tab(911) && is_primary && is_drop;
        }, {});

    QMimeData mime;
    auto bytes = ticket.nonce.bytes();
    mime.setData("application/x-ladybird-tab-drag", QByteArray(reinterpret_cast<char const*>(bytes.data()), static_cast<qsizetype>(bytes.size())));
    auto& target_view = target_strip.primary_strip();
    auto target_position = position_of_item(target_view, ModelItemId::tab(912));
    ASSERT(target_position.has_value());
    auto global = target_view.viewport()->mapToGlobal(*target_position);
    EXPECT(!Ladybird::TabStripViewTestAccess::dispatch(target_view, &target_strip, mime, global, ModelItemId::tab(912), true));
    EXPECT(Ladybird::TabStripViewTestAccess::dispatch(target_view, &source_strip.primary_strip(), mime, global, ModelItemId::tab(912), true));
    EXPECT_EQ(cross_checks, 1u);
    EXPECT_EQ(registry.pending_count(), 0u);
}

TEST_CASE(native_same_window_adapter_preserves_dwell_group_and_ungrab_cancellation)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 920 }, .window_id = 1, .name = "target"_string }));
    MUST(model.insert_tabs({
        { .id = 921, .window_id = 1, .parent_stack = StackId { 920 }, .url = stack_strip_url() },
        { .id = 922, .window_id = 1, .title = "source"_string, .url = stack_strip_url() },
    }));
    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(500, 120);
    strip.show();
    QApplication::processEvents();
    auto& registry = Ladybird::TabWindowDragRegistry::the();
    Optional<Ladybird::TabWindowDragRegistry::Ticket> ticket;
    auto set_ticket = [&] {
        if (ticket.has_value())
            registry.cancel(ticket.value());
        ticket = MUST(registry.begin(strip, 9201, 1, ModelItemId::tab(922)));
    };
    set_ticket();
    strip.set_native_drag_callbacks(
        [&](ModelItemId item) -> Optional<String> { return item == ModelItemId::tab(922) ? Optional<String> { ticket->nonce } : Optional<String> {}; },
        [&](StringView nonce, bool consume) -> Optional<Ladybird::TabWindowDragRegistry::Source> {
            auto parsed = String::from_utf8(nonce);
            if (parsed.is_error())
                return {};
            Ladybird::TabWindowDragRegistry::Ticket key { parsed.release_value() };
            auto validator = [&](QObject& owner, SessionWindowId window, ModelItemId item) { return &owner == &strip && window == 1 && item == ModelItemId::tab(922); };
            if (consume)
                return registry.consume(key, 9201, move(validator));
            return registry.inspect(key, 9201, move(validator));
        }, {}, {});
    Optional<Ladybird::TabStackDragIntent::DropIntent> received;
    strip.set_on_drop_requested([&](auto const& intent) { received = intent; });

    auto& view = strip.primary_strip();
    auto source_position = position_of_item(view, ModelItemId::tab(922));
    auto target_position = position_of_item(view, ModelItemId::stack({ 920 }));
    ASSERT(source_position.has_value());
    ASSERT(target_position.has_value());
    auto global_for = [&](QPoint point) { return view.viewport()->mapToGlobal(point); };
    auto source_global = global_for(*source_position);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(*source_position), QPointF(*source_position), QPointF(source_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &press);
    auto threshold_position = *source_position + QPoint { 10, 0 };
    auto threshold_global = global_for(threshold_position);
    QMouseEvent threshold_move(QEvent::MouseMove, QPointF(threshold_position), QPointF(threshold_position), QPointF(threshold_global), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &threshold_move);
    auto target_rect = view.item_rect_global(ModelItemId::stack({ 920 }));
    ASSERT(target_rect.has_value());
    auto target_global = target_rect->center();
    QMimeData mime;
    auto nonce_bytes = ticket->nonce.bytes();
    mime.setData("application/x-ladybird-tab-drag", QByteArray(reinterpret_cast<char const*>(nonce_bytes.data()), static_cast<qsizetype>(nonce_bytes.size())));
    EXPECT(Ladybird::TabStripViewTestAccess::dispatch(view, &view, mime, target_global, ModelItemId::stack({ 920 }), false));
    wait_for_qt_timers(500);
    EXPECT(view.drag_feedback_item() == Optional<ModelItemId> { ModelItemId::stack({ 920 }) });
    EXPECT(view.drag_feedback() == Optional<Ladybird::TabStripView::DragFeedback> { Ladybird::TabStripView::DragFeedback::Group });
    EXPECT(Ladybird::TabStripViewTestAccess::dispatch(view, &view, mime, target_global, ModelItemId::stack({ 920 }), true));
    ASSERT(received.has_value());
    EXPECT_EQ(received->kind, Ladybird::TabStackDragIntent::DropKind::Group);
    EXPECT_EQ(received->source, ModelItemId::tab(922));
    EXPECT_EQ(received->target, ModelItemId::stack({ 920 }));
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(threshold_position), QPointF(threshold_position), QPointF(threshold_global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &release);

    received.clear();
    set_ticket();
    source_position = position_of_item(view, ModelItemId::tab(922));
    ASSERT(source_position.has_value());
    source_global = global_for(*source_position);
    QMouseEvent second_press(QEvent::MouseButtonPress, QPointF(*source_position), QPointF(*source_position), QPointF(source_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &second_press);
    QMouseEvent second_move(QEvent::MouseMove, QPointF(threshold_position), QPointF(threshold_position), QPointF(threshold_global), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &second_move);
    nonce_bytes = ticket->nonce.bytes();
    mime.setData("application/x-ladybird-tab-drag", QByteArray(reinterpret_cast<char const*>(nonce_bytes.data()), static_cast<qsizetype>(nonce_bytes.size())));
    EXPECT(Ladybird::TabStripViewTestAccess::dispatch(view, &view, mime, target_global, ModelItemId::stack({ 920 }), false));
    QEvent ungrab(QEvent::UngrabMouse);
    QApplication::sendEvent(view.viewport(), &ungrab);
    EXPECT(!view.drag_feedback_item().has_value());
    wait_for_qt_timers(500);
    EXPECT(!view.drag_feedback_item().has_value());
    EXPECT(!received.has_value());
    registry.cancel(ticket.value());
}

TEST_CASE(native_same_window_adapter_drives_shared_autoscroll_and_stops_on_cancel)
{
    TabModel model;
    Vector<TabModelRecord> tabs;
    for (i64 id = 1; id <= 250; ++id)
        tabs.append({ .id = id, .window_id = 1, .url = stack_strip_url() });
    MUST(model.insert_tabs(move(tabs)));
    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(180, 130);
    strip.set_mode(Ladybird::TabStackStrip::Mode::Vertical);
    strip.show();
    QApplication::processEvents();
    auto& registry = Ladybird::TabWindowDragRegistry::the();
    auto ticket = MUST(registry.begin(strip, 9202, 1, ModelItemId::tab(1)));
    strip.set_native_drag_callbacks(
        [](ModelItemId item) -> Optional<String> { return item == ModelItemId::tab(1) ? "unused"_string : Optional<String> {}; },
        [&](StringView nonce, bool consume) -> Optional<Ladybird::TabWindowDragRegistry::Source> {
            auto parsed = String::from_utf8(nonce);
            if (parsed.is_error())
                return {};
            Ladybird::TabWindowDragRegistry::Ticket key { parsed.release_value() };
            auto validator = [&](QObject& owner, SessionWindowId window, ModelItemId item) { return &owner == &strip && window == 1 && item == ModelItemId::tab(1); };
            if (consume)
                return registry.consume(key, 9202, move(validator));
            return registry.inspect(key, 9202, move(validator));
        }, {}, {});
    auto& view = strip.primary_strip();
    auto source_position = position_of_item(view, ModelItemId::tab(1), true);
    ASSERT(source_position.has_value());
    auto* viewport = view.viewport();
    auto source_global = viewport->mapToGlobal(*source_position);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(*source_position), QPointF(*source_position), QPointF(source_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(viewport, &press);
    auto threshold_position = *source_position + QPoint { 10, 0 };
    auto threshold_global = viewport->mapToGlobal(threshold_position);
    QMouseEvent move_event(QEvent::MouseMove, QPointF(threshold_position), QPointF(threshold_position), QPointF(threshold_global), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(viewport, &move_event);
    auto edge = QPoint { viewport->width() / 2, viewport->height() - 2 };
    auto edge_global = viewport->mapToGlobal(edge);
    auto target = view.item_at(edge);
    auto initial_scroll = view.verticalScrollBar()->value();
    QMimeData mime;
    auto nonce_bytes = ticket.nonce.bytes();
    mime.setData("application/x-ladybird-tab-drag", QByteArray(reinterpret_cast<char const*>(nonce_bytes.data()), static_cast<qsizetype>(nonce_bytes.size())));
    EXPECT(Ladybird::TabStripViewTestAccess::dispatch(view, &view, mime, edge_global, target, false));
    wait_for_qt_timers(120);
    EXPECT(view.verticalScrollBar()->value() > initial_scroll);
    QEvent ungrab(QEvent::UngrabMouse);
    QApplication::sendEvent(viewport, &ungrab);
    auto canceled_scroll = view.verticalScrollBar()->value();
    wait_for_qt_timers(120);
    EXPECT_EQ(view.verticalScrollBar()->value(), canceled_scroll);
    EXPECT(!view.drag_feedback_item().has_value());
    registry.cancel(ticket);
}

static void click_item(Ladybird::TabStripView& view, QPoint position)
{
    auto global_position = view.viewport()->mapToGlobal(position);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(position), QPointF(position), QPointF(global_position), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &press);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(position), QPointF(position), QPointF(global_position), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &release);
}

static void right_click_item(Ladybird::TabStripView& view, QPoint position)
{
    auto global_position = view.viewport()->mapToGlobal(position);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(position), QPointF(position), QPointF(global_position), Qt::RightButton, Qt::RightButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &press);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(position), QPointF(position), QPointF(global_position), Qt::RightButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &release);
}

static void drag_item_to(Ladybird::TabStripView& source_view, QPoint source_position, QPoint target_global_position)
{
    auto source_global_position = source_view.viewport()->mapToGlobal(source_position);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(source_position), QPointF(source_position), QPointF(source_global_position), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(source_view.viewport(), &press);

    auto target_local_position = source_view.viewport()->mapFromGlobal(target_global_position);
    QMouseEvent move(QEvent::MouseMove, QPointF(target_local_position), QPointF(target_local_position), QPointF(target_global_position), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(source_view.viewport(), &move);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(target_local_position), QPointF(target_local_position), QPointF(target_global_position), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(source_view.viewport(), &release);
}

static Optional<QPoint> position_of_item(Ladybird::TabStripView& view, ModelItemId item, bool vertical)
{
    if (vertical) {
        auto x = view.viewport()->width() / 2;
        for (int y = 0; y < view.viewport()->height(); y += 4) {
            if (view.item_at({ x, y }) == item)
                return QPoint { x, y };
        }
    } else {
        auto y = view.viewport()->height() / 2;
        for (int x = 0; x < view.viewport()->width(); x += 4) {
            if (view.item_at({ x, y }) == item)
                return QPoint { x, y };
        }
    }
    return {};
}

static void wait_for_qt_timers(int duration_ms)
{
    QEventLoop loop;
    QTimer::singleShot(duration_ms, &loop, &QEventLoop::quit);
    loop.exec();
}


TEST_CASE(primary_strip_hosting_preserves_visibility_and_survives_host_first_teardown)
{
    TabModel model;
    Ladybird::TabStackStrip strip(model, 1);
    QWidget header;
    QHBoxLayout header_layout(&header);
    auto& primary = strip.primary_strip();
    primary.show();

    EXPECT(primary.parentWidget() == &strip);
    strip.set_primary_host(&header);
    EXPECT(primary.parentWidget() == &header);
    EXPECT(!primary.isHidden());
    header_layout.addWidget(&primary);

    primary.hide();
    strip.set_primary_host(nullptr);
    EXPECT(primary.parentWidget() == &strip);
    EXPECT(primary.isHidden());

    primary.show();
    strip.set_primary_host(&header);
    EXPECT(primary.parentWidget() == &header);
    EXPECT(!primary.isHidden());
    header_layout.addWidget(&primary);

    auto* short_lived_header = new QWidget;
    auto* short_lived_layout = new QHBoxLayout(short_lived_header);
    strip.set_primary_host(short_lived_header);
    short_lived_layout->addWidget(&primary);
    delete short_lived_header;
    // The primary is guarded; destroying its external host first nulls the handle.
    // Destroying the composite afterwards must not double-delete the hosted view.
}

TEST_CASE(horizontal_overflow_preserves_tab_target_height_in_both_rows_and_mode_changes)
{
    TabModel baseline_model;
    MUST(baseline_model.insert_tab({ .id = 1000, .window_id = 1, .url = stack_strip_url() }));
    Ladybird::TabStackStrip baseline(baseline_model, 1);
    baseline.resize(400, 80);
    baseline.show();
    QApplication::processEvents();
    auto normal_viewport_height = baseline.primary_strip().viewport()->height();
    ASSERT(normal_viewport_height > 0);
    EXPECT_EQ(baseline.primary_strip().horizontalScrollBar()->maximum(), 0);

    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1, .name = "Density group"_string }));
    Vector<TabModelRecord> records;
    records.ensure_capacity(83);
    for (i64 id = 1; id <= 41; ++id)
        records.append({ .id = id, .window_id = 1, .url = stack_strip_url() });
    for (i64 id = 42; id <= 83; ++id)
        records.append({ .id = id, .window_id = 1, .parent_stack = StackId { 10 }, .url = stack_strip_url() });
    MUST(model.insert_tabs(move(records)));

    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(400, 140);
    strip.show();
    QApplication::processEvents();
    strip.set_current_tab(42);
    wait_for_qt_timers(240);

    auto& primary = strip.primary_strip();
    auto& secondary = strip.secondary_strip();
    EXPECT_EQ(primary.projection_count(), 42u);
    EXPECT_EQ(secondary.projection_count(), 42u);
    EXPECT(primary.horizontalScrollBar()->maximum() > 0);
    EXPECT(secondary.horizontalScrollBar()->maximum() > 0);
    EXPECT_EQ(primary.viewport()->height(), normal_viewport_height);
    EXPECT_EQ(secondary.viewport()->height(), normal_viewport_height);

    strip.set_mode(Ladybird::TabStackStrip::Mode::Vertical);
    QApplication::processEvents();
    EXPECT_EQ(secondary.isVisible(), false);
    EXPECT(primary.viewport()->height() > normal_viewport_height);
    strip.set_mode(Ladybird::TabStackStrip::Mode::Horizontal);
    wait_for_qt_timers(240);
    EXPECT_EQ(primary.viewport()->height(), normal_viewport_height);
    EXPECT_EQ(secondary.viewport()->height(), normal_viewport_height);
}

TEST_CASE(horizontal_stack_strip_virtualizes_large_secondary_row)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1, .name = "Large group"_string }));
    Vector<TabModelRecord> tabs;
    tabs.ensure_capacity(3000);
    for (i64 id = 1; id <= 3000; ++id)
        tabs.append({ .id = id, .window_id = 1, .parent_stack = StackId { 10 }, .title = "Large child"_string, .url = stack_strip_url() });
    MUST(model.insert_tabs(move(tabs)));

    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(480, 180);
    strip.show();
    QApplication::processEvents();
    strip.set_current_tab(1);
    wait_for_qt_timers(240);

    EXPECT_EQ(strip.mode(), Ladybird::TabStackStrip::Mode::Horizontal);
    EXPECT(strip.primary_strip().maximumHeight() >= 36);
    EXPECT_EQ(strip.secondary_strip().maximumHeight(), 36);
    EXPECT(strip.secondary_strip().horizontalScrollBar()->maximum() > 0);
    EXPECT(!strip.secondary_strip().horizontalScrollBar()->isVisible());
    EXPECT_EQ(strip.primary_strip().projection_count(), 1u);
    EXPECT_EQ(strip.secondary_strip().projection_count(), 3000u);
    EXPECT(&strip.primary_strip() != &strip.secondary_strip());
    auto range = strip.secondary_strip().visible_range();
    EXPECT(range.end > range.first);
    EXPECT(strip.secondary_strip().last_painted_count() <= range.end - range.first);
    EXPECT(strip.breadcrumb_path() == (Vector<StackId> { StackId { 10 } }));

    strip.set_mode(Ladybird::TabStackStrip::Mode::Vertical);
    EXPECT_EQ(strip.primary_strip().projection_count(), 3001u);
    EXPECT_EQ(strip.secondary_strip().isVisible(), false);
    EXPECT_EQ(strip.primary_strip().sizePolicy().verticalPolicy(), QSizePolicy::Expanding);
    strip.set_mode(Ladybird::TabStackStrip::Mode::Horizontal);
    EXPECT_EQ(strip.secondary_strip().projection_count(), 3000u);

    strip.set_current_tab(1);
    wait_for_qt_timers(240);
    auto& secondary = strip.secondary_strip();
    auto source_position = position_of_item(secondary, ModelItemId::tab(1));
    auto target_position = position_of_item(secondary, ModelItemId::tab(3));
    ASSERT(source_position.has_value());
    ASSERT(target_position.has_value());
    Optional<TabModelDelta> reorder_delta;
    size_t activations = 0;
    strip.set_on_activate([&](auto) { ++activations; });
    model.set_change_callback([&](auto const& delta) { reorder_delta = delta; });
    strip.set_on_drop_requested([&](auto const& intent) {
        EXPECT_EQ(intent.kind, Ladybird::TabStackDragIntent::DropKind::Reorder);
        EXPECT_EQ(intent.source, ModelItemId::tab(1));
        EXPECT_EQ(intent.target, ModelItemId::tab(3));
        MUST(model.reorder(intent.source, 1));
        if (reorder_delta.has_value())
            strip.refresh(reorder_delta.value());
    });
    auto target_global = secondary.viewport()->mapToGlobal(target_position.value() + QPoint { 6, 0 });
    drag_item_to(secondary, source_position.value(), target_global);
    EXPECT(model.children(1, StackId { 10 })[0] == ModelItemId::tab(2));
    EXPECT(model.children(1, StackId { 10 })[1] == ModelItemId::tab(1));
    EXPECT(model.children(1, StackId { 10 })[2] == ModelItemId::tab(3));
    EXPECT_EQ(activations, 0u);
    EXPECT_EQ(secondary.projection_count(), 3000u);
    QImage image(secondary.viewport()->size(), QImage::Format_ARGB32);
    secondary.viewport()->render(&image);
    EXPECT(secondary.last_painted_count() <= secondary.visible_range().end - secondary.visible_range().first + 4);
}

TEST_CASE(dwell_groups_a_tab_into_a_nested_stack_across_strip_rows)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1, .name = "Outer"_string }));
    MUST(model.create_stack({ .id = { 11 }, .window_id = 1, .parent_stack = StackId { 10 }, .name = "Nested target"_string }));
    MUST(model.create_stack({ .id = { 12 }, .window_id = 1, .parent_stack = StackId { 11 }, .name = "Deep target"_string }));
    MUST(model.insert_tabs({
        { .id = 2, .window_id = 1, .parent_stack = StackId { 12 }, .url = stack_strip_url() },
        { .id = 20, .window_id = 1, .parent_stack = StackId { 10 }, .url = stack_strip_url() },
    }));
    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(600, 180);
    strip.show();
    QApplication::processEvents();
    strip.set_current_tab(2);
    wait_for_qt_timers(240);
    auto& intermediate = *strip.intermediate_strip_at(0);
    auto source_position = position_of_item(intermediate, ModelItemId::tab(20));
    auto target_position = position_of_item(intermediate, ModelItemId::stack({ 11 }));
    ASSERT(source_position.has_value());
    ASSERT(target_position.has_value());

    Optional<Ladybird::TabStackDragIntent::DropIntent> received_intent;
    strip.set_on_drop_requested([&](auto const& intent) {
        received_intent = intent;
        auto children = model.children(1, StackId { 11 });
        MUST(model.move_items({ intent.source }, 1, StackId { 11 }, children.size()));
    });

    auto source_global = intermediate.viewport()->mapToGlobal(source_position.value());
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(source_position.value()), QPointF(source_position.value()), QPointF(source_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(intermediate.viewport(), &press);
    auto target_item_rect = intermediate.item_rect_global(ModelItemId::stack({ 11 }));
    ASSERT(target_item_rect.has_value());
    auto target_global = target_item_rect->center();
    auto target_local = intermediate.viewport()->mapFromGlobal(target_global);
    QMouseEvent move(QEvent::MouseMove, QPointF(target_local), QPointF(target_local), QPointF(target_global), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(intermediate.viewport(), &move);
    // No new mouse event is sent after hover: the strip-owned timer must promote the visible
    // feedback after the dwell while the pointer stays stationary.
    wait_for_qt_timers(500);
    EXPECT(intermediate.drag_feedback_item() == Optional<ModelItemId> { ModelItemId::stack({ 11 }) });
    EXPECT(intermediate.drag_feedback() == Optional<Ladybird::TabStripView::DragFeedback> { Ladybird::TabStripView::DragFeedback::Group });
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(target_local), QPointF(target_local), QPointF(target_global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(intermediate.viewport(), &release);

    ASSERT(received_intent.has_value());
    EXPECT_EQ(received_intent->kind, Ladybird::TabStackDragIntent::DropKind::Group);
    EXPECT_EQ(received_intent->target, ModelItemId::stack({ 11 }));
    EXPECT(model.tab(20)->parent_stack == Optional<StackId> { StackId { 11 } });
}

TEST_CASE(stationary_dwell_feedback_restarts_on_target_change_and_cancels)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .url = stack_strip_url() },
        { .id = 2, .window_id = 1, .url = stack_strip_url() },
        { .id = 3, .window_id = 1, .url = stack_strip_url() },
    }));
    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(600, 100);
    strip.show();
    QApplication::processEvents();
    auto& view = strip.primary_strip();
    auto source_position = position_of_item(view, ModelItemId::tab(1));
    auto first_target_position = position_of_item(view, ModelItemId::tab(2));
    auto second_target_position = position_of_item(view, ModelItemId::tab(3));
    ASSERT(source_position.has_value());
    ASSERT(first_target_position.has_value());
    ASSERT(second_target_position.has_value());

    size_t drop_count = 0;
    strip.set_on_drop_requested([&](auto const&) { ++drop_count; });
    auto send_mouse = [&](QEvent::Type type, QPoint local, Qt::MouseButton button, Qt::MouseButtons buttons) {
        auto global = view.viewport()->mapToGlobal(local);
        QMouseEvent event(type, QPointF(local), QPointF(local), QPointF(global), button, buttons, Qt::NoModifier);
        QApplication::sendEvent(view.viewport(), &event);
    };

    send_mouse(QEvent::MouseButtonPress, source_position.value(), Qt::LeftButton, Qt::LeftButton);
    auto first_target_rect = view.item_rect_global(ModelItemId::tab(2));
    auto second_target_rect = view.item_rect_global(ModelItemId::tab(3));
    ASSERT(first_target_rect.has_value());
    ASSERT(second_target_rect.has_value());
    auto first_target_center = view.viewport()->mapFromGlobal(first_target_rect->center());
    auto second_target_center = view.viewport()->mapFromGlobal(second_target_rect->center());
    send_mouse(QEvent::MouseMove, first_target_center, Qt::NoButton, Qt::LeftButton);
    wait_for_qt_timers(240);
    EXPECT(view.drag_feedback() != Optional<Ladybird::TabStripView::DragFeedback> { Ladybird::TabStripView::DragFeedback::Group });
    EXPECT(view.drag_feedback() == Optional<Ladybird::TabStripView::DragFeedback> { Ladybird::TabStripView::DragFeedback::GroupPending });

    // Changing the target restarts the dwell, even though the original target's timer has elapsed.
    send_mouse(QEvent::MouseMove, second_target_center, Qt::NoButton, Qt::LeftButton);
    wait_for_qt_timers(240);
    EXPECT(view.drag_feedback_item() == Optional<ModelItemId> { ModelItemId::tab(3) });
    EXPECT(view.drag_feedback() != Optional<Ladybird::TabStripView::DragFeedback> { Ladybird::TabStripView::DragFeedback::Group });
    EXPECT(view.drag_feedback() == Optional<Ladybird::TabStripView::DragFeedback> { Ladybird::TabStripView::DragFeedback::GroupPending });
    wait_for_qt_timers(260);
    EXPECT(view.drag_feedback() == Optional<Ladybird::TabStripView::DragFeedback> { Ladybird::TabStripView::DragFeedback::Group });

    QEvent ungrab(QEvent::UngrabMouse);
    QApplication::sendEvent(view.viewport(), &ungrab);
    EXPECT(!view.drag_feedback_item().has_value());
    wait_for_qt_timers(500);
    EXPECT(!view.drag_feedback_item().has_value());
    EXPECT_EQ(drop_count, 0u);
    EXPECT(model.tab(1)->parent_stack == Optional<StackId> {});
    EXPECT(model.tab(3)->parent_stack == Optional<StackId> {});
}

TEST_CASE(local_fallback_drag_shows_same_title_ghost_and_clears_on_ungrab)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .title = "Source tab"_string, .url = stack_strip_url() },
        { .id = 2, .window_id = 1, .title = "Target tab"_string, .url = stack_strip_url() },
    }));
    QPointer<QLabel> ghost_guard;
    {
        Ladybird::TabStackStrip strip(model, 1);
        strip.resize(520, 80);
        strip.show();
        QApplication::processEvents();
        auto& view = strip.primary_strip();
        auto source = position_of_item(view, ModelItemId::tab(1));
        auto target = position_of_item(view, ModelItemId::tab(2));
        ASSERT(source.has_value());
        ASSERT(target.has_value());
        auto source_rect = view.item_rect_global(ModelItemId::tab(1));
        ASSERT(source_rect.has_value());
        auto source_global = view.viewport()->mapToGlobal(source.value());
        auto hot_spot = source_global - source_rect->topLeft();
        auto send_mouse = [&](QEvent::Type type, QPoint local, Qt::MouseButton button, Qt::MouseButtons buttons) {
            auto global = view.viewport()->mapToGlobal(local);
            QMouseEvent event(type, QPointF(local), QPointF(local), QPointF(global), button, buttons, Qt::NoModifier);
            QApplication::sendEvent(view.viewport(), &event);
        };
        send_mouse(QEvent::MouseButtonPress, source.value(), Qt::LeftButton, Qt::LeftButton);
        auto crossed_threshold = source.value() + QPoint(12, 0);
        auto crossed_global = view.viewport()->mapToGlobal(crossed_threshold);
        send_mouse(QEvent::MouseMove, crossed_threshold, Qt::NoButton, Qt::LeftButton);
        QLabel* ghost = nullptr;
        for (auto* widget : QApplication::topLevelWidgets()) {
            if (widget->objectName() == QStringLiteral("tabStackDragGhost")) {
                ghost = qobject_cast<QLabel*>(widget);
                break;
            }
        }
        ASSERT(ghost);
        ghost_guard = ghost;
        EXPECT(ghost->isWindow());
        EXPECT(ghost->parentWidget() == nullptr);
        EXPECT(ghost->windowFlags().testFlag(Qt::ToolTip));
        EXPECT(ghost->testAttribute(Qt::WA_TransparentForMouseEvents));
        EXPECT(ghost->testAttribute(Qt::WA_ShowWithoutActivating));
        EXPECT_EQ(ghost->focusPolicy(), Qt::NoFocus);
        EXPECT(ghost->isVisible());
        EXPECT(ghost->width() > 0 && ghost->height() > 0);
        EXPECT_EQ(ghost->pos(), crossed_global - hot_spot);
        auto target_global = view.viewport()->mapToGlobal(target.value());
        send_mouse(QEvent::MouseMove, target.value(), Qt::NoButton, Qt::LeftButton);
        EXPECT_EQ(ghost->pos(), target_global - hot_spot);
        QEvent ungrab(QEvent::UngrabMouse);
        QApplication::sendEvent(view.viewport(), &ungrab);
        EXPECT(!ghost->isVisible());
        EXPECT(!strip.primary_strip().drag_feedback_item().has_value());
    }
    EXPECT(ghost_guard.isNull());
}

TEST_CASE(disappearing_drag_target_cancels_before_drop_callback)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .url = stack_strip_url() },
        { .id = 2, .window_id = 1, .url = stack_strip_url() },
    }));
    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(600, 120);
    strip.show();
    QApplication::processEvents();
    auto& primary = strip.primary_strip();
    auto source_position = position_of_item(primary, ModelItemId::tab(1));
    auto target_position = position_of_item(primary, ModelItemId::tab(2));
    ASSERT(source_position.has_value());
    ASSERT(target_position.has_value());
    size_t drop_count = 0;
    strip.set_on_drop_requested([&](auto const&) { ++drop_count; });

    auto source_global = primary.viewport()->mapToGlobal(source_position.value());
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(source_position.value()), QPointF(source_position.value()), QPointF(source_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(primary.viewport(), &press);
    auto target_global = primary.viewport()->mapToGlobal(target_position.value() + QPoint { 50, 0 });
    auto target_local = primary.viewport()->mapFromGlobal(target_global);
    QMouseEvent move(QEvent::MouseMove, QPointF(target_local), QPointF(target_local), QPointF(target_global), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(primary.viewport(), &move);

    auto closed = model.close_snapshot({ 2 });
    ASSERT(!closed.is_error());
    TabModelDelta removed;
    removed.removed.append(ModelItemId::tab(2));
    strip.refresh(removed);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(target_local), QPointF(target_local), QPointF(target_global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(primary.viewport(), &release);

    EXPECT_EQ(drop_count, 0u);
    EXPECT(!primary.drag_feedback_item().has_value());
}

TEST_CASE(lost_grab_deactivation_and_replacement_press_cancel_shared_drag_state)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1, .name = "Group"_string }));
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .parent_stack = StackId { 10 }, .url = stack_strip_url() },
        { .id = 2, .window_id = 1, .parent_stack = StackId { 10 }, .url = stack_strip_url() },
    }));
    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(480, 120);
    strip.show();
    QApplication::processEvents();
    strip.set_current_tab(1);

    auto& view = strip.secondary_strip();
    auto source_position = position_of_item(view, ModelItemId::tab(1));
    auto target_position = position_of_item(view, ModelItemId::tab(2));
    ASSERT(source_position.has_value());
    ASSERT(target_position.has_value());
    size_t drop_count = 0;
    strip.set_on_drop_requested([&](auto const&) { ++drop_count; });

    auto begin_drag_to_target = [&] {
        auto source_global = view.viewport()->mapToGlobal(source_position.value());
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(source_position.value()), QPointF(source_position.value()), QPointF(source_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(view.viewport(), &press);
        auto target_global = view.viewport()->mapToGlobal(target_position.value() + QPoint { 48, 0 });
        auto target_local = view.viewport()->mapFromGlobal(target_global);
        QMouseEvent move(QEvent::MouseMove, QPointF(target_local), QPointF(target_local), QPointF(target_global), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(view.viewport(), &move);
    };

    begin_drag_to_target();
    EXPECT(view.drag_feedback_item() == Optional<ModelItemId> { ModelItemId::tab(2) });
    QEvent ungrab(QEvent::UngrabMouse);
    QApplication::sendEvent(view.viewport(), &ungrab);
    EXPECT(!view.drag_feedback_item().has_value());
    auto target_global = view.viewport()->mapToGlobal(target_position.value());
    QMouseEvent late_release(QEvent::MouseButtonRelease, QPointF(target_position.value()), QPointF(target_position.value()), QPointF(target_global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &late_release);
    EXPECT_EQ(drop_count, 0u);

    begin_drag_to_target();
    EXPECT(view.drag_feedback_item() == Optional<ModelItemId> { ModelItemId::tab(2) });
    QEvent deactivation(QEvent::WindowDeactivate);
    QApplication::sendEvent(&view, &deactivation);
    EXPECT(!view.drag_feedback_item().has_value());

    begin_drag_to_target();
    EXPECT(view.drag_feedback_item() == Optional<ModelItemId> { ModelItemId::tab(2) });
    auto replacement_global = view.viewport()->mapToGlobal(target_position.value());
    QMouseEvent replacement_press(QEvent::MouseButtonPress, QPointF(target_position.value()), QPointF(target_position.value()), QPointF(replacement_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &replacement_press);
    EXPECT(!view.drag_feedback_item().has_value());
    EXPECT_EQ(drop_count, 0u);
}

TEST_CASE(nested_path_and_header_activation_nominate_at_most_one_valid_leaf)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1, .name = "Outer"_string }));
    MUST(model.create_stack({ .id = { 11 }, .window_id = 1, .parent_stack = StackId { 10 }, .name = "Inner"_string }));
    MUST(model.insert_tabs({
        { .id = 20, .window_id = 1, .parent_stack = StackId { 11 }, .url = stack_strip_url() },
        { .id = 21, .window_id = 1, .parent_stack = StackId { 11 }, .url = stack_strip_url() },
    }));
    MUST(model.activate_tab(21));

    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(420, 180);
    strip.show();
    QApplication::processEvents();
    Vector<SessionTabId> activations;
    strip.set_on_activate([&](auto id) { activations.append(id); });
    strip.set_current_tab(20);
    EXPECT(strip.shown_stack() == Optional<StackId> { StackId { 11 } });
    EXPECT(strip.breadcrumb_path() == (Vector<StackId> { StackId { 10 }, StackId { 11 } }));
    EXPECT(strip.primary_strip().selected() == Optional<ModelItemId> { ModelItemId::stack({ 10 }) });
    EXPECT(strip.secondary_strip().selected() == Optional<ModelItemId> { ModelItemId::tab(20) });
    EXPECT(activations.is_empty());
    auto breadcrumb_controls = strip.findChildren<QToolButton*>(QString {}, Qt::FindDirectChildrenOnly);
    EXPECT_EQ(breadcrumb_controls.size(), 1);
    EXPECT_EQ(strip.intermediate_strip_count(), 1u);
    EXPECT(strip.intermediate_strip_at(0)->selected() == Optional<ModelItemId> { ModelItemId::stack({ 11 }) });
    EXPECT_EQ(strip.visible_projection_views().size(), 3u);
    for (auto* button : breadcrumb_controls)
        EXPECT(!button->isVisible());

    strip.set_current_tab(999);
    EXPECT(!strip.current_tab().has_value());
    EXPECT(!strip.shown_stack().has_value());
    for (auto* button : breadcrumb_controls)
        EXPECT(!button->isVisible());
    EXPECT(activations.is_empty());

    auto root_hit = strip.primary_strip().item_at(QPoint(40, strip.primary_strip().viewport()->height() / 2));
    EXPECT(root_hit == Optional<ModelItemId> { ModelItemId::stack({ 10 }) });
    click_item(strip.primary_strip(), QPoint(40, strip.primary_strip().viewport()->height() / 2));
    EXPECT(strip.shown_stack() == Optional<StackId> { StackId { 10 } });
    EXPECT_EQ(activations.size(), 1u);
    EXPECT_EQ(activations[0], 21);

    auto nested_hit = strip.secondary_strip().item_at(QPoint(40, strip.secondary_strip().viewport()->height() / 2));
    EXPECT(nested_hit == Optional<ModelItemId> { ModelItemId::stack({ 11 }) });
    click_item(strip.secondary_strip(), QPoint(40, strip.secondary_strip().viewport()->height() / 2));
    EXPECT(strip.shown_stack() == Optional<StackId> { StackId { 11 } });
    EXPECT_EQ(activations.size(), 2u);
    EXPECT_EQ(activations[1], 21);

    strip.set_mode(Ladybird::TabStackStrip::Mode::Vertical);
    EXPECT_EQ(strip.intermediate_strip_count(), 0u);
    EXPECT_EQ(strip.visible_projection_views().size(), 1u);
    strip.refresh({});
    EXPECT_EQ(activations.size(), 2u);
    strip.set_mode(Ladybird::TabStackStrip::Mode::Horizontal);
    EXPECT_EQ(strip.intermediate_strip_count(), 1u);
    EXPECT(strip.intermediate_strip_at(0)->selected() == Optional<ModelItemId> { ModelItemId::stack({ 11 }) });
}

TEST_CASE(empty_stack_navigation_and_refresh_repair_do_not_activate)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 29 }, .window_id = 1, .name = "Empty"_string }));
    MUST(model.create_stack({ .id = { 30 }, .window_id = 1, .name = "Outer"_string }));
    MUST(model.create_stack({ .id = { 31 }, .window_id = 1, .parent_stack = StackId { 30 }, .name = "Nested empty"_string }));
    MUST(model.insert_tab({ .id = 40, .window_id = 1, .parent_stack = StackId { 31 }, .url = stack_strip_url() }));
    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(420, 180);
    strip.show();
    QApplication::processEvents();
    Vector<SessionTabId> activations;
    strip.set_on_activate([&](auto id) { activations.append(id); });

    auto empty_position = position_of_item(strip.primary_strip(), ModelItemId::stack({ 29 }));
    ASSERT(empty_position.has_value());
    click_item(strip.primary_strip(), empty_position.value());
    EXPECT(strip.shown_stack() == Optional<StackId> { StackId { 29 } });
    EXPECT(activations.is_empty());

    strip.set_current_tab(40);
    Optional<TabModelDelta> latest_delta;
    model.set_change_callback([&](auto const& delta) { latest_delta = delta; });
    MUST(model.move_items({ ModelItemId::tab(40) }, 2, {}, 0));
    ASSERT(latest_delta.has_value());
    strip.refresh(latest_delta.value());
    EXPECT(!strip.current_tab().has_value());
    EXPECT(strip.shown_stack() == Optional<StackId> { StackId { 31 } });
    EXPECT(activations.is_empty());

    latest_delta.clear();
    MUST(model.move_items({ ModelItemId::stack({ 30 }) }, 2, {}, 1));
    ASSERT(latest_delta.has_value());
    strip.refresh(latest_delta.value());
    EXPECT(!strip.shown_stack().has_value());
    EXPECT_EQ(strip.breadcrumb_control_count(), 0u);
    EXPECT(activations.is_empty());
}

TEST_CASE(stack_context_menu_reaches_empty_header_without_activation)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 71 }, .window_id = 1, .name = "Empty destination"_string }));
    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(420, 120);
    strip.show();
    QApplication::processEvents();

    Optional<ModelItemId> context_item;
    Vector<SessionTabId> activations;
    strip.set_on_context_requested([&](auto item, auto) { context_item = item; });
    strip.set_on_activate([&](auto id) { activations.append(id); });
    auto point = position_of_item(strip.primary_strip(), ModelItemId::stack({ 71 }));
    ASSERT(point.has_value());
    right_click_item(strip.primary_strip(), point.value());

    EXPECT(context_item == Optional<ModelItemId> { ModelItemId::stack({ 71 }) });
    EXPECT(activations.is_empty());
    EXPECT_EQ(model.stack({ 71 })->descendant_count, 0u);
}

TEST_CASE(nested_projection_rows_cover_maximum_model_stack_depth)
{
    TabModel model;
    Vector<Variant<TabModelStack, TabModelRecord>> tree;
    Optional<StackId> parent;
    for (i64 id = 100; id < 165; ++id) {
        tree.append(TabModelStack { .id = { id }, .window_id = 1, .parent_stack = parent });
        parent = StackId { id };
    }
    MUST(model.insert_tree(move(tree)));

    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(420, 180);
    strip.show();
    QApplication::processEvents();
    for (i64 id = 100; id < 165; ++id) {
        auto target = ModelItemId::stack({ id });
        auto* view = id == 100 ? &strip.primary_strip() : &strip.secondary_strip();
        auto position = position_of_item(*view, target);
        ASSERT(position.has_value());
        click_item(*view, position.value());
        EXPECT(strip.shown_stack() == Optional<StackId> { StackId { id } });
    }
    EXPECT_EQ(strip.breadcrumb_path().size(), 65u);
    EXPECT_EQ(strip.breadcrumb_control_count(), 0u);
    EXPECT_EQ(strip.intermediate_strip_count(), 64u);
    EXPECT_EQ(strip.visible_projection_views().size(), 66u);
    EXPECT_EQ(strip.secondary_strip().projection_count(), 0u);
}

TEST_CASE(nested_two_level_rows_follow_path_repair_actions_and_large_leaf_projection)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 30 }, .window_id = 1, .name = "Root"_string }));
    MUST(model.create_stack({ .id = { 31 }, .window_id = 1, .parent_stack = StackId { 30 }, .name = "Middle"_string }));
    MUST(model.create_stack({ .id = { 32 }, .window_id = 1, .parent_stack = StackId { 31 }, .name = "Deep"_string }));
    MUST(model.insert_tab({ .id = 99, .window_id = 1, .parent_stack = StackId { 30 }, .url = stack_strip_url() }));
    Vector<TabModelRecord> leaves;
    for (SessionTabId id = 100; id < 3100; ++id)
        leaves.append({ .id = id, .window_id = 1, .parent_stack = StackId { 32 }, .url = stack_strip_url() });
    MUST(model.insert_tabs(move(leaves)));

    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(900, 180);
    strip.show();
    QApplication::processEvents();
    strip.set_current_tab(100);

    EXPECT(strip.breadcrumb_path() == (Vector<StackId> { StackId { 30 }, StackId { 31 }, StackId { 32 } }));
    EXPECT_EQ(strip.intermediate_strip_count(), 2u);
    EXPECT_EQ(strip.visible_projection_views().size(), 4u);
    EXPECT(strip.primary_strip().selected() == Optional<ModelItemId> { ModelItemId::stack({ 30 }) });
    EXPECT(strip.intermediate_strip_at(0)->selected() == Optional<ModelItemId> { ModelItemId::stack({ 31 }) });
    EXPECT(strip.intermediate_strip_at(1)->selected() == Optional<ModelItemId> { ModelItemId::stack({ 32 }) });
    EXPECT(strip.secondary_strip().selected() == Optional<ModelItemId> { ModelItemId::tab(100) });
    EXPECT_EQ(strip.secondary_strip().projection_count(), 3000u);
    EXPECT_EQ(strip.findChildren<QAbstractScrollArea*>(QString {}, Qt::FindDirectChildrenOnly).size(), 4);

    Optional<ModelItemId> context_item;
    strip.set_on_context_requested([&](auto item, auto) { context_item = item; });
    auto middle_stack_position = position_of_item(*strip.intermediate_strip_at(0), ModelItemId::stack({ 31 }));
    ASSERT(middle_stack_position.has_value());
    right_click_item(*strip.intermediate_strip_at(0), middle_stack_position.value());
    EXPECT(context_item == Optional<ModelItemId> { ModelItemId::stack({ 31 }) });

    Optional<ModelItemId> close_item;
    strip.set_on_close_requested([&](auto item) { close_item = item; });
    auto& root_children = *strip.intermediate_strip_at(0);
    auto close_index = Ladybird::TabStripViewTestAccess::index_of(root_children, ModelItemId::tab(99));
    ASSERT(close_index.has_value());
    auto close_position = Ladybird::TabStripViewTestAccess::close_button_rect(root_children, close_index.value()).center();
    QMouseEvent hover(QEvent::MouseMove, QPointF(close_position), QPointF(close_position), QPointF(root_children.viewport()->mapToGlobal(close_position)), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(root_children.viewport(), &hover);
    QMouseEvent close_press(QEvent::MouseButtonPress, QPointF(close_position), QPointF(close_position), QPointF(root_children.viewport()->mapToGlobal(close_position)), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(root_children.viewport(), &close_press);
    QMouseEvent close_release(QEvent::MouseButtonRelease, QPointF(close_position), QPointF(close_position), QPointF(root_children.viewport()->mapToGlobal(close_position)), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(root_children.viewport(), &close_release);
    EXPECT(close_item == Optional<ModelItemId> { ModelItemId::tab(99) });

    Optional<TabModelDelta> latest_delta;
    model.set_change_callback([&](auto const& delta) { latest_delta = delta; });
    MUST(model.move_items({ ModelItemId::tab(100) }, 1, {}, 0));
    ASSERT(latest_delta.has_value());
    strip.refresh(latest_delta.value());
    EXPECT(strip.breadcrumb_path().is_empty());
    EXPECT_EQ(strip.intermediate_strip_count(), 0u);
    EXPECT_EQ(strip.visible_projection_views().size(), 1u);
    EXPECT(!strip.secondary_strip().isVisible());
}

TEST_CASE(nested_current_tab_parent_change_opens_new_rows_without_overriding_ancestor_browsing)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 50 }, .window_id = 1, .name = "Outer"_string }));
    MUST(model.insert_tabs({
        { .id = 51, .window_id = 1, .parent_stack = StackId { 50 }, .url = stack_strip_url() },
        { .id = 52, .window_id = 1, .parent_stack = StackId { 50 }, .url = stack_strip_url() },
    }));
    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(600, 180);
    strip.show();
    QApplication::processEvents();
    strip.set_on_activate([&](auto id) { strip.set_current_tab(id); });
    strip.set_current_tab(51);
    EXPECT(strip.shown_stack() == Optional<StackId> { StackId { 50 } });
    EXPECT_EQ(strip.intermediate_strip_count(), 0u);

    Optional<TabModelDelta> latest_delta;
    model.set_change_callback([&](auto const& delta) { latest_delta = delta; });
    MUST(model.create_stack({ .id = { 53 }, .window_id = 1, .parent_stack = StackId { 50 }, .name = "Middle"_string }));
    ASSERT(latest_delta.has_value());
    strip.refresh(latest_delta.value());
    EXPECT(strip.shown_stack() == Optional<StackId> { StackId { 50 } });
    EXPECT_EQ(strip.intermediate_strip_count(), 0u);

    latest_delta.clear();
    MUST(model.move_items({ ModelItemId::tab(51) }, 1, StackId { 53 }, 0));
    ASSERT(latest_delta.has_value());
    strip.refresh(latest_delta.value());
    EXPECT(strip.shown_stack() == Optional<StackId> { StackId { 53 } });
    EXPECT(strip.breadcrumb_path() == (Vector<StackId> { StackId { 50 }, StackId { 53 } }));
    EXPECT_EQ(strip.intermediate_strip_count(), 1u);
    EXPECT(strip.intermediate_strip_at(0)->selected() == Optional<ModelItemId> { ModelItemId::stack({ 53 }) });
    EXPECT(strip.secondary_strip().selected() == Optional<ModelItemId> { ModelItemId::tab(51) });

    auto outer_position = position_of_item(strip.primary_strip(), ModelItemId::stack({ 50 }));
    ASSERT(outer_position.has_value());
    click_item(strip.primary_strip(), outer_position.value());
    EXPECT(strip.shown_stack() == Optional<StackId> { StackId { 50 } });
    EXPECT_EQ(strip.intermediate_strip_count(), 0u);

    latest_delta.clear();
    MUST(model.set_tab_metadata(52, "Unrelated update"_string, stack_strip_url()));
    ASSERT(latest_delta.has_value());
    strip.refresh(latest_delta.value());
    EXPECT(strip.shown_stack() == Optional<StackId> { StackId { 50 } });
    EXPECT_EQ(strip.intermediate_strip_count(), 0u);
}

TEST_CASE(drag_autoscroll_rehits_virtualized_targets_across_rows_and_axes)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 1000 }, .window_id = 1, .name = "Scrollable stack"_string }));
    Vector<TabModelRecord> records;
    for (i64 id = 1; id <= 80; ++id)
        records.append({ .id = id, .window_id = 1, .url = stack_strip_url() });
    for (i64 id = 1001; id <= 1080; ++id)
        records.append({ .id = id, .window_id = 1, .parent_stack = StackId { 1000 }, .url = stack_strip_url() });
    MUST(model.insert_tabs(move(records)));

    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(420, 190);
    strip.show();
    QApplication::processEvents();

    size_t activations = 0;
    Optional<Ladybird::TabStackDragIntent::DropIntent> dropped;
    strip.set_on_activate([&](auto) { ++activations; });
    strip.set_on_drop_requested([&](auto const& intent) { dropped = intent; });
    auto counts_before = model.lifecycle_counts();
    auto revision_before = model.revision();

    auto drag_to_edge = [&](Ladybird::TabStripView& view, ModelItemId source, bool positive_edge, QScrollBar& scrollbar, bool vertical) {
        scrollbar.setValue(scrollbar.minimum());
        if (!view.projects(source)) {
            EXPECT(false);
            return;
        }
        // Selecting the current stack or a previous drag may have moved this virtualized row;
        // make the requested stable source visible before deriving its pointer coordinate.
        view.ensure_visible(source);
        auto source_position = position_of_item(view, source, vertical);
        if (!source_position.has_value()) {
            EXPECT(false);
            return;
        }
        auto* viewport = view.viewport();
        auto local_edge = vertical
            ? QPoint { viewport->width() / 2, positive_edge ? viewport->height() - 2 : 1 }
            : QPoint { positive_edge ? viewport->width() - 2 : 1, viewport->height() / 2 };
        auto global_source = viewport->mapToGlobal(source_position.value());
        auto global_edge = viewport->mapToGlobal(local_edge);
        auto initial_target = view.item_at(local_edge);
        auto initial_scroll = scrollbar.value();
        dropped.clear();

        QMouseEvent press(QEvent::MouseButtonPress, QPointF(source_position.value()), QPointF(source_position.value()), QPointF(global_source), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(viewport, &press);
        QMouseEvent move(QEvent::MouseMove, QPointF(local_edge), QPointF(local_edge), QPointF(global_edge), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(viewport, &move);
        wait_for_qt_timers(150);

        EXPECT((positive_edge ? scrollbar.value() > initial_scroll : scrollbar.value() < initial_scroll));
        auto target_after_scroll = view.item_at(local_edge);
        if (!target_after_scroll.has_value()) {
            EXPECT(false);
            return;
        }
        EXPECT(target_after_scroll.value() != source);
        if (initial_target.has_value())
            EXPECT(target_after_scroll != initial_target);

        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(local_edge), QPointF(local_edge), QPointF(global_edge), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(viewport, &release);
        if (!dropped.has_value()) {
            EXPECT(false);
            return;
        }
        EXPECT_EQ(dropped->kind, Ladybird::TabStackDragIntent::DropKind::Reorder);
        EXPECT_EQ(dropped->source, source);
        EXPECT_EQ(dropped->target, target_after_scroll.value());
    };

    // Both visible horizontal rows use the same timer and re-hit-test the item under the stationary pointer.
    drag_to_edge(strip.primary_strip(), ModelItemId::tab(1), true, *strip.primary_strip().horizontalScrollBar(), false);
    strip.set_current_tab(1001);
    QApplication::processEvents();

    // A drag captured by the primary row can move onto the secondary row. Only the hovered
    // managed view should scroll; the captured view must not apply its old synchronous step.
    auto& primary = strip.primary_strip();
    auto& secondary = strip.secondary_strip();
    EXPECT(!primary.drag_autoscroll_enabled());
    EXPECT(!secondary.drag_autoscroll_enabled());
    primary.horizontalScrollBar()->setValue(primary.horizontalScrollBar()->minimum());
    secondary.horizontalScrollBar()->setValue(secondary.horizontalScrollBar()->minimum());
    auto primary_before_crossing = primary.horizontalScrollBar()->value();
    auto secondary_before_crossing = secondary.horizontalScrollBar()->value();
    auto primary_source_position = position_of_item(primary, ModelItemId::tab(1));
    if (!primary_source_position.has_value()) {
        EXPECT(false);
        return;
    }
    auto secondary_edge = QPoint { secondary.viewport()->width() - 2, secondary.viewport()->height() / 2 };
    auto secondary_edge_global = secondary.viewport()->mapToGlobal(secondary_edge);
    auto captured_local_position = primary.viewport()->mapFromGlobal(secondary_edge_global);
    auto primary_source_global = primary.viewport()->mapToGlobal(primary_source_position.value());
    dropped.clear();
    QMouseEvent cross_row_press(QEvent::MouseButtonPress, QPointF(primary_source_position.value()), QPointF(primary_source_position.value()), QPointF(primary_source_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(primary.viewport(), &cross_row_press);
    QMouseEvent cross_row_move(QEvent::MouseMove, QPointF(captured_local_position), QPointF(captured_local_position), QPointF(secondary_edge_global), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(primary.viewport(), &cross_row_move);
    wait_for_qt_timers(150);
    EXPECT_EQ(primary.horizontalScrollBar()->value(), primary_before_crossing);
    EXPECT(secondary.horizontalScrollBar()->value() > secondary_before_crossing + 16);
    auto cross_row_target = secondary.item_at(secondary_edge);
    if (!cross_row_target.has_value()) {
        EXPECT(false);
        return;
    }
    EXPECT(cross_row_target->kind == ModelItemId::Kind::Tab);
    QMouseEvent cross_row_release(QEvent::MouseButtonRelease, QPointF(captured_local_position), QPointF(captured_local_position), QPointF(secondary_edge_global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(primary.viewport(), &cross_row_release);
    if (!dropped.has_value()) {
        EXPECT(false);
        return;
    }
    EXPECT_EQ(dropped->target, cross_row_target.value());

    drag_to_edge(strip.secondary_strip(), ModelItemId::tab(1001), true, *strip.secondary_strip().horizontalScrollBar(), false);

    // Vertical tree mode scrolls the primary projection on its own axis.
    strip.set_mode(Ladybird::TabStackStrip::Mode::Vertical);
    QApplication::processEvents();
    drag_to_edge(strip.primary_strip(), ModelItemId::tab(1), true, *strip.primary_strip().verticalScrollBar(), true);

    EXPECT_EQ(activations, 0u);
    EXPECT_EQ(model.revision(), revision_before);
    EXPECT_EQ(model.lifecycle_counts().logical_tab_count, counts_before.logical_tab_count);
    EXPECT_EQ(model.lifecycle_counts().dormant_tab_count, counts_before.dormant_tab_count);
    EXPECT_EQ(model.lifecycle_counts().live_tab_count, counts_before.live_tab_count);

    // Standalone views keep the old immediate edge-scroll behavior by default.
    Ladybird::TabStripView standalone(model, 1);
    standalone.resize(420, 36);
    standalone.show();
    QApplication::processEvents();
    EXPECT(standalone.drag_autoscroll_enabled());
    auto standalone_source_position = position_of_item(standalone, ModelItemId::tab(1));
    if (!standalone_source_position.has_value()) {
        EXPECT(false);
        return;
    }
    auto* standalone_viewport = standalone.viewport();
    auto standalone_source_global = standalone_viewport->mapToGlobal(standalone_source_position.value());
    auto standalone_edge = QPoint { standalone_viewport->width() - 2, standalone_viewport->height() / 2 };
    auto standalone_edge_global = standalone_viewport->mapToGlobal(standalone_edge);
    auto standalone_initial_scroll = standalone.horizontalScrollBar()->value();
    QMouseEvent standalone_press(QEvent::MouseButtonPress, QPointF(standalone_source_position.value()), QPointF(standalone_source_position.value()), QPointF(standalone_source_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(standalone_viewport, &standalone_press);
    QMouseEvent standalone_move(QEvent::MouseMove, QPointF(standalone_edge), QPointF(standalone_edge), QPointF(standalone_edge_global), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(standalone_viewport, &standalone_move);
    EXPECT_EQ(standalone.horizontalScrollBar()->value(), standalone_initial_scroll + 16);
    QMouseEvent standalone_release(QEvent::MouseButtonRelease, QPointF(standalone_edge), QPointF(standalone_edge), QPointF(standalone_edge_global), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(standalone_viewport, &standalone_release);
}

TEST_CASE(drag_autoscroll_stops_at_scroll_boundary_and_after_cancellation_or_mode_change)
{
    TabModel model;
    Vector<TabModelRecord> records;
    for (i64 id = 1; id <= 100; ++id)
        records.append({ .id = id, .window_id = 1, .url = stack_strip_url() });
    MUST(model.insert_tabs(move(records)));

    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(420, 120);
    strip.show();
    QApplication::processEvents();
    auto& view = strip.primary_strip();
    auto* scrollbar = view.horizontalScrollBar();
    size_t drops = 0;
    strip.set_on_drop_requested([&](auto const&) { ++drops; });

    auto source_position = position_of_item(view, ModelItemId::tab(1));
    ASSERT(source_position.has_value());
    auto* viewport = view.viewport();
    auto right_edge = QPoint { viewport->width() - 2, viewport->height() / 2 };
    auto start_drag = [&](QPoint edge) {
        auto source_global = viewport->mapToGlobal(source_position.value());
        auto edge_global = viewport->mapToGlobal(edge);
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(source_position.value()), QPointF(source_position.value()), QPointF(source_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(viewport, &press);
        QMouseEvent move(QEvent::MouseMove, QPointF(edge), QPointF(edge), QPointF(edge_global), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(viewport, &move);
    };

    start_drag({ 1, viewport->height() / 2 });
    wait_for_qt_timers(90);
    EXPECT_EQ(scrollbar->value(), scrollbar->minimum());
    QEvent lower_boundary_ungrab(QEvent::UngrabMouse);
    QApplication::sendEvent(viewport, &lower_boundary_ungrab);

    start_drag(right_edge);
    wait_for_qt_timers(90);
    EXPECT(scrollbar->value() > scrollbar->minimum());
    QEvent ungrab(QEvent::UngrabMouse);
    QApplication::sendEvent(viewport, &ungrab);
    auto canceled_value = scrollbar->value();
    wait_for_qt_timers(90);
    EXPECT_EQ(scrollbar->value(), canceled_value);
    EXPECT_EQ(drops, 0u);

    // A horizontal-mode change cancels the previous edge timer before switching the primary axis.
    scrollbar->setValue(scrollbar->minimum());
    start_drag(right_edge);
    wait_for_qt_timers(60);
    EXPECT(scrollbar->value() > scrollbar->minimum());
    strip.set_mode(Ladybird::TabStackStrip::Mode::Vertical);
    auto* vertical_scrollbar = strip.primary_strip().verticalScrollBar();
    auto mode_change_value = vertical_scrollbar->value();
    wait_for_qt_timers(90);
    EXPECT_EQ(vertical_scrollbar->value(), mode_change_value);
    EXPECT_EQ(drops, 0u);

    // At the maximum, an edge hover remains bounded and cannot wrap or keep scheduling movement.
    auto& vertical_view = strip.primary_strip();
    vertical_scrollbar = vertical_view.verticalScrollBar();
    vertical_scrollbar->setValue(vertical_scrollbar->maximum());
    auto last_visible = vertical_view.item_at({ vertical_view.viewport()->width() / 2, vertical_view.viewport()->height() / 2 });
    ASSERT(last_visible.has_value());
    auto last_position = position_of_item(vertical_view, last_visible.value());
    ASSERT(last_position.has_value());
    auto last_global = vertical_view.viewport()->mapToGlobal(last_position.value());
    auto bottom_edge = QPoint { vertical_view.viewport()->width() / 2, vertical_view.viewport()->height() - 2 };
    auto bottom_global = vertical_view.viewport()->mapToGlobal(bottom_edge);
    QMouseEvent final_press(QEvent::MouseButtonPress, QPointF(last_position.value()), QPointF(last_position.value()), QPointF(last_global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(vertical_view.viewport(), &final_press);
    QMouseEvent final_move(QEvent::MouseMove, QPointF(bottom_edge), QPointF(bottom_edge), QPointF(bottom_global), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(vertical_view.viewport(), &final_move);
    auto maximum_value = vertical_scrollbar->maximum();
    wait_for_qt_timers(90);
    EXPECT_EQ(vertical_scrollbar->value(), maximum_value);
    QEvent final_ungrab(QEvent::UngrabMouse);
    QApplication::sendEvent(vertical_view.viewport(), &final_ungrab);
    EXPECT_EQ(drops, 0u);
}

TEST_CASE(dragging_to_trailing_or_empty_row_space_appends_through_the_model)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 70 }, .window_id = 1, .name = "Empty destination"_string }));
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .url = stack_strip_url() },
        { .id = 2, .window_id = 1, .url = stack_strip_url() },
        { .id = 3, .window_id = 1, .url = stack_strip_url() },
    }));
    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(1100, 180);
    strip.show();
    QApplication::processEvents();
    Optional<TabModelDelta> latest_delta;
    model.set_change_callback([&](auto const& delta) { latest_delta = delta; });
    Optional<Ladybird::TabStackDragIntent::DropIntent> received;
    strip.set_on_drop_requested([&](auto const& intent) {
        received = intent;
        EXPECT_EQ(intent.kind, Ladybird::TabStackDragIntent::DropKind::Append);
        auto insertion_index = intent.destination_index;
        auto* source_record = intent.source.kind == ModelItemId::Kind::Tab
            ? model.tab(static_cast<SessionTabId>(intent.source.value))
            : nullptr;
        if (source_record && source_record->parent_stack == intent.destination_parent) {
            auto current_children = model.children(1, intent.destination_parent);
            auto source_index = current_children.find_first_index(intent.source);
            if (source_index.has_value() && source_index.value() < insertion_index)
                --insertion_index;
        }
        MUST(model.move_items({ intent.source }, 1, intent.destination_parent, insertion_index));
    });

    auto& primary = strip.primary_strip();
    auto source = position_of_item(primary, ModelItemId::tab(1));
    ASSERT(source.has_value());
    auto trailing = QPoint { primary.viewport()->width() - 2, primary.viewport()->height() / 2 };
    EXPECT(!primary.item_at(trailing).has_value());
    auto trailing_global = primary.viewport()->mapToGlobal(trailing);
    drag_item_to(primary, source.value(), trailing_global);
    ASSERT(received.has_value());
    EXPECT_EQ(received->destination_index, 4u);
    if (latest_delta.has_value())
        strip.refresh(latest_delta.value());
    EXPECT(model.children(1) == (Vector<ModelItemId> {
        ModelItemId::stack({ 70 }), ModelItemId::tab(2), ModelItemId::tab(3), ModelItemId::tab(1),
    }));

    auto empty_stack_header = position_of_item(primary, ModelItemId::stack({ 70 }));
    ASSERT(empty_stack_header.has_value());
    click_item(primary, empty_stack_header.value());
    QApplication::processEvents();
    auto& empty_children = strip.secondary_strip();
    EXPECT_EQ(empty_children.projection_count(), 0u);
    auto second_source = position_of_item(primary, ModelItemId::tab(2));
    ASSERT(second_source.has_value());
    auto empty_row_point = QPoint { empty_children.viewport()->width() - 2, empty_children.viewport()->height() / 2 };
    auto empty_row_global = empty_children.viewport()->mapToGlobal(empty_row_point);
    received.clear();
    latest_delta.clear();
    drag_item_to(primary, second_source.value(), empty_row_global);
    ASSERT(received.has_value());
    ASSERT(received->destination_parent.has_value());
    EXPECT_EQ(received->destination_parent.value(), StackId { 70 });
    EXPECT_EQ(received->destination_index, 0u);
    if (latest_delta.has_value())
        strip.refresh(latest_delta.value());
    EXPECT(model.children(1, StackId { 70 }) == (Vector<ModelItemId> { ModelItemId::tab(2) }));
}

TEST_CASE(ancestor_stack_activation_keeps_its_row_open_across_active_tab_echo_and_refresh)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 30 }, .window_id = 1, .name = "Root"_string }));
    MUST(model.create_stack({ .id = { 31 }, .window_id = 1, .parent_stack = StackId { 30 }, .name = "Middle"_string }));
    MUST(model.create_stack({ .id = { 32 }, .window_id = 1, .parent_stack = StackId { 31 }, .name = "Deep"_string }));
    MUST(model.insert_tabs({
        { .id = 51, .window_id = 1, .parent_stack = StackId { 32 }, .url = stack_strip_url() },
        { .id = 52, .window_id = 1, .parent_stack = StackId { 31 }, .url = stack_strip_url() },
    }));
    Ladybird::TabStackStrip strip(model, 1);
    strip.resize(700, 220);
    strip.show();
    QApplication::processEvents();
    strip.set_on_activate([&](auto id) { strip.set_current_tab(id); });
    strip.set_current_tab(51);
    ASSERT(strip.intermediate_strip_count() == 2u);

    auto* middle_row = strip.intermediate_strip_at(0);
    ASSERT(middle_row);
    auto middle_header = position_of_item(*middle_row, ModelItemId::stack({ 31 }));
    ASSERT(middle_header.has_value());
    click_item(*middle_row, middle_header.value());
    EXPECT(strip.shown_stack() == Optional<StackId> { StackId { 31 } });
    EXPECT_EQ(strip.intermediate_strip_count(), 1u);
    EXPECT(strip.secondary_strip().projection_count() == 2u);

    auto root_header = position_of_item(strip.primary_strip(), ModelItemId::stack({ 30 }));
    ASSERT(root_header.has_value());
    click_item(strip.primary_strip(), root_header.value());
    EXPECT(strip.shown_stack() == Optional<StackId> { StackId { 30 } });
    EXPECT_EQ(strip.intermediate_strip_count(), 0u);
    EXPECT(strip.secondary_strip().projection_count() == 1u);

    MUST(model.set_tab_metadata(52, "Unrelated update"_string, stack_strip_url()));
    TabModelDelta metadata;
    metadata.updated.append(ModelItemId::tab(52));
    strip.refresh(metadata);
    EXPECT(strip.shown_stack() == Optional<StackId> { StackId { 30 } });
    EXPECT_EQ(strip.intermediate_strip_count(), 0u);
    EXPECT(strip.secondary_strip().projection_count() == 1u);
}

TEST_CASE(child_row_new_tab_buttons_follow_content_and_remain_reachable_during_overflow)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 60 }, .window_id = 1, .name = "Outer"_string }));
    MUST(model.create_stack({ .id = { 61 }, .window_id = 1, .parent_stack = StackId { 60 }, .name = "Middle"_string }));
    MUST(model.create_stack({ .id = { 62 }, .window_id = 1, .parent_stack = StackId { 61 }, .name = "Deep"_string }));
    MUST(model.insert_tabs({
        { .id = 80, .window_id = 1, .parent_stack = StackId { 62 }, .url = stack_strip_url() },
        { .id = 83, .window_id = 1, .parent_stack = StackId { 62 }, .url = stack_strip_url() },
        { .id = 82, .window_id = 1, .parent_stack = StackId { 61 }, .url = stack_strip_url() },
        { .id = 81, .window_id = 1, .parent_stack = StackId { 60 }, .url = stack_strip_url() },
    }));
    MUST(model.create_stack({ .id = { 63 }, .window_id = 1, .name = "Empty"_string }));

    Ladybird::TabStackStrip strip(model, 1);
    auto presentation = strip.presentation_options();
    presentation.overflow_mode = Ladybird::TabStripView::OverflowMode::FixedWidthScroll;
    presentation.preferred_horizontal_item_width = 184;
    strip.set_presentation_options(presentation);
    strip.resize(900, 180);
    strip.show();
    QApplication::processEvents();
    strip.set_current_tab(80);
    wait_for_qt_timers(240);
    QApplication::processEvents();

    Vector<StackId> requested_stacks;
    strip.set_on_new_tab_in_stack([&](auto stack_id) { requested_stacks.append(stack_id); });
    ASSERT(strip.intermediate_strip_count() == 2u);

    auto button_for = [](Ladybird::TabStripView& row) {
        return row.findChild<QToolButton*>(QStringLiteral("LadybirdStackNewTabButton"));
    };
    Vector<Ladybird::TabStripView*> rows {
        strip.intermediate_strip_at(0),
        strip.intermediate_strip_at(1),
        &strip.secondary_strip(),
    };
    Vector<StackId> expected_stacks { StackId { 60 }, StackId { 61 }, StackId { 62 } };
    Vector<SessionTabId> expected_last_tabs { 81, 82, 83 };
    for (size_t index = 0; index < rows.size(); ++index) {
        auto* row = rows[index];
        auto* button = button_for(*row);
        ASSERT(button);
        EXPECT(button->isVisible());
        EXPECT_EQ(button->accessibleName(), QStringLiteral("New tab in this stack"));
        EXPECT_EQ(row->horizontalScrollBar()->maximum(), 0);
        auto last_item = ModelItemId::tab(expected_last_tabs[index]);
        auto last_rect = row->item_rect_global(last_item);
        ASSERT(last_rect.has_value());
        auto button_global = QRect(button->mapToGlobal(QPoint {}), button->size());
        EXPECT_EQ(button_global.left(), last_rect->right() + 8);
        EXPECT(button_global.left() < row->mapToGlobal(row->rect().topRight()).x());
        EXPECT(button_global.intersects(QRect(row->viewport()->mapToGlobal(QPoint {}), row->viewport()->size())));
        EXPECT(row->trailing_action_button_contains_global(button_global.center()));
        EXPECT(!row->trailing_action_button_contains_global(last_rect->center()));

        button->click();
        ASSERT(requested_stacks.size() == index + 1);
        EXPECT_EQ(requested_stacks[index], expected_stacks[index]);
    }

    // A drag over the floating action is not an append-drop target, even though it is
    // positioned in otherwise-empty viewport space on these fitting rows.
    size_t drops = 0;
    strip.set_on_drop_requested([&](auto const&) { ++drops; });
    auto source_position = position_of_item(strip.secondary_strip(), ModelItemId::tab(80));
    ASSERT(source_position.has_value());
    auto* secondary_button = button_for(strip.secondary_strip());
    ASSERT(secondary_button);
    auto before_children = model.children(1, StackId { 62 });
    auto button_global = QRect(secondary_button->mapToGlobal(QPoint {}), secondary_button->size());
    drag_item_to(strip.secondary_strip(), source_position.value(), button_global.center());
    EXPECT_EQ(drops, 0u);
    EXPECT(model.children(1, StackId { 62 }) == before_children);

    // Structural changes recompute the button anchor from the row's new last item.
    MUST(model.insert_tab({ .id = 84, .window_id = 1, .parent_stack = StackId { 62 }, .url = stack_strip_url() }));
    TabModelDelta inserted;
    inserted.inserted.append(ModelItemId::tab(84));
    strip.refresh(inserted);
    QApplication::processEvents();
    auto inserted_last_rect = strip.secondary_strip().item_rect_global(ModelItemId::tab(84));
    ASSERT(inserted_last_rect.has_value());
    auto moved_button_global = QRect(secondary_button->mapToGlobal(QPoint {}), secondary_button->size());
    EXPECT(moved_button_global.left() > inserted_last_rect->right());

    // At narrow widths, the fixed-width row scrolls and the button remains in its
    // reserved right slot rather than covering a visible tab or close target.
    presentation.horizontal_row_height = 28;
    strip.set_presentation_options(presentation);
    strip.resize(88, 180);
    QApplication::processEvents();
    strip.set_horizontal_tabs_at_bottom(true);
    for (size_t index = 0; index < rows.size(); ++index) {
        auto* row = rows[index];
        auto* button = button_for(*row);
        ASSERT(button);
        EXPECT(button->isVisible());
        EXPECT_EQ(button->width(), 24);
        EXPECT_EQ(row->height(), 28);
        EXPECT(button->geometry().right() < row->width());
        EXPECT(!button->geometry().intersects(row->viewport()->geometry()));
        EXPECT_EQ(button->geometry().left(), row->viewport()->geometry().right() + 1);
        EXPECT(row->viewport()->width() < 88);
        EXPECT(row->horizontalScrollBar()->maximum() > 0);
        button->click();
        ASSERT(requested_stacks.size() == rows.size() + index + 1);
        EXPECT_EQ(requested_stacks.last(), expected_stacks[index]);
        row->horizontalScrollBar()->setValue(row->horizontalScrollBar()->maximum());
        QApplication::processEvents();
        EXPECT_EQ(button->geometry().left(), row->viewport()->geometry().right() + 1);
    }
    // A reused secondary row must not silently redirect a held press.
    secondary_button->pressed();
    strip.set_current_tab(81);
    secondary_button->clicked();
    EXPECT_EQ(requested_stacks.size(), 2 * rows.size());
    strip.set_current_tab(80);
    QApplication::processEvents();

    strip.set_horizontal_tabs_at_bottom(false);

    strip.set_mode(Ladybird::TabStackStrip::Mode::Vertical);
    EXPECT(!button_for(strip.secondary_strip())->isVisible());
    EXPECT_EQ(strip.intermediate_strip_count(), 0u);
    strip.set_mode(Ladybird::TabStackStrip::Mode::Horizontal);
    strip.set_stack_presentation(Ladybird::TabStackStrip::StackPresentation::Compact);
    EXPECT(!button_for(strip.secondary_strip())->isVisible());
    EXPECT_EQ(strip.intermediate_strip_count(), 0u);
    strip.set_stack_presentation(Ladybird::TabStackStrip::StackPresentation::Accordion);
    EXPECT(!button_for(strip.secondary_strip())->isVisible());
    EXPECT_EQ(strip.intermediate_strip_count(), 0u);
    strip.set_stack_presentation(Ladybird::TabStackStrip::StackPresentation::TwoLevel);
    strip.set_current_tab(80);
    strip.resize(520, 180);
    QApplication::processEvents();

    auto empty_stack_position = position_of_item(strip.primary_strip(), ModelItemId::stack({ 63 }));
    ASSERT(empty_stack_position.has_value());
    click_item(strip.primary_strip(), empty_stack_position.value());
    ASSERT(strip.shown_stack() == Optional<StackId> { StackId { 63 } });
    EXPECT_EQ(strip.secondary_strip().projection_count(), 0u);
    auto* empty_row_button = button_for(strip.secondary_strip());
    ASSERT(empty_row_button);
    EXPECT(empty_row_button->isVisible());
    EXPECT_EQ(empty_row_button->mapToGlobal(QPoint {}).x(), strip.secondary_strip().viewport()->mapToGlobal(QPoint {}).x() + 7);
    empty_row_button->click();
    ASSERT(requested_stacks.size() == 7u);
    EXPECT_EQ(requested_stacks[6], StackId { 63 });
}
