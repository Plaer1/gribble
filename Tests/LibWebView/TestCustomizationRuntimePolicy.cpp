/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/StringBuilder.h>
#include <AK/StringBuilder.h>
#include <LibDatabase/Database.h>
#include <LibHTTP/HeaderList.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Customization/DocumentScriptDescriptors.h>
#include <LibWebCommon/Customization/UserCSSResourcePolicy.h>
#include <LibWebView/Customization/DocumentScriptSnapshotIssueReport.h>
#include <LibWebView/Customization/NetworkFetch.h>
#include <LibWebView/Customization/Runtime.h>
#include <LibWebView/Customization/Store.h>
#include <LibWebView/Customization/XhrResponseHeaders.h>

using namespace WebView::Customization;

TEST_CASE(xhr_response_header_budget_checks_exact_boundary_and_overflow)
{
    auto exact_boundary = next_xhr_response_headers_serialized_size(0, 1, maximum_xhr_response_headers_bytes - 5);
    EXPECT(exact_boundary.has_value());
    EXPECT_EQ(*exact_boundary, maximum_xhr_response_headers_bytes);
    EXPECT(!next_xhr_response_headers_serialized_size(0, 1, maximum_xhr_response_headers_bytes - 4).has_value());

    EXPECT(!next_xhr_response_headers_serialized_size(NumericLimits<size_t>::max() - 1, 1, 1).has_value());
    EXPECT(!next_xhr_response_headers_serialized_size(0, NumericLimits<size_t>::max(), 0).has_value());

    auto exact_headers = HTTP::HeaderList::create();
    exact_headers->append({ ByteString { "X"sv }, ByteString::repeated('a', maximum_xhr_response_headers_bytes - 5) });
    auto serialized = serialize_xhr_response_headers(*exact_headers);
    EXPECT(!serialized.is_error());
    if (!serialized.is_error())
        EXPECT_EQ(serialized.value().bytes().size(), maximum_xhr_response_headers_bytes);

    auto oversized_headers = HTTP::HeaderList::create();
    oversized_headers->append({ ByteString { "X"sv }, ByteString::repeated('a', maximum_xhr_response_headers_bytes - 4) });
    EXPECT(serialize_xhr_response_headers(*oversized_headers).is_error());
}

static URL::URL url(StringView text)
{
    return URL::Parser::basic_parse(text).release_value();
}

static DocumentScriptSnapshotIdentity snapshot_identity()
{
    return {
        .page_id = Web::PageId { 11 },
        .view_id = 44,
        .navigable_id = { .namespace_id = 2, .local_id = 9 },
        .navigation_id = Utf16String::from_utf8("navigation-a"sv),
        .document_id = { .namespace_id = 2, .local_id = 31 },
    };
}

static String encode_snapshot_issues(ReadonlySpan<Web::Customization::WireDocumentScriptSnapshotIssue> issues, bool discarded = false)
{
    JsonArray records;
    for (auto const& issue : issues) {
        JsonObject record;
        record.set("id"sv, issue.installation_id);
        record.set("revision"sv, issue.revision);
        record.set("code"sv, issue.code);
        records.must_append(move(record));
    }
    JsonObject root;
    root.set("version"sv, 1);
    root.set("discarded"sv, discarded);
    root.set("issues"sv, move(records));
    return root.serialized();
}

static void append_expected_snapshot_installations(Vector<String>& ids, Vector<u32>& revisions)
{
    ids.append("script-a"_string);
    revisions.append(3);
    ids.append("script-b"_string);
    revisions.append(4);
}

TEST_CASE(snapshot_issue_report_requires_exact_page_navigation_and_document_identity)
{
    auto expected = snapshot_identity();
    Vector<String> expected_ids;
    Vector<u32> expected_revisions;
    append_expected_snapshot_installations(expected_ids, expected_revisions);
    Vector<Web::Customization::WireDocumentScriptSnapshotIssue> issue_list {
        { .installation_id = "script-a"_string, .revision = 3, .code = "value-record-missing"_string },
    };
    auto encoded = encode_snapshot_issues(issue_list);

    auto validate = [&](DocumentScriptSnapshotIdentity actual) {
        return validate_document_script_snapshot_issue_report(encoded, actual, expected, expected_ids, expected_revisions);
    };
    EXPECT(!validate(expected).is_error());

    auto wrong_page = expected;
    wrong_page.page_id = Web::PageId { 12 };
    EXPECT_EQ(validate(wrong_page).error(), SnapshotIssueReportError::WrongSnapshotIdentity);

    auto wrong_view = expected;
    ++wrong_view.view_id;
    EXPECT_EQ(validate(wrong_view).error(), SnapshotIssueReportError::WrongSnapshotIdentity);

    auto wrong_navigable = expected;
    ++wrong_navigable.navigable_id.local_id;
    EXPECT_EQ(validate(wrong_navigable).error(), SnapshotIssueReportError::WrongSnapshotIdentity);

    auto wrong_navigation = expected;
    wrong_navigation.navigation_id = Utf16String::from_utf8("navigation-b"sv);
    EXPECT_EQ(validate(wrong_navigation).error(), SnapshotIssueReportError::WrongSnapshotIdentity);

    auto wrong_document = expected;
    ++wrong_document.document_id.local_id;
    EXPECT_EQ(validate(wrong_document).error(), SnapshotIssueReportError::WrongSnapshotIdentity);
}

