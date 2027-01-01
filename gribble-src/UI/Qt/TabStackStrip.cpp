/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/TabStackStrip.h>
#include <UI/Qt/Theme.h>

#include <AK/NumericLimits.h>
#include <UI/Qt/Motion.h>
#include <UI/Qt/SystemAppearance.h>
#include <UI/Qt/TabStripView.h>

#include <QApplication>
#include <QBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QScrollBar>
#include <QString>
#include <QTimer>
#include <QToolButton>
#include <QVariantAnimation>
#include <QVBoxLayout>

namespace Ladybird {

static constexpr size_t maximum_breadcrumb_depth = 65;
static constexpr int horizontal_strip_row_height = 36;
static constexpr int drag_timer_interval_ms = 30;
static constexpr int drag_autoscroll_edge_size = 28;
static constexpr int child_row_action_maximum_size = 32;
static constexpr int child_row_action_minimum_size = 24;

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
    m_secondary_new_tab_button = new QToolButton(m_secondary_strip);
    m_secondary_new_tab_button->setObjectName(QStringLiteral("LadybirdStackNewTabButton"));
    m_secondary_new_tab_button->setText(QStringLiteral("+"));
    m_secondary_new_tab_button->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_secondary_new_tab_button->setAccessibleName(QObject::tr("New tab in this stack"));
    m_secondary_new_tab_button->setToolTip(QObject::tr("New tab in this stack"));
    m_secondary_new_tab_button->setAutoRaise(true);
    m_secondary_new_tab_button->setFocusPolicy(Qt::StrongFocus);
    m_secondary_new_tab_button->setFixedSize(child_row_action_maximum_size, child_row_action_maximum_size);
    m_secondary_strip->set_trailing_action_button(m_secondary_new_tab_button);
    connect_new_tab_button(*m_secondary_new_tab_button, *m_secondary_strip);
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
    m_secondary_strip->setMinimumHeight(0);
    m_secondary_strip->setMaximumHeight(horizontal_strip_row_height);
    register_child_row_transition(*m_secondary_strip);
    QObject::connect(&SystemAppearance::the(), &SystemAppearance::motion_preference_changed, this, [this] {
        for (auto& transition : m_child_row_transitions)
            set_child_row_visible(*transition.view, transition.target_visible);
    });
    m_breadcrumb_layout = new QHBoxLayout;
    m_breadcrumb_layout->setContentsMargins(0, 0, 0, 0);
    m_breadcrumb_layout->setSpacing(2);
    m_up_button = new QToolButton(this);
    m_up_button->setText(QObject::tr("Up"));
    m_up_button->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_breadcrumb_layout->addWidget(m_up_button);
    m_layout->addWidget(m_primary_strip);
    // Keep the deepest child row in its historical slot. Intermediate rows are inserted
    // immediately before it as the selected stack path grows.
    m_layout->addWidget(m_secondary_strip);
    m_layout->addLayout(m_breadcrumb_layout);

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
            m_explicit_stack_navigation = true;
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
    m_base_chrome_palette = palette;
    m_has_chrome_palette = true;
    setPalette(palette);
    setAutoFillBackground(true);
    apply_projection_row_palettes();
    if (auto* popup_strip = compact_stack_popup_strip()) {
        auto popup_palette = palette;
        auto depth = static_cast<int>(m_breadcrumb_path.size());
        auto amount = min(24, depth * 4);
        if (amount > 0) {
            auto shade = [&](QPalette::ColorRole role) {
                auto color = popup_palette.color(role);
                color = Theme::is_dark(palette) ? color.lighter(100 + amount) : color.darker(100 + amount);
                popup_palette.setColor(role, color);
            };
            for (auto role : { QPalette::Window, QPalette::Base, QPalette::AlternateBase, QPalette::Button })
                shade(role);
        }
        popup_strip->setPalette(popup_palette);
        popup_strip->viewport()->setPalette(popup_palette);
    }
}

