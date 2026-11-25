/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteString.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/WebCompatReport.h>

using namespace WebView;

static WebCompatReport::Page test_page()
{
    return {
        .url = URL::Parser::basic_parse("https://user:secret@example.com/broken?private=value"sv).release_value(),
        .user_agent = "Mozilla/5.0 Gribble/1.0"_string,
        .viewport_size = { 1280, 720 },
        .device_pixel_ratio = 2,
        .zoom_level = 1.1,
    };
}

TEST_CASE(web_compat_report_draft_and_local_export)
{
    VERIFY(WebCompatReport::validate(""sv) == "Describe what is wrong with this website."sv);
    VERIFY(WebCompatReport::validate(" \n "sv) == "Describe what is wrong with this website."sv);
    VERIFY(!WebCompatReport::validate("The menu does not open"sv).has_value());

    auto long_description = ByteString::repeated('a', WebCompatReport::maximum_description_bytes + 1);
    VERIFY(WebCompatReport::validate(long_description) == "This description is too long to include in a report."sv);

    WebCompatReport report { test_page() };
    auto issue_url = report.new_website_issue_url("The menu & tab #1 + café"sv);
    VERIFY(issue_url.has_value());
    auto serialized_url = issue_url->serialize();
    VERIFY(serialized_url.bytes_as_string_view().starts_with("https://github.com/Plaer1/gribble/issues/new?template=website_compatibility_report.yml"sv));
    VERIFY(serialized_url.contains("summary=The%20menu%20%26%20tab%20%231%20%2B%20caf%C3%A9"sv));
    VERIFY(serialized_url.contains("site-url=https%3A%2F%2Fexample.com%2Fbroken%3Fprivate%3Dvalue"sv));
    VERIFY(!serialized_url.contains("user%3Asecret"sv));
    VERIFY(!serialized_url.contains("secret"sv));
    VERIFY(serialized_url.contains("user-agent=Mozilla%2F5.0%20Gribble%2F1.0"sv));
    VERIFY(serialized_url.contains("browser-setup=Gribble"sv));

    auto too_long_for_url = ByteString::repeated('x', WebCompatReport::maximum_issue_draft_url_bytes);
    VERIFY(!report.new_website_issue_url(too_long_for_url).has_value());

    auto diagnostics_without_dumps = report.diagnostics(WebCompatReport::IncludePageDumps::Yes);
    VERIFY(diagnostics_without_dumps.starts_with("Gribble web compatibility report, format 1\n"sv));
    VERIFY(diagnostics_without_dumps.contains("Upstream base: 37fc28c05f7a8be4227bf9c1efd570abe183ff44\n"sv));
    VERIFY(diagnostics_without_dumps.contains("URL: https://example.com/broken?private=value\n"sv));
    VERIFY(!diagnostics_without_dumps.contains("secret"sv));
    VERIFY(diagnostics_without_dumps.contains("Viewport size: 1280x720\n"sv));
    VERIFY(diagnostics_without_dumps.contains("Zoom level: 110%\n"sv));

    auto page_dumps = "Layout tree:\nViewport <#document>\n\nDisplay list:\nFillRect\n"sv;
    report.set_page_dumps(String::from_utf8_without_validation(page_dumps.bytes()));
    VERIFY(report.has_page_dumps());
    VERIFY(!report.new_website_issue_url("The menu does not open"sv)->serialize().contains("Layout%20tree"sv));
    VERIFY(report.diagnostics(WebCompatReport::IncludePageDumps::No) == diagnostics_without_dumps);
    VERIFY(report.diagnostics(WebCompatReport::IncludePageDumps::Yes).ends_with(ByteString::formatted("\n\n{}", page_dumps)));

    auto bug_url = new_bug_report_url({ .disable_sandbox = DisableSandbox::No }).serialize();
    VERIFY(bug_url.bytes_as_string_view().starts_with("https://github.com/Plaer1/gribble/issues/new?template=bug_report.yml"sv));
    VERIFY(bug_url.contains("browser-version="sv));
    VERIFY(bug_url.contains("upstream-base=37fc28c05f7a8be4227bf9c1efd570abe183ff44"sv));
}

TEST_CASE(new_bug_report_url)
{
    auto plain_url = WebView::new_bug_report_url({}).serialize();
    auto plain = plain_url.bytes_as_string_view();
    EXPECT(plain.starts_with("https://github.com/LadybirdBrowser/ladybird/issues/new?template=bug_report.yml&"sv));
    EXPECT(plain.contains("&build-flags=Ladybird%20"sv));
    EXPECT(!plain.contains("sandbox"sv));
    EXPECT(!plain.contains("painting"sv));

    WebView::BugReportDetails details {
        .disable_sandbox = WebView::DisableSandbox::Yes,
        .gpu_painting_enabled = false,
    };
    auto detailed_url = WebView::new_bug_report_url(details).serialize();
    auto detailed = detailed_url.bytes_as_string_view();
    EXPECT(detailed.ends_with("%2C%20sandbox%3A%20off%2C%20GPU%20painting%3A%20off"sv));
}