TEST_CASE(menu_command_display_budget_bounds_rows_and_aggregate_label_bytes)
{
    MenuCommandDisplayBudget row_budget;
    for (size_t i = 0; i < MenuCommandDisplayBudget::maximum_rows; ++i)
        EXPECT(row_budget.try_add(1));
    EXPECT_EQ(row_budget.row_count(), MenuCommandDisplayBudget::maximum_rows);
    EXPECT_EQ(row_budget.retained_label_bytes(), MenuCommandDisplayBudget::maximum_rows);
    EXPECT(!row_budget.try_add(1));
    EXPECT_EQ(row_budget.omitted_count(), 1u);

    MenuCommandDisplayBudget byte_budget;
    EXPECT(byte_budget.try_add(MenuCommandDisplayBudget::maximum_label_bytes));
    EXPECT_EQ(byte_budget.retained_label_bytes(), MenuCommandDisplayBudget::maximum_label_bytes);
    EXPECT(!byte_budget.try_add(1));
    EXPECT_EQ(byte_budget.row_count(), 1u);
    EXPECT_EQ(byte_budget.omitted_count(), 1u);
    EXPECT(!byte_budget.try_add(SIZE_MAX));
    EXPECT_EQ(byte_budget.omitted_count(), 2u);

    StringBuilder long_name;
    for (size_t i = 0; i < 100; ++i)
        long_name.append("é"sv);
    auto displayed_name = MenuCommandDisplayBudget::bounded_script_name(long_name.string_view());
    EXPECT(displayed_name.bytes().size() <= 128u);
    EXPECT(displayed_name.bytes_as_string_view().ends_with("…"sv));
    EXPECT(!displayed_name.bytes_as_string_view().is_empty());
}

TEST_CASE(snapshot_issue_report_rejects_unknown_revision_and_mixed_invalid_reports_atomically)
{
    auto expected = snapshot_identity();
    Vector<String> expected_ids;
    Vector<u32> expected_revisions;
    append_expected_snapshot_installations(expected_ids, expected_revisions);

    Vector<Web::Customization::WireDocumentScriptSnapshotIssue> wrong_revision {
        { .installation_id = "script-a"_string, .revision = 2, .code = "first"_string },
    };
    EXPECT_EQ(validate_document_script_snapshot_issue_report(encode_snapshot_issues(wrong_revision), expected, expected, expected_ids, expected_revisions).error(), SnapshotIssueReportError::UnauthorizedInstallation);

    Vector<Web::Customization::WireDocumentScriptSnapshotIssue> mixed_report {
        { .installation_id = "script-a"_string, .revision = 3, .code = "authorized"_string },
        { .installation_id = "forged-installation"_string, .revision = 1, .code = "forged"_string },
    };
    auto mixed = validate_document_script_snapshot_issue_report(encode_snapshot_issues(mixed_report), expected, expected, expected_ids, expected_revisions);
    EXPECT(mixed.is_error());
    EXPECT_EQ(mixed.error(), SnapshotIssueReportError::UnauthorizedInstallation);

    auto report_with_extra_field = MUST(String::from_utf8("{\"version\":1,\"issues\":[{\"id\":\"script-a\",\"revision\":3,\"code\":\"x\",\"extra\":true}]}"sv));
    EXPECT_EQ(validate_document_script_snapshot_issue_report(report_with_extra_field, expected, expected, expected_ids, expected_revisions).error(), SnapshotIssueReportError::InvalidPayload);

    auto oversized_report = MUST(String::repeated('x', 128 * 1024 + 1));
    EXPECT_EQ(validate_document_script_snapshot_issue_report(oversized_report, expected, expected, expected_ids, expected_revisions).error(), SnapshotIssueReportError::TooLarge);
}

