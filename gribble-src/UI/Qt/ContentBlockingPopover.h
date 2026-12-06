/*
 * Copyright (c) 2026-present, the Ladybird developers.
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/String.h>
#include <LibWebView/ContentBlocking.h>
#include <UI/Qt/Popover.h>

#include <QComboBox>
#include <QLabel>
#include <QPushButton>

class QCheckBox;

namespace Ladybird {

// Content blocking controls that hang from the address field's shield chip.
class ContentBlockingPopover final : public Popover {
    Q_OBJECT
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit ContentBlockingPopover(QWidget* parent);

    void set_site(String const& host, bool site_supported, bool private_window, bool browser_page);
    void set_content_blocking(WebView::ContentBlockingSnapshot const& blocking);
    void update_chrome_style(QPalette const&);

    Function<void(bool)> on_content_blocking_toggle;
    Function<void()> on_pick_element;
    Function<void()> on_zap_element;
    Function<void()> on_open_filter_settings;

private:
    void update_status();

    QLabel* m_host_label { nullptr };
    QLabel* m_status_label { nullptr };
    QCheckBox* m_toggle { nullptr };
    QLabel* m_blocked_label { nullptr };
    QPushButton* m_block_element { nullptr };
    QPushButton* m_zap_element { nullptr };
    QPushButton* m_filter_settings { nullptr };
    String m_host;
    bool m_site_supported { false };
    bool m_private_window { false };
    bool m_browser_page { false };
    WebView::ContentBlockingSnapshot m_blocking {};
};

}
