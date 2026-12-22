/*
 * Copyright (c) 2026-present, the Ladybird developers.
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/String.h>
#include <LibWebView/Settings.h>
#include <UI/Qt/Popover.h>

#include <QComboBox>
#include <QLabel>
#include <QPushButton>

namespace Ladybird {

// Compact Force dark control that hangs from the address field's moon chip.
class ForceDarkPopover final : public Popover
    , private WebView::SettingsObserver {
    Q_OBJECT
public:
    AK_ALLOC_WITH_KMALLOC;

    ForceDarkPopover(QWidget* parent, WebView::Settings& settings);

    void set_site(String const& host, bool site_supported, bool private_window, bool skin_active, bool skin_light = false);
    void set_skin(bool active, bool light);
    void update_chrome_style(QPalette const&);

    Function<void()> on_open_appearance_settings;
    Function<void()> on_pick_background;
    Function<void()> on_pick_invert;

private:
    virtual void content_settings_changed() override;
    void update_status();

    QLabel* m_icon { nullptr };
    QLabel* m_title { nullptr };
    QLabel* m_host_label { nullptr };
    QLabel* m_status_label { nullptr };
    QComboBox* m_override { nullptr };
    QPushButton* m_background_link { nullptr };
    QPushButton* m_invert_link { nullptr };
    QPushButton* m_reset_styles { nullptr };
    QPushButton* m_appearance_link { nullptr };
    WebView::Settings& m_settings;
    String m_host;
    bool m_site_supported { false };
    bool m_private_window { false };
    bool m_skin_active { false };
    bool m_skin_light { false };
};

}
