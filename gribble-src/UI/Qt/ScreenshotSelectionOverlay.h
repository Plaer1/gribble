/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/Vector.h>
#include <AK/kmalloc.h>
#include <LibWebView/ScreenshotFormat.h>

#include <QDeadlineTimer>
#include <QImage>
#include <QPoint>
#include <QRect>
#include <QWidget>

class QLabel;
class QPushButton;
class QTimer;

namespace Ladybird {

class BuddyWidget;

class ScreenshotSelectionOverlay final : public QWidget {
public:
    AK_ALLOC_WITH_KMALLOC;

    static constexpr int minimum_selection_size = 8;

    enum class Purpose {
        ReportIssue,
        SaveScreenshot,
    };

    using Format = WebView::ScreenshotFormat;

    ScreenshotSelectionOverlay(QImage frame, QWidget* parent, Purpose = Purpose::ReportIssue);

    Format format() const { return m_format; }

    void select(QRect);
    void use_whole_frame();
    void use_full_page();
    void skip();
    void dismiss();

    bool selecting_elements() const { return m_selecting_elements; }
    bool reveals_page() const { return m_reveals_page; }
    void page_did_scroll();
    void page_did_paint();
    void toggle_selected_element(u64 node_id, QRect bounds);

    Function<void()> on_close;
    Function<void(QImage)> on_finished;
    Function<void(QImage, Format)> on_raster_requested;
    Function<void(Format)> on_full_page_requested;
    Function<void(Format, bool full_page, Optional<QRect> region, QSize frame_size, Vector<QRect> clip)> on_vector_requested;
    // The frame is requested asynchronously from the renderer, which owns the current snapshot.
    Function<void(Function<void(QImage)>)> on_request_page_frame;
    Function<void()> on_element_requested;
    Function<void(bool)> on_element_selection_changed;
    Function<void(QPointF)> on_element_pick_requested;
    Function<void()> on_page_visibility_change;

protected:
    virtual void paintEvent(QPaintEvent*) override;
    virtual void mousePressEvent(QMouseEvent*) override;
    virtual void mouseMoveEvent(QMouseEvent*) override;
    virtual void mouseReleaseEvent(QMouseEvent*) override;
    virtual void resizeEvent(QResizeEvent*) override;
    virtual void keyPressEvent(QKeyEvent*) override;
    virtual bool focusNextPrevChild(bool next) override;
    virtual void changeEvent(QEvent*) override;
    virtual bool eventFilter(QObject*, QEvent*) override;

private:
    void place_instructions();
    void cover_page();
    void once_page_is_covered(Function<void()>);
    QRect selection() const;
    QRect buddy_rect() const;
    void sync_buddy();
    bool request_vector_capture(bool full_page, Optional<QRect> region = {}, Vector<QRect> clip = {});
    QRect rect_in_frame(QRect) const;
    void set_element_selection(bool);
    void clear_selection();
    void finish(QImage);
    void update_chrome_style();

    QImage m_frame;
    bool m_reveals_page { false };
    // Moves on whenever the page scrolls, so a frame that was asked for before then is not taken.
    u64 m_reveal_generation { 0 };
    // What the user asked for while the page was revealed, which takes the frame that covers it.
    Function<void()> m_action_once_page_is_covered;
    QTimer* m_scroll_settle_timer { nullptr };
    QDeadlineTimer m_follow_frames_until;
    Optional<QPoint> m_drag_start;
    QPoint m_drag_end;
    QRect m_staged_selection;
    bool m_selecting_elements { false };
    struct SelectedElement {
        u64 node_id;
        QRect bounds;
    };
    Vector<SelectedElement> m_selected_elements;
    QLabel* m_instructions_label { nullptr };
    QWidget* m_instructions { nullptr };
    Optional<QPoint> m_instructions_position;
    Optional<QPoint> m_instructions_grab_offset;
    Vector<QPushButton*> m_buttons;
    QPushButton* m_close_button { nullptr };
    QPushButton* m_save_selection_button { nullptr };
    Format m_format { Format::PNG };
    BuddyWidget* m_buddy { nullptr };
};

}