TEST_CASE(snapshot_issue_report_duplicates_are_deduplicated_and_token_match_is_document_scoped)
{
    auto expected = snapshot_identity();
    Vector<String> expected_ids;
    Vector<u32> expected_revisions;
    append_expected_snapshot_installations(expected_ids, expected_revisions);
    Vector<Web::Customization::WireDocumentScriptSnapshotIssue> duplicate_reports {
        { .installation_id = "script-a"_string, .revision = 3, .code = "value-record-missing"_string },
        { .installation_id = "script-a"_string, .revision = 3, .code = "value-record-missing"_string },
    };
    auto duplicate_report = validate_document_script_snapshot_issue_report(encode_snapshot_issues(duplicate_reports), expected, expected, expected_ids, expected_revisions);
    EXPECT_EQ(duplicate_report.error(), SnapshotIssueReportError::InvalidPayload);
    Vector<Web::Customization::WireDocumentScriptSnapshotIssue> merged;
    append_unique_document_script_snapshot_issues(merged, duplicate_reports);
    EXPECT_EQ(merged.size(), 1u);

    auto const& issue = merged[0];
    DocumentScriptSnapshotTokenIdentity matching_token {
        .snapshot = expected,
        .installation_id = "script-a"_string,
        .revision = 3,
    };
    EXPECT(document_script_snapshot_issue_matches_token(expected, issue, matching_token));

    auto sibling_installation = matching_token;
    sibling_installation.installation_id = "script-b"_string;
    sibling_installation.revision = 4;
    EXPECT(!document_script_snapshot_issue_matches_token(expected, issue, sibling_installation));

    auto newer_document = matching_token;
    ++newer_document.snapshot.document_id.local_id;
    EXPECT(!document_script_snapshot_issue_matches_token(expected, issue, newer_document));

    auto newer_navigation = matching_token;
    newer_navigation.snapshot.navigation_id = Utf16String::from_utf8("navigation-new"sv);
    EXPECT(!document_script_snapshot_issue_matches_token(expected, issue, newer_navigation));

    auto other_view = matching_token;
    ++other_view.snapshot.view_id;
    EXPECT(!document_script_snapshot_issue_matches_token(expected, issue, other_view));
}

TEST_CASE(snapshot_report_preserves_all_256_descriptor_omissions_with_bounded_wire_size)
{
    auto identity = snapshot_identity();
    Vector<String> ids;
    Vector<u32> revisions;
    Vector<Web::Customization::WireDocumentScriptSnapshotIssue> issues;
    for (u32 index = 0; index < 256; ++index) {
        StringBuilder id_builder;
        id_builder.append_repeated('a', 116);
        id_builder.appendff("{}", index);
        auto id = MUST(id_builder.to_string());
        ids.append(id);
        revisions.append(index + 1);
        issues.append({ .installation_id = move(id), .revision = index + 1, .code = MUST(String::repeated('x', 96)) });
    }
    auto encoded = encode_snapshot_issues(issues);
    EXPECT(encoded.bytes().size() <= 128 * 1024);
    auto validated = validate_document_script_snapshot_issue_report(encoded, identity, identity, ids, revisions);
    EXPECT(!validated.is_error());
    EXPECT_EQ(validated.value().issues.size(), 256u);

    issues.append({ .installation_id = "extra-installation"_string, .revision = 1, .code = "omitted"_string });
    EXPECT_EQ(validate_document_script_snapshot_issue_report(encode_snapshot_issues(issues), identity, identity, ids, revisions).error(), SnapshotIssueReportError::InvalidPayload);
}

TEST_CASE(snapshot_terminal_reports_acknowledge_success_and_discard)
{
    auto identity = snapshot_identity();
    Vector<String> ids;
    Vector<u32> revisions;
    append_expected_snapshot_installations(ids, revisions);
    Vector<Web::Customization::WireDocumentScriptSnapshotIssue> no_issues;

    auto success = MUST(validate_document_script_snapshot_issue_report(encode_snapshot_issues(no_issues), identity, identity, ids, revisions));
    EXPECT(!success.snapshot_was_discarded);
    EXPECT(success.issues.is_empty());

    auto discarded = MUST(validate_document_script_snapshot_issue_report(encode_snapshot_issues(no_issues, true), identity, identity, ids, revisions));
    EXPECT(discarded.snapshot_was_discarded);
    EXPECT(discarded.issues.is_empty());
}

