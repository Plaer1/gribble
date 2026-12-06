/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/BuddyWidget.h>
#include <UI/Qt/SystemAppearance.h>
#include <UI/Qt/Theme.h>

#include <QApplication>
#include <QDate>
#include <QPainter>
#include <QPainterPath>
#include <QtMath>

#include <cmath>
#include <numbers>

namespace Ladybird {

BuddyWidget::BuddyWidget(QWidget& parent, bool motion_enabled)
    : QWidget(&parent)
    , m_motion_enabled(motion_enabled)
{
    setObjectName("GribbleBuddy");
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::NoFocus);
    m_timer.setInterval(40);
    connect(&m_timer, &QTimer::timeout, this, qOverload<>(&QWidget::update));
    connect(qApp, &QGuiApplication::applicationStateChanged, this, &BuddyWidget::sync_motion);
    connect(qApp, &QGuiApplication::focusWindowChanged, this, &BuddyWidget::sync_motion);
    connect(&SystemAppearance::the(), &SystemAppearance::reduced_motion_changed, this, &BuddyWidget::sync_motion);
    connect(&SystemAppearance::the(), &SystemAppearance::motion_preference_changed, this, &BuddyWidget::sync_motion);
}

void BuddyWidget::sync_motion()
{
    if (isVisible() && window()->isActiveWindow() && m_motion_enabled && qApp->applicationState() == Qt::ApplicationActive
        && !SystemAppearance::user_prefers_reduced_motion() && !SystemAppearance::prefers_reduced_motion()) {
        if (!m_timer.isActive()) {
            m_clock.start();
            m_timer.start();
        }
    } else {
        m_timer.stop();
        m_gaze = {};
    }
    update();
}

void BuddyWidget::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    m_winter = QDate::currentDate().month() == 12;
    sync_motion();
}

void BuddyWidget::hideEvent(QHideEvent* event)
{
    m_timer.stop();
    m_gaze = {};
    QWidget::hideEvent(event);
}

void BuddyWidget::look_at(QPointF position_in_parent)
{
    if (!isVisible() || !m_motion_enabled || SystemAppearance::user_prefers_reduced_motion() || SystemAppearance::prefers_reduced_motion())
        return;
    auto direction = position_in_parent - (QPointF(pos()) + QPointF(width() * .5, height() * .54));
    auto gaze = direction * (5.0 / (std::hypot(direction.x(), direction.y()) + width()));
    if (m_gaze != gaze) {
        m_gaze = gaze;
        update();
    }
}

static qreal tilt(qreal phase)
{
    // Buddy's turn lags the high point of the float.
    constexpr qreal times[] { 0, .35, .60, .85, 1 };
    constexpr qreal angles[] { 0, 3, -1, -3, 0 };
    for (size_t i = 1; i < 5; ++i) {
        if (phase <= times[i]) {
            auto t = (phase - times[i - 1]) / (times[i] - times[i - 1]);
            return std::lerp(angles[i - 1], angles[i], t * t * (3 - 2 * t));
        }
    }
    return 0;
}

static void draw_hat(QPainter& p)
{
    QPainterPath crown;
    crown.moveTo(16, 27);
    crown.cubicTo(23, 13, 32, 8, 39, 9);
    crown.cubicTo(46, 9, 51, 17, 54, 25);
    crown.lineTo(49, 27);
    crown.quadTo(45, 19, 40, 17);
    crown.lineTo(42, 28);
    crown.closeSubpath();
    p.setPen(QPen(QColor(112, 40, 49), 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(QColor(237, 67, 77));
    p.drawPath(crown);
    p.setPen(QPen(QColor(114, 83, 90), 1.3));
    p.setBrush(QColor(255, 244, 220));
    p.save();
    p.translate(29, 27);
    p.rotate(-8);
    p.drawRoundedRect(QRectF(-15, -4, 30, 8), 3.5, 3.5);
    p.restore();
    p.drawEllipse(QPointF(53, 26), 4.6, 4.6);
}

static void draw_snow(QPainter& p, qint64 ms)
{
    p.save();
    for (int lane = 0; lane < 8; ++lane) {
        auto progress = std::fmod(ms / (3500.0 + (lane % 3) * 530) + lane * .157, 1.0);
        p.save();
        p.translate(4 + lane * 8 + 3 * std::sin(ms / 1100.0 + lane), 2 + 60 * progress);
        p.rotate(42 * progress);
        p.setPen(QPen(QColor(227, 248, 255, qRound(170 * std::sin(std::numbers::pi * progress))), .9, Qt::SolidLine, Qt::RoundCap));
        for (int axis = 0; axis < 3; ++axis) {
            p.drawLine(QLineF(0, -2.6, 0, 2.6));
            p.drawLine(QLineF(0, -1.1, 1, -2));
            p.drawLine(QLineF(0, 1.1, -1, 2));
            p.rotate(60);
        }
        p.restore();
    }
    p.restore();
}

void BuddyWidget::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    auto size = qMin(width(), height());
    p.translate((width() - size) / 2.0, (height() - size) / 2.0);
    p.scale(size / 64.0, size / 64.0);
    auto ms = m_timer.isActive() ? m_clock.elapsed() : 0;
    if (m_winter && m_timer.isActive())
        draw_snow(p, ms);
    auto phase = (ms % 4000) / 4000.0;
    auto lift = std::sin(2 * std::numbers::pi * phase);
    p.translate(32, 49 - (lift > 0 ? 3 : 2) * lift);
    p.rotate(tilt(phase));
    p.translate(-32, -49);
    auto breath = std::sin(2 * std::numbers::pi * (ms % 3700) / 3700.0);
    p.translate(32, 35);
    p.scale(1 + (breath > 0 ? .025 : .018) * breath, 1 - (breath > 0 ? .024 : .019) * breath);
    p.translate(-32, -35);

    bool dark = Theme::is_dark(*this);
    QColor ink = dark ? (m_winter ? QColor(138, 223, 255) : QColor(255, 214, 98)) : QColor(36, 105, 216);
    QColor panel = dark ? QColor(52, 55, 62) : palette().color(QPalette::Window);
    p.setPen(Qt::NoPen);
    p.setBrush(panel);
    p.drawPolygon(QPolygonF { { 32, 7 }, { 60, 55 }, { 4, 55 } });
    p.setPen(QPen(ink, 2.9, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    p.drawPolygon(QPolygonF { { 32, 13 }, { 53, 50 }, { 11, 50 } });
    QPainterPath eye;
    eye.moveTo(19, 36);
    eye.quadTo(32, 19.5, 45, 36);
    eye.quadTo(32, 52.5, 19, 36);
    eye.closeSubpath();
    p.drawPath(eye);
    p.setPen(Qt::NoPen);
    p.setBrush(ink);
    p.drawEllipse(QPointF(32, 36), 6.7, 6.7);
    p.setBrush(panel);
    p.drawEllipse(QPointF(32, 36) + m_gaze, 2.2, 2.2);
    if (m_winter)
        draw_hat(p);
}

}
