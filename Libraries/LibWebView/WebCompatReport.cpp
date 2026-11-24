/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Math.h>
#include <AK/StringBuilder.h>
#include <LibCore/BrowserVersion.h>
#include <LibCore/Promise.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Loader/UserAgent.h>
#include <LibWebCommon/WebView/PageInfo.h>
#include <LibWebView/Application.h>
#include <LibWebView/BuildInformation.h>
#include <LibWebView/ForkMetadata.h>
#include <LibWebView/ViewImplementation.h>
#include <LibWebView/WebCompatReport.h>

namespace WebView {

static constexpr auto browser_version = BROWSER_VERSION ""sv;
static constexpr auto platform = OS_STRING ""sv;
static constexpr auto architecture = CPU_STRING ""sv;

static constexpr auto build_configuration = BROWSER_BUILD_CONFIGURATION ""sv;

static String to_string(StringView text)
{
    return String::from_utf8_with_replacement_character(text);
}

static URL::URL page_url_without_credentials(URL::URL const& url)
{
    auto sanitized_url = url;
    sanitized_url.set_username(""sv);
    sanitized_url.set_password(""sv);
    return sanitized_url;
}

static String format_viewport_size(Gfx::IntSize size)
{
    return MUST(String::formatted("{}x{}", size.width(), size.height()));
}

static String format_zoom_level(double zoom_level)
{
    return MUST(String::formatted("{}%", round_to<int>(zoom_level * 100)));
}

WebCompatReport::Page WebCompatReport::describe_page(ViewImplementation const& view)
{
    // The viewport in CSS pixels, as the page sees it.
    auto device_size = view.viewport_size();
    auto scale = view.device_pixel_ratio() * view.zoom_level();
    Gfx::IntSize viewport_size {
        round_to<int>(static_cast<double>(device_size.width().value()) / scale),
        round_to<int>(static_cast<double>(device_size.height().value()) / scale),
    };

    return {
        .url = view.url(),
        .user_agent = Application::the().user_agent_string(),
        .viewport_size = viewport_size,
        .device_pixel_ratio = view.device_pixel_ratio(),
        .zoom_level = view.zoom_level(),
    };
}

// The dumps of how the page was laid out and painted, taken together so they describe the same moment. Each one starts
// with what it is: the layout tree with its viewport, the stacking context tree with "SC for", and the display list with
// its visual context tree.
NonnullRefPtr<Core::Promise<String>> WebCompatReport::request_page_dumps(ViewImplementation& view)
{
    return view.request_internal_page_info(PageInfoType::LayoutTree | PageInfoType::StackingContextTree | PageInfoType::DisplayList);
}

Optional<String> WebCompatReport::validate(StringView description)
{
    if (description.trim_whitespace().is_empty())
        return "Describe what is wrong with this website."_string;
    if (description.length() > maximum_description_bytes)
        return "This description is too long to include in a report."_string;
    return {};
}

WebCompatReport::WebCompatReport(Page page)
    : m_page(move(page))
{
}

WebCompatReport::~WebCompatReport() = default;

Vector<ReportDetail> WebCompatReport::details() const
{
    Vector<ReportDetail> details;
    details.append({ "Website"_string, page_url_without_credentials(m_page.url).serialize(), false });
    details.append({ "User agent"_string, m_page.user_agent, true });
    details.append({ "Viewport size"_string, format_viewport_size(m_page.viewport_size), false });
    details.append({ "Device pixel ratio"_string, MUST(String::formatted("{}", m_page.device_pixel_ratio)), false });
    details.append({ "Zoom level"_string, format_zoom_level(m_page.zoom_level), false });
    details.append({ "Gribble version"_string, to_string(browser_version), true });
    details.append({ "Platform"_string, to_string(platform), false });
    details.append({ "Architecture"_string, to_string(architecture), false });
    details.append({ "Git commit"_string, to_string(LADYBIRD_COMMIT), true });
    return details;
}

// Dumps that exceed the limit are cut at a character boundary, and say so.
void WebCompatReport::set_page_dumps(String dumps)
{
    auto bytes = dumps.bytes();
    if (bytes.size() <= maximum_page_dumps_bytes) {
        m_page_dumps = move(dumps);
        return;
    }

    auto length = maximum_page_dumps_bytes;
    while (length > 0 && (bytes[length] & 0xC0) == 0x80)
        --length;
    m_page_dumps = MUST(String::formatted("{}\n(Truncated)\n", StringView { bytes.slice(0, length) }));
}

ByteString WebCompatReport::diagnostics(IncludePageDumps include_page_dumps) const
{
    StringBuilder builder;
    builder.appendff("{} web compatibility report, format 1\n", ForkMetadata::product_name);
    builder.appendff("Version: {}\n", browser_version);
    builder.appendff("Upstream base: {}\n", ForkMetadata::upstream_base);
    builder.appendff("Platform: {}\n", platform);
    builder.appendff("Architecture: {}\n", architecture);
    builder.appendff("Git commit: {}\n", LADYBIRD_COMMIT);
    builder.appendff("Build configuration: {}\n", build_configuration);
    builder.appendff("URL: {}\n", page_url_without_credentials(m_page.url).serialize());
    builder.appendff("User agent: {}\n", m_page.user_agent);
    builder.appendff("Viewport size: {}\n", format_viewport_size(m_page.viewport_size));
    builder.appendff("Device pixel ratio: {}\n", m_page.device_pixel_ratio);
    builder.appendff("Zoom level: {}\n", format_zoom_level(m_page.zoom_level));

    if (include_page_dumps == IncludePageDumps::Yes && m_page_dumps.has_value())
        builder.appendff("\n{}", *m_page_dumps);

    return builder.to_byte_string();
}

Optional<URL::URL> WebCompatReport::new_website_issue_url(StringView description) const
{
    if (auto error = validate(description); error.has_value())
        return {};

    StringBuilder url;
    url.appendff("https://github.com/{}/issues/new?template=website_compatibility_report.yml", ForkMetadata::issue_repository);
    auto append_field = [&](StringView id, StringView value) {
        url.appendff("&{}={}", id, URL::percent_encode(value, URL::PercentEncodeSet::Component));
    };

    append_field("title"sv, "Website compatibility issue"sv);
    append_field("summary"sv, description);
    append_field("site-url"sv, page_url_without_credentials(m_page.url).serialize());
    append_field("user-agent"sv, m_page.user_agent);
    auto setup = ByteString::formatted("{} {}, {}, {}, upstream {}", ForkMetadata::product_name, browser_version, platform, architecture, ForkMetadata::upstream_base);
    append_field("browser-setup"sv, setup);

    // GitHub reports 414 for oversized prefill links. Page dumps and screenshots are exported locally instead.
    if (url.length() > maximum_issue_draft_url_bytes)
        return {};

    auto parsed = URL::Parser::basic_parse(url.string_view());
    if (!parsed.has_value())
        return {};
    return parsed.release_value();
}

URL::URL new_bug_report_url(BugReportDetails const& details)
{
    StringBuilder url;
    url.appendff("https://github.com/{}/issues/new?template=bug_report.yml", ForkMetadata::issue_repository);
    auto append_field = [&](StringView id, StringView value) {
        url.appendff("&{}={}", id, URL::percent_encode(value, URL::PercentEncodeSet::Component));
    };

    // NB: These are the IDs of the fields in .github/ISSUE_TEMPLATE/bug_report.yml, where the architecture is a choice
    //     of these values.
    append_field("title"sv, "Gribble bug report"sv);
    append_field("os"sv, platform);
    append_field("architecture"sv, architecture == "x86_64"sv || architecture == "AArch64"sv ? architecture : "Other"sv);
    append_field("commit"sv, LADYBIRD_COMMIT);
    append_field("browser-version"sv, browser_version);
    append_field("upstream-base"sv, ForkMetadata::upstream_base);
    StringBuilder build_flags;
    build_flags.appendff("Gribble {}, {}, upstream {}", browser_version, build_configuration, ForkMetadata::upstream_base);
    if (details.disable_sandbox == DisableSandbox::Yes)
        build_flags.append(", sandbox: off"sv);
    if (!details.gpu_painting_enabled)
        build_flags.append(", GPU painting: off"sv);
    append_field("build-flags"sv, build_flags.string_view());

    return URL::Parser::basic_parse(url.string_view()).release_value();
}

}
