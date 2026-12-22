/*
 * Copyright (c) 2026-present, the Ladybird developers.
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibWebView/Settings.h>

#include <QColor>
#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QVector>
#include <memory>

class QPainter;
class QWidget;

namespace Web::FFI {
struct WindowBackdropScene;
}

namespace Ladybird {

class WindowBackdrop final : public QObject
    , private WebView::SettingsObserver {
    Q_OBJECT
public:
    static bool enabled();
    static WindowBackdrop& for_window(QWidget& top_level);
    void set_view_interested(QWidget&, bool);
    void paint(QPainter&, QWidget const& view) const;
    QImage current_frame() const { return m_frame; }
    QColor base_color() const { return m_base; }

signals:
    void frame_changed();
    void chrome_eligibility_changed();

private:
    explicit WindowBackdrop(QWidget&);
    virtual void appearance_changed() override;
    virtual bool eventFilter(QObject*, QEvent*) override;
    void synchronize();
    void rebuild_scene();
    void draw_frame(bool advance = false);
    void tick();
    void request_repaint();

    struct SceneDeleter {
        void operator()(Web::FFI::WindowBackdropScene*) const;
    };
    enum class Artwork { System,
        Kitchen,
        Standard };
    struct Sprite {
        QString glyph;
        u32 seed;
        Artwork artwork;
        QImage image;
        QImage preview;
        qint64 blend_started_at { -1 };
        bool packed;
    };

    QWidget& m_window;
    u32 const m_scene_seed;
    QList<QPointer<QWidget>> m_views;
    std::unique_ptr<Web::FFI::WindowBackdropScene, SceneDeleter> m_scene;
    QVector<Sprite> m_sprites;
    QImage m_frame;
    QColor m_base;
    QColor m_glow;
    QSize m_scene_size;
    QTimer m_timer;
    QElapsedTimer m_elapsed;
    QElapsedTimer m_artwork_clock;
    double m_time { 0 };
    double m_intensity { 0.65 };
    qsizetype m_loaded_sprites { 0 };
    bool m_moving { false };
    bool m_blending { false };
    bool m_dirty { true };
};

}
