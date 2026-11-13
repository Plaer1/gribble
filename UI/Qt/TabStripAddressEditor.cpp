/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StdLibExtras.h>
#include <UI/Qt/LocationEdit.h>
#include <UI/Qt/TabStripAddressEditor.h>

#include <QApplication>
#include <QDynamicPropertyChangeEvent>
#include <QEvent>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QResizeEvent>
#include <QTimer>
#include <QVBoxLayout>

namespace Ladybird {

static constexpr int EDITOR_HORIZONTAL_PADDING = 8;
static constexpr int EDITOR_FIELD_HEIGHT = 38;
static constexpr int EDITOR_MAXIMUM_WIDTH = 440;
static constexpr int EDITOR_MINIMUM_WIDTH = 280;

TabStripAddressEditor::TabStripAddressEditor(QWidget& parent, WebView::IsPrivate is_private, Optional<WebView::SessionWindowId> window_id)
    : QFrame(&parent)
{
    setObjectName(QStringLiteral("TabStripAddressEditor"));
    setFrameShape(QFrame::StyledPanel);
    setFrameShadow(QFrame::Raised);
    setAutoFillBackground(true);
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_StyledBackground);
    setStyleSheet(QStringLiteral("#TabStripAddressEditor { border-radius: 7px; }"));

    m_layout = new QVBoxLayout(this);
    m_layout->setContentsMargins(EDITOR_HORIZONTAL_PADDING, EDITOR_HORIZONTAL_PADDING, EDITOR_HORIZONTAL_PADDING, EDITOR_HORIZONTAL_PADDING);
    m_layout->setSpacing(0);

    m_location_edit = new LocationEdit(this, is_private, window_id);
    m_location_edit->setObjectName(QStringLiteral("TabStripAddressEditorField"));
    m_location_edit->setMinimumWidth(0);
    m_location_edit->setFixedHeight(EDITOR_FIELD_HEIGHT);
    m_location_edit->installEventFilter(this);
    m_layout->addWidget(m_location_edit);

    m_suggestions_host = new QWidget(this);
    m_suggestions_host->setObjectName(QStringLiteral("TabStripAddressEditorSuggestions"));
    auto* suggestions_layout = new QVBoxLayout(m_suggestions_host);
    suggestions_layout->setContentsMargins(0, 0, 0, 0);
    suggestions_layout->setSpacing(0);
    m_location_edit->set_suggestions_host(m_suggestions_host);
    m_layout->addWidget(m_suggestions_host);
    connect(m_location_edit, &LocationEdit::focus_return_requested, this, [this] {
        if (!m_cancelled && on_focus_lost)
            on_focus_lost();
    });

    hide();
}

void TabStripAddressEditor::begin_editing(URL::URL const& url, WebView::SessionWindowId window_id, WebView::SessionTabId tab_id, QRect global_anchor, QRect global_bounds)
{
    m_cancelled = false;
    m_global_anchor = global_anchor;
    m_global_bounds = global_bounds;
    m_location_edit->set_local_suggestion_context(window_id, tab_id);
    m_location_edit->set_url(url);

    show();
    update_bounded_position();
    if (m_cancelled)
        return;
    raise();
    m_location_edit->setFocus(Qt::OtherFocusReason);
    m_location_edit->selectAll();
    m_location_edit->show_autocomplete();
    queue_position_update();
}

void TabStripAddressEditor::cancel()
{
    if (m_cancelled)
        return;
    m_cancelled = true;
    m_location_edit->clearFocus();
    hide();
}

void TabStripAddressEditor::queue_position_update()
{
    if (m_position_update_queued)
        return;
    m_position_update_queued = true;
    QTimer::singleShot(0, this, [this] {
        m_position_update_queued = false;
        if (!m_cancelled)
            update_bounded_position();
    });
}

