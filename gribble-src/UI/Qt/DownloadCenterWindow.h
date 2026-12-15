/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Types.h>
#include <AK/JsonValue.h>
#include <AK/JsonObject.h>
#include <AK/StringView.h>
#include <AK/Vector.h>
#include <LibWebView/Settings.h>
#include <UI/Qt/RemoteDownloads.h>

#include <QDialog>
#include <QPointer>
#include <QStringList>

class QComboBox;
class QLabel;
class QLineEdit;
class QMenu;
class QTableView;
class QTimer;

namespace Ladybird {

class DownloadCenterTableModel;
class DownloadCenterFilterModel;

// Native, session-scoped view of the Hub-owned queue. This widget contains no download transport or path policy.
class DownloadCenterWindow final : public QDialog, private WebView::SettingsObserver, private RemoteDownloadsObserver {
    Q_OBJECT

public:
    static void show_for(QWidget* parent, u64 view_id, WebView::IsPrivate);
    static void initialize_completion_notifications();

    ~DownloadCenterWindow() override;

private:
    DownloadCenterWindow(QWidget* parent, u64 view_id, WebView::IsPrivate);

    void set_context(u64 view_id, WebView::IsPrivate);
    bool rebind_request_view();
    void open_picker();
    void open_quick_picker();
    void import_metadata(StringView format);
    void export_metadata(StringView format);
    void import_preferences_file();
    void export_preferences_file();
    void queue_imported_metadata(JsonArray const& records, JsonArray const& warnings);
    void refresh_snapshot();
    void schedule_refresh();
    void perform_action(StringView action, bool selected_only = true, bool confirm_file_deletion = false);
    void update_summary();
    void handle_service_change();
    void apply_display_preferences();
    void apply_default_table_layout();
    void restore_table_layout();
    void schedule_table_layout_save();
    void save_table_layout();
    void reset_table_layout();
    void show_table_column_menu(QPoint const&);
    void edit_queue_preferences();
    void remove_terminal_queue_entries(QStringList const& states);
    void remove_visible_matches();
    void remove_all_managed_queue_entries();
    void remove_queue_batch();
    void remove_by_host();
    void remove_by_site();
    void remove_ids(JsonArray ids, QString const& scope);
    void show_context_menu(QPoint const&);
    Vector<JsonValue> selected_ids() const;
    void open_selected_file(bool show_folder);
    void copy_selected_url();
    void report_request_error(StringView operation, JsonValue const& result);
    void refresh_appearance();
    void refresh_typography();
    virtual void changeEvent(QEvent*) override;

    virtual void appearance_changed() override;
    virtual void download_added(RemoteDownloads::Download const&) override;
    virtual void download_updated(RemoteDownloads::Download const&) override;
    virtual void download_removed(u64, WebView::IsPrivate) override;

    u64 m_view_id { 0 };
    WebView::IsPrivate m_is_private { WebView::IsPrivate::No };
    u64 m_observer_id { 0 };
    bool m_refresh_pending { false };
    u32 m_global_limit { 4 };
    QTimer* m_summary_timer { nullptr };
    QTimer* m_table_layout_save_timer { nullptr };
    bool m_applying_table_layout { false };
    bool m_table_layout_applied { false };
    JsonObject m_preferences;

    QLabel* m_summary { nullptr };
    QLabel* m_feedback { nullptr };
    QLineEdit* m_search { nullptr };
    QComboBox* m_state_filter { nullptr };
    QTableView* m_table { nullptr };
    DownloadCenterTableModel* m_model { nullptr };
    DownloadCenterFilterModel* m_filter_model { nullptr };
};

}
