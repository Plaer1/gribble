/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibCore/Timer.h>
#include <LibWebView/CrashReportReview.h>
#include <LibWebView/Forward.h>

namespace WebView {

class CrashReportOutboxObserver;

// Compatibility surface for older callers. This fork keeps reports local and ignores queued send requests.
class WEBVIEW_API CrashReportOutbox {
public:
    struct Report {
        ByteString name;
        String description;
        Optional<String> url {};
        Optional<CrashReportReview::PreparedSubmission> earlier_attempt {};
    };

    static CrashReportOutbox& the();
    explicit CrashReportOutbox(CrashReportStore& = CrashReportStore::the());

    void start_removing_expired_reports();
    // Ignores legacy queued-send calls.
    void send(Vector<Report>);
    // Returns the local-only explanation; it does not send or queue the report.
    Optional<String> send_from_review(CrashReportReview&, String const& description, Optional<String> const& url);
    void remove(ReadonlySpan<ByteString> names);
    void discard_all();

    bool is_sending(ByteString const&) const { return false; }
    bool could_not_send(ByteString const&) const { return false; }
    Optional<CrashReportReview::PreparedSubmission> failed_attempt(ByteString const&) const { return {}; }
    size_t waiting_report_count() const;

    void reports_changed();
    void add_observer(Badge<CrashReportOutboxObserver>, CrashReportOutboxObserver&);
    void remove_observer(Badge<CrashReportOutboxObserver>, CrashReportOutboxObserver&);

private:
    void remove_expired_reports();

    CrashReportStore& m_store;
    Vector<CrashReportOutboxObserver&> m_observers;
    RefPtr<Core::Timer> m_expiry_timer;
};

class WEBVIEW_API CrashReportOutboxObserver {
public:
    CrashReportOutboxObserver();
    virtual ~CrashReportOutboxObserver();
    virtual void crash_reports_changed() = 0;
};

}
