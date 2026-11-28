/*
 * Copyright (c) 2026-present, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <QEventLoop>
#include <QGraphicsOpacityEffect>
#include <QGuiApplication>
#include <QPalette>
#include <QPropertyAnimation>
#include <UI/Qt/Application.h>
#include <UI/Qt/CloseFade.h>

namespace Ladybird {

CloseFadeStyle close_fade_style()
{
    return {};
}

void run_close_fade(QWidget& window)
{
    if (Application::browser_options().headless_mode.has_value())
        return;
    // Offscreen runs are tests and automation; they must not wait on the fade.
    if (QGuiApplication::platformName() == "offscreen")
        return;
    if (!window.isVisible())
        return;

    auto const style = close_fade_style();
    if (style.duration_ms <= 0)
        return;

    auto* veil = new QWidget(&window);
    veil->setObjectName("close-fade-veil");
    veil->setGeometry(window.rect());
    auto palette = veil->palette();
    palette.setColor(QPalette::Window, style.color);
    veil->setPalette(palette);
    veil->setAutoFillBackground(true);
    veil->setAttribute(Qt::WA_TransparentForMouseEvents);
    veil->raise();
    veil->show();

    auto* effect = new QGraphicsOpacityEffect(veil);
    veil->setGraphicsEffect(effect);

    auto* animation = new QPropertyAnimation(effect, "opacity", veil);
    animation->setDuration(style.duration_ms);
    animation->setStartValue(0.0);
    animation->setEndValue(1.0);

    QEventLoop loop;
    QObject::connect(animation, &QPropertyAnimation::finished, &loop, &QEventLoop::quit);
    animation->start();
    loop.exec();
}

}
