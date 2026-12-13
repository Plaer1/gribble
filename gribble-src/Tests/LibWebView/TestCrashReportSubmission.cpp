/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "HeadlessTest.h"
#include <AK/LexicalPath.h>
#include <AK/Vector.h>
#include <LibCore/Directory.h>
#include <LibCore/Environment.h>
#include <LibCore/File.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/CrashReportOutbox.h>
#include <LibWebView/CrashReportReview.h>
#include <LibWebView/ReportSubmission.h>

static constexpr auto report_text = "Ladybird crash report, format 1\nProcess: ladybird-render\nVersion: 1.0\n"sv;

TEST_CASE(crash_report_submission_stays_local)
{
    Test::HeadlessTestEnvironment environment { "TestCrashReportSubmission"sv };
    auto app = TRY_OR_FAIL(environment.create_application());

    auto directory = LexicalPath::join(environment.directory(), "CrashReports"sv).string();
    auto reports = MUST(Core::Directory::create(directory, Core::Directory::CreateDirectories::Yes));
    auto name = ByteString { "2026-11-15T12-00-00Z-ladybird-render-abc123.txt"sv };
    auto file = MUST(reports.open(name, Core::File::OpenMode::Write));
    MUST(file->write_until_depleted(report_text.bytes()));

    WebView::CrashReportStore store { directory };
    WebView::CrashReportReview review { store };
    MUST(review.open(name));

    auto reason = review.send("A local review note"_string, {});
    VERIFY(reason.has_value());
    VERIFY(reason->contains("stay on this device"sv));
    VERIFY(!review.is_sending());
    VERIFY(FileSystem::exists(LexicalPath::join(directory, name).string()));

    WebView::CrashReportOutbox outbox { store };
    Vector<WebView::CrashReportOutbox::Report> previous_queue;
    previous_queue.append({ name, "Previously queued"_string, {} });
    outbox.send(move(previous_queue));
    VERIFY(!outbox.is_sending(name));
    VERIFY(MUST(store.pending_report_names()).contains_slow(name));

    auto upstream = URL::Parser::basic_parse("https://reports.app.ladybird.org/api/v1/reports"sv).release_value();
    VERIFY(!WebView::ReportSubmission::is_report_server_url(upstream));

    // A caller that bypasses review/outbox still cannot redirect the production transport.
    auto previous_endpoint = Core::Environment::get("LADYBIRD_REPORTS_ENDPOINT"sv);
    MUST(Core::Environment::set("LADYBIRD_REPORTS_ENDPOINT"sv, "http://127.0.0.1:9/collect"sv, Core::Environment::Overwrite::Yes));
    WebView::ReportSubmission::Contents contents;
    contents.kind = "crash"sv;
    contents.client_version = ByteString { "1.0"sv };
    WebView::ReportSubmission::Payload payload;
    payload.manifest = WebView::ReportSubmission::build_manifest(contents, {});
    auto submission = WebView::ReportSubmission::create(move(payload));
    bool failed = false;
    bool sent = false;
    u32 retry_count = 0;
    submission->on_failed = [&](auto, String reason) {
        failed = true;
        VERIFY(reason.contains("stay on this device"sv));
    };
    submission->on_sent = [&] { sent = true; };
    submission->on_retry = [&](auto, auto, auto, auto) { ++retry_count; };
    submission->start();
    VERIFY(failed);
    VERIFY(!sent);
    VERIFY(retry_count == 0);
    if (previous_endpoint.has_value())
        MUST(Core::Environment::set("LADYBIRD_REPORTS_ENDPOINT"sv, *previous_endpoint, Core::Environment::Overwrite::Yes));
    else
        MUST(Core::Environment::unset("LADYBIRD_REPORTS_ENDPOINT"sv));
}
