/*
 * Copyright (c) 2026-present, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <QJsonObject>
#include <QObject>
#include <QTimer>
#include <QUrl>
#include <memory>
#include <optional>

class QTemporaryFile;
typedef struct _GstBus GstBus;
typedef struct _GstElement GstElement;

namespace Ladybird {

class TidalPlayer final : public QObject {
    Q_OBJECT

public:
    explicit TidalPlayer(QObject* parent = nullptr);
    ~TidalPlayer() override;

    static bool supports_manifest(QUrl const&, bool preview);
    static bool supports_direct_source(QUrl const&);
    bool play(QUrl const&, bool fixture = false, bool preview = false, bool direct = false);
    void pause();
    void resume();
    void stop();
    void seek(qint64 position_ms);
    void set_volume(double);
    void set_muted(bool);
    void set_visualization_enabled(bool);
    QJsonObject status() const;

signals:
    void status_changed(QJsonObject);
    void ended();
    void visualization_frame(QJsonObject);

private:
    enum class State { Idle, Loading, Buffering, Playing, Paused, Ended, Error };

    void poll();
    void clear_pipeline(bool publish_empty_visualization = true);
    bool fail(QString);
    bool seek_to(qint64 position_ms);
    void update_position();
    void start_visualization();
    void stop_visualization(bool publish_empty = true);
    void publish_visualization();

    struct Visualization;

    GstElement* m_pipeline { nullptr };
    GstElement* m_audio_sink { nullptr };
    GstElement* m_volume_element { nullptr };
    GstBus* m_bus { nullptr };
    std::unique_ptr<QTemporaryFile> m_fixture_file;
    std::unique_ptr<Visualization> m_visualization;
    QTimer m_timer;
    quint64 m_generation { 0 };
    qint64 m_position_ms { 0 };
    qint64 m_duration_ms { 0 };
    std::optional<qint64> m_clip_end_ms;
    double m_volume { 1.0 };
    int m_buffer_percent { 100 };
    State m_state { State::Idle };
    QString m_error;
    bool m_play_requested { false };
    bool m_initial_clip_seek_pending { false };
    bool m_muted { false };
    bool m_visualization_enabled { false };
};

}
