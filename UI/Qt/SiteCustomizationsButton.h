/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/kmalloc.h>
#include <AK/Function.h>

#include <QToolButton>

namespace Ladybird {

class SiteCustomizationsButton final : public QToolButton {
public:
    AK_ALLOC_WITH_KMALLOC;

    // Which half of the split-document glyph was clicked: the upper-left code
    // brackets half is Scripts, the lower-right CSS hash half is Styles.
    enum class Section : u8 {
        Scripts,
        Styles,
    };

    explicit SiteCustomizationsButton(QWidget* parent = nullptr);

    void set_activity(u32 executed_scripts, u32 active_styles, bool site_supported, bool activity_complete);
    u32 executed_script_count() const { return m_executed_scripts; }
    u32 active_style_count() const { return m_active_styles; }

    Function<void(Section)> on_section_clicked;

private:
    virtual void paintEvent(QPaintEvent*) override;
    virtual void mouseReleaseEvent(QMouseEvent*) override;
    void update_accessible_description();

    // The glyph is painted in a 38-wide coordinate space and centered at run
    // time; this is the left inset of its ink in that space.
    static constexpr qreal glyph_paint_width = 36;

    u32 m_executed_scripts { 0 };
    u32 m_active_styles { 0 };
    bool m_site_supported { false };
    bool m_activity_complete { false };
};

}