void TabStackStrip::apply_projection_row_palettes()
{
    if (!m_has_chrome_palette)
        return;
    auto strips = all_projection_views();
    for (size_t index = 0; index < strips.size(); ++index) {
        auto palette = m_base_chrome_palette;
        auto amount = min(24, static_cast<int>(index) * 4);
        if (amount > 0) {
            auto shade = [&](QPalette::ColorRole role) {
                auto color = palette.color(role);
                color = Theme::is_dark(m_base_chrome_palette) ? color.lighter(100 + amount) : color.darker(100 + amount);
                palette.setColor(role, color);
            };
            for (auto role : { QPalette::Window, QPalette::Base, QPalette::AlternateBase, QPalette::Button })
                shade(role);
        }
        strips[index]->setPalette(palette);
        strips[index]->viewport()->setPalette(palette);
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
    for (auto* strip : all_projection_views()) {
        strip->setFont(application_font);
        strip->set_presentation_options(options);
    }
    if (auto* popup_strip = compact_stack_popup_strip()) {
        popup_strip->setFont(application_font);
        popup_strip->set_presentation_options(options);
    }
    update_horizontal_row_heights();
}

void TabStackStrip::connect_new_tab_button(QToolButton& button, TabStripView& row)
{
    // A projection can reuse this row for another stack while the button is down.
    QObject::connect(&button, &QToolButton::pressed, this, [this, &row] {
        m_pressed_new_tab_stack = new_tab_target(row);
    });
    QObject::connect(&button, &QToolButton::clicked, this, [this, &row] {
        auto target = m_pressed_new_tab_stack;
        m_pressed_new_tab_stack.clear();
        if (target.has_value() && target == new_tab_target(row) && m_on_new_tab_in_stack)
            m_on_new_tab_in_stack(target.value());
    });
}

Optional<WebView::StackId> TabStackStrip::new_tab_target(TabStripView const& row) const
{
    if (m_mode != Mode::Horizontal || m_stack_presentation != StackPresentation::TwoLevel)
        return {};

    Optional<WebView::StackId> target_stack;
    if (&row == m_secondary_strip) {
        if (m_shown_stack.has_value())
            target_stack = m_configured_secondary_root;
    } else {
        for (size_t index = 0; index < intermediate_strip_count(); ++index) {
            if (&row == m_intermediate_strips[index]) {
                target_stack = m_configured_intermediate_roots[index];
                break;
            }
        }
    }
    if (!target_stack.has_value() || target_stack->value <= 0)
        return {};
    auto const* record = m_model.stack(target_stack.value());
    if (!record || record->window_id != m_window_id)
        return {};
    return target_stack;
}

void TabStackStrip::set_on_plain_leaf_clicked(PlainLeafClickCallback callback)
{
    m_on_plain_leaf_clicked = AK::move(callback);
    for (auto* view : all_projection_views()) {
        view->set_on_plain_leaf_clicked([this](auto id) {
            if (m_on_plain_leaf_clicked)
                m_on_plain_leaf_clicked(id);
        });
    }
    if (auto* popup = compact_stack_popup_strip())
        popup->set_on_plain_leaf_clicked([this](auto id) { if (m_on_plain_leaf_clicked) m_on_plain_leaf_clicked(id); });
}

void TabStackStrip::set_on_geometry_changed(GeometryChangeCallback callback)
{
    m_on_geometry_changed = AK::move(callback);
    for (auto* view : all_projection_views()) {
        view->set_on_geometry_changed([this] {
            if (m_on_geometry_changed)
                m_on_geometry_changed();
        });
    }
    if (auto* popup = compact_stack_popup_strip())
        popup->set_on_geometry_changed([this] { if (m_on_geometry_changed) m_on_geometry_changed(); });
}

void TabStackStrip::forward_requested_actions()
{
    for (auto* view : all_projection_views())
        configure_projection_view(*view, view == m_primary_strip.data());
}

void TabStackStrip::configure_projection_view(TabStripView& view, bool is_primary)
{
    view.set_on_activate([this](auto item) { handle_user_activation(item); });
    view.set_cycle_callback([this](int direction) {
        if (m_cycle_callback)
            m_cycle_callback(direction);
    });
    view.set_on_leaf_double_clicked([this](auto item) {
        if (item.kind == WebView::ModelItemId::Kind::Tab && m_on_leaf_double_clicked)
            m_on_leaf_double_clicked(item.value);
    });
    view.set_on_plain_leaf_clicked([this](auto id) {
        if (m_on_plain_leaf_clicked)
            m_on_plain_leaf_clicked(id);
    });
    view.set_on_geometry_changed([this] {
        if (m_on_geometry_changed)
            m_on_geometry_changed();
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
    view.set_on_audio_toggle([this](auto id) {
        if (m_on_audio_toggle)
            m_on_audio_toggle(id);
    });
    view.set_on_drag_event([this](auto const& event) { handle_drag_event(event); });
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
}

void TabStackStrip::apply_providers_to_projection_view(TabStripView& view)
{
    view.set_icon_provider([this](WebView::SessionTabId id) { return m_icon_provider ? m_icon_provider(id) : QIcon {}; });
    view.set_loading_provider([this](WebView::SessionTabId id) { return m_loading_provider && m_loading_provider(id); });
    view.set_attention_provider([this](WebView::SessionTabId id) { return m_attention_provider && m_attention_provider(id); });
    view.set_thumbnail_provider([this](WebView::SessionTabId id, QSize size) { return m_thumbnail_provider ? m_thumbnail_provider(id, size) : Optional<QPixmap> {}; });
    view.set_memory_details_provider([this](WebView::SessionTabId id) { return m_memory_details_provider ? m_memory_details_provider(id) : QString {}; });
    view.set_audio_provider([this](WebView::SessionTabId id) -> Optional<TabStripView::AudioState> {
        return m_audio_provider ? m_audio_provider(id) : Optional<TabStripView::AudioState> {};
    });
}

void TabStackStrip::ensure_intermediate_strip_count(size_t count)
{
    while (m_intermediate_strips.size() < count) {
        auto* strip = new TabStripView(m_model, m_window_id, this);
        strip->set_drag_autoscroll_enabled(false);
        strip->set_projection(TabStripView::Axis::Horizontal, WebView::StackId { 0 }, false);
        strip->set_horizontal_tabs_at_bottom(m_horizontal_tabs_at_bottom);
        strip->setFont(QApplication::font());
        strip->setPalette(palette());
        strip->viewport()->setPalette(palette());
        strip->set_presentation_options(m_presentation_options);
        strip->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        auto row_height = m_presentation_options.show_tab_thumbnails
            ? max(m_presentation_options.horizontal_row_height, m_presentation_options.tab_thumbnail_height + 8)
            : m_presentation_options.horizontal_row_height;
        strip->setMinimumHeight(0);
        strip->setMaximumHeight(row_height);
        auto* new_tab_button = new QToolButton(strip);
        new_tab_button->setObjectName(QStringLiteral("LadybirdStackNewTabButton"));
        new_tab_button->setText(QStringLiteral("+"));
        new_tab_button->setToolButtonStyle(Qt::ToolButtonTextOnly);
        new_tab_button->setAccessibleName(QObject::tr("New tab in this stack"));
        new_tab_button->setToolTip(QObject::tr("New tab in this stack"));
        new_tab_button->setAutoRaise(true);
        new_tab_button->setFocusPolicy(Qt::StrongFocus);
        new_tab_button->setFixedSize(child_row_action_maximum_size, child_row_action_maximum_size);
        strip->set_trailing_action_button(new_tab_button);
        connect_new_tab_button(*new_tab_button, *strip);
        auto index = m_layout->indexOf(m_secondary_strip);
        m_layout->insertWidget(index < 0 ? m_layout->count() - 1 : index, strip);
        m_intermediate_strips.append(strip);
        register_child_row_transition(*strip);
        set_child_row_height(*strip, row_height);
        m_intermediate_new_tab_buttons.append(new_tab_button);
        m_configured_intermediate_roots.append(WebView::StackId { 0 });
        configure_projection_view(*strip, false);
        apply_providers_to_projection_view(*strip);
        QObject::connect(strip->horizontalScrollBar(), &QScrollBar::rangeChanged, this, [this](int, int) {
            update_horizontal_row_heights();
        });
    }
    for (size_t index = 0; index < m_intermediate_strips.size(); ++index)
        set_child_row_visible(*m_intermediate_strips[index], index < count && m_mode == Mode::Horizontal && m_stack_presentation == StackPresentation::TwoLevel);
}

void TabStackStrip::register_child_row_transition(TabStripView& view)
{
    auto* animation = new QVariantAnimation(this);
    animation->setStartValue(0);
    animation->setEndValue(horizontal_strip_row_height);
    QPointer<TabStripView> guarded_view(&view);
    QObject::connect(animation, &QVariantAnimation::valueChanged, this, [this, guarded_view](QVariant const& value) {
        if (!guarded_view)
            return;
        guarded_view->setMinimumHeight(0);
        guarded_view->setMaximumHeight(max(0, value.toInt()));
        if (m_on_geometry_changed)
            m_on_geometry_changed();
    });
    QObject::connect(animation, &QVariantAnimation::finished, this, [this, guarded_view] {
        if (!guarded_view)
            return;
        auto* transition = child_row_transition(*guarded_view);
        if (!transition)
            return;
        guarded_view->setMaximumHeight(transition->full_height);
        if (transition->target_visible) {
            guarded_view->setMinimumHeight(transition->full_height);
            guarded_view->show();
        } else {
            guarded_view->setMinimumHeight(0);
            guarded_view->hide();
        }
        if (m_on_geometry_changed)
            m_on_geometry_changed();
    });
    m_child_row_transitions.append({ &view, animation, horizontal_strip_row_height, false });
}

TabStackStrip::ChildRowTransition* TabStackStrip::child_row_transition(TabStripView& view)
{
    for (auto& transition : m_child_row_transitions) {
        if (transition.view == &view)
            return &transition;
    }
    return nullptr;
}

void TabStackStrip::set_child_row_height(TabStripView& view, int height)
{
    auto* transition = child_row_transition(view);
    if (!transition || transition->full_height == height)
        return;
    transition->full_height = height;
    if (transition->animation->state() == QAbstractAnimation::Running)
        transition->animation->stop();
    view.setMinimumHeight(transition->target_visible ? height : 0);
    view.setMaximumHeight(height);
    view.setVisible(transition->target_visible);
}

void TabStackStrip::set_child_row_visible(TabStripView& view, bool visible)
{
    auto* transition = child_row_transition(view);
    if (!transition)
        return;
    auto* animation = transition->animation;
    auto can_animate = m_mode == Mode::Horizontal
        && m_stack_presentation == StackPresentation::TwoLevel
        && isVisible()
        && !m_close_transition_active
        && !SystemAppearance::prefers_reduced_motion();
    if (!can_animate) {
        animation->stop();
        transition->target_visible = visible;
        view.setMaximumHeight(transition->full_height);
        view.setMinimumHeight(visible ? transition->full_height : 0);
        view.setVisible(visible);
        return;
    }
    if (transition->target_visible == visible && animation->state() != QAbstractAnimation::Running && view.isHidden() == !visible)
        return;
    if (transition->target_visible == visible && animation->state() == QAbstractAnimation::Running)
        return;

    auto current_height = view.isHidden() ? 0 : view.height();
    transition->target_visible = visible;
    view.setMinimumHeight(0);
    if (visible) {
        view.setMaximumHeight(current_height);
        view.show();
    }
    animation->stop();
    animation->setStartValue(current_height);
    animation->setEndValue(visible ? transition->full_height : 0);
    animation->setDuration(visible ? Motion::BASE : Motion::EXIT);
    animation->setEasingCurve(visible ? Motion::enter_easing() : Motion::exit_easing());
    animation->start();
}

Vector<TabStripView*> TabStackStrip::all_projection_views() const
{
    Vector<TabStripView*> views;
    views.ensure_capacity(m_intermediate_strips.size() + 2);
    if (m_primary_strip)
        views.append(m_primary_strip.data());
    for (auto* strip : m_intermediate_strips)
        views.append(strip);
    if (m_secondary_strip)
        views.append(m_secondary_strip);
    return views;
}

Vector<TabStripView*> TabStackStrip::visible_projection_views() const
{
    Vector<TabStripView*> views;
    if (m_primary_strip)
        views.append(m_primary_strip.data());
    if (m_mode == Mode::Horizontal && m_stack_presentation == StackPresentation::TwoLevel) {
        auto intermediate_count = intermediate_strip_count();
        for (size_t index = 0; index < intermediate_count; ++index)
            views.append(m_intermediate_strips[index]);
        if (m_shown_stack.has_value())
            views.append(m_secondary_strip);
    }
    return views;
}

size_t TabStackStrip::intermediate_strip_count() const
{
    if (m_mode != Mode::Horizontal || m_stack_presentation != StackPresentation::TwoLevel || m_breadcrumb_path.is_empty())
        return 0;
    return m_breadcrumb_path.size() - 1;
}

TabStripView* TabStackStrip::intermediate_strip_at(size_t index) const
{
    if (index >= intermediate_strip_count() || index >= m_intermediate_strips.size())
        return nullptr;
    return m_intermediate_strips[index];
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
        if (!source_item_record || source_item_record->window_id != source->window_id || (source_item_record->pinned && source->owner != window()))
            return false;
    } else if (source->item.kind == WebView::ModelItemId::Kind::Stack) {
        auto* source_item_record = m_model.stack({ source->item.value });
        if (!source_item_record || source_item_record->window_id != source->window_id)
            return false;
        if (source->owner != window() && source_item_record->parent_stack.has_value())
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
    for (auto* view : all_projection_views()) {
        view->set_drag_feedback({}, {}, 0.0, {});
        view->set_append_drop_feedback(false);
    }
    if (m_drag_append_target && m_drag_append_view) {
        m_drag_append_view->set_append_drop_feedback(true);
        return;
    }
    if (!m_drag_target.has_value() || !target_rect.has_value())
        return;

    auto target = m_drag_target.value();
    TabStripView* target_view = nullptr;
    for (auto* view : visible_projection_views()) {
        if (view->item_rect_global(target).has_value()) {
            target_view = view;
            break;
        }
    }
    if (!target_view)
        return;
    auto feedback = TabStripView::DragFeedback::ReorderBefore;
    auto progress = m_drag_intent.group_progress(static_cast<u64>(max<qint64>(0, m_drag_clock.elapsed())));
    QString hint;
    // NB: A dwell over a stack groups into it; a dwell over a tab stacks the two tabs together.
    if (!m_presentation_options.stacking_enabled || (m_drag_source.has_value() && m_model.is_pinned(*m_drag_source))) {
        auto coordinate = m_mode == Mode::Horizontal ? global_position.x() : global_position.y();
        auto center = m_mode == Mode::Horizontal ? target_rect->center().x() : target_rect->center().y();
        feedback = coordinate < center ? TabStripView::DragFeedback::ReorderBefore : TabStripView::DragFeedback::ReorderAfter;
    } else if (m_drag_group_ready) {
        feedback = TabStripView::DragFeedback::Group;
        if (target.kind == WebView::ModelItemId::Kind::Stack) {
            if (auto* stack = m_model.stack({ target.value }); stack && !stack->name.is_empty()) {
                auto bytes = stack->name.bytes_as_string_view();
                hint = QObject::tr("Add to %1").arg(QString::fromUtf8(bytes.characters_without_null_termination(), static_cast<qsizetype>(bytes.length())));
            } else {
                hint = QObject::tr("Add to stack");
            }
        } else if (auto* tab = m_model.tab(target.value); tab && (!tab->display_title_override.has_value() ? !tab->title.is_empty() : !tab->display_title_override->is_empty())) {
            auto const& display_title = tab->display_title_override.has_value() ? tab->display_title_override.value() : tab->title;
            auto bytes = display_title.bytes_as_string_view();
            hint = QObject::tr("Stack with %1").arg(QString::fromUtf8(bytes.characters_without_null_termination(), static_cast<qsizetype>(bytes.length())));
        } else {
            hint = QObject::tr("Stack with tab");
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
    TabStripView* row_view = nullptr;
    bool pointer_over_source = false;
    bool pointer_over_trailing_action = false;
    for (auto* view : visible_projection_views()) {
        if (view->trailing_action_button_contains_global(global_position)) {
            pointer_over_trailing_action = true;
            break;
        }
        auto candidate = view->item_at_global(global_position);
        if (candidate.has_value() && m_drag_source.has_value() && candidate.value() == m_drag_source.value()) {
            pointer_over_source = true;
            break;
        }
        if (candidate.has_value()) {
            auto candidate_rect = view->item_rect_global(candidate.value());
            if (candidate_rect.has_value()) {
                target = candidate.value();
                target_rect = candidate_rect.value();
                row_view = view;
                break;
            }
        }
        auto* viewport = view->viewport();
        if (view->isVisible() && viewport->isVisible()
            && QRect(viewport->mapToGlobal(QPoint {}), viewport->size()).contains(global_position))
            row_view = view;
    }

    m_drag_append_target = false;
    m_drag_append_view.clear();
    if (pointer_over_trailing_action)
        row_view = nullptr;
    if (m_drag_source.has_value() && m_model.is_pinned(m_drag_source.value())) {
        auto parent_of = [&](WebView::ModelItemId item) -> Optional<WebView::StackId> {
            if (item.kind == WebView::ModelItemId::Kind::Tab) {
                if (auto* tab = m_model.tab(item.value))
                    return tab->parent_stack;
            } else if (auto* stack = m_model.stack({ item.value })) {
                return stack->parent_stack;
            }
            return {};
        };
        row_view = nullptr;
        if (target.has_value() && (!m_model.is_pinned(target.value()) || parent_of(target.value()) != parent_of(m_drag_source.value()))) {
            target.clear();
            target_rect.clear();
        }
    } else if (target.has_value() && m_model.is_pinned(target.value())) {
        target.clear();
        target_rect.clear();
        row_view = nullptr;
    }
    if (!target.has_value() && row_view && !pointer_over_source) {
        Optional<WebView::StackId> destination_parent;
        if (row_view == m_secondary_strip) {
            destination_parent = m_configured_secondary_root;
        } else {
            for (size_t index = 0; index < m_intermediate_strips.size(); ++index) {
                if (row_view == m_intermediate_strips[index]) {
                    destination_parent = m_configured_intermediate_roots[index];
                    break;
                }
            }
        }
        auto children = m_model.children(m_window_id, destination_parent);
        auto viewport = row_view->viewport();
        auto row_rect = QRect(viewport->mapToGlobal(QPoint {}), viewport->size());
        if (!children.is_empty()) {
            auto local_position = viewport->mapFromGlobal(global_position);
            auto content_end = static_cast<int>(row_view->projection_content_extent())
                - (m_mode == Mode::Horizontal ? row_view->horizontalScrollBar()->value() : row_view->verticalScrollBar()->value());
            auto pointer_coordinate = m_mode == Mode::Horizontal ? local_position.x() : local_position.y();
            if (pointer_coordinate < content_end) {
                m_drag_target.clear();
                auto result = m_drag_intent.update_hover({}, 0, {}, { static_cast<double>(global_position.x()), static_cast<double>(global_position.y()) }, now_ms);
                if (result.is_error()) {
                    cancel_drag();
                    return;
                }
                m_drag_group_ready = false;
                update_drag_feedback(global_position, {});
                update_drag_timer();
                return;
            }
        }
        m_drag_target = m_drag_source;
        auto result = m_drag_intent.update_append_hover(destination_parent, children.size(), m_window_id,
            { static_cast<double>(row_rect.x()), static_cast<double>(row_rect.y()), static_cast<double>(row_rect.width()), static_cast<double>(row_rect.height()) },
            { static_cast<double>(global_position.x()), static_cast<double>(global_position.y()) }, now_ms);
        if (result.is_error()) {
            cancel_drag();
            return;
        }
        m_drag_append_target = true;
        m_drag_append_view = row_view;
    } else {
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
        for (auto* view : visible_projection_views()) {
            auto* viewport = view->viewport();
            if (!view->isVisible() || !viewport->isVisible()
                || view->trailing_action_button_contains_global(m_drag_pointer_global))
                continue;
            QRect viewport_global(viewport->mapToGlobal(QPoint {}), viewport->size());
            if (viewport_global.contains(m_drag_pointer_global))
                return view;
        }
        return nullptr;
    };

    auto* view = visible_view_at_pointer();
    auto dwell_pending = m_drag_target.has_value() && !m_drag_group_ready && !m_drag_append_target;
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
    for (auto* candidate : visible_projection_views()) {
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
        config.grouping_enabled = m_presentation_options.stacking_enabled && !m_model.is_pinned(event.source);
        m_drag_intent = TabStackDragIntent(config);
        auto result = m_drag_intent.begin(event.source, m_window_id,
            { static_cast<double>(event.global_position.x()), static_cast<double>(event.global_position.y()) }, now_ms);
        if (result.is_error())
            return;
        m_drag_source = event.source;
        return;
    }

    if (event.kind == TabStripView::DragEvent::Kind::FallbackStarted) {
        TabStripView* source_view = nullptr;
        for (auto* view : visible_projection_views()) {
            if (view->projects(event.source)) {
                source_view = view;
                break;
            }
        }
        if (!source_view)
            return;
        m_drag_ghost_hot_spot = {};
        auto preview = source_view->drag_preview(event.source, m_drag_ghost_hot_spot);
        m_drag_ghost->setPixmap(preview);
        m_drag_ghost->setAccessibleName(QObject::tr("Moving tab"));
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
    m_drag_append_view.clear();
    m_drag_append_target = false;
    m_drag_group_ready = false;
    m_drag_pointer_global = {};
    if (m_drag_ghost)
        m_drag_ghost->hide();
    for (auto* view : all_projection_views()) {
        view->set_drag_feedback({}, {});
        view->set_append_drop_feedback(false);
    }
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
    auto row_height = m_presentation_options.show_tab_thumbnails
        ? max(m_presentation_options.horizontal_row_height, m_presentation_options.tab_thumbnail_height + 8)
        : m_presentation_options.horizontal_row_height;
    if (m_mode == Mode::Horizontal && m_primary_strip)
        m_primary_strip->setFixedHeight(row_height);
    auto action_size = clamp(m_presentation_options.horizontal_row_height - 4, child_row_action_minimum_size, child_row_action_maximum_size);
    for (size_t index = 0; index < m_intermediate_strips.size(); ++index) {
        m_intermediate_strips[index]->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        set_child_row_height(*m_intermediate_strips[index], row_height);
        m_intermediate_new_tab_buttons[index]->setFixedSize(action_size, action_size);
        m_intermediate_strips[index]->set_trailing_action_button(m_intermediate_new_tab_buttons[index]);
    }
    set_child_row_height(*m_secondary_strip, row_height);
    m_secondary_new_tab_button->setFixedSize(action_size, action_size);
    m_secondary_strip->set_trailing_action_button(m_secondary_new_tab_button);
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
        for (auto* strip : m_intermediate_strips)
            strip->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    } else {
        m_primary_strip->setMinimumHeight(0);
        m_primary_strip->setMaximumHeight(QWIDGETSIZE_MAX);
        m_primary_strip->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    }
    update_projections_and_selection();
    update_horizontal_row_heights();
    if (m_on_geometry_changed)
        m_on_geometry_changed();
}

void TabStackStrip::set_close_transition_active(bool active)
{
    if (m_close_transition_active == active)
        return;
    m_close_transition_active = active;
    if (!active)
        return;

    // Finish any opening/reflow extent animation before the close computes final
    // page geometry. The departing row can then be represented by its paint-only
    // capture without keeping the live layout temporarily tall.
    for (auto& transition : m_child_row_transitions) {
        if (!transition.view)
            continue;
        transition.animation->stop();
        transition.view->setMinimumHeight(transition.target_visible ? transition.full_height : 0);
        transition.view->setMaximumHeight(transition.full_height);
        transition.view->setVisible(transition.target_visible);
    }
    if (m_on_geometry_changed)
        m_on_geometry_changed();
}

void TabStackStrip::set_horizontal_tabs_at_bottom(bool value)
{
    if (m_horizontal_tabs_at_bottom == value)
        return;
    m_horizontal_tabs_at_bottom = value;
    m_layout->setDirection(value ? QBoxLayout::BottomToTop : QBoxLayout::TopToBottom);
    for (auto* strip : all_projection_views())
        strip->set_horizontal_tabs_at_bottom(value);
    if (m_on_geometry_changed)
        m_on_geometry_changed();
}

void TabStackStrip::set_current_tab(WebView::SessionTabId id)
{
    auto* record = m_model.tab(id);
    if (!record || record->window_id != m_window_id) {
        m_current_tab.clear();
        m_current_tab_parent_stack.clear();
        m_shown_stack.clear();
        m_explicit_stack_navigation = false;
    } else {
        bool keep_explicit_navigation = m_explicit_stack_navigation && m_current_tab == id
            && (!m_shown_stack.has_value() || is_descendant_of(id, m_shown_stack.value()));
        m_current_tab = id;
        m_current_tab_parent_stack = record->parent_stack;
        if (!keep_explicit_navigation) {
            m_shown_stack = record->parent_stack;
            m_explicit_stack_navigation = false;
        }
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

    auto nested_path = m_mode == Mode::Horizontal && m_stack_presentation == StackPresentation::TwoLevel
        ? path_to_stack(m_shown_stack.value_or(WebView::StackId { 0 }))
        : Vector<WebView::StackId> {};
    if (!m_shown_stack.has_value())
        nested_path.clear();
    ensure_intermediate_strip_count(nested_path.is_empty() ? 0 : nested_path.size() - 1);
    for (size_t index = 0; index < (nested_path.is_empty() ? 0 : nested_path.size() - 1); ++index) {
        auto root = nested_path[index];
        if (m_configured_intermediate_roots[index] != root) {
            m_intermediate_strips[index]->set_projection(TabStripView::Axis::Horizontal, root, false);
            m_configured_intermediate_roots[index] = root;
        } else {
            m_intermediate_strips[index]->refresh(delta);
        }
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
    // In horizontal TwoLevel mode each ancestor's children are a real row, so the old
    // breadcrumb row would duplicate navigation already represented by the projections.
    if (m_mode != Mode::Horizontal || !m_shown_stack.has_value() || m_stack_presentation == StackPresentation::TwoLevel)
        return 0;
    return m_breadcrumb_path.size() + (m_breadcrumb_path.size() > 1 ? 1 : 0);
}

Vector<WebView::SessionTabId> TabStackStrip::selected_tab_ids() const
{
    Vector<WebView::SessionTabId> result;
    auto append_selected = [&](TabStripView& view) {
        for (auto id : view.selected_tab_ids()) {
            if (!result.contains_slow(id))
                result.append(id);
        }
    };
    for (auto* view : visible_projection_views())
        append_selected(*view);
    if (m_compact_popup_strip)
        append_selected(*m_compact_popup_strip);
    return result;
}

void TabStackStrip::clear_multi_selection()
{
    for (auto* view : all_projection_views())
        view->clear_multi_selection();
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
        m_explicit_stack_navigation = false;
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
    m_explicit_stack_navigation = true;
    m_shown_stack = stack->id;
    m_current_tab = preferred_descendant(stack->id);
    m_current_tab_parent_stack = m_current_tab.has_value() ? m_model.tab(m_current_tab.value())->parent_stack : Optional<WebView::StackId> {};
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
    if (m_audio_provider)
        list->set_audio_provider([this](WebView::SessionTabId id) -> Optional<TabStripView::AudioState> {
            return m_audio_provider ? m_audio_provider(id) : Optional<TabStripView::AudioState> {};
        });
    list->set_on_activate([this](WebView::ModelItemId item) {
        if (item.kind != WebView::ModelItemId::Kind::Tab)
            return;
        close_compact_stack_popup();
        handle_user_activation(item);
    });
    list->set_on_plain_leaf_clicked([this](auto id) {
        if (m_on_plain_leaf_clicked)
            m_on_plain_leaf_clicked(id);
    });
    list->set_on_geometry_changed([this] {
        if (m_on_geometry_changed)
            m_on_geometry_changed();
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
    list->set_on_audio_toggle([this](auto id) {
        if (m_on_audio_toggle)
            m_on_audio_toggle(id);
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
    m_explicit_stack_navigation = true;
    m_shown_stack = id;
    if (!preserve_current_tab) {
        m_current_tab = preferred_descendant(id);
        m_current_tab_parent_stack = m_current_tab.has_value() ? m_model.tab(m_current_tab.value())->parent_stack : Optional<WebView::StackId> {};
    }
    update_projections_and_selection();
    if (m_on_geometry_changed)
        m_on_geometry_changed();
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
        if (!current || current->window_id != m_window_id) {
            m_current_tab.clear();
            m_current_tab_parent_stack.clear();
            m_explicit_stack_navigation = false;
        } else if (m_current_tab_parent_stack != current->parent_stack) {
            // Follow a selected tab when grouping/reparenting changes its actual parent.
            // Ordinary refreshes leave intentional browsing at an ancestor untouched.
            m_current_tab_parent_stack = current->parent_stack;
            m_shown_stack = current->parent_stack;
            m_explicit_stack_navigation = false;
        } else if (m_shown_stack.has_value() && !is_descendant_of(current->id, m_shown_stack.value())) {
            m_shown_stack = current->parent_stack;
            m_explicit_stack_navigation = false;
        } else if (!m_shown_stack.has_value() && !m_explicit_stack_navigation) {
            m_shown_stack = current->parent_stack;
        }
    }
    if (m_shown_stack.has_value()) {
        auto* stack = m_model.stack(m_shown_stack.value());
        if (!stack || stack->window_id != m_window_id) {
            m_shown_stack = m_current_tab.has_value() ? m_model.tab(m_current_tab.value())->parent_stack : Optional<WebView::StackId> {};
            m_explicit_stack_navigation = false;
        }
    }
    if (m_shown_stack.has_value() && path_to_stack(m_shown_stack.value()).is_empty()) {
        m_shown_stack.clear();
        m_explicit_stack_navigation = false;
    }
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
    auto intermediate_count = horizontal && m_stack_presentation == StackPresentation::TwoLevel && !m_breadcrumb_path.is_empty()
        ? m_breadcrumb_path.size() - 1
        : 0;
    ensure_intermediate_strip_count(intermediate_count);
    apply_projection_row_palettes();
    for (size_t index = 0; index < m_intermediate_strips.size(); ++index) {
        if (index >= intermediate_count)
            continue;
        auto root = m_breadcrumb_path[index];
        if (m_configured_intermediate_roots[index] != root) {
            m_intermediate_strips[index]->set_projection(TabStripView::Axis::Horizontal, root, false);
            m_configured_intermediate_roots[index] = root;
        }
    }
    // Nested stacks are first-class in every presentation: headers and children stay in the strip.
    // TwoLevel keeps the primary row to its own level only, so a stack's members come through the
    // second row rather than also being expanded inline beside their header.
    Optional<Vector<WebView::StackId>> inline_expanded_stacks;
    if (horizontal && m_stack_presentation == StackPresentation::Accordion)
        inline_expanded_stacks = m_current_tab_parent_stack.has_value() ? path_to_stack(*m_current_tab_parent_stack) : Vector<WebView::StackId> {};
    m_primary_strip->set_horizontal_nesting(horizontal && m_stack_presentation != StackPresentation::TwoLevel, AK::move(inline_expanded_stacks));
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
        set_child_row_visible(*m_secondary_strip, false);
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
        set_child_row_visible(*m_secondary_strip, false);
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
    set_child_row_visible(*m_secondary_strip, m_shown_stack.has_value());
    for (size_t index = 0; index < intermediate_count; ++index) {
        Optional<WebView::ModelItemId> selection;
        if (m_current_tab.has_value())
            selection = direct_child_containing(m_current_tab.value(), m_breadcrumb_path[index]);
        m_intermediate_strips[index]->set_selected(selection);
    }
    m_breadcrumb_layout->setEnabled(false);
    update_breadcrumb_controls();
}

void TabStackStrip::update_breadcrumb_controls()
{
    // Every ancestor is now represented by its own virtual child projection. Keep the
    // navigation path API intact, but do not add a redundant breadcrumb row.
    m_up_button->hide();
    for (auto* button : m_breadcrumb_buttons)
        button->hide();
}

void TabStackStrip::set_icon_provider(Function<QIcon(WebView::SessionTabId)> provider)
{
    // Both rows paint the same tabs, so they share this strip's provider.
    m_icon_provider = AK::move(provider);
    for (auto* strip : all_projection_views())
        apply_providers_to_projection_view(*strip);
}

void TabStackStrip::set_loading_provider(Function<bool(WebView::SessionTabId)> provider)
{
    m_loading_provider = AK::move(provider);
    for (auto* strip : all_projection_views())
        apply_providers_to_projection_view(*strip);
    if (auto* popup_strip = compact_stack_popup_strip()) {
        popup_strip->set_loading_provider([this](WebView::SessionTabId id) {
            return m_loading_provider && m_loading_provider(id);
        });
    }
}

void TabStackStrip::set_attention_provider(Function<bool(WebView::SessionTabId)> provider)
{
    m_attention_provider = AK::move(provider);
    for (auto* strip : all_projection_views())
        apply_providers_to_projection_view(*strip);
    if (auto* popup = compact_stack_popup_strip())
        apply_providers_to_projection_view(*popup);
}

void TabStackStrip::set_thumbnail_provider(Function<Optional<QPixmap>(WebView::SessionTabId, QSize)> provider)
{
    m_thumbnail_provider = AK::move(provider);
    for (auto* strip : all_projection_views())
        apply_providers_to_projection_view(*strip);
    if (auto* popup = compact_stack_popup_strip())
        apply_providers_to_projection_view(*popup);
}

void TabStackStrip::set_memory_details_provider(Function<QString(WebView::SessionTabId)> provider)
{
    m_memory_details_provider = AK::move(provider);
    for (auto* strip : all_projection_views())
        apply_providers_to_projection_view(*strip);
    if (auto* popup = compact_stack_popup_strip())
        apply_providers_to_projection_view(*popup);
}

void TabStackStrip::set_audio_provider(AudioProvider provider)
{
    m_audio_provider = AK::move(provider);
    for (auto* strip : all_projection_views())
        apply_providers_to_projection_view(*strip);
    if (auto* popup = compact_stack_popup_strip())
        apply_providers_to_projection_view(*popup);
}

void TabStackStrip::refresh_audio_state()
{
    for (auto* strip : all_projection_views())
        strip->refresh_audio_state();
    if (auto* popup = compact_stack_popup_strip())
        popup->refresh_audio_state();
}

}
