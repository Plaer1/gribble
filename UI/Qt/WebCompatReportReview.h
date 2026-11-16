/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/kmalloc.h>
#include <LibWebView/WebCompatReport.h>

#include <QImage>
#include <QWidget>

class QCheckBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;

namespace Ladybird {

class ScreenshotThumbnail;

class WebCompatReportReview final : public QWidget {
public:
    AK_ALLOC_WITH_KMALLOC;

    WebCompatReportReview(WebView::WebCompatReport::Page, QImage screenshot, QWidget* parent);

    void set_screenshot(QImage);
    void set_page_dumps(String);
    void set_platform_features(ByteString const&);

    Function<void()> on_select_screenshot;
    Function<void(QImage const&)> on_view_screenshot;
    Function<void(URL::URL const&)> on_open_issue_draft;
    // Leaving the review returns to the site it is about.
    Function<void()> on_exit;
    Function<void(bool)> on_report_text_visibility_change;

protected:
    virtual bool event(QEvent*) override;
    virtual bool focusNextPrevChild(bool next) override;

private:
    void open_issue_draft();
    void export_diagnostics();
    void export_screenshot();
    void exit();
    void show_report_text();
    void show_page(QWidget&);
    void update_chrome_style();

    WebView::WebCompatReport::IncludePageDumps include_page_dumps() const;
    WebView::WebCompatReport::IncludePlatformFeatures include_platform_features() const;

    WebView::WebCompatReport m_report;
    QImage m_screenshot;

    QWidget* m_review_page { nullptr };
    QWidget* m_report_text_page { nullptr };

    QPlainTextEdit* m_description_edit { nullptr };
    ScreenshotThumbnail* m_screenshot_preview { nullptr };
    QLabel* m_no_screenshot_note { nullptr };
    QLabel* m_selected_area_label { nullptr };
    QPushButton* m_select_screenshot_button { nullptr };
    QPushButton* m_remove_screenshot_button { nullptr };
    QPushButton* m_save_screenshot_button { nullptr };
    QCheckBox* m_include_page_dumps { nullptr };
    QCheckBox* m_include_platform_features { nullptr };
    QPushButton* m_show_report_button { nullptr };
    QPushButton* m_export_diagnostics_button { nullptr };
    QPlainTextEdit* m_report_text { nullptr };
    QLabel* m_validation { nullptr };

    bool m_is_updating_chrome_style { false };
};

}
