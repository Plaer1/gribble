/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/TabStackStrip.h>

#include <AK/NumericLimits.h>
#include <UI/Qt/TabStripView.h>

#include <QApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QScrollBar>
#include <QString>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

namespace Ladybird {

static constexpr size_t maximum_breadcrumb_depth = 65;
static constexpr int horizontal_strip_row_height = 36;
static constexpr int drag_timer_interval_ms = 30;
static constexpr int drag_autoscroll_edge_size = 28;

TabStackStrip::TabStackStrip(WebView::TabModel const& model, WebView::SessionWindowId window_id, QWidget* parent)
    : QWidget(parent)
    , m_model(model)
    , m_window_id(window_id)
{
    m_drag_clock.start();
    m_drag_timer = new QTimer(this);
    m_drag_timer->setInterval(drag_timer_interval_ms);
    QObject::connect(m_drag_timer, &QTimer::timeout, this, [this] { advance_drag_timer(); });
    m_layout = new QVBoxLayout(this);
    m_layout->setContentsMargins(0, 0, 0, 0);
    m_layout->setSpacing(0);

    m_primary_strip = new TabStripView(m_model, m_window_id, this);
    m_secondary_strip = new TabStripView(m_model, m_window_id, this);
    m_drag_ghost = new QLabel(nullptr, Qt::ToolTip | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus);
    m_drag_ghost->setObjectName(QStringLiteral("tabStackDragGhost"));
    m_drag_ghost->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_drag_ghost->setAttribute(Qt::WA_ShowWithoutActivating);
    m_drag_ghost->setFocusPolicy(Qt::NoFocus);
    m_drag_ghost->hide();
    m_primary_strip->set_drag_autoscroll_enabled(false);
    m_secondary_strip->set_drag_autoscroll_enabled(false);
    m_primary_strip->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_secondary_strip->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_primary_strip->setFixedHeight(horizontal_strip_row_height);
    m_secondary_strip->setFixedHeight(horizontal_strip_row_height);
    m_breadcrumb_layout = new QHBoxLayout;
    m_breadcrumb_layout->setContentsMargins(0, 0, 0, 0);
    m_breadcrumb_layout->setSpacing(2);
    m_up_button = new QToolButton(this);
    m_up_button->setText("Up");
    m_up_button->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_breadcrumb_layout->addWidget(m_up_button);
    m_layout->addWidget(m_primary_strip);
    m_layout->addLayout(m_breadcrumb_layout);
    m_layout->addWidget(m_secondary_strip);

    m_primary_strip->set_projection(TabStripView::Axis::Horizontal);
    m_secondary_strip->set_projection(TabStripView::Axis::Horizontal, WebView::StackId { 0 }, false);
    QObject::connect(m_primary_strip->horizontalScrollBar(), &QScrollBar::rangeChanged, this, [this](int, int) {
        update_horizontal_row_heights();
    });
    QObject::connect(m_secondary_strip->horizontalScrollBar(), &QScrollBar::rangeChanged, this, [this](int, int) {
        update_horizontal_row_heights();
    });
    update_horizontal_row_heights();
    m_secondary_strip->hide();
    m_breadcrumb_path.clear();
    m_up_button->hide();
    m_up_button->setEnabled(false);

    forward_requested_actions();
    QObject::connect(m_up_button, &QToolButton::clicked, this, [this] {
        if (!m_shown_stack.has_value())
            return;
        auto* current = m_model.stack(m_shown_stack.value());
        if (current && current->parent_stack.has_value())
            navigate_to_stack(current->parent_stack.value(), true);
        else {
            m_shown_stack.clear();
            update_projections_and_selection();
        }
    });
}

TabStackStrip::~TabStackStrip()
{
    cancel_drag();
    delete m_drag_ghost;
    m_drag_ghost = nullptr;
    set_primary_host(nullptr);
}

void TabStackStrip::set_primary_host(QWidget* host)
{
    auto* primary = m_primary_strip.data();
    if (!primary)
        return;

    auto was_explicitly_hidden = primary->isHidden();
    auto* destination = host ? host : this;
    if (primary->parentWidget() != destination) {
        if (auto* old_layout = primary->parentWidget() ? primary->parentWidget()->layout() : nullptr)
            old_layout->removeWidget(primary);
        primary->setParent(destination);
    }
    if (!host && m_layout->indexOf(primary) < 0)
        m_layout->insertWidget(0, primary);
    if (was_explicitly_hidden)
        primary->hide();
    else
        primary->show();
}

void TabStackStrip::apply_chrome_palette(QPalette const& palette)
{
    setPalette(palette);
    setAutoFillBackground(true);
    for (auto* strip : { m_primary_strip.data(), m_secondary_strip }) {
        strip->setPalette(palette);
        strip->viewport()->setPalette(palette);
    }
    if (auto* popup_strip = compact_stack_popup_strip()) {
        popup_strip->setPalette(palette);
        popup_strip->viewport()->setPalette(palette);
    }
}

void TabStackStrip::set_presentation_options(TabStripView::PresentationOptions options)
{
    options.active_tab_minimum_width = clamp(options.active_tab_minimum_width, 60, 480);
    options.stacking_drop_delay_ms = clamp(options.stacking_drop_delay_ms, static_cast<u64>(100), static_cast<u64>(2000));
    if (m_drag_source.has_value())
        cancel_drag();
    m_presentation_options = options;
    auto application_font = QApplication::font();
    m_primary_strip->setFont(application_font);
    m_secondary_strip->setFont(application_font);
    m_primary_strip->set_presentation_options(options);
    m_secondary_strip->set_presentation_options(options);
    if (auto* popup_strip = compact_stack_popup_strip()) {
        popup_strip->setFont(application_font);
        popup_strip->set_presentation_options(options);
    }
    update_horizontal_row_heights();
}

void TabStackStrip::forward_requested_actions()
{
    auto install = [this](TabStripView& view) {
        view.set_on_activate([this](auto item) { handle_user_activation(item); });
        view.set_cycle_callback([this](int direction) {
            if (m_cycle_callback)
                m_cycle_callback(direction);
        });
        view.set_on_leaf_double_clicked([this](auto item) {
            if (item.kind == WebView::ModelItemId::Kind::Tab && m_on_leaf_double_clicked)
                m_on_leaf_double_clicked(item.value);
        });
        view.set_on_context_requested([this](auto item, auto position) {
            if (m_on_context_requested)
                m_on_context_requested(item, position);
        });
        view.set_on_reorder_requested([this](auto item, int direction) {
            if (m_on_reorder_requested)
                m_on_reorder_requested(item, direction);
        });
        view.set_on_close_requested([this](auto item) {
            if (m_on_close_requested)
                m_on_close_requested(item);
        });
        view.set_on_stack_toggle_requested([this](auto item) {
            if (m_on_stack_toggle_requested)
                m_on_stack_toggle_requested(item);
        });
        view.set_on_drag_event([this](auto const& event) { handle_drag_event(event); });
        auto is_primary = &view == m_primary_strip.data();
        view.set_native_drag_callbacks(
            [this](auto item) -> Optional<String> {
                if (!m_native_drag_ticket_callback || !model_item_exists_in_window(item))
                    return {};
                return m_native_drag_ticket_callback(item);
            },
            [this, is_primary](auto ticket, auto position, auto target, bool is_drop) {
                return handle_native_drag_event(ticket, position, target, is_drop, is_primary);
            },
            [this](auto ticket, bool accepted) {
                if (m_native_drag_finish_callback)
                    m_native_drag_finish_callback(ticket, accepted);
                cancel_drag();
            });
    };
    install(*m_primary_strip);
    install(*m_secondary_strip);
}

void TabStackStrip::set_native_drag_callbacks(NativeDragTicketCallback ticket, NativeDragResolveCallback resolve, NativeCrossWindowDropCallback cross_drop, NativeDragFinishCallback finish, NativeContentDropCallback content_drop)
{
    m_native_drag_ticket_callback = AK::move(ticket);
    m_native_drag_resolve_callback = AK::move(resolve);
    m_native_cross_window_drop_callback = AK::move(cross_drop);
    m_native_drag_finish_callback = AK::move(finish);
    m_native_content_drop_callback = AK::move(content_drop);
    // Reinstall the event closures now that owner callbacks are available.
    forward_requested_actions();
}

bool TabStackStrip::dispatch_native_content_drop(QObject const* source_object, QMimeData const& mime_data, QPoint global_position, bool is_drop)
{
    if (!m_native_drag_resolve_callback || !m_native_content_drop_callback)
        return false;
    auto ticket = TabStripView::ticket_from_drag_payload(source_object, mime_data);
    if (!ticket.has_value())
        return false;
    auto source = m_native_drag_resolve_callback(ticket->bytes_as_string_view(), is_drop);
    if (!source.has_value() || source->owner.isNull())
        return false;

    if (source->item.kind == WebView::ModelItemId::Kind::Tab) {
        auto* record = m_model.tab(source->item.value);
        if (!record || record->window_id != source->window_id || record->pinned)
            return false;
    } else if (source->item.kind == WebView::ModelItemId::Kind::Stack) {
        auto* record = m_model.stack({ source->item.value });
        if (!record || record->window_id != source->window_id || record->parent_stack.has_value())
            return false;
    } else {
        return false;
    }
    return m_native_content_drop_callback(source.value(), global_position, is_drop);
}

bool TabStackStrip::handle_native_drag_event(StringView nonce, QPoint global_position, Optional<WebView::ModelItemId> target, bool is_drop, bool is_primary)
{
    m_drag_pointer_global = global_position;
    if (!m_native_drag_resolve_callback)
        return false;
    auto source = m_native_drag_resolve_callback(nonce, is_drop);
    if (!source.has_value() || source->owner.isNull())
        return false;

    if (source->item.kind == WebView::ModelItemId::Kind::Tab) {
        auto* source_item_record = m_model.tab(source->item.value);
        if (!source_item_record || source_item_record->window_id != source->window_id || source_item_record->pinned)
            return false;
    } else if (source->item.kind == WebView::ModelItemId::Kind::Stack) {
        auto* source_item_record = m_model.stack({ source->item.value });
        if (!source_item_record || source_item_record->window_id != source->window_id || source_item_record->parent_stack.has_value())
            return false;
    } else {
        return false;
    }

    // A source owned by this top-level window stays on the existing intent path;
    // only a different owner reaches BrowserWindow's cross-window transfer callback.
    if (source->owner == window()) {
        auto source_item = source->item;
        if (!m_drag_source.has_value() || m_drag_source.value() != source_item || !model_item_exists_in_window(source_item))
            return false;
        if (target.has_value() && target.value() != source_item && !model_item_exists_in_window(target.value()))
            return false;
        m_drag_source = source_item;
        update_drag_target(global_position, static_cast<u64>(max<qint64>(0, m_drag_clock.elapsed())));
        if (!is_drop)
            return true;
        auto now_ms = static_cast<u64>(max<qint64>(0, m_drag_clock.elapsed()));
        auto result = m_drag_intent.drop({ static_cast<double>(global_position.x()), static_cast<double>(global_position.y()) }, now_ms);
        Optional<TabStackDragIntent::DropIntent> intent;
        if (!result.is_error())
            intent = result.release_value();
        cancel_drag();
        if (!intent.has_value() || !m_on_drop_requested)
            return false;
        m_on_drop_requested(intent.value());
        return true;
    }

    if (!is_primary || !m_native_cross_window_drop_callback)
        return false;
    return m_native_cross_window_drop_callback(source.value(), global_position, is_primary, is_drop);
}

bool TabStackStrip::model_item_exists_in_window(WebView::ModelItemId item) const
{
    if (item.value <= 0)
        return false;
    if (item.kind == WebView::ModelItemId::Kind::Tab) {
        auto* record = m_model.tab(item.value);
        return record && record->window_id == m_window_id;
    }
    if (item.kind == WebView::ModelItemId::Kind::Stack) {
        auto* stack = m_model.stack({ item.value });
        return stack && stack->window_id == m_window_id;
    }
    return false;
}

void TabStackStrip::update_drag_feedback(QPoint global_position, Optional<QRect> const& target_rect)
{
    m_primary_strip->set_drag_feedback({}, {}, 0.0, {});
    m_secondary_strip->set_drag_feedback({}, {}, 0.0, {});
    if (!m_drag_target.has_value() || !target_rect.has_value())
        return;

    auto target = m_drag_target.value();
    auto* target_view = m_primary_strip->item_rect_global(target).has_value() ? m_primary_strip.data() : m_secondary_strip;
    auto feedback = TabStripView::DragFeedback::ReorderBefore;
    auto progress = m_drag_intent.group_progress(static_cast<u64>(max<qint64>(0, m_drag_clock.elapsed())));
    QString hint;
    // NB: A dwell over a stack groups into it; a dwell over a tab stacks the two tabs together.
    if (!m_presentation_options.stacking_enabled) {
        auto coordinate = m_mode == Mode::Horizontal ? global_position.x() : global_position.y();
        auto center = m_mode == Mode::Horizontal ? target_rect->center().x() : target_rect->center().y();
        feedback = coordinate < center ? TabStripView::DragFeedback::ReorderBefore : TabStripView::DragFeedback::ReorderAfter;
    } else if (m_drag_group_ready) {
        feedback = TabStripView::DragFeedback::Group;
        if (target.kind == WebView::ModelItemId::Kind::Stack) {
            if (auto* stack = m_model.stack({ target.value }); stack && !stack->name.is_empty()) {
                auto bytes = stack->name.bytes_as_string_view();
                hint = QStringLiteral("Add to %1").arg(QString::fromUtf8(bytes.characters_without_null_termination(), static_cast<qsizetype>(bytes.length())));
            } else {
                hint = QStringLiteral("Add to stack");
            }
        } else if (auto* tab = m_model.tab(target.value); tab && (!tab->display_title_override.has_value() ? !tab->title.is_empty() : !tab->display_title_override->is_empty())) {
            auto const& display_title = tab->display_title_override.has_value() ? tab->display_title_override.value() : tab->title;
            auto bytes = display_title.bytes_as_string_view();
            hint = QStringLiteral("Stack with %1").arg(QString::fromUtf8(bytes.characters_without_null_termination(), static_cast<qsizetype>(bytes.length())));
        } else {
            hint = QStringLiteral("Stack with tab");
        }
    } else if (progress > 0.0) {
        feedback = TabStripView::DragFeedback::GroupPending;
    } else {
        auto coordinate = m_mode == Mode::Horizontal ? global_position.x() : global_position.y();
        auto center = m_mode == Mode::Horizontal ? target_rect->center().x() : target_rect->center().y();
        feedback = coordinate < center ? TabStripView::DragFeedback::ReorderBefore : TabStripView::DragFeedback::ReorderAfter;
    }
    target_view->set_drag_feedback(target, feedback, progress, hint);
}

void TabStackStrip::update_drag_target(QPoint global_position, u64 now_ms)
{
    m_drag_pointer_global = global_position;
    Optional<WebView::ModelItemId> target;
    Optional<QRect> target_rect;
    for (auto* view : { m_primary_strip.data(), m_secondary_strip }) {
        auto candidate = view->item_at_global(global_position);
        if (!candidate.has_value() || (m_drag_source.has_value() && candidate.value() == m_drag_source.value()))
            continue;
        auto candidate_rect = view->item_rect_global(candidate.value());
        if (!candidate_rect.has_value())
            continue;
        target = candidate.value();
        target_rect = candidate_rect.value();
        break;
    }

    m_drag_target = target;
    if (target.has_value()) {
        auto result = m_drag_intent.update_hover(target, m_window_id,
            { static_cast<double>(target_rect->x()), static_cast<double>(target_rect->y()), static_cast<double>(target_rect->width()), static_cast<double>(target_rect->height()) },
            { static_cast<double>(global_position.x()), static_cast<double>(global_position.y()) }, now_ms);
        if (result.is_error()) {
            cancel_drag();
            return;
        }
    } else {
        auto result = m_drag_intent.update_hover({}, 0, {},
            { static_cast<double>(global_position.x()), static_cast<double>(global_position.y()) }, now_ms);
        if (result.is_error()) {
            cancel_drag();
            return;
        }
    }
    m_drag_group_ready = m_drag_intent.is_group_ready();
    update_drag_feedback(global_position, target_rect);
    update_drag_timer();
}

void TabStackStrip::update_drag_timer()
{
    if (!m_drag_source.has_value()) {
        m_drag_timer->stop();
        return;
    }

    auto visible_view_at_pointer = [&]() -> TabStripView* {
        TabStripView* views[] { m_primary_strip.data(), m_secondary_strip };
        auto view_count = m_mode == Mode::Horizontal ? 2u : 1u;
        for (size_t index = 0; index < view_count; ++index) {
            auto* view = views[index];
            auto* viewport = view->viewport();
            if (!view->isVisible() || !viewport->isVisible())
                continue;
            QRect viewport_global(viewport->mapToGlobal(QPoint {}), viewport->size());
            if (viewport_global.contains(m_drag_pointer_global))
                return view;
        }
        return nullptr;
    };

    auto* view = visible_view_at_pointer();
    auto dwell_pending = m_drag_target.has_value() && !m_drag_group_ready;
    if (!view) {
        if (dwell_pending) {
            if (!m_drag_timer->isActive())
                m_drag_timer->start();
        } else {
            m_drag_timer->stop();
        }
        return;
    }

    auto* scrollbar = m_mode == Mode::Horizontal ? view->horizontalScrollBar() : view->verticalScrollBar();
    auto viewport_origin = view->viewport()->mapToGlobal(QPoint {});
    auto edge_coordinate = m_mode == Mode::Horizontal
        ? m_drag_pointer_global.x() - viewport_origin.x()
        : m_drag_pointer_global.y() - viewport_origin.y();
    auto viewport_extent = m_mode == Mode::Horizontal ? view->viewport()->width() : view->viewport()->height();
    int direction = 0;
    if (edge_coordinate < drag_autoscroll_edge_size)
        direction = -1;
    else if (edge_coordinate >= viewport_extent - drag_autoscroll_edge_size)
        direction = 1;

    if ((direction < 0 && scrollbar->value() <= scrollbar->minimum())
        || (direction > 0 && scrollbar->value() >= scrollbar->maximum()))
        direction = 0;

    if (direction == 0) {
        if (dwell_pending) {
            if (!m_drag_timer->isActive())
                m_drag_timer->start();
        } else {
            m_drag_timer->stop();
        }
        return;
    }
    if (!m_drag_timer->isActive())
        m_drag_timer->start();
}

void TabStackStrip::advance_drag_timer()
{
    if (!m_drag_source.has_value()) {
        m_drag_timer->stop();
        return;
    }

    // The stationary-pointer case needs timer-driven intent updates too: without another native
    // mouse-move event, an elapsed group dwell would otherwise remain painted as a reorder until
    // the eventual drop. update_drag_target also re-hit-tests the stable target after scrolling.
    auto now_ms = static_cast<u64>(max<qint64>(0, m_drag_clock.elapsed()));
    update_drag_target(m_drag_pointer_global, now_ms);
    if (!m_drag_source.has_value())
        return;

    TabStripView* view = nullptr;
    TabStripView* views[] { m_primary_strip.data(), m_secondary_strip };
    auto view_count = m_mode == Mode::Horizontal ? 2u : 1u;
    for (size_t index = 0; index < view_count; ++index) {
        auto* candidate = views[index];
        auto* viewport = candidate->viewport();
        if (!candidate->isVisible() || !viewport->isVisible())
            continue;
        QRect viewport_global(viewport->mapToGlobal(QPoint {}), viewport->size());
        if (viewport_global.contains(m_drag_pointer_global)) {
            view = candidate;
            break;
        }
    }
    if (!view) {
        if (!m_drag_target.has_value() || m_drag_group_ready)
            m_drag_timer->stop();
        return;
    }

    auto* scrollbar = m_mode == Mode::Horizontal ? view->horizontalScrollBar() : view->verticalScrollBar();
    auto viewport_origin = view->viewport()->mapToGlobal(QPoint {});
    auto edge_coordinate = m_mode == Mode::Horizontal
        ? m_drag_pointer_global.x() - viewport_origin.x()
        : m_drag_pointer_global.y() - viewport_origin.y();
    auto viewport_extent = m_mode == Mode::Horizontal ? view->viewport()->width() : view->viewport()->height();
    int direction = edge_coordinate < drag_autoscroll_edge_size ? -1 : (edge_coordinate >= viewport_extent - drag_autoscroll_edge_size ? 1 : 0);
    if ((direction < 0 && scrollbar->value() <= scrollbar->minimum())
        || (direction > 0 && scrollbar->value() >= scrollbar->maximum()))
        direction = 0;
    if (direction == 0) {
        if (!m_drag_target.has_value() || m_drag_group_ready)
            m_drag_timer->stop();
        return;
    }

    auto step = clamp(scrollbar->pageStep() / 10, 24, 96);
    auto previous_value = scrollbar->value();
    scrollbar->setValue(previous_value + direction * step);
    if (scrollbar->value() == previous_value) {
        m_drag_timer->stop();
        return;
    }

    // The pointer stays in place while content moves beneath it. Resolve the new stable-ID target
    // after every step so feedback and dwell never refer to the row that just scrolled away.
    update_drag_target(m_drag_pointer_global, static_cast<u64>(max<qint64>(0, m_drag_clock.elapsed())));
}

void TabStackStrip::handle_drag_event(TabStripView::DragEvent const& event)
{
    auto now_ms = static_cast<u64>(max<qint64>(0, m_drag_clock.elapsed()));
    if (event.kind == TabStripView::DragEvent::Kind::Started) {
        cancel_drag();
        if (!model_item_exists_in_window(event.source))
            return;
        TabStackDragIntent::Config config;
        config.axis = m_mode == Mode::Horizontal ? TabStackDragIntent::Axis::Horizontal : TabStackDragIntent::Axis::Vertical;
        config.group_dwell_ms = m_presentation_options.stacking_drop_delay_ms;
        config.grouping_enabled = m_presentation_options.stacking_enabled;
        m_drag_intent = TabStackDragIntent(config);
        auto result = m_drag_intent.begin(event.source, m_window_id,
            { static_cast<double>(event.global_position.x()), static_cast<double>(event.global_position.y()) }, now_ms);
        if (result.is_error())
            return;
        m_drag_source = event.source;
        return;
    }

    if (event.kind == TabStripView::DragEvent::Kind::FallbackStarted) {
        TabStripView* source_view = m_primary_strip.data();
        if (!source_view->projects(event.source))
            source_view = m_secondary_strip;
        m_drag_ghost_hot_spot = {};
        auto preview = source_view->drag_preview(event.source, m_drag_ghost_hot_spot);
        m_drag_ghost->setPixmap(preview);
        m_drag_ghost->setAccessibleName(QStringLiteral("Moving tab"));
        m_drag_ghost->adjustSize();
        m_drag_ghost->move(event.global_position - m_drag_ghost_hot_spot);
        m_drag_ghost->show();
        m_drag_ghost->raise();
        return;
    }

    if (!m_drag_source.has_value() || event.source != m_drag_source.value())
        return;
    if (event.kind == TabStripView::DragEvent::Kind::Canceled) {
        cancel_drag();
        return;
    }

    update_drag_target(event.global_position, now_ms);
    if (m_drag_ghost->isVisible())
        m_drag_ghost->move(event.global_position - m_drag_ghost_hot_spot);
    if (event.kind != TabStripView::DragEvent::Kind::Dropped || !m_drag_source.has_value())
        return;

    auto result = m_drag_intent.drop(
        { static_cast<double>(event.global_position.x()), static_cast<double>(event.global_position.y()) }, now_ms);
    Optional<TabStackDragIntent::DropIntent> intent;
    if (!result.is_error())
        intent = result.release_value();
    cancel_drag();
    if (intent.has_value() && m_on_drop_requested)
        m_on_drop_requested(intent.value());
}

void TabStackStrip::cancel_drag()
{
    m_drag_timer->stop();
    m_drag_intent.cancel();
    m_drag_source.clear();
    m_drag_target.clear();
    m_drag_group_ready = false;
    m_drag_pointer_global = {};
    if (m_drag_ghost)
        m_drag_ghost->hide();
    if (m_primary_strip)
        m_primary_strip->set_drag_feedback({}, {});
    if (m_secondary_strip)
        m_secondary_strip->set_drag_feedback({}, {});
}

void TabStackStrip::set_primary_width(Optional<int> width)
{
    auto* primary = m_primary_strip.data();
    if (!primary)
        return;
    auto* parent_layout = primary->parentWidget() ? primary->parentWidget()->layout() : nullptr;
    if (!parent_layout)
        parent_layout = m_layout;

    if (width.has_value()) {
        primary->setFixedWidth(width.value());
        parent_layout->setAlignment(primary, Qt::AlignLeft | Qt::AlignTop);
        primary->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        return;
    }

    primary->setMinimumWidth(0);
    primary->setMaximumWidth(QWIDGETSIZE_MAX);
    parent_layout->setAlignment(primary, Qt::Alignment {});
    if (m_mode == Mode::Horizontal)
        primary->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    else
        primary->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
}

void TabStackStrip::update_horizontal_row_heights()
{
    auto update_height = [this](TabStripView* view) {
        auto row_height = m_presentation_options.show_tab_thumbnails
            ? max(m_presentation_options.horizontal_row_height, m_presentation_options.tab_thumbnail_height + 8)
            : m_presentation_options.horizontal_row_height;
        view->setFixedHeight(row_height);
    };

    if (m_mode == Mode::Horizontal && m_primary_strip)
        update_height(m_primary_strip);
    update_height(m_secondary_strip);
}

void TabStackStrip::set_mode(Mode mode)
{
    if (m_mode == mode)
        return;
    cancel_drag();
    m_mode = mode;
    if (m_mode == Mode::Horizontal) {
        auto row_height = m_presentation_options.show_tab_thumbnails
            ? max(m_presentation_options.horizontal_row_height, m_presentation_options.tab_thumbnail_height + 8)
            : m_presentation_options.horizontal_row_height;
        m_primary_strip->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        m_primary_strip->setFixedHeight(row_height);
        m_secondary_strip->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        m_secondary_strip->setFixedHeight(row_height);
    } else {
        m_primary_strip->setMinimumHeight(0);
        m_primary_strip->setMaximumHeight(QWIDGETSIZE_MAX);
        m_primary_strip->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    }
    update_projections_and_selection();
    update_horizontal_row_heights();
}

void TabStackStrip::set_current_tab(WebView::SessionTabId id)
{
    auto* record = m_model.tab(id);
    if (!record || record->window_id != m_window_id) {
        m_current_tab.clear();
        m_shown_stack.clear();
    } else {
        m_current_tab = id;
        m_shown_stack = record->parent_stack;
    }
    update_projections_and_selection();
}

void TabStackStrip::refresh(WebView::TabModelDelta const& delta)
{
    if (m_drag_source.has_value() && (!model_item_exists_in_window(m_drag_source.value()) || (m_drag_target.has_value() && !model_item_exists_in_window(m_drag_target.value()))))
        cancel_drag();
    repair_navigation_after_change();

    auto configured_secondary_root = m_shown_stack.value_or(WebView::StackId { 0 });
    bool primary_projection_changed = m_configured_mode != m_mode;
    bool secondary_projection_changed = m_configured_secondary_root != configured_secondary_root;
    if (primary_projection_changed) {
        m_primary_strip->set_projection(m_mode == Mode::Vertical ? TabStripView::Axis::Vertical : TabStripView::Axis::Horizontal);
        m_configured_mode = m_mode;
    }
    if (secondary_projection_changed) {
        m_secondary_strip->set_projection(TabStripView::Axis::Horizontal, configured_secondary_root, false);
        m_configured_secondary_root = configured_secondary_root;
    }

    if (!primary_projection_changed)
        m_primary_strip->refresh(delta);
    if (!secondary_projection_changed)
        m_secondary_strip->refresh(delta);
    if (auto* popup_strip = compact_stack_popup_strip())
        popup_strip->refresh(delta);
    update_projections_and_selection();
}

size_t TabStackStrip::breadcrumb_control_count() const
{
    if (m_mode != Mode::Horizontal || !m_shown_stack.has_value())
        return 0;
    return m_breadcrumb_path.size() + (m_breadcrumb_path.size() > 1 ? 1 : 0);
}

Vector<WebView::SessionTabId> TabStackStrip::selected_tab_ids() const
{
    Vector<WebView::SessionTabId> result;
    auto append = [&](TabStripView const& view) {
        for (auto id : view.selected_tab_ids()) {
            if (!result.contains_slow(id))
                result.append(id);
        }
    };
    append(*m_primary_strip);
    append(*m_secondary_strip);
    if (m_compact_popup_strip)
        append(*m_compact_popup_strip);
    return result;
}

void TabStackStrip::clear_multi_selection()
{
    m_primary_strip->clear_multi_selection();
    m_secondary_strip->clear_multi_selection();
    if (m_compact_popup_strip)
        m_compact_popup_strip->clear_multi_selection();
}

void TabStackStrip::handle_user_activation(WebView::ModelItemId item)
{
    clear_multi_selection();
    if (item.kind == WebView::ModelItemId::Kind::Tab) {
        auto* record = m_model.tab(item.value);
        if (!record || record->window_id != m_window_id)
            return;
        set_current_tab(record->id);
        if (m_on_activate)
            m_on_activate(record->id);
        return;
    }
    if (item.kind != WebView::ModelItemId::Kind::Stack)
        return;
    auto* stack = m_model.stack({ item.value });
    if (!stack || stack->window_id != m_window_id)
        return;

    if (m_mode == Mode::Horizontal && m_stack_presentation == StackPresentation::Compact) {
        // A second click on the stack that holds the current tab lists its tabs; otherwise activate its tab.
        if (m_current_tab.has_value() && is_descendant_of(m_current_tab.value(), stack->id)) {
            show_compact_stack_popup(stack->id);
            return;
        }
    }
    if (m_mode == Mode::Horizontal && m_stack_presentation == StackPresentation::Accordion && stack->collapsed && m_on_stack_toggle_requested)
        m_on_stack_toggle_requested(WebView::ModelItemId::stack(stack->id));

    m_shown_stack = stack->id;
    m_current_tab = preferred_descendant(stack->id);
    update_projections_and_selection();
    if (m_current_tab.has_value() && m_on_activate)
        m_on_activate(m_current_tab.value());
}

void TabStackStrip::set_stack_presentation(StackPresentation presentation)
{
    if (m_stack_presentation == presentation)
        return;
    cancel_drag();
    close_compact_stack_popup();
    m_stack_presentation = presentation;
    update_projections_and_selection();
}

TabStripView* TabStackStrip::compact_stack_popup_strip() const
{
    return m_compact_popup ? m_compact_popup_strip : nullptr;
}

void TabStackStrip::close_compact_stack_popup()
{
    if (!m_compact_popup)
        return;
    auto* popup = m_compact_popup.data();
    m_compact_popup.clear();
    m_compact_popup_strip = nullptr;
    popup->hide();
    popup->deleteLater();
}

void TabStackStrip::show_compact_stack_popup(WebView::StackId stack_id)
{
    auto const* stack = m_model.stack(stack_id);
    if (!stack || stack->window_id != m_window_id)
        return;
    close_compact_stack_popup();

    auto* popup = new QFrame(this, Qt::Popup);
    auto popup_palette = palette();
    popup->setPalette(popup_palette);
    popup->setAutoFillBackground(true);
    popup->setObjectName("CompactStackPopup");
    popup->setAttribute(Qt::WA_DeleteOnClose);
    popup->setFrameShape(QFrame::StyledPanel);
    auto* layout = new QVBoxLayout(popup);
    layout->setContentsMargins(2, 2, 2, 2);
    // One virtualized view lists the whole stack, so a stack of thousands of tabs costs one widget.
    auto* list = new TabStripView(m_model, m_window_id, popup);
    list->setFont(QApplication::font());
    list->setPalette(popup_palette);
    list->viewport()->setPalette(popup_palette);
    list->set_presentation_options(m_presentation_options);
    list->set_drag_autoscroll_enabled(false);
    list->set_projection(TabStripView::Axis::Vertical, stack_id, true);
    if (m_current_tab.has_value())
        list->set_selected(WebView::ModelItemId::tab(m_current_tab.value()));
    layout->addWidget(list);
    if (m_icon_provider) {
        list->set_icon_provider([this](WebView::SessionTabId id) -> QIcon {
            return m_icon_provider ? m_icon_provider(id) : QIcon {};
        });
    }
    if (m_loading_provider) {
        list->set_loading_provider([this](WebView::SessionTabId id) {
            return m_loading_provider && m_loading_provider(id);
        });
    }
    if (m_attention_provider)
        list->set_attention_provider([this](WebView::SessionTabId id) { return m_attention_provider && m_attention_provider(id); });
    if (m_thumbnail_provider)
        list->set_thumbnail_provider([this](WebView::SessionTabId id, QSize size) { return m_thumbnail_provider ? m_thumbnail_provider(id, size) : Optional<QPixmap> {}; });
    if (m_memory_details_provider)
        list->set_memory_details_provider([this](WebView::SessionTabId id) { return m_memory_details_provider ? m_memory_details_provider(id) : QString {}; });
    list->set_on_activate([this](WebView::ModelItemId item) {
        if (item.kind != WebView::ModelItemId::Kind::Tab)
            return;
        close_compact_stack_popup();
        handle_user_activation(item);
    });
    list->set_cycle_callback([this](int direction) {
        if (m_cycle_callback)
            m_cycle_callback(direction);
    });
    list->set_on_context_requested([this](auto item, auto position) {
        if (m_on_context_requested)
            m_on_context_requested(item, position);
    });
    list->set_on_reorder_requested([this](auto item, int direction) {
        if (m_on_reorder_requested)
            m_on_reorder_requested(item, direction);
    });
    list->set_on_close_requested([this](auto item) {
        if (m_on_close_requested)
            m_on_close_requested(item);
    });
    list->set_on_stack_toggle_requested([this](auto item) {
        if (m_on_stack_toggle_requested)
            m_on_stack_toggle_requested(item);
    });

    constexpr int row_height = 32;
    auto rows = static_cast<int>(min<size_t>(list->projection_count(), 14));
    popup->resize(340, max(rows, 1) * row_height + 8);
    auto anchor = m_primary_strip->item_rect_global(WebView::ModelItemId::stack(stack_id));
    auto origin = anchor.has_value() ? anchor->bottomLeft() : mapToGlobal(rect().bottomLeft());
    popup->move(origin);
    m_compact_popup = popup;
    m_compact_popup_strip = list;
    QObject::connect(popup, &QObject::destroyed, this, [this, popup] {
        if (m_compact_popup.data() == popup || !m_compact_popup) {
            m_compact_popup.clear();
            m_compact_popup_strip = nullptr;
        }
    });
    popup->show();
    if (m_current_tab.has_value())
        list->ensure_visible(WebView::ModelItemId::tab(m_current_tab.value()));
}

void TabStackStrip::navigate_to_stack(WebView::StackId id, bool preserve_current_tab)
{
    auto* stack = m_model.stack(id);
    if (!stack || stack->window_id != m_window_id)
        return;
    m_shown_stack = id;
    if (!preserve_current_tab)
        m_current_tab = preferred_descendant(id);
    update_projections_and_selection();
}

Optional<WebView::SessionTabId> TabStackStrip::preferred_descendant(WebView::StackId stack_id) const
{
    auto* stack = m_model.stack(stack_id);
    if (!stack || stack->window_id != m_window_id)
        return {};
    if (stack->last_active_tab.has_value() && is_descendant_of(stack->last_active_tab.value(), stack_id))
        return stack->last_active_tab.value();

    Vector<WebView::ModelItemId> pending;
    auto children = m_model.children(m_window_id, stack_id);
    for (size_t index = children.size(); index > 0; --index)
        pending.append(children[index - 1]);
    while (!pending.is_empty()) {
        auto item = pending.take_last();
        if (item.kind == WebView::ModelItemId::Kind::Tab) {
            auto* record = m_model.tab(item.value);
            if (record && record->window_id == m_window_id)
                return record->id;
            continue;
        }
        if (item.kind != WebView::ModelItemId::Kind::Stack)
            continue;
        auto* child_stack = m_model.stack({ item.value });
        if (!child_stack || child_stack->window_id != m_window_id)
            continue;
        auto child_items = m_model.children(m_window_id, child_stack->id);
        for (size_t index = child_items.size(); index > 0; --index)
            pending.append(child_items[index - 1]);
    }
    return {};
}

bool TabStackStrip::is_descendant_of(WebView::SessionTabId tab_id, WebView::StackId stack_id) const
{
    auto* record = m_model.tab(tab_id);
    if (!record || record->window_id != m_window_id)
        return false;
    auto parent = record->parent_stack;
    size_t depth = 0;
    while (parent.has_value() && depth++ <= maximum_breadcrumb_depth) {
        if (parent.value() == stack_id)
            return true;
        auto* current = m_model.stack(parent.value());
        if (!current || current->window_id != m_window_id)
            return false;
        parent = current->parent_stack;
    }
    return false;
}

Optional<WebView::ModelItemId> TabStackStrip::direct_child_containing(WebView::SessionTabId tab_id, WebView::StackId stack_id) const
{
    auto* record = m_model.tab(tab_id);
    if (!record || record->window_id != m_window_id)
        return {};
    WebView::ModelItemId child = WebView::ModelItemId::tab(tab_id);
    auto parent = record->parent_stack;
    size_t depth = 0;
    while (parent.has_value() && depth++ <= maximum_breadcrumb_depth) {
        if (parent.value() == stack_id)
            return child;
        child = WebView::ModelItemId::stack(parent.value());
        auto* current = m_model.stack(parent.value());
        if (!current || current->window_id != m_window_id)
            return {};
        parent = current->parent_stack;
    }
    return {};
}

Vector<WebView::StackId> TabStackStrip::path_to_stack(WebView::StackId stack_id) const
{
    Vector<WebView::StackId> reverse_path;
    auto current_id = Optional<WebView::StackId> { stack_id };
    while (current_id.has_value() && reverse_path.size() < maximum_breadcrumb_depth) {
        auto* current = m_model.stack(current_id.value());
        if (!current || current->window_id != m_window_id)
            return {};
        reverse_path.append(current->id);
        current_id = current->parent_stack;
    }
    if (current_id.has_value())
        return {};
    Vector<WebView::StackId> result;
    result.ensure_capacity(reverse_path.size());
    while (!reverse_path.is_empty())
        result.append(reverse_path.take_last());
    return result;
}

void TabStackStrip::repair_navigation_after_change()
{
    if (m_current_tab.has_value()) {
        auto* current = m_model.tab(m_current_tab.value());
        if (!current || current->window_id != m_window_id)
            m_current_tab.clear();
        else if (m_shown_stack.has_value() && !is_descendant_of(current->id, m_shown_stack.value()))
            m_shown_stack = current->parent_stack;
        else if (!m_shown_stack.has_value())
            m_shown_stack = current->parent_stack;
    }
    if (m_shown_stack.has_value()) {
        auto* stack = m_model.stack(m_shown_stack.value());
        if (!stack || stack->window_id != m_window_id)
            m_shown_stack = m_current_tab.has_value() ? m_model.tab(m_current_tab.value())->parent_stack : Optional<WebView::StackId> {};
    }
    if (m_shown_stack.has_value() && path_to_stack(m_shown_stack.value()).is_empty())
        m_shown_stack.clear();
}

void TabStackStrip::update_projections_and_selection()
{
    auto configured_secondary_root = m_shown_stack.value_or(WebView::StackId { 0 });
    if (m_configured_mode != m_mode) {
        m_primary_strip->set_projection(m_mode == Mode::Vertical ? TabStripView::Axis::Vertical : TabStripView::Axis::Horizontal);
        m_configured_mode = m_mode;
    }
    if (m_configured_secondary_root != configured_secondary_root) {
        m_secondary_strip->set_projection(TabStripView::Axis::Horizontal, configured_secondary_root, false);
        m_configured_secondary_root = configured_secondary_root;
    }

    auto path = m_shown_stack.has_value() ? path_to_stack(m_shown_stack.value()) : Vector<WebView::StackId> {};
    m_breadcrumb_path = AK::move(path);
    bool horizontal = m_mode == Mode::Horizontal;
    m_primary_strip->set_horizontal_nesting(horizontal && m_stack_presentation == StackPresentation::Accordion);
    m_primary_strip->set_stack_headers_show_active_tab(horizontal && m_stack_presentation == StackPresentation::Compact);
    if (horizontal && m_stack_presentation != StackPresentation::TwoLevel) {
        // Accordion selects the tab itself where it is shown inline; compact selects the root stack holding it.
        Optional<WebView::ModelItemId> selection;
        if (m_current_tab.has_value()) {
            if (m_stack_presentation == StackPresentation::Accordion && m_primary_strip->projects(WebView::ModelItemId::tab(m_current_tab.value())))
                selection = WebView::ModelItemId::tab(m_current_tab.value());
            else if (!m_breadcrumb_path.is_empty())
                selection = WebView::ModelItemId::stack(m_breadcrumb_path[0]);
            else
                selection = WebView::ModelItemId::tab(m_current_tab.value());
        }
        m_primary_strip->set_selected(selection);
        m_secondary_strip->hide();
        m_breadcrumb_layout->setEnabled(false);
        m_up_button->hide();
        for (auto* button : m_breadcrumb_buttons)
            button->hide();
        return;
    }
    if (m_mode == Mode::Vertical) {
        m_primary_strip->set_selected(m_current_tab.has_value() ? Optional<WebView::ModelItemId> { WebView::ModelItemId::tab(m_current_tab.value()) } : Optional<WebView::ModelItemId> {});
        m_breadcrumb_layout->setEnabled(false);
        m_up_button->hide();
        for (auto* button : m_breadcrumb_buttons)
            button->hide();
        m_secondary_strip->hide();
        return;
    }

    Optional<WebView::ModelItemId> root_selection;
    if (!m_breadcrumb_path.is_empty())
        root_selection = WebView::ModelItemId::stack(m_breadcrumb_path[0]);
    else if (m_current_tab.has_value())
        root_selection = WebView::ModelItemId::tab(m_current_tab.value());
    m_primary_strip->set_selected(root_selection);

    Optional<WebView::ModelItemId> secondary_selection;
    if (m_shown_stack.has_value() && m_current_tab.has_value())
        secondary_selection = direct_child_containing(m_current_tab.value(), m_shown_stack.value());
    m_secondary_strip->set_selected(secondary_selection);
    m_secondary_strip->setVisible(m_shown_stack.has_value());
    m_breadcrumb_layout->setEnabled(m_shown_stack.has_value());
    update_breadcrumb_controls();
}

void TabStackStrip::update_breadcrumb_controls()
{
    auto const& path = m_breadcrumb_path;
    if (m_mode != Mode::Horizontal || !m_shown_stack.has_value() || path.size() <= 1) {
        m_up_button->hide();
        for (auto* button : m_breadcrumb_buttons)
            button->hide();
        return;
    }

    while (m_breadcrumb_buttons.size() < path.size()) {
        auto* button = new QToolButton(this);
        button->setToolButtonStyle(Qt::ToolButtonTextOnly);
        m_breadcrumb_buttons.append(button);
        m_breadcrumb_layout->addWidget(button);
        QObject::connect(button, &QToolButton::clicked, this, [this, button] {
            auto index = m_breadcrumb_buttons.find_first_index(button);
            if (!index.has_value() || index.value() >= m_breadcrumb_path.size())
                return;
            navigate_to_stack(m_breadcrumb_path[index.value()], true);
        });
    }
    for (size_t index = 0; index < path.size(); ++index) {
        auto* stack = m_model.stack(path[index]);
        auto* button = m_breadcrumb_buttons[index];
        if (stack && !stack->name.is_empty()) {
            auto name = stack->name.bytes_as_string_view();
            button->setText(QString::fromUtf8(name.characters_without_null_termination(), static_cast<qsizetype>(name.length())));
        } else {
            button->setText(QStringLiteral("Stack"));
        }
        button->setVisible(true);
        button->setEnabled(index + 1 < path.size());
    }
    for (size_t index = path.size(); index < m_breadcrumb_buttons.size(); ++index) {
        m_breadcrumb_buttons[index]->setEnabled(false);
        m_breadcrumb_buttons[index]->hide();
    }
    m_up_button->setVisible(path.size() > 1);
    m_up_button->setEnabled(path.size() > 1);
}

void TabStackStrip::set_icon_provider(Function<QIcon(WebView::SessionTabId)> provider)
{
    // Both rows paint the same tabs, so they share this strip's provider.
    m_icon_provider = AK::move(provider);
    m_primary_strip->set_icon_provider([this](WebView::SessionTabId id) -> QIcon {
        return m_icon_provider ? m_icon_provider(id) : QIcon {};
    });
    m_secondary_strip->set_icon_provider([this](WebView::SessionTabId id) -> QIcon {
        return m_icon_provider ? m_icon_provider(id) : QIcon {};
    });
}

void TabStackStrip::set_loading_provider(Function<bool(WebView::SessionTabId)> provider)
{
    m_loading_provider = AK::move(provider);
    m_primary_strip->set_loading_provider([this](WebView::SessionTabId id) {
        return m_loading_provider && m_loading_provider(id);
    });
    m_secondary_strip->set_loading_provider([this](WebView::SessionTabId id) {
        return m_loading_provider && m_loading_provider(id);
    });
    if (auto* popup_strip = compact_stack_popup_strip()) {
        popup_strip->set_loading_provider([this](WebView::SessionTabId id) {
            return m_loading_provider && m_loading_provider(id);
        });
    }
}

void TabStackStrip::set_attention_provider(Function<bool(WebView::SessionTabId)> provider)
{
    m_attention_provider = AK::move(provider);
    auto install = [this](TabStripView& strip) {
        strip.set_attention_provider([this](WebView::SessionTabId id) {
            return m_attention_provider && m_attention_provider(id);
        });
    };
    install(*m_primary_strip);
    install(*m_secondary_strip);
    if (auto* popup = compact_stack_popup_strip())
        install(*popup);
}

void TabStackStrip::set_thumbnail_provider(Function<Optional<QPixmap>(WebView::SessionTabId, QSize)> provider)
{
    m_thumbnail_provider = AK::move(provider);
    auto install = [this](TabStripView& strip) {
        strip.set_thumbnail_provider([this](WebView::SessionTabId id, QSize size) {
            return m_thumbnail_provider ? m_thumbnail_provider(id, size) : Optional<QPixmap> {};
        });
    };
    install(*m_primary_strip);
    install(*m_secondary_strip);
    if (auto* popup = compact_stack_popup_strip())
        install(*popup);
}

void TabStackStrip::set_memory_details_provider(Function<QString(WebView::SessionTabId)> provider)
{
    m_memory_details_provider = AK::move(provider);
    auto install = [this](TabStripView& strip) {
        strip.set_memory_details_provider([this](WebView::SessionTabId id) {
            return m_memory_details_provider ? m_memory_details_provider(id) : QString {};
        });
    };
    install(*m_primary_strip);
    install(*m_secondary_strip);
    if (auto* popup = compact_stack_popup_strip())
        install(*popup);
}

}