TEST_CASE(delayed_snapshot_report_after_status_eviction_matches_only_exact_issued_token)
{
    // The runtime bounds its status cache to 256 records. A late report remains useful only
    // when its full UI-issued identity and installation/revision still name a live token.
    auto delayed_identity = snapshot_identity();
    Vector<DocumentScriptSnapshotIdentity> active_documents;
    for (u32 index = 0; index < 300; ++index) {
        auto identity = delayed_identity;
        identity.document_id.local_id += index;
        active_documents.append(move(identity));
    }
    auto const& delayed = active_documents[0];
    Vector<Web::Customization::WireDocumentScriptSnapshotIssue> issue_list {
        { .installation_id = "script-a"_string, .revision = 3, .code = "value-record-missing"_string },
    };
    Vector<String> no_expected_ids;
    Vector<u32> no_expected_revisions;
    auto validated = MUST(validate_document_script_snapshot_issue_report(
        encode_snapshot_issues(issue_list), delayed, delayed, no_expected_ids, no_expected_revisions, false));
    EXPECT_EQ(validated.issues.size(), 1u);

    DocumentScriptSnapshotTokenIdentity exact_token {
        .snapshot = delayed,
        .installation_id = "script-a"_string,
        .revision = 3,
    };
    EXPECT(document_script_snapshot_issue_matches_token(delayed, validated.issues[0], exact_token));
    auto newer_navigation = exact_token;
    newer_navigation.snapshot.navigation_id = Utf16String::from_utf8("navigation-new"sv);
    EXPECT(!document_script_snapshot_issue_matches_token(delayed, validated.issues[0], newer_navigation));
    auto sibling_document = exact_token;
    sibling_document.snapshot = active_documents[1];
    EXPECT(!document_script_snapshot_issue_matches_token(delayed, validated.issues[0], sibling_document));

    auto discarded = MUST(validate_document_script_snapshot_issue_report(
        encode_snapshot_issues(ReadonlySpan<Web::Customization::WireDocumentScriptSnapshotIssue> {}, true), delayed, delayed, no_expected_ids, no_expected_revisions, false));
    EXPECT(discarded.snapshot_was_discarded);
    EXPECT(discarded.issues.is_empty());
}

TEST_CASE(connect_allowlist_matches_hosts_subdomains_self_and_wildcard)
{
    auto connects = Array { "example.com"_string, "localhost"_string };
    auto self = Optional<URL::URL> { url("https://page.test/index.html"sv) };
    EXPECT(connect_allows(connects, url("https://example.com/api"sv), self));
    EXPECT(connect_allows(connects, url("https://api.example.com/api"sv), self));
    EXPECT(!connect_allows(connects, url("https://notexample.com/api"sv), self));
    EXPECT(!connect_allows(connects, url("https://example.com.evil.test/"sv), self));
    EXPECT(connect_allows(connects, url("http://localhost:8080/"sv), self));
    EXPECT(connect_allows(connects, url("https://page.test/other"sv), self));
    EXPECT(!connect_allows(connects, url("https://other.test/"sv), self));
    EXPECT(!connect_allows(connects, url("ftp://example.com/"sv), self));
    EXPECT(!connect_allows(connects, url("data:text/plain,x"sv), self));

    auto wildcard = Array { "*"_string };
    EXPECT(connect_allows(wildcard, url("https://anything.test/"sv), {}));
    EXPECT(!connect_allows({}, url("https://anything.test/"sv), {}));
}

TEST_CASE(user_script_clipboard_accepts_only_canonical_text_formats)
{
    EXPECT_EQ(user_script_clipboard_mime_type("text/plain"sv).value(), "text/plain"sv);
    EXPECT_EQ(user_script_clipboard_mime_type("text/html"sv).value(), "text/html"sv);
    EXPECT(!user_script_clipboard_mime_type("image/svg+xml"sv).has_value());
    EXPECT(!user_script_clipboard_mime_type("text/html; charset=utf-8"sv).has_value());
    EXPECT(!user_script_clipboard_mime_type(""sv).has_value());
}

