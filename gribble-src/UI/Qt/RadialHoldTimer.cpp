/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/OpenClankAccents.h>
#include <UI/Qt/RadialHoldTimer.h>

#include <QPainter>
#include <QRasterWindow>
#include <QWidget>

namespace Ladybird {

namespace {
class ChargeBar final : public QRasterWindow {
public:
    ChargeBar(QWindow& parent, QTimer& hold)
        : QRasterWindow(&parent)
        , m_hold(hold)
    {
        setFlags(Qt::SubWindow | Qt::WindowTransparentForInput | Qt::WindowDoesNotAcceptFocus);
        resize(38, 6);
        m_progress_timer.setSingleShot(true);
        m_progress_timer.setTimerType(Qt::PreciseTimer);
        connect(&m_progress_timer, &QTimer::timeout, this, &ChargeBar::update_progress);
        update_progress();
    }

private:
    void update_progress()
    {
        auto remaining = m_hold.remainingTime();
        if (remaining <= 0)
            return;
        // Schedule the next visible change against the activation timer, even when
        // a previous paint or event was delayed.
        auto duration = m_hold.interval();
        auto elapsed = duration - remaining;
        auto track_width = width() - 2;
        auto filled = static_cast<int>(qint64(elapsed) * track_width / duration);
        if (filled != m_filled) {
            m_filled = filled;
            update();
        }
        auto next_change = (qint64(filled + 1) * duration + track_width - 1) / track_width;
        if (next_change < duration)
            m_progress_timer.start(static_cast<int>(next_change - elapsed));
    }

    void paintEvent(QPaintEvent*) override
    {
        if (!m_hold.isActive())
            return;
        QPainter painter(this);
        painter.fillRect(0, 0, width(), height(), QColor(31, 33, 38));
        auto track = QRect(1, 1, width() - 2, height() - 2);
        painter.fillRect(track, QColor(93, 96, 102));
        track.setWidth(m_filled);
        painter.fillRect(track, QColor::fromRgb(open_clank_accents[0]));
    }

    QTimer& m_hold;
    QTimer m_progress_timer;
    int m_filled { 0 };
};
}

RadialHoldTimer::RadialHoldTimer(QObject* parent)
    : QTimer(parent)
{
    setSingleShot(true);
    setTimerType(Qt::PreciseTimer);
    connect(this, &QTimer::timeout, this, &RadialHoldTimer::stop);
}

RadialHoldTimer::~RadialHoldTimer()
{
    stop();
}

void RadialHoldTimer::start_at(QWidget& source, QPoint global_position, int delay_ms)
{
    stop();
    QTimer::start(delay_ms);
    auto* parent = source.window()->windowHandle();
    if (!parent || delay_ms <= 0)
        return;
    m_bar = new ChargeBar(*parent, *this);
    follow(global_position);
    m_bar->show();
}

void RadialHoldTimer::follow(QPoint global_position)
{
    if (!m_bar)
        return;
    auto* parent = m_bar->parent();
    auto point = parent->mapFromGlobal(global_position);
    int x = qBound(0, point.x() - m_bar->width() / 2, qMax(0, parent->width() - m_bar->width()));
    int y = point.y() - 10 - m_bar->height();
    if (y < 0)
        y = point.y() + 14;
    m_bar->setPosition(x, qBound(0, y, qMax(0, parent->height() - m_bar->height())));
}

void RadialHoldTimer::stop()
{
    QTimer::stop();
    delete m_bar.data();
}

}
