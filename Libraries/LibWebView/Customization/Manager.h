/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/HashMap.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/NonnullRefPtr.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <AK/kmalloc.h>
#include <LibDatabase/Database.h>
#include <LibWebView/Customization/Store.h>

namespace WebView::Customization {

struct WEBVIEW_API ManagerDiagnostic {
    String code;
    String message;
    size_t line { 0 };
    bool is_error { false };
};

struct WEBVIEW_API SourcePreview {
    Kind kind { Kind::Script };
    String name;
    String version;
    String description;
    Vector<String> requested_grants;
    Vector<String> dependencies;
    Vector<String> unknown_metadata;
    Vector<String> variables;
    Vector<ManagerDiagnostic> diagnostics;
    bool has_errors { false };
    bool valid { false };
};

struct WEBVIEW_API StagedReview {
    String review_key;
    String installation_id;
    u32 candidate_revision { 0 };
    Optional<u32> active_revision;
    SourcePreview preview;
    Vector<String> added_grants;
    bool overwrites_local_edits { false };
};

// Browser-owned manager state for a single persistent profile or ephemeral session.
// It never evaluates installed source or fetches dependencies.
class WEBVIEW_API Manager {
public:
    AK_ALLOC_WITH_KMALLOC;

    static constexpr size_t maximum_source_bytes = 2 * 1024 * 1024;
    static constexpr size_t maximum_review_keys = 16;
    static constexpr size_t maximum_diagnostics = 64;

    static ErrorOr<NonnullOwnPtr<Manager>> create(NonnullRefPtr<Database::Database>);

    ErrorOr<Vector<Summary>> list(size_t offset, size_t limit);
    ErrorOr<Optional<RevisionedInstallation>> active(StringView installation_id);

    ErrorOr<SourcePreview> preview_source(Kind, StringView source);
    ErrorOr<StagedReview> stage_source(Optional<StringView> existing_installation_id, Kind, String source, bool is_local_edit = false, i64 order = 0, bool enabled = true);
    ErrorOr<StagedReview> stage_import(Installation const&);
    ErrorOr<void> promote(StringView review_key, ReadonlySpan<String> acknowledged_added_grants, bool allow_overwrite_local_edits);
    ErrorOr<void> cancel_review(StringView review_key);

    ErrorOr<void> set_enabled(StringView installation_id, bool enabled);
    ErrorOr<void> rollback(StringView installation_id);
    ErrorOr<void> remove(StringView installation_id);

private:
    struct PendingReview {
        String installation_id;
        u32 candidate_revision { 0 };
        Optional<u32> active_revision;
        String candidate_digest;
        Optional<String> active_digest;
        Vector<String> added_grants;
        bool active_has_local_edits { false };
    };

    explicit Manager(NonnullOwnPtr<Store>);

    ErrorOr<StagedReview> stage_derived(Installation, SourcePreview);
    ErrorOr<Installation> derive_installation(Optional<StringView> existing_installation_id, Kind, String source, bool is_local_edit, i64 order, bool enabled, SourcePreview&);
    void invalidate_reviews(StringView installation_id);
    static ErrorOr<String> digest(RevisionedInstallation const&);

    NonnullOwnPtr<Store> m_store;
    HashMap<String, PendingReview> m_reviews;
};

}
