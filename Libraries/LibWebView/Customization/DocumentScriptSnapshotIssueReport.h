/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Utf16String.h>
#include <LibWebCommon/Customization/DocumentScriptDescriptors.h>
#include <LibWebCommon/HTML/CrossProcessId.h>
#include <LibWebCommon/Page/PageId.h>
#include <LibWebView/Export.h>

namespace WebView::Customization {

struct WEBVIEW_API DocumentScriptSnapshotIdentity {
    Web::PageId page_id;
    u64 view_id { 0 };
    Web::HTML::CrossProcessId navigable_id;
    Utf16String navigation_id;
    Web::HTML::CrossProcessId document_id;

    bool operator==(DocumentScriptSnapshotIdentity const&) const = default;
};

struct WEBVIEW_API DocumentScriptSnapshotInstallationRevision {
    String installation_id;
    u32 revision { 0 };
};

struct WEBVIEW_API DocumentScriptSnapshotTokenIdentity {
    DocumentScriptSnapshotIdentity snapshot;
    String installation_id;
    u32 revision { 0 };
};

enum class SnapshotIssueReportError {
    TooLarge,
    InvalidPayload,
    WrongSnapshotIdentity,
    UnauthorizedInstallation,
};

struct WEBVIEW_API ValidatedDocumentScriptSnapshotIssueReport {
    Vector<Web::Customization::WireDocumentScriptSnapshotIssue> issues;
    bool snapshot_was_discarded { false };
};

// Validates the entire bounded renderer report before any caller mutates browser state.
WEBVIEW_API ErrorOr<ValidatedDocumentScriptSnapshotIssueReport, SnapshotIssueReportError> validate_document_script_snapshot_issue_report(
    StringView encoded_report,
    DocumentScriptSnapshotIdentity const& report_identity,
    DocumentScriptSnapshotIdentity const& expected_identity,
    ReadonlySpan<String> expected_installation_ids,
    ReadonlySpan<u32> expected_revisions,
    bool require_expected_installations = true);

// Used by Runtime to ensure a validated issue can revoke only the exact document/install revision
// which received the original browser-issued snapshot.
WEBVIEW_API bool document_script_snapshot_issue_matches_token(
    DocumentScriptSnapshotIdentity const& report_identity,
    Web::Customization::WireDocumentScriptSnapshotIssue const&,
    DocumentScriptSnapshotTokenIdentity const&);

WEBVIEW_API void append_unique_document_script_snapshot_issues(
    Vector<Web::Customization::WireDocumentScriptSnapshotIssue>& existing,
    ReadonlySpan<Web::Customization::WireDocumentScriptSnapshotIssue> validated_issues);

}