TEST_CASE(grants_map_to_native_capabilities)
{
    auto grants = Array { "GM_getValue"_string, "GM_setValue"_string, "GM.xmlHttpRequest"_string, "GM_getTab"_string, "GM_saveTab"_string, "unsafeWindow"_string, "GM_cookie"_string };
    auto capabilities = capabilities_for_grants(grants);
    EXPECT(capabilities.contains_slow(Capability::ValueWrite));
    EXPECT(capabilities.contains_slow(Capability::ValueRead));
    EXPECT(capabilities.contains_slow(Capability::Network));
    EXPECT(capabilities.contains_slow(Capability::TabStorage));
    EXPECT(!capabilities.contains_slow(Capability::Download));
    EXPECT_EQ(capabilities.size(), 4u);
    auto get_tab_only = capabilities_for_grants(Array { "GM_getTab"_string });
    EXPECT_EQ(get_tab_only.size(), 1u);
    EXPECT(get_tab_only.contains_slow(Capability::TabStorage));
    auto save_tab_only = capabilities_for_grants(Array { "GM_saveTab"_string });
    EXPECT_EQ(save_tab_only.size(), 1u);
    EXPECT(save_tab_only.contains_slow(Capability::TabStorage));
    auto modern_get_tab_only = capabilities_for_grants(Array { "GM.getTab"_string });
    EXPECT_EQ(modern_get_tab_only.size(), 1u);
    EXPECT(modern_get_tab_only.contains_slow(Capability::TabStorage));
    auto modern_save_tab_only = capabilities_for_grants(Array { "GM.saveTab"_string });
    EXPECT_EQ(modern_save_tab_only.size(), 1u);
    EXPECT(modern_save_tab_only.contains_slow(Capability::TabStorage));
    auto modern_add_style_only = capabilities_for_grants(Array { "GM.addStyle"_string });
    EXPECT_EQ(modern_add_style_only.size(), 1u);
    EXPECT(modern_add_style_only.contains_slow(Capability::AddStyle));
    auto modern_add_element_only = capabilities_for_grants(Array { "GM.addElement"_string });
    EXPECT_EQ(modern_add_element_only.size(), 1u);
    EXPECT(modern_add_element_only.contains_slow(Capability::AddStyle));
    auto legacy_get_tabs_only = capabilities_for_grants(Array { "GM_getTabs"_string });
    EXPECT_EQ(legacy_get_tabs_only.size(), 1u);
    EXPECT(legacy_get_tabs_only.contains_slow(Capability::TabStorage));
    auto modern_get_tabs_only = capabilities_for_grants(Array { "GM.getTabs"_string });
    EXPECT_EQ(modern_get_tabs_only.size(), 1u);
    EXPECT(modern_get_tabs_only.contains_slow(Capability::TabStorage));
    EXPECT(capabilities_for_grants(Array { "GM_getTab"_string }).contains_slow(Capability::TabStorage));
    EXPECT(capabilities_for_grants(Array { "GM_getValue"_string }).contains_slow(Capability::ValueRead));
    auto set_only = capabilities_for_grants(Array { "GM_setValue"_string });
    EXPECT(set_only.contains_slow(Capability::ValueWrite));
    EXPECT(!set_only.contains_slow(Capability::ValueRead));
    EXPECT(capabilities_for_grants({}).is_empty());
}

TEST_CASE(user_script_urls_open_install_review)
{
    auto page = install_page_for_navigation(url("https://example.com/scripts/fixture.user.js?x=1"sv));
    EXPECT(page.has_value());
    EXPECT(page->serialize().starts_with_bytes("about:customization?install="sv));
    EXPECT(install_page_for_navigation(url("https://example.com/style.USER.CSS"sv)).has_value());
    EXPECT(!install_page_for_navigation(url("https://example.com/app.js"sv)).has_value());
    EXPECT(!install_page_for_navigation(url("file:///tmp/a.user.js"sv)).has_value());
}

