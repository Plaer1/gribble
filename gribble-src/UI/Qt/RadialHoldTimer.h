/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <QPoint>
#include <QPointer>
#include <QTimer>

class QRasterWindow;
class QWidget;

namespace Ladybird {

class RadialHoldTimer final : public QTimer {
public:
    explicit RadialHoldTimer(QObject* parent = nullptr);
    ~RadialHoldTimer() override;

    void start_at(QWidget&, QPoint global_position, int delay_ms);
    void follow(QPoint global_position);
    void stop();

private:
    QPointer<QRasterWindow> m_bar;
};

}
