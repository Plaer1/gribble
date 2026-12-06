/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>

namespace Ladybird {

class BuddyWidget final : public QWidget {
public:
    explicit BuddyWidget(QWidget&, bool motion_enabled = true);
    void look_at(QPointF position_in_parent);

private:
    void sync_motion();
    void showEvent(QShowEvent*) override;
    void hideEvent(QHideEvent*) override;
    void paintEvent(QPaintEvent*) override;

    QElapsedTimer m_clock;
    QTimer m_timer;
    QPointF m_gaze;
    bool m_motion_enabled;
    bool m_winter { false };
};

}
