/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/kmalloc.h>

#include <QToolButton>

namespace Ladybird {

class SiteCustomizationsButton final : public QToolButton {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit SiteCustomizationsButton(QWidget* parent = nullptr);

    void set_activity(u32 executed_scripts, u32 active_styles, bool site_supported, bool activity_complete);
    u32 executed_script_count() const { return m_executed_scripts; }
    u32 active_style_count() const { return m_active_styles; }

private:
    virtual void paintEvent(QPaintEvent*) override;
    void update_accessible_description();

    u32 m_executed_scripts { 0 };
    u32 m_active_styles { 0 };
    bool m_site_supported { false };
    bool m_activity_complete { false };
};

}
