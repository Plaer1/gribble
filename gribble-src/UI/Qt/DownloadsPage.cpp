/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/DownloadCenterWindow.h>
#include <UI/Qt/DownloadDrag.h>
#include <UI/Qt/DownloadPickerDialog.h>
#include <UI/Qt/DownloadsPage.h>
#include <UI/Qt/RemoteDownloadCenter.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/TorrentPicker.h>

#include <QClipboard>
#include <QDesktopServices>
#include <QFileInfo>
#include <QPointer>
#include <QSet>
#include <QUrl>

namespace Ladybird {

using WebView::FileDownloader;

static StringView status_to_string(FileDownloader::DownloadStatus status)
{
    switch (status) {
    case FileDownloader::DownloadStatus::InProgress:
        return "in-progress"sv;
    case FileDownloader::DownloadStatus::Paused:
        return "paused"sv;
    case FileDownloader::DownloadStatus::Completed:
        return "completed"sv;
    case FileDownloader::DownloadStatus::Canceled:
        return "canceled"sv;
    case FileDownloader::DownloadStatus::Failed:
        return "failed"sv;
    }
    VERIFY_NOT_REACHED();
}

static String path_string_for_display(StringView path)
{
    return String::from_utf8_with_replacement_character(path, String::WithBOMHandling::No);
}

static JsonArray available_actions(JsonObject const& job)
{
    JsonArray actions;
    for (auto action : { "pause"sv, "resume"sv, "forceStart"sv, "retry"sv, "cancel"sv, "remove"sv, "openDownload"sv, "showDownloadInFolder"sv,
             "deleteFiles"sv, "dragDownload"sv, "copyURL"sv, "export"sv, "moveTop"sv, "moveUp"sv, "moveDown"sv, "moveBottom"sv }) {
        if (DownloadCenterWindow::can_act(job, action))
            actions.must_append(action);
    }
    return actions;
}

static JsonObject serialize_download(String const& job_id, FileDownloader::Download const& download)
{
    JsonObject serialized;
    serialized.set("id"sv, job_id);
    serialized.set("url"sv, download.url.serialize());
    serialized.set("fileName"sv, path_string_for_display(download.destination.basename()));
    serialized.set("destination"sv, path_string_for_display(download.destination.string().view()));
    serialized.set("status"sv, status_to_string(download.status));
    serialized.set("downloadedSize"sv, download.downloaded_size);
    serialized.set("totalSize"sv, download.total_size.has_value() ? JsonValue { *download.total_size } : JsonValue {});
    serialized.set("error"sv, download.error.value_or(String {}));
    serialized.set("canResume"sv, download.can_resume);
    serialized.set("canRetry"sv, download.can_retry);
    serialized.set("isWaitingToRetry"sv, download.is_waiting_to_retry);
    serialized.set("bytesPerSecond"sv, download.bytes_per_second.has_value() ? JsonValue { *download.bytes_per_second } : JsonValue {});

    auto time_remaining = download.estimated_time_remaining();
    serialized.set("secondsRemaining"sv, time_remaining.has_value() ? JsonValue { time_remaining->to_seconds() } : JsonValue {});

    JsonArray segments;
    u64 unfinished_segments = 0;
    for (auto const& segment : RemoteDownloads::the().segment_progress(download.id)) {
        if (segment.next_offset <= segment.end_offset)
            ++unfinished_segments;
        JsonObject serialized_segment;
        serialized_segment.set("start"sv, segment.start_offset);
        serialized_segment.set("end"sv, segment.end_offset);
        serialized_segment.set("next"sv, segment.next_offset);

        segments.must_append(move(serialized_segment));
    }
    serialized.set("unfinishedSegments"sv, unfinished_segments);
    serialized.set("segments"sv, move(segments));

    auto status = status_to_string(download.status);
    serialized.set("state"sv, status == "in-progress"sv ? "running"sv : status == "completed"sv ? "complete"sv
                                                                                                : status);
    serialized.set("actions"sv, available_actions(serialized));
    return serialized;
}

static bool is_finished_job(JsonObject const& job)
{
    auto state = job.get_string("state"sv);
    return state == "complete"sv || state == "canceled"sv || state == "failed"sv;
}

DownloadsPage::DownloadsPage(u64 web_ui_id, WebView::IsPrivate is_private, Optional<u64> owner_view_id)
    : WebUIPage(web_ui_id)
    , m_is_private(is_private)
    , m_owner_view_id(owner_view_id)
{
    m_snapshot_timer.setSingleShot(true);
    m_snapshot_timer.setInterval(80);
    QObject::connect(&m_snapshot_timer, &QTimer::timeout, &m_snapshot_timer, [this] { load_downloads(); });
    m_observer_id = RemoteDownloadCenter::the().add_observer([this] {
        auto event = RemoteDownloadCenter::the().last_change();
        if (event.is_object() && event.as_object().get_bool("isPrivate"sv) == (m_is_private == WebView::IsPrivate::Yes))
            schedule_snapshot();
    });
}

DownloadsPage::~DownloadsPage()
{
    RemoteDownloadCenter::the().remove_observer(m_observer_id);
}

BrowserWindow* DownloadsPage::owner_window() const
{
    if (!m_owner_view_id.has_value())
        return nullptr;
    auto* owner = RemoteView::find(*m_owner_view_id);
    for (auto* widget : QApplication::topLevelWidgets()) {
        auto* window = qobject_cast<BrowserWindow*>(widget);
        if (owner && window && window->is_private() == m_is_private && window->tab_for_view(*owner))
            return window;
    }
    return nullptr;
}

void DownloadsPage::received_message(String const& name, JsonValue const& data)
{
    if (name == "loadDownloads"sv) {
        load_downloads();
        return;
    }

    if (name == "newDownloads"sv || name == "quickDownload"sv || name == "openDownloadManager"sv || name == "addTorrent"sv || name == "downloadSettings"sv || name == "downloadDialog"sv) {
        if (!consume_user_activation())
            return;
        auto* window = owner_window();
        if (!window) {
            send_message("downloadsError"_string, "The download window is no longer available."_string);
            return;
        }
        if (name == "newDownloads"sv)
            DownloadPickerDialog::open_for(*window, *m_owner_view_id, m_is_private);
        else if (name == "quickDownload"sv)
            DownloadPickerDialog::open_quick_for(*window, *m_owner_view_id, m_is_private);
        else if (name == "openDownloadManager"sv)
            DownloadCenterWindow::show_for(window, *m_owner_view_id, m_is_private);
        else if (name == "downloadSettings"sv)
            DownloadCenterWindow::open_settings(*window);
        else if (name == "addTorrent"sv) {
            if (m_torrent_enabled)
                open_torrent_picker(*window, *m_owner_view_id, m_is_private);
        } else if (data.is_object()) {
            auto command = data.as_object().get_string("command"sv);
            auto format = data.as_object().get_string("format"sv).value_or(String {});
            auto ids = data.as_object().get_array("ids"sv);
            if (!command.has_value() || !ids.has_value() || ids->size() > m_jobs.size())
                return;
            for (auto const& id : ids->values()) {
                if (!id.is_string())
                    return;
            }
            QPointer<QTimer> alive(&m_snapshot_timer);
            auto feedback = DownloadCenterWindow::run_dialog(*window, *m_owner_view_id, m_is_private, *command, format, *ids);
            if (alive) {
                schedule_snapshot();
                send_message("downloadFeedback"_string, ak_string_from_qstring(feedback));
            }
        }
        return;
    }
    if (name == "selectedDownloadsAction"sv && data.is_object()) {
        auto action = data.as_object().get_string("action"sv);
        auto ids = data.as_object().get_array("ids"sv);
        if (!action.has_value() || !ids.has_value() || ids->is_empty() || !consume_user_activation())
            return;
        if (*action == "pause"sv || *action == "resume"sv || *action == "forceStart"sv || *action == "retry"sv || *action == "cancel"sv || *action == "moveTop"sv || *action == "moveUp"sv || *action == "moveDown"sv || *action == "moveBottom"sv)
            queue_action(*action, *ids);
        return;
    }
    if (name == "clearCompleted"sv) {
        if (consume_user_activation())
            queue_action("clearCompleted"sv, {});
        return;
    }
    if (name == "pruneInactiveDownloads"sv) {
        JsonArray ids;
        for (auto const& entry : m_jobs.values()) {
            auto const& job = entry.as_object();
            auto id = job.get_string("id"sv);
            if (id.has_value() && is_finished_job(job))
                ids.must_append(*id);
        }
        if (!ids.is_empty() && consume_user_activation())
            queue_action("remove"sv, move(ids));
        return;
    }

    if (!data.is_object())
        return;
    if (name == "dragDownload"sv) {
        auto ids = data.as_object().get_array("ids"sv);
        if (!ids.has_value() || ids->is_empty() || ids->size() > m_jobs.size() || !consume_user_activation() || !QApplication::mouseButtons().testFlag(Qt::LeftButton) || !load_downloads())
            return;
        QSet<QString> selected;
        for (auto const& value : ids->values()) {
            if (value.is_string())
                selected.insert(qstring_from_ak_string(value.as_string()));
        }
        QStringList paths;
        for (auto const& entry : m_jobs.values()) {
            auto const& job = entry.as_object();
            if (selected.contains(qstring_from_ak_string(job.get_string("id"sv).value_or(String {}))) && DownloadCenterWindow::can_act(job, "dragDownload"sv))
                paths.append(qstring_from_ak_string(job.get_string("destination"sv).value_or(String {})));
        }
        paths.removeDuplicates();
        drag_download_files(paths);
        return;
    }
    auto id = data.as_object().get_string("id"sv);
    if (!id.has_value())
        return;
    if (name == "openDownload"sv || name == "showDownloadInFolder"sv || name == "copyURL"sv) {
        if (consume_user_activation())
            handle_file_action(*id, name);
        return;
    }

    StringView action;
    if (name == "cancelDownload"sv)
        action = "cancel"sv;
    else if (name == "pauseDownload"sv)
        action = "pause"sv;
    else if (name == "resumeDownload"sv)
        action = "resume"sv;
    else if (name == "retryDownload"sv)
        action = "retry"sv;
    else
        return;
    if (!consume_user_activation())
        return;
    JsonArray ids;
    ids.must_append(*id);
    queue_action(action, move(ids));
}

void DownloadsPage::queue_action(StringView action, JsonArray ids)
{
    if (!m_owner_view_id.has_value()) {
        send_message("downloadsError"_string, "The download page is no longer connected to its browsing session."_string);
        return;
    }
    JsonObject request;
    request.set("operation"sv, "action"sv);
    request.set("viewId"sv, *m_owner_view_id);
    request.set("action"sv, action);
    request.set("ids"sv, move(ids));
    auto result = RemoteDownloadCenter::the().request(request);
    if (!result.is_object() || !result.as_object().get_bool("ok"sv).value_or(false)) {
        auto error = result.is_object() ? result.as_object().get_string("error"sv) : Optional<String> {};
        send_message("downloadsError"_string, error.value_or("Unable to update downloads."_string));
        return;
    }
    schedule_snapshot();
}

void DownloadsPage::download_added(FileDownloader::Download const& download)
{
    if (download.is_private == m_is_private)
        schedule_snapshot();
}

void DownloadsPage::download_updated(FileDownloader::Download const& download)
{
    if (download.is_private != m_is_private)
        return;
    if (auto id = m_manager_ids.get(download.id); id.has_value())
        send_message("downloadUpdated"_string, serialize_download(*id, download));
}

void DownloadsPage::download_removed(u64, WebView::IsPrivate is_private)
{
    if (is_private == m_is_private)
        schedule_snapshot();
}

void DownloadsPage::schedule_snapshot()
{
    if (!m_snapshot_timer.isActive())
        m_snapshot_timer.start();
}

bool DownloadsPage::load_downloads()
{
    m_snapshot_timer.stop();
    JsonObject request;
    request.set("operation"sv, "snapshot"sv);
    if (!m_owner_view_id.has_value()) {
        send_message("downloadsError"_string, "The download page is no longer connected to its browsing session."_string);
        return false;
    }
    request.set("viewId"sv, *m_owner_view_id);

    auto result = RemoteDownloadCenter::the().request(request);
    if (!result.is_object() || !result.as_object().get_bool("ok"sv).value_or(false)) {
        auto error = result.is_object() ? result.as_object().get_string("error"sv) : Optional<String> {};
        send_message("downloadsError"_string, error.value_or("Unable to load downloads."_string));
        return false;
    }
    auto jobs = result.as_object().get_array("jobs"sv);
    if (!jobs.has_value()) {
        send_message("downloadsError"_string, "The download manager returned no history."_string);
        return false;
    }

    m_jobs.clear();
    m_manager_ids.clear();
    JsonArray serialized_downloads;
    for (auto const& entry : jobs->values()) {
        if (!entry.is_object())
            continue;
        auto const& job = entry.as_object();
        auto id = job.get_string("id"sv);
        if (!id.has_value())
            continue;
        m_jobs.must_append(job);
        auto state = job.get_string("state"sv).value_or("failed"_string);
        auto native_id = job.get_integer<u64>("downloadId"sv);
        if (native_id.has_value()) {
            m_manager_ids.set(*native_id, *id);
            auto download = RemoteDownloads::the().download(*native_id);
            if (download.has_value() && download->is_private == m_is_private) {
                serialized_downloads.must_append(serialize_download(*id, *download));
                continue;
            }
        }
        JsonObject row;
        row.set("id"sv, *id);
        bool torrent = job.get_string("kind"sv) == "torrent"sv;
        row.set("actions"sv, available_actions(job));
        row.set("url"sv, torrent ? String {} : job.get_string("url"sv).value_or(String {}));
        if (torrent) {
            row.set("kind"sv, "torrent"sv);
            row.set("details"sv, ak_string_from_qstring(DownloadCenterWindow::torrent_details(job)));
        }
        row.set("bytesPerSecond"sv, job.get("bytesPerSecond"sv).value_or(JsonValue {}));
        row.set("secondsRemaining"sv, job.get("secondsRemaining"sv).value_or(JsonValue {}));
        auto filename = job.get_string("filename"sv).value_or(String {});
        row.set("fileName"sv, filename.is_empty() ? job.get_string("name"sv).value_or(String {}) : filename);
        row.set("destination"sv, job.get_string("destination"sv).value_or(String {}));
        row.set("error"sv, job.get_string("error"sv).value_or(String {}));
        if (state == "running"sv)
            state = "in-progress"_string;
        else if (state == "complete"sv)
            state = "completed"_string;
        row.set("status"sv, state);
        row.set("canRetry"sv, job.get_bool("canRetry"sv).value_or(false));
        row.set("downloadedSize"sv, job.get_integer<u64>("downloadedSize"sv).value_or(0));
        row.set("totalSize"sv, job.get("totalSize"sv).value_or(JsonValue {}));
        serialized_downloads.must_append(move(row));
    }

    if (auto preferences = result.as_object().get_object("preferences"sv); preferences.has_value()) {
        JsonObject display;
        m_show_url = preferences->get_bool("showURL"sv).value_or(true);
        m_torrent_enabled = preferences->get_bool("torrentEnabled"sv).value_or(true);
        display.set("showURL"sv, m_show_url);
        display.set("torrentEnabled"sv, m_torrent_enabled);
        display.set("tableLayout"sv, preferences->get_object("tableLayout"sv).value_or(JsonObject {}));
        display.set("showTooltips"sv, preferences->get_bool("showTooltips"sv).value_or(true));
        send_message("downloadDisplayPreferences"_string, move(display));
    }
    send_message("loadDownloads"_string, move(serialized_downloads));
    return true;
}

void DownloadsPage::handle_file_action(String const& id, StringView action)
{
    if (!load_downloads())
        return;
    for (auto const& entry : m_jobs.values()) {
        auto const& job = entry.as_object();
        if (job.get_string("id"sv) != id || !DownloadCenterWindow::can_act(job, action))
            continue;
        if (action == "copyURL"sv) {
            if (m_show_url)
                QApplication::clipboard()->setText(qstring_from_ak_string(job.get_string("url"sv).value_or(String {})));
            return;
        }
        auto path = job.get_string("destination"sv);
        if (!path.has_value() || !QFileInfo::exists(qstring_from_ak_string(*path))) {
            send_message("downloadsError"_string, "The downloaded file is no longer available."_string);
            return;
        }
        QFileInfo file(qstring_from_ak_string(*path));
        if (action == "openDownload"sv && m_torrent_enabled && file.isFile() && file.suffix().compare(QStringLiteral("torrent"), Qt::CaseInsensitive) == 0) {
            if (auto* window = owner_window())
                open_torrent_picker(*window, *m_owner_view_id, m_is_private, file.absoluteFilePath());
            return;
        }
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(action == "showDownloadInFolder"sv && !file.isDir() ? file.absolutePath() : file.absoluteFilePath())))
            send_message("downloadsError"_string, "Unable to open the downloaded file."_string);
        return;
    }
}

}
