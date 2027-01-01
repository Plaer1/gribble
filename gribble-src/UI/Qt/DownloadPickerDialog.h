/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/String.h>
#include <AK/Types.h>
#include <AK/Vector.h>
#include <LibWebView/Settings.h>

#include <QDialog>
#include <QPointer>
#include <QSet>
#include <QStringList>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QTableView;
class QTextEdit;
class QTimer;

namespace Ladybird {

class BrowserWindow;
class DownloadCandidateTableModel;

// Candidate collection, filtering, naming and enqueue preview. It never starts a transfer until Enqueue is pressed.
class DownloadPickerDialog final : public QDialog, private WebView::SettingsObserver {
public:
    enum class SelectionKind { All, Files, Media };

    static void open_for(BrowserWindow&, u64 view_id, WebView::IsPrivate);
    static void open_selection_for(BrowserWindow&, u64 view_id, WebView::IsPrivate, SelectionKind = SelectionKind::All);
    static void open_quick_for(BrowserWindow&, u64 view_id, WebView::IsPrivate);
    static void open_for_candidate(BrowserWindow&, u64 view_id, WebView::IsPrivate, JsonObject candidate);

private:
    friend void open_torrent_picker(BrowserWindow&, u64, WebView::IsPrivate, QString);
    void begin_torrent(QString source = {});
    void setup_torrent_picker(QString source);

    DownloadPickerDialog(BrowserWindow&, u64 view_id, WebView::IsPrivate, bool quick_download = false, Optional<QString> torrent = {});

    void load_catalog_and_preferences();
    void set_initial_candidate(JsonObject);
    void collect_candidates();
    void dispatch_collection_batch(u64 generation);
    void schedule_collection_batch(u64 generation);
    void receive_collection(u64 generation, u64 view_id, JsonValue);
    void finish_collection(u64 generation);
    void append_collection_detail(QString);
    void show_collection_details();
    void import_pasted_text();
    void apply_filter();
    void update_name_preview();
    void enqueue_selected();
    void choose_directory();
    void edit_file_type_preset(bool creating);
    void update_file_type_actions();
    void rebuild_file_type_list(QSet<QString> const& enabled_ids, bool use_catalog_defaults);
    void restore_default_file_types();
    JsonArray selected_candidates() const;
    JsonArray selected_candidates(size_t limit) const;
    bool rebind_view_id();
    void update_selection_summary();
    void schedule_filter();
    void schedule_name_preview();
    JsonValue call_planner(JsonObject const&, QString& error) const;
    void show_error(QString const&);
    bool persist_preferences();
    void finish_modal(BrowserWindow*, int result);
    void refresh_theme();
    virtual void appearance_changed() override;
    void refresh_typography();
    virtual void changeEvent(QEvent*) override;

    QPointer<QWidget> m_browser_window;
    u64 m_view_id { 0 };
    WebView::IsPrivate m_is_private { WebView::IsPrivate::No };
    u64 m_collection_generation { 0 };
    size_t m_collection_pending { 0 };
    size_t m_next_collection_view { 0 };
    Vector<u64> m_collection_views;
    u64 m_collection_skipped_candidates { 0 };
    bool m_batch_expansion { false };
    Optional<QString> m_pending_torrent;
    bool m_quick_download { false };
    bool m_quick_confirmation_accepted { false };
    bool m_collection_selection_only { false };
    SelectionKind m_selection_kind { SelectionKind::All };
    bool m_collection_text_links { true };
    bool m_collection_dispatch_scheduled { false };
    bool m_collection_finished { false };
    u64 m_batch_count { 0 };
    u32 m_next_batch { 1 };
    QString m_collection_errors;
    QStringList m_collection_detail_messages;
    size_t m_collection_detail_bytes { 0 };
    size_t m_collection_detail_omitted { 0 };
    Vector<JsonObject> m_all_candidates;
    Vector<JsonObject> m_catalog_presets;
    Vector<JsonObject> m_default_catalog_presets;
    QSet<QString> m_custom_preset_ids;
    Vector<String> m_mask_tags;
    JsonObject m_saved_preferences;

    QComboBox* m_scope { nullptr };
    QCheckBox* m_include_links { nullptr };
    QCheckBox* m_include_media { nullptr };
    QCheckBox* m_include_text { nullptr };
    QListWidget* m_file_types { nullptr };
    QPushButton* m_edit_file_type { nullptr };
    QPushButton* m_remove_file_type { nullptr };
    QPushButton* m_reset_file_types { nullptr };
    QLineEdit* m_query { nullptr };
    QComboBox* m_query_mode { nullptr };
    QCheckBox* m_invert { nullptr };
    QTextEdit* m_pasted_text { nullptr };
    QTableView* m_candidates_table { nullptr };
    QPushButton* m_collect_button { nullptr };
    DownloadCandidateTableModel* m_model { nullptr };
    QLineEdit* m_mask { nullptr };
    QLineEdit* m_subfolder { nullptr };
    QLineEdit* m_directory { nullptr };
    QComboBox* m_conflict { nullptr };
    QCheckBox* m_start_paused { nullptr };
    QLabel* m_status { nullptr };
    QPushButton* m_collection_details_button { nullptr };
    QLabel* m_name_preview { nullptr };
    QLabel* m_selection_summary { nullptr };
    QTimer* m_filter_timer { nullptr };
    QTimer* m_preview_timer { nullptr };
};

}