TEST_CASE(user_css_resource_policy_rejects_fetching_constructs)
{
    using Web::Customization::check_user_css_resource_policy;
    using Web::Customization::is_safe_user_css_png_image_component_value;
    using Web::Customization::UserCSSResourcePolicyViolation;
    EXPECT(!check_user_css_resource_policy("a { color: red; } /* url(x) @import */ b::before { content: \"url(x) @import\"; }"sv).is_error());
    EXPECT(!check_user_css_resource_policy("@media (min-width: 1px) { a { --x: linear-gradient(red, blue) } }"sv).is_error());
    EXPECT(!check_user_css_resource_policy("a { --accent: #ff0000; color: #ff0000; }"sv).is_error());
    EXPECT(!check_user_css_resource_policy("a { background-image: url(\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNgYGD4DwABBAEAX+XDSwAAAABJRU5ErkJggg==\") }"sv).is_error());
    EXPECT(is_safe_user_css_png_image_component_value("url(\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNgYGD4DwABBAEAX+XDSwAAAABJRU5ErkJggg==\")"sv));
    EXPECT(is_safe_user_css_png_image_component_value(" URL( 'data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNgYGD4DwABBAEAX+XDSwAAAABJRU5ErkJggg==' ) "sv));
    EXPECT(!is_safe_user_css_png_image_component_value("url(https://example.test/image.png)"sv));
    EXPECT(!is_safe_user_css_png_image_component_value("url(\"data:image/svg+xml,%3Csvg%3E\")"sv));
    EXPECT(!is_safe_user_css_png_image_component_value("url(\"data:image/png;base64,AAAA\")"sv));
    EXPECT(!is_safe_user_css_png_image_component_value("url(\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNgYGD4DwABBAEAX+XDSwAAAABJRU5ErkJggg==\"); color:red"sv));

    auto violation = [](StringView css) { return check_user_css_resource_policy(css).error().violation; };
    EXPECT_EQ(violation("@import url(x.css);"sv), UserCSSResourcePolicyViolation::Import);
    EXPECT_EQ(violation("@IMPORT 'x.css';"sv), UserCSSResourcePolicyViolation::Import);
    EXPECT_EQ(violation("a { background: url(https://evil.test/x.png) }"sv), UserCSSResourcePolicyViolation::ExternalURL);
    EXPECT_EQ(violation("a { --x: URL( 'x.png' ) }"sv), UserCSSResourcePolicyViolation::ExternalURL);
    EXPECT_EQ(violation("a { background: URL('DaTa:image/svg+xml,%3Csvg%3E') }"sv), UserCSSResourcePolicyViolation::ExternalURL);
    EXPECT_EQ(violation("a { background: url('data:image/png;base64,PGh0bWw+PGltZyBzcmM9Imh0dHA6Ly8xMjcuMC4wLjE6MS9uby1oaXQiPjwvaHRtbD4=') }"sv), UserCSSResourcePolicyViolation::ExternalURL);
    EXPECT_EQ(violation("a { background: url(data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNgYGD4DwABBAEAX+XDSwAAAABJRU5ErkJggg==) }"sv), UserCSSResourcePolicyViolation::ExternalURL);
    EXPECT_EQ(violation("a { background: url('data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAEAEAAAABCAYAAACx4wBCAAAACUlEQVR4nGMAAAABAAFe/335AAAAAElFTkSuQmCC') }"sv), UserCSSResourcePolicyViolation::ExternalURL);
    EXPECT_EQ(violation("a { background: url('data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSIAAAADUlEQVR4nGNgYGD4DwABBAEAX+XDSwAAAABJRU5ErkJggg==') }"sv), UserCSSResourcePolicyViolation::ExternalURL);
    EXPECT_EQ(violation("a { background: url('data:image/png;base64,iVBORw0KGgoAAAANSURBVHicY2BgYPgPAAEEAQBf5cNLAAAADUlIRFIAAAABAAAAAQgGAAAAHxXEiQAAAABJRU5ErkJggg==') }"sv), UserCSSResourcePolicyViolation::ExternalURL);
    EXPECT_EQ(violation("a { background: url('data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAACnRFWHRDb21tZW50AGhpoqJYZgAAAA1JREFUeJxjYGBg+A8AAQQBAF/lw0sAAAAASUVORK5CYII=') }"sv), UserCSSResourcePolicyViolation::ExternalURL);
    EXPECT_EQ(violation("a { background: url('data:image/png;base64,AAAA%3D%3D') }"sv), UserCSSResourcePolicyViolation::ExternalURL);
    EXPECT_EQ(violation("a { background: url('data:image/png;charset=utf-8;base64,AAAA') }"sv), UserCSSResourcePolicyViolation::ExternalURL);
    EXPECT_EQ(violation("a { background: url('data:image/png;base64,AA=A') }"sv), UserCSSResourcePolicyViolation::ExternalURL);
    EXPECT_EQ(violation("a { --image: url(data:image/gif;base64,R0lG) }"sv), UserCSSResourcePolicyViolation::ExternalURL);
    EXPECT_EQ(violation("@font-face { src: url(font.woff) }"sv), UserCSSResourcePolicyViolation::ExternalURL);
    EXPECT_EQ(violation("a { background: image-set(\"x.png\" 1x) }"sv), UserCSSResourcePolicyViolation::ResourceFunction);
    EXPECT_EQ(violation("a { background-image: var(--page-image) }"sv), UserCSSResourcePolicyViolation::UnresolvedVariable);
    EXPECT_EQ(violation("a { background-image: var(--missing, var(--page-image, url('https://evil.test/x.png'))) }"sv), UserCSSResourcePolicyViolation::UnresolvedVariable);
    EXPECT_EQ(violation("a { --local-image: var(--page-image); background-image: var(--local-image) }"sv), UserCSSResourcePolicyViolation::UnresolvedVariable);
    EXPECT_EQ(violation("a { color: VAR( --ordinary-color, red ) }"sv), UserCSSResourcePolicyViolation::UnresolvedVariable);
    EXPECT_EQ(violation("a { background-image: var/**/(--page-image) }"sv), UserCSSResourcePolicyViolation::UnresolvedVariable);
    EXPECT_EQ(violation("a { background: u\\72l(x.png) }"sv), UserCSSResourcePolicyViolation::EscapeOutsideString);
    EXPECT_EQ(violation("a { content: \"open }"sv), UserCSSResourcePolicyViolation::UnterminatedString);
    EXPECT_EQ(violation("a { } /* open"sv), UserCSSResourcePolicyViolation::UnterminatedComment);

    StringBuilder oversized_data_url;
    oversized_data_url.append("a { background: url(\"data:image/png;base64,"sv);
    oversized_data_url.append_repeated('A', 512 * 1024);
    oversized_data_url.append("\") }"sv);
    EXPECT_EQ(violation(oversized_data_url.string_view()), UserCSSResourcePolicyViolation::ExternalURL);
}

