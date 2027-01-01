/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Error.h>
#include <AK/JsonArray.h>
#include <AK/StdLibExtras.h>
#include <AK/StringView.h>
#include <UI/Qt/DownloadPresentation.h>
#include <UI/Qt/StringUtils.h>

#include <QObject>

namespace Ladybird {

static String download_count_text(u64 count, StringView singular, StringView plural)
{
    return MUST(String::formatted("{} {}", count, translated_ui_text(count == 1 ? singular : plural)));
}

static String download_percent_text(double progress)
{
    if (progress < 0.0)
        progress = 0.0;
    if (progress > 1.0)
        progress = 1.0;

    return MUST(String::formatted("{}%", static_cast<int>(progress * 100.0)));
}

struct SizeUnit {
    u64 divisor;
    StringView suffix;
};

// Sizes are given in the decimal units the system's file browser shows them in.
static SizeUnit unit_for_download_size(u64 size)
{
    static constexpr u64 kilobyte = 1000;
    static constexpr u64 megabyte = kilobyte * 1000;
    static constexpr u64 gigabyte = megabyte * 1000;
    static constexpr u64 terabyte = gigabyte * 1000;

    if (size < kilobyte)
        return { 1, "bytes"sv };
    if (size < megabyte)
        return { kilobyte, "KB"sv };
    if (size < gigabyte)
        return { megabyte, "MB"sv };
    if (size < terabyte)
        return { gigabyte, "GB"sv };
    return { terabyte, "TB"sv };
}

static String unitless_download_size_text(u64 size, SizeUnit unit)
{
    if (unit.divisor == 1)
        return MUST(String::formatted("{}", size));

    return MUST(String::formatted("{:.1f}", static_cast<double>(size) / static_cast<double>(unit.divisor)));
}

static String download_size_text(u64 size)
{
    auto unit = unit_for_download_size(size);
    return MUST(String::formatted("{} {}", unitless_download_size_text(size, unit), translated_ui_text(unit.suffix)));
}

String download_time_remaining_text(AK::Duration time_remaining)
{
    auto seconds = time_remaining.to_seconds();

    if (seconds < 60)
        return ak_string_from_qstring(ui_formatted("{} left", download_count_text(max(seconds, static_cast<i64>(1)), "second"sv, "seconds"sv)));

    auto total_minutes = (seconds + 59) / 60;
    if (total_minutes < 60)
        return ak_string_from_qstring(ui_formatted("{} left", download_count_text(total_minutes, "minute"sv, "minutes"sv)));

    auto hours = total_minutes / 60;
    auto minutes = total_minutes % 60;
    if (minutes == 0)
        return ak_string_from_qstring(ui_formatted("{} left", download_count_text(hours, "hour"sv, "hours"sv)));
    return ak_string_from_qstring(ui_formatted("{} {} left", download_count_text(hours, "hour"sv, "hours"sv), download_count_text(minutes, "minute"sv, "minutes"sv)));
}

String download_status_text(WebView::FileDownloader::Download const& download)
{
    using DownloadStatus = WebView::FileDownloader::DownloadStatus;

    // The progress bar beside the status shows how far along a download is, so the status says only how much of
    // it has arrived, such as "12.4 of 19.3 MB".
    auto downloaded_size_text = [&]() {
        if (download.total_size.has_value() && *download.total_size > 0) {
            auto unit = unit_for_download_size(*download.total_size);
            return ak_string_from_qstring(ui_formatted("{} of {} {}",
                unitless_download_size_text(min(download.downloaded_size, *download.total_size), unit),
                unitless_download_size_text(*download.total_size, unit),
                translated_ui_text(unit.suffix)));
        }
        return download_size_text(download.downloaded_size);
    };

    switch (download.status) {
    case DownloadStatus::InProgress:
        if (download.is_waiting_to_retry)
            return ak_string_from_qstring(ui_formatted("Waiting to retry, {} downloaded", downloaded_size_text()));

        if (auto time_remaining = download.estimated_time_remaining(); time_remaining.has_value())
            return ak_string_from_qstring(ui_formatted("{}, {}", downloaded_size_text(), download_time_remaining_text(*time_remaining)));
        if (!download.total_size.has_value() || *download.total_size == 0)
            return ak_string_from_qstring(ui_formatted("{} downloaded", downloaded_size_text()));
        return downloaded_size_text();
    case DownloadStatus::Paused:
        if (download.error.has_value() && !download.error->is_empty())
            return ak_string_from_qstring(ui_formatted("Paused: {}", *download.error));
        return ak_string_from_qstring(ui_formatted("Paused at {}", downloaded_size_text()));
    case DownloadStatus::Completed:
        // NB: A finished download is the one with nothing else to say, so its status is just its size.
        return download_size_text(download.downloaded_size);
    case DownloadStatus::Canceled:
        return ak_string_from_qstring(QObject::tr("Canceled"));
    case DownloadStatus::Failed:
        if (download.error.has_value() && !download.error->is_empty())
            return ak_string_from_qstring(ui_formatted("Failed: {}", *download.error));
        return ak_string_from_qstring(QObject::tr("Failed"));
    }
    VERIFY_NOT_REACHED();
}

bool finished_download(JsonObject const& job)
{
    auto state = job.get_string("state"sv);
    return state == "complete"sv || state == "canceled"sv || state == "failed"sv;
}

Vector<JsonObject const*> recent_downloads_for_popover(JsonArray const& jobs, size_t limit)
{
    // The Hub appends native history after managed jobs. Prefer active transfers
    // over queued and paused jobs, then fill the remaining slots with history.
    Vector<JsonObject const*> visible;
    visible.ensure_capacity(AK::min(jobs.size(), limit));
    for (int priority = 0; priority < 3; ++priority) {
        for (size_t i = jobs.size(); i > 0 && visible.size() < limit; --i) {
            auto const& job = jobs[i - 1].as_object();
            auto state = job.get_string("state"sv);
            auto waiting = state == "queued"sv || state == "paused"sv;
            if (priority == (finished_download(job) ? 2 : waiting ? 1 : 0))
                visible.append(&job);
        }
    }
    return visible;
}

DownloadsButtonState downloads_button_state(ReadonlySpan<WebView::FileDownloader::Download> downloads, JsonObject const& queue_summary)
{
    // Hub excludes all transfers with native IDs from these counters.
    DownloadsButtonState state;
    state.active_download_count = queue_summary.get_integer<u32>("active"sv).value_or(0);
    state.completed_download_count = queue_summary.get_integer<u32>("completed"sv).value_or(0);
    state.paused_download_count = queue_summary.get_integer<u32>("paused"sv).value_or(0);
    state.failed_download_count = queue_summary.get_integer<u32>("failed"sv).value_or(0);
    auto queued = queue_summary.get_integer<u32>("queued"sv).value_or(0);
    auto seeding = queue_summary.get_integer<u32>("seeding"sv).value_or(0);
    size_t unknown_active_download_count = queue_summary.get_bool("indeterminate"sv).value_or(false) ? 1 : 0;
    double known_downloaded_size = queue_summary.get_integer<u64>("downloadedSize"sv).value_or(0);
    double known_total_size = queue_summary.get_integer<u64>("totalSize"sv).value_or(0);

    for (auto const& download : downloads) {
        switch (download.status) {
        case WebView::FileDownloader::DownloadStatus::InProgress:
            ++state.active_download_count;
            if (download.total_size.has_value() && *download.total_size > 0) {
                known_downloaded_size += AK::min(download.downloaded_size, *download.total_size);
                known_total_size += *download.total_size;
            } else {
                ++unknown_active_download_count;
            }
            break;
        case WebView::FileDownloader::DownloadStatus::Paused:
            ++state.paused_download_count;
            break;
        case WebView::FileDownloader::DownloadStatus::Completed:
            ++state.completed_download_count;
            break;
        case WebView::FileDownloader::DownloadStatus::Canceled:
            break;
        case WebView::FileDownloader::DownloadStatus::Failed:
            ++state.failed_download_count;
            break;
        }
    }

    if (known_total_size > 0.0)
        state.active_download_progress = known_downloaded_size / known_total_size;

    if (state.active_download_count > 0) {
        if (state.active_download_progress.has_value() && unknown_active_download_count == 0) {
            if (state.active_download_count == 1)
                state.tooltip = ak_string_from_qstring(ui_formatted("Downloading ({})", download_percent_text(*state.active_download_progress)));
            else
                state.tooltip = ak_string_from_qstring(ui_formatted("{} downloads ({})", state.active_download_count, download_percent_text(*state.active_download_progress)));
        } else {
            state.tooltip = download_count_text(state.active_download_count, "download in progress"sv, "downloads in progress"sv);
        }
    } else if (state.failed_download_count > 0) {
        state.tooltip = download_count_text(state.failed_download_count, "download failed"sv, "downloads failed"sv);
    } else if (queued > 0) {
        state.tooltip = download_count_text(queued, "download queued"sv, "downloads queued"sv);
    } else if (seeding > 0) {
        state.tooltip = download_count_text(seeding, "torrent seeding"sv, "torrents seeding"sv);
    } else if (state.paused_download_count > 0) {
        state.tooltip = download_count_text(state.paused_download_count, "download paused"sv, "downloads paused"sv);
    } else {
        state.tooltip = ak_string_from_qstring(QObject::tr("Downloads"));
    }

    return state;
}

}
