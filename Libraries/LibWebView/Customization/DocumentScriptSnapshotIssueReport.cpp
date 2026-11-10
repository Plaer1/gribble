/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonParser.h>
#include <AK/HashTable.h>
#include <LibWebView/Customization/DocumentScriptSnapshotIssueReport.h>

namespace WebView::Customization {

static constexpr size_t maximum_issue_report_bytes = 128 * 1024;
static constexpr size_t maximum_reported_issues = 256;
static constexpr size_t maximum_issue_code_bytes = 96;

ErrorOr<ValidatedDocumentScriptSnapshotIssueReport, SnapshotIssueReportError> validate_document_script_snapshot_issue_report(
    StringView encoded_report,
    DocumentScriptSnapshotIdentity const& report_identity,
    DocumentScriptSnapshotIdentity const& expected_identity,
    ReadonlySpan<String> expected_installation_ids,
    ReadonlySpan<u32> expected_revisions,
    bool require_expected_installations)
{
    if (encoded_report.bytes().size() > maximum_issue_report_bytes)
        return SnapshotIssueReportError::TooLarge;
    if (!(report_identity == expected_identity))
        return SnapshotIssueReportError::WrongSnapshotIdentity;
    if (expected_installation_ids.size() != expected_revisions.size())
        return SnapshotIssueReportError::InvalidPayload;

    auto parsed = JsonParser::parse(encoded_report);
    if (parsed.is_error() || !parsed.value().is_object())
        return SnapshotIssueReportError::InvalidPayload;
    auto const& root = parsed.value().as_object();
    if (root.size() != 3 || root.get_u32("version"sv) != 1u)
        return SnapshotIssueReportError::InvalidPayload;
    auto snapshot_was_discarded = root.get_bool("discarded"sv);
    if (!snapshot_was_discarded.has_value())
        return SnapshotIssueReportError::InvalidPayload;
    auto issues = root.get_array("issues"sv);
    if (!issues.has_value() || issues->size() > maximum_reported_issues)
        return SnapshotIssueReportError::InvalidPayload;

    Vector<Web::Customization::WireDocumentScriptSnapshotIssue> validated;
    validated.ensure_capacity(issues->size());
    HashTable<String> seen_installations;
    for (auto const& value : issues->values()) {
        if (!value.is_object())
            return SnapshotIssueReportError::InvalidPayload;
        auto const& object = value.as_object();
        auto installation_id = object.get_string("id"sv);
        auto revision = object.get_u32("revision"sv);
        auto code = object.get_string("code"sv);
        if (object.size() != 3 || !installation_id.has_value() || installation_id->is_empty()
            || !revision.has_value() || !code.has_value() || code->is_empty() || code->bytes().size() > maximum_issue_code_bytes)
            return SnapshotIssueReportError::InvalidPayload;
        if (installation_id->bytes().size() > 128)
            return SnapshotIssueReportError::InvalidPayload;
        for (auto ch : installation_id->bytes()) {
            if (!(is_ascii_alphanumeric(ch) || ch == '-' || ch == '_'))
                return SnapshotIssueReportError::InvalidPayload;
        }
        for (auto ch : code->bytes()) {
            // Runtime diagnostics may be human-readable, but excluding controls and JSON
            // escape characters keeps the 256-entry report's encoded-size bound predictable.
            if (ch < 0x20 || ch > 0x7e || ch == '"' || ch == '\\')
                return SnapshotIssueReportError::InvalidPayload;
        }
        if (seen_installations.contains(*installation_id))
            return SnapshotIssueReportError::InvalidPayload;
        seen_installations.set(*installation_id);

        if (require_expected_installations) {
            bool expected_installation = false;
            for (size_t index = 0; index < expected_installation_ids.size(); ++index) {
                if (expected_installation_ids[index] == *installation_id && expected_revisions[index] == *revision) {
                    expected_installation = true;
                    break;
                }
            }
            if (!expected_installation)
                return SnapshotIssueReportError::UnauthorizedInstallation;
        }

        validated.append(Web::Customization::WireDocumentScriptSnapshotIssue {
            .installation_id = *installation_id,
            .revision = *revision,
            .code = *code,
        });
    }
    return ValidatedDocumentScriptSnapshotIssueReport {
        .issues = move(validated),
        .snapshot_was_discarded = *snapshot_was_discarded,
    };
}

bool document_script_snapshot_issue_matches_token(
    DocumentScriptSnapshotIdentity const& report_identity,
    Web::Customization::WireDocumentScriptSnapshotIssue const& issue,
    DocumentScriptSnapshotTokenIdentity const& token)
{
    return report_identity == token.snapshot
        && issue.installation_id == token.installation_id
        && issue.revision == token.revision;
}

void append_unique_document_script_snapshot_issues(
    Vector<Web::Customization::WireDocumentScriptSnapshotIssue>& existing,
    ReadonlySpan<Web::Customization::WireDocumentScriptSnapshotIssue> validated_issues)
{
    constexpr size_t maximum_reported_issues = 256;
    HashTable<String> seen_installations;
    for (auto const& issue : existing)
        seen_installations.set(issue.installation_id);
    for (auto const& issue : validated_issues) {
        if (!seen_installations.contains(issue.installation_id) && existing.size() < maximum_reported_issues) {
            existing.append(issue);
            seen_installations.set(issue.installation_id);
        }
    }
}

}