TEST_CASE(dependency_cache_and_snapshot_values_are_bounded)
{
    auto database = MUST(Database::Database::create_memory_backed({ .foreign_keys = Database::Database::ForeignKeys::Yes }));
    MUST(Store::migrate_schema(*database));
    auto store = MUST(Store::create(database));

    EXPECT(!MUST(store->cached_dependency("https://cdn.test/lib.js"sv)).has_value());
    MUST(store->set_cached_dependency("https://cdn.test/lib.js"sv, "text/javascript"sv, "var x = 1;"sv.bytes()));
    auto cached = MUST(store->cached_dependency("https://cdn.test/lib.js"sv));
    EXPECT(cached.has_value());
    EXPECT_EQ(cached->content_type, "text/javascript"sv);
    EXPECT_EQ(cached->body_base64, "dmFyIHggPSAxOw=="sv);
    EXPECT_EQ(MUST(store->cached_dependency_body_base64_size("https://cdn.test/lib.js"sv)).value(), cached->body_base64.bytes().size());
    MUST(store->set_cached_dependency("https://cdn.test/lib.js"sv, "text/plain"sv, "y"sv.bytes()));
    EXPECT_EQ(MUST(store->cached_dependency("https://cdn.test/lib.js"sv))->content_type, "text/plain"sv);
    EXPECT(store->set_cached_dependency("file:///etc/passwd"sv, "text/plain"sv, "x"sv.bytes()).is_error());

    Installation installation {
        .id = "script-a"_string,
        .kind = Kind::Script,
        .name = "A"_string,
        .version = "1"_string,
        .source = "// ==UserScript==\n// @name A\n// ==/UserScript==\n"_string,
        .provenance_json = "{}"_string,
        .grants = {},
        .dependencies = {},
        .order = 0,
        .enabled = true,
        .has_local_edits = false,
    };
    auto revision = MUST(store->stage_install(installation));
    auto pending = MUST(store->pending_installation("script-a"sv));
    VERIFY(pending.has_value());
    MUST(store->promote_staged("script-a"sv, revision, {}, pending->installation_incarnation, pending->mutation_generation));
    MUST(store->set_value("script-a"sv, "b"sv, "\"two\""sv));
    MUST(store->set_value("script-a"sv, "a"sv, "1"sv));
    auto values = MUST(store->values_for_snapshot("script-a"sv, 1024));
    EXPECT_EQ(values.size(), 2u);
    EXPECT_EQ(values[0].key, "a"sv);
    EXPECT_EQ(values[1].data, "\"two\""sv);
    EXPECT(store->values_for_snapshot("script-a"sv, 4).is_error());
}

