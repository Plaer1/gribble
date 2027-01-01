/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <LibTest/TestCase.h>
#include <LibURL/URL.h>
#include <UI/Qt/DownloadPresentation.h>

TEST_CASE(time_remaining_text)
{
    auto text = [](i64 seconds) {
        return Ladybird::download_time_remaining_text(AK::Duration::from_seconds(seconds));
    };

    EXPECT_EQ(text(0), "1 second left"_string);
    EXPECT_EQ(text(45), "45 seconds left"_string);
    EXPECT_EQ(text(59), "59 seconds left"_string);

    EXPECT_EQ(text(60), "1 minute left"_string);
    EXPECT_EQ(text(61), "2 minutes left"_string);
    EXPECT_EQ(text(59 * 60), "59 minutes left"_string);

    EXPECT_EQ(text(60 * 60), "1 hour left"_string);
    EXPECT_EQ(text(61 * 60), "1 hour 1 minute left"_string);
    EXPECT_EQ(text(90 * 60), "1 hour 30 minutes left"_string);
    EXPECT_EQ(text(7199), "2 hours left"_string);
    EXPECT_EQ(text(25 * 60 * 60), "25 hours left"_string);
}

TEST_CASE(status_text)
{
    WebView::FileDownloader::Download download {
        .id = 1,
        .is_private = WebView::IsPrivate::No,
        .url = URL::about_blank(),
        .destination = LexicalPath { "/tmp/file"sv },
        .status = WebView::FileDownloader::DownloadStatus::InProgress,
        .downloaded_size = 12'400'000,
        .total_size = 19'300'000,
        .error = {},
        .can_resume = true,
        .bytes_per_second = 862'500,
        .is_waiting_to_retry = false,
        .created_time = {},
    };
    EXPECT_EQ(Ladybird::download_status_text(download), "12.4 of 19.3 MB, 8 seconds left"_string);

    download.is_waiting_to_retry = true;
    EXPECT_EQ(Ladybird::download_status_text(download), "Waiting to retry, 12.4 of 19.3 MB downloaded"_string);
    download.is_waiting_to_retry = false;

    download.status = WebView::FileDownloader::DownloadStatus::Paused;
    EXPECT_EQ(Ladybird::download_status_text(download), "Paused at 12.4 of 19.3 MB"_string);
    download.status = WebView::FileDownloader::DownloadStatus::InProgress;

    download.total_size = {};
    EXPECT_EQ(Ladybird::download_status_text(download), "12.4 MB downloaded"_string);

    download.status = WebView::FileDownloader::DownloadStatus::Completed;
    download.downloaded_size = 4'200'000;
    EXPECT_EQ(Ladybird::download_status_text(download), "4.2 MB"_string);
    download.downloaded_size = 512;
    EXPECT_EQ(Ladybird::download_status_text(download), "512 bytes"_string);

    download.status = WebView::FileDownloader::DownloadStatus::Failed;
    download.error = "The connection was interrupted"_string;
    EXPECT_EQ(Ladybird::download_status_text(download), "Failed: The connection was interrupted"_string);
}

TEST_CASE(recent_downloads_in_compact_and_expanded_popover)
{
    JsonArray history;
    EXPECT(Ladybird::recent_downloads_for_popover(history, Ladybird::compact_download_count).is_empty());
    auto append = [&](StringView id, StringView state) {
        JsonObject row;
        row.set("id"sv, id);
        row.set("state"sv, state);
        history.must_append(move(row));
    };
    for (u64 id = 1; id <= 40; ++id)
        append(MUST(String::formatted("download:{}", id)), "complete"sv);
    for (auto limit : { Ladybird::compact_download_count, Ladybird::expanded_download_count }) {
        auto recent = Ladybird::recent_downloads_for_popover(history, limit);
        EXPECT_EQ(recent.size(), limit);
        for (size_t i = 0; i < recent.size(); ++i)
            EXPECT_EQ(recent[i]->get_string("id"sv).value(), MUST(String::formatted("download:{}", 40u - i)));
    }

    append("queue:1"sv, "running"sv);
    append("queue:2"sv, "seeding"sv);
    append("queue:3"sv, "paused"sv);
    append("queue:4"sv, "queued"sv);
    append("download:41"sv, "complete"sv);
    auto recent = Ladybird::recent_downloads_for_popover(history, Ladybird::compact_download_count);
    EXPECT_EQ(recent.size(), 4u);
    EXPECT_EQ(recent[0]->get_string("id"sv).value(), "queue:2"_string);
    EXPECT_EQ(recent[1]->get_string("id"sv).value(), "queue:1"_string);
    EXPECT_EQ(recent[2]->get_string("id"sv).value(), "queue:4"_string);
    EXPECT_EQ(recent[3]->get_string("id"sv).value(), "queue:3"_string);
    EXPECT(!Ladybird::finished_download(*recent[0]));
    EXPECT(Ladybird::finished_download(history[44].as_object()));
}

TEST_CASE(mixed_download_button)
{
    JsonObject summary;
    summary.set("active"sv, 1);
    summary.set("downloadedSize"sv, 75);
    summary.set("totalSize"sv, 100);
    summary.set("failed"sv, 2);
    summary.set("completed"sv, 4);
    WebView::FileDownloader::Download native {
        .url = URL::about_blank(),
        .destination = LexicalPath { "/tmp/file"sv },
        .downloaded_size = 50,
        .total_size = 400,
        .error = {},
        .bytes_per_second = {},
        .created_time = {},
    };
    auto state = Ladybird::downloads_button_state({ &native, 1 }, summary);
    EXPECT_EQ(state.active_download_count, 2u);
    EXPECT_EQ(state.active_download_progress.value(), 0.25);
    EXPECT_EQ(state.failed_download_count, 2u);
    EXPECT_EQ(state.completed_download_count, 4u);
    EXPECT_EQ(state.tooltip, "2 downloads (25%)"_string);
    summary.set("indeterminate"sv, true);
    EXPECT_EQ(Ladybird::downloads_button_state({ &native, 1 }, summary).tooltip, "2 downloads in progress"_string);
}
