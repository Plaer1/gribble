/*
 * Copyright (c) 2026-present, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <QColor>
#include <QWidget>

namespace Ladybird {

// Theming seam: the close fade's look lives in one place so a later theme or
// setting can supply these values without touching the close flow. The veil
// also carries objectName "close-fade-veil" as a stylesheet target.
struct CloseFadeStyle {
    QColor color { 0, 0, 0 };
    int duration_ms { 180 };
};

CloseFadeStyle close_fade_style();

// Fades the window to the style color, returning when the fade completes. Does
// nothing in headless mode or when the window is not visible; the caller then
// proceeds with teardown while the window is already covered.
void run_close_fade(QWidget& window);

}