TEST_CASE(dependency_snapshot_size_preflight_rejects_fanout_before_materialization)
{
    Vector<DependencySnapshotEntrySize> entries;
    entries.ensure_capacity(256);
    for (size_t i = 0; i < 256; ++i) {
        entries.append({
            .encoded_body_bytes = 8 * 1024 * 1024,
            .url_bytes = 64,
            .resource_name_bytes = 16,
            .is_resource = true,
        });
    }
    // The sizing pass operates only on scalar lengths; it rejects this fan-out before
    // Runtime copies, base64-decodes, or builds JSON objects for any dependency body.
    EXPECT(estimate_dependency_snapshot_payload_size(entries, 128).is_error());

    Vector<DependencySnapshotEntrySize> small_entries {
        { .encoded_body_bytes = 128, .is_resource = false },
        { .encoded_body_bytes = 256, .url_bytes = 40, .resource_name_bytes = 8, .is_resource = true },
    };
    auto estimate = MUST(estimate_dependency_snapshot_payload_size(small_entries, 64));
    EXPECT(estimate < Runtime::maximum_script_gm_payload_bytes);

    Vector<DependencySnapshotEntrySize> resource_body {
        { .encoded_body_bytes = 1024 * 1024, .url_bytes = 48, .resource_name_bytes = 8, .is_resource = true },
    };
    auto resource_estimate = MUST(estimate_dependency_snapshot_payload_size(resource_body, 64));
    EXPECT(resource_estimate < 2 * 1024 * 1024);
}

TEST_CASE(dependency_snapshot_reads_one_consistent_cache_generation)
{
    auto database = MUST(Database::Database::create_memory_backed({ .foreign_keys = Database::Database::ForeignKeys::Yes }));
    MUST(Store::migrate_schema(*database));
    auto store = MUST(Store::create(database));
    MUST(store->set_cached_dependency("https://cdn.test/same-length.js"sv, "text/javascript"sv, "old"sv.bytes()));

    Vector<String> urls { "https://cdn.test/same-length.js"_string };
    bool concurrent_replacement_was_blocked = false;
    bool size_preflight_had_one_entry = false;
    auto snapshot = MUST(store->cached_dependencies_for_snapshot(urls, [&](ReadonlySpan<size_t> body_sizes) -> ErrorOr<bool> {
        size_preflight_had_one_entry = body_sizes.size() == 1;
        // This attempts a same-length cache replacement after preflight but before body read.
        // The Store transaction prevents the preflight and body read from mixing generations.
        concurrent_replacement_was_blocked = store->set_cached_dependency("https://cdn.test/same-length.js"sv, "text/javascript"sv, "new"sv.bytes()).is_error();
        return true;
    }));
    EXPECT(size_preflight_had_one_entry);
    EXPECT(concurrent_replacement_was_blocked);
    EXPECT_EQ(snapshot.status, CachedDependencySnapshotStatus::Ready);
    EXPECT_EQ(snapshot.dependencies.size(), 1u);
    EXPECT_EQ(snapshot.dependencies[0].body_base64, "b2xk"sv);

    // Once the snapshot transaction is complete, a replacement can proceed normally.
    MUST(store->set_cached_dependency("https://cdn.test/same-length.js"sv, "text/javascript"sv, "new"sv.bytes()));
    EXPECT_EQ(MUST(store->cached_dependency("https://cdn.test/same-length.js"sv))->body_base64, "bmV3"sv);
}

TEST_CASE(wire_descriptors_round_trip_gm_payload)
{
    Web::Customization::WireDocumentScriptDescriptor descriptor {
        .installation_id = "script-a"_string,
        .revision = 3,
        .source = "void 0;"_string,
        .patterns = { .matches = { "https://example.com/*"_string }, .includes = {}, .excludes = {}, .exclude_matches = {}, .noframes = false },
        .stage = Web::Customization::WireDocumentScriptRunStage::Idle,
        .order = 2,
        .gm = "{\"data\":{}}"_string,
    };
    auto encoded = MUST(Web::Customization::serialize_wire_document_script_descriptors({ &descriptor, 1 }));
    auto decoded = MUST(Web::Customization::parse_wire_document_script_descriptors(encoded));
    EXPECT_EQ(decoded.size(), 1u);
    EXPECT_EQ(decoded[0].gm, "{\"data\":{}}"sv);

    descriptor.gm = {};
    auto plain = MUST(Web::Customization::serialize_wire_document_script_descriptors({ &descriptor, 1 }));
    EXPECT(!plain.contains("\"gm\""sv));
    EXPECT(MUST(Web::Customization::parse_wire_document_script_descriptors(plain))[0].gm.is_empty());
}
