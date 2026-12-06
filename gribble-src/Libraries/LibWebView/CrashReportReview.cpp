/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Hex.h>
#include <AK/WeakPtr.h>
#include <AK/StringBuilder.h>
#include <LibCrypto/Hash/Hash.h>
#include <LibCrypto/Hash/Hash.h>
#include <LibURL/URL.h>
#include <LibURL/Parser.h>
#include <LibWebView/ForkMetadata.h>
#include <LibWebView/CrashReportDiagnostics.h>
#include <LibWebView/CrashReportReview.h>
#include <LibWebView/SystemDescription.h>

namespace WebView {

static String to_string(StringView text)
{
    return String::from_utf8_with_replacement_character(text);
}

static ByteString sha256_hex(ReadonlyBytes bytes)
{
    return encode_hex(Crypto::Hash::digest(Crypto::Hash::HashKind::SHA256, bytes).bytes());
}

CrashReportReview::CrashReportReview(CrashReportStore& store)
    : m_store(store)
{
}

CrashReportReview::~CrashReportReview() = default;

ErrorOr<CrashReportReview::Report> CrashReportReview::open(ByteString const& report_name)
{
    VERIFY(!m_submission);

    m_report_name = {};
    m_text_digest = {};
    m_prepared_manifest = {};
    m_prepared_description = {};
    m_prepared_url = {};

    auto saved_report = TRY(m_store.saved_report(report_name));

    m_report_name = report_name;
    m_text_digest = sha256_hex(saved_report.text.bytes());

    // A submission sends what this same parse produces, so the user cannot be shown one reading of a report and send
    // another.
    auto diagnostics = CrashReportDiagnostics::parse(saved_report.text);

    Report report;
    report.name = report_name;

    auto add_field = [&](StringView label, StringView value, bool is_code = false) {
        if (!value.is_empty())
            report.fields.append({ to_string(label), to_string(value), is_code });
    };

    // A signal reads best as its name followed by its number.
    auto signal = [&](StringView prefix) {
        auto name = diagnostics.header(prefix);
        auto number = diagnostics.header(ByteString::formatted("{} number", prefix));
        if (name.is_empty() || number.is_empty())
            return name;
        return ByteString::formatted("{} ({})", name, number);
    };

    // Shown in local time.
    if (diagnostics.crashed_at.has_value()) {
        if (auto crashed_at = diagnostics.crashed_at->to_string("%Y-%m-%d %H:%M:%S"sv, UnixDateTime::LocalTime::Yes); !crashed_at.is_error())
            add_field("Crash date"sv, crashed_at.value().bytes_as_string_view());
    }
    for (auto header : CrashReportDiagnostics::failure_headers) {
        if (auto value = diagnostics.header(header); !value.is_empty()) {
            add_field(header, value, true);
            break;
        }
    }
    add_field("Termination signal"sv, signal("Termination signal"sv));
    if (auto name = diagnostics.header("Termination exception"sv); !name.is_empty()) {
        auto code = diagnostics.header("Termination exception code"sv);
        add_field("Termination exception"sv, code.is_empty() ? name : ByteString::formatted("{} ({})", name, code));
    }
    add_field("Ladybird version"sv, diagnostics.header("Version"sv), true);
    add_field("Platform"sv, diagnostics.header("Platform"sv));
    add_field("Process"sv, diagnostics.header("Process"sv));
    add_field("Architecture"sv, diagnostics.header("Architecture"sv));
    for (auto const& field : reported_system_fields)
        add_field(field.name, diagnostics.header(field.name));
    add_field("Git commit"sv, diagnostics.header("Git commit"sv), true);
    add_field("Sandbox"sv, diagnostics.header("Sandbox"sv));

    return report;
}

ErrorOr<ByteString> CrashReportReview::report_text() const
{
    VERIFY(!m_report_name.is_empty());
    return TRY(m_store.saved_report(m_report_name)).text;
}

Optional<String> CrashReportReview::website_from_url(URL::URL const& url)
{
    if (url.scheme() != "http"sv && url.scheme() != "https"sv)
        return {};

    auto website = url;
    website.set_username(""sv);
    website.set_password(""sv);
    auto serialized_website = website.serialize(URL::ExcludeFragment::Yes);
    if (serialized_website.bytes().size() > maximum_url_bytes)
        return {};
    return serialized_website;
}

Optional<String> CrashReportReview::new_issue_draft_url(StringView description, Optional<StringView> url)
{
    if (auto error = validate(description, url); error.has_value())
        return {};

    StringBuilder body;
    body.append("Crash details remain on this device. This draft does not submit or attach the local crash report.\n\n"sv);
    if (!description.is_empty()) {
        body.append("What I was doing:\n"sv);
        body.append(description);
        body.append("\n\n"sv);
    }
    if (url.has_value()) {
        auto parsed = URL::Parser::basic_parse(*url);
        if (!parsed.has_value())
            return {};
        auto safe_url = website_from_url(*parsed);
        if (!safe_url.has_value())
            return {};
        body.append("Website (included by choice):\n"sv);
        body.append(*safe_url);
        body.append("\n\n"sv);
    }
    body.append("Attach a crash report only if you have reviewed it and want to share it."sv);

    auto title = URL::percent_encode("Gribble crash report"sv, URL::PercentEncodeSet::Component);
    auto encoded_body = URL::percent_encode(body.string_view(), URL::PercentEncodeSet::Component);
    auto result = MUST(String::formatted("https://github.com/{}/issues/new?title={}&body={}", ForkMetadata::issue_repository, title, encoded_body));
    if (result.bytes().size() > 6000)
        return {};
    return result;
}

Optional<String> CrashReportReview::validate(StringView description, Optional<StringView> url)
{
    if (description.length() > maximum_description_bytes)
        return "This description is too long to include in a report."_string;
    if (!url.has_value())
        return {};
    if (url->is_empty())
        return "Enter a website URL or leave the option unchecked."_string;
    if (url->length() > maximum_url_bytes)
        return "This website URL is too long to include in a report."_string;
    if (!url->starts_with("http://"sv, CaseSensitivity::CaseInsensitive)
        && !url->starts_with("https://"sv, CaseSensitivity::CaseInsensitive))
        return "Enter an http or https URL."_string;
    return {};
}

Optional<String> CrashReportReview::send(String const&, Optional<String> const&)
{
    return "Crash reports stay on this device. Open a Gribble issue draft if you choose to report this crash."_string;
}

void CrashReportReview::set_prepared_submission(PreparedSubmission submission)
{
    m_prepared_manifest = move(submission.manifest);
    m_prepared_description = move(submission.description);
    m_prepared_url = move(submission.url);
}

ErrorOr<void> CrashReportReview::decline()
{
    VERIFY(!m_report_name.is_empty());
    return m_store.mark_seen(m_report_name);
}

// The report stays on the device, and sending it again sends the same submission, which the server recognizes if the
// canceled one reached it after all.
void CrashReportReview::cancel_sending()
{
    if (auto submission = move(m_submission))
        submission->cancel();
}

}
