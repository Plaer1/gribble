/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/TabStackStrip.h>

#include <AK/NumericLimits.h>
#include <UI/Qt/TabStripView.h>

#include <QHBoxLayout>
#include <QString>
#include <QToolButton>
#include <QVBoxLayout>

namespace Ladybird {

static constexpr size_t maximum_breadcrumb_depth = 65;
static constexpr int horizontal_strip_row_height = 36;

TabStackStrip::TabStackStrip(WebView::TabModel const& model, WebView::SessionWindowId window_id, QWidget* parent)
    : QWidget(parent)
    , m_model(model)
    , m_window_id(window_id)
{
    m_drag_clock.start();
    m_layout = new QVBoxLayout(this);
    m_layout->setContentsMargins(0, 0, 0, 0);
    m_layout->setSpacing(0);

    m_primary_strip = new TabStripView(m_model, m_window_id, this);
    m_secondary_strip = new TabStripView(m_model, m_window_id, this);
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

TabStackStrip::~TabStackStrip() = default;

void TabStackStrip::forward_requested_actions()
{
    auto install = [this](TabStripView& view) {
        view.set_on_activate([this](auto item) { handle_user_activation(item); });
        view.set_on_context_requested([this](auto item, auto position) {
            if (m_on_context_requested)
                m_on_context_requested(item, position);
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
    };
    install(*m_primary_strip);
    install(*m_secondary_strip);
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
    m_primary_strip->set_drag_feedback({}, {});
    m_secondary_strip->set_drag_feedback({}, {});
    if (!m_drag_target.has_value() || !target_rect.has_value())
        return;

    auto target = m_drag_target.value();
    auto* target_view = m_primary_strip->item_rect_global(target).has_value() ? m_primary_strip : m_secondary_strip;
    auto feedback = TabStripView::DragFeedback::ReorderBefore;
    if (m_drag_group_ready && target.kind == WebView::ModelItemId::Kind::Stack) {
        feedback = TabStripView::DragFeedback::Group;
    } else {
        auto coordinate = m_mode == Mode::Horizontal ? global_position.x() : global_position.y();
        auto center = m_mode == Mode::Horizontal ? target_rect->center().x() : target_rect->center().y();
        feedback = coordinate < center ? TabStripView::DragFeedback::ReorderBefore : TabStripView::DragFeedback::ReorderAfter;
    }
    target_view->set_drag_feedback(target, feedback);
}

void TabStackStrip::update_drag_target(QPoint global_position, u64 now_ms)
{
    Optional<WebView::ModelItemId> target;
    Optional<QRect> target_rect;
    for (auto* view : { m_primary_strip, m_secondary_strip }) {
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
        m_drag_intent = TabStackDragIntent(config);
        auto result = m_drag_intent.begin(event.source, m_window_id,
            { static_cast<double>(event.global_position.x()), static_cast<double>(event.global_position.y()) }, now_ms);
        if (result.is_error())
            return;
        m_drag_source = event.source;
        return;
    }

    if (!m_drag_source.has_value() || event.source != m_drag_source.value())
        return;
    if (event.kind == TabStripView::DragEvent::Kind::Canceled) {
        cancel_drag();
        return;
    }

    update_drag_target(event.global_position, now_ms);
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
    m_drag_intent.cancel();
    m_drag_source.clear();
    m_drag_target.clear();
    m_drag_group_ready = false;
    if (m_primary_strip)
        m_primary_strip->set_drag_feedback({}, {});
    if (m_secondary_strip)
        m_secondary_strip->set_drag_feedback({}, {});
}

void TabStackStrip::set_mode(Mode mode)
{
    if (m_mode == mode)
        return;
    cancel_drag();
    m_mode = mode;
    if (m_mode == Mode::Horizontal) {
        m_primary_strip->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        m_primary_strip->setFixedHeight(horizontal_strip_row_height);
        m_secondary_strip->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        m_secondary_strip->setFixedHeight(horizontal_strip_row_height);
    } else {
        m_primary_strip->setMinimumHeight(0);
        m_primary_strip->setMaximumHeight(QWIDGETSIZE_MAX);
        m_primary_strip->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    }
    update_projections_and_selection();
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
    update_projections_and_selection();
}

size_t TabStackStrip::breadcrumb_control_count() const
{
    if (m_mode != Mode::Horizontal || !m_shown_stack.has_value())
        return 0;
    return m_breadcrumb_path.size() + (m_breadcrumb_path.size() > 1 ? 1 : 0);
}

void TabStackStrip::handle_user_activation(WebView::ModelItemId item)
{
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

    m_shown_stack = stack->id;
    m_current_tab = preferred_descendant(stack->id);
    update_projections_and_selection();
    if (m_current_tab.has_value() && m_on_activate)
        m_on_activate(m_current_tab.value());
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
    if (m_mode != Mode::Horizontal || !m_shown_stack.has_value()) {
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

}
