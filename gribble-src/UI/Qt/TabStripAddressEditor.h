/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <LibURL/URL.h>
#include <LibWebView/SessionIds.h>
#include <LibWebView/Settings.h>

#include <QFrame>
#include <QRect>

class QEvent;
class QResizeEvent;
class QWidget;
class QVBoxLayout;

namespace Ladybird {

class LocationEdit;

// One window-owned address field that temporarily borrows a leaf tab's native Omnibox callbacks.
class TabStripAddressEditor final : public QFrame {
public:
    explicit TabStripAddressEditor(QWidget& parent, WebView::IsPrivate, Optional<WebView::SessionWindowId>);
    virtual ~TabStripAddressEditor() override = default;

    LocationEdit& location_edit() const { return *m_location_edit; }
    void begin_editing(URL::URL const&, WebView::SessionWindowId, WebView::SessionTabId, QRect global_anchor, QRect global_bounds);
    void cancel();
    bool is_open() const { return isVisible(); }


    Function<void()> on_focus_lost;

protected:
    virtual bool eventFilter(QObject*, QEvent*) override;
    virtual void resizeEvent(QResizeEvent*) override;

private:
    void queue_position_update();
    void update_bounded_position();

    LocationEdit* m_location_edit { nullptr };
    QWidget* m_suggestions_host { nullptr };
    QVBoxLayout* m_layout { nullptr };
    bool m_suggestions_above { false };
    QRect m_global_anchor;
    QRect m_global_bounds;
    bool m_cancelled { true };
    bool m_position_update_queued { false };
};

}