void TabStripAddressEditor::update_bounded_position()
{
    if (m_global_bounds.isEmpty() || m_global_bounds.height() < EDITOR_FIELD_HEIGHT + (2 * EDITOR_HORIZONTAL_PADDING)) {
        if (on_focus_lost)
            on_focus_lost();
        return;
    }

    constexpr int frame_padding = EDITOR_HORIZONTAL_PADDING * 2;
    auto field_top = m_global_anchor.center().y() - EDITOR_FIELD_HEIGHT / 2;
    field_top = clamp(field_top, m_global_bounds.top() + EDITOR_HORIZONTAL_PADDING,
        m_global_bounds.bottom() - EDITOR_FIELD_HEIGHT - EDITOR_HORIZONTAL_PADDING + 1);
    auto available_below = max(0, m_global_bounds.bottom() + 1 - (field_top + EDITOR_FIELD_HEIGHT + (2 * EDITOR_HORIZONTAL_PADDING)));
    auto available_above = max(0, field_top - m_global_bounds.top() - EDITOR_HORIZONTAL_PADDING);

    // Choose the side before autocomplete is visible: on the initial open the
    // suggestion host is still empty, but a zero height cap would prevent it
    // from opening and asking us to place it again.
    constexpr int useful_suggestions_height = 160;
    m_suggestions_above = available_above > available_below && available_below < useful_suggestions_height;
    auto available_suggestions_height = m_suggestions_above ? available_above : available_below;
    m_location_edit->set_suggestions_maximum_height(available_suggestions_height);
    if (layout())
        layout()->activate();
    auto suggestions_height = m_suggestions_host->isVisible() ? min(m_suggestions_host->sizeHint().height(), available_suggestions_height) : 0;
    m_suggestions_host->setMaximumHeight(available_suggestions_height);
    m_suggestions_host->setMinimumHeight(0);

    if (m_suggestions_above) {
        m_layout->insertWidget(0, m_suggestions_host);
        m_layout->insertWidget(1, m_location_edit);
    } else {
        m_layout->insertWidget(0, m_location_edit);
        m_layout->insertWidget(1, m_suggestions_host);
    }
    m_layout->activate();

    auto desired_width = clamp(max(sizeHint().width(), EDITOR_MINIMUM_WIDTH), 1, min(EDITOR_MAXIMUM_WIDTH, m_global_bounds.width()));
    auto desired_height = frame_padding + EDITOR_FIELD_HEIGHT + suggestions_height;
    auto x = clamp(m_global_anchor.center().x() - desired_width / 2, m_global_bounds.left(), m_global_bounds.right() - desired_width + 1);
    auto field_frame_top = m_suggestions_above ? field_top - suggestions_height - EDITOR_HORIZONTAL_PADDING : field_top - EDITOR_HORIZONTAL_PADDING;
    auto y = clamp(field_frame_top, m_global_bounds.top(), m_global_bounds.bottom() - desired_height + 1);
    setGeometry(QRect(parentWidget()->mapFromGlobal(QPoint(x, y)), QSize(desired_width, desired_height)));
    raise();
}

bool TabStripAddressEditor::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_location_edit && event->type() == QEvent::KeyPress
        && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
        if (on_focus_lost)
            on_focus_lost();
        return true;
    }
    if (watched == m_location_edit && event->type() == QEvent::FocusOut) {
        auto* focus_event = static_cast<QFocusEvent*>(event);
        if (focus_event->reason() != Qt::PopupFocusReason) {
            QTimer::singleShot(0, this, [this] {
                auto* focus = QApplication::focusWidget();
                if (!m_cancelled && (!focus || (focus != this && !isAncestorOf(focus))) && on_focus_lost)
                    on_focus_lost();
            });
        }
    } else if (watched == m_location_edit && event->type() == QEvent::DynamicPropertyChange) {
        auto* property_event = static_cast<QDynamicPropertyChangeEvent*>(event);
        if (property_event->propertyName() == "autocompleteOpen")
            queue_position_update();
    }
    return QFrame::eventFilter(watched, event);
}

void TabStripAddressEditor::resizeEvent(QResizeEvent* event)
{
    QFrame::resizeEvent(event);
    if (!m_cancelled)
        queue_position_update();
}

}
