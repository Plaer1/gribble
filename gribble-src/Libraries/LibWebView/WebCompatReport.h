/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/NonnullRefPtr.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <LibCore/Forward.h>
#include <LibGfx/Size.h>
#include <LibURL/URL.h>
#include <LibWebView/Forward.h>
#include <LibWebView/Options.h>
#include <LibWebView/ReportDetail.h>
#include <LibWebView/ReportSubmission.h>
#include <LibWebView/SystemDescription.h>

namespace WebView {

class WEBVIEW_API WebCompatReport {
public:
    AK_ALLOC_WITH_KMALLOC;

    static constexpr size_t maximum_description_bytes = 16384;
    static constexpr size_t maximum_page_dumps_bytes = 8 * MiB;
    static constexpr size_t maximum_issue_draft_url_bytes = 6000;

    struct Page {
        URL::URL url;
        String user_agent;
        Gfx::IntSize viewport_size;
        double device_pixel_ratio { 1 };
        double zoom_level { 1 };
    };

    enum class IncludePageDumps : bool {
        No,
        Yes,
    };

    static Page describe_page(ViewImplementation const&);
    static NonnullRefPtr<Core::Promise<String>> request_page_dumps(ViewImplementation&);
    static Optional<String> validate(StringView description);

    explicit WebCompatReport(Page);
    ~WebCompatReport();

    Page const& page() const { return m_page; }
    Vector<ReportDetail> details() const;

    void set_page_dumps(String);
    bool has_page_dumps() const { return m_page_dumps.has_value(); }

    ByteString diagnostics(IncludePageDumps) const;

    Optional<URL::URL> new_website_issue_url(StringView description) const;

private:
    Page m_page;
    Vector<ReportedSystemDetail> m_system;
    Optional<String> m_page_dumps;
};

// What a new bug report says about how this browser runs, beyond the details of its build.
struct BugReportDetails {
    DisableSandbox disable_sandbox { DisableSandbox::No };
    bool gpu_painting_enabled { true };
};

// A new issue on GitHub, with the given details and what we know of this build already filled in.
WEBVIEW_API URL::URL new_bug_report_url(BugReportDetails const&);

}
